/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC encoding in software with x265 (GPL-2.0-or-later): 4:2:0 and 4:4:4, 8 and 10 bit
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/* An encoder only, for HEVC only, built only when asked for twice (WITH_X265 and
 * WITH_GPL_CODECS): x265 is GPL, so a FreeRDP linked with it can only be distributed under the
 * GPL's terms. Registered before Kvazaar: a build that has it was made for it.
 *
 * x265 holds one API per bit depth (x265_api_get(8), x265_api_get(10), a multilib build has
 * both); h264->hevcBitDepth picks it. The planes handed to Compress have 8 bit samples for 8
 * bits and 16 bit words (the value in the low bits) for 10, as x265's pictures of that depth.
 *
 * Low delay: --preset ultrafast --tune zerolatency (no B frames, no lookahead, no frame
 * parallelism), one picture in and its bitstream out, the parameter sets with every key picture,
 * only the first picture a key picture. Constant QP by default, a bit rate with VBR. The VUI says
 * BT.709 full range, as the YUV conversions in libfreerdp/primitives compute it. */

#include <freerdp/config.h>

#include <stdio.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/string.h>
#include <freerdp/log.h>

#include <x265.h>

#include "h264.h"

typedef struct
{
	const x265_api* api;
	x265_param* param;
	x265_encoder* enc;
	x265_picture* pic;
	UINT32 width;
	UINT32 height;
	UINT32 bitDepth;
	BOOL i444;
	H264_RATECONTROL_MODE rateControl;
	UINT32 qp;
	UINT32 bitRate;
	UINT32 frameRate;
	int64_t pts;
	BYTE* data; /**< the last picture's bitstream, owned here until the next Compress */
	size_t size;
	BOOL named; /**< the log has named the encoder */
} H264_CONTEXT_X265;

static void x265_close(H264_CONTEXT_X265* sys)
{
	WINPR_ASSERT(sys);
	if (sys->enc)
		sys->api->encoder_close(sys->enc);
	sys->enc = nullptr;
	if (sys->pic)
		sys->api->picture_free(sys->pic);
	sys->pic = nullptr;
	if (sys->param)
		sys->api->param_free(sys->param);
	sys->param = nullptr;
}

WINPR_ATTR_NODISCARD
static BOOL x265_set(H264_CONTEXT* h264, H264_CONTEXT_X265* sys, const char* name,
                     const char* value)
{
	if (sys->api->param_parse(sys->param, name, value) == 0)
		return TRUE;
	WLog_Print(h264->log, WLOG_ERROR, "x265 refuses --%s %s", name, value);
	return FALSE;
}

/* a new encoder for the context's size, depth, chroma format and rate control */
WINPR_ATTR_NODISCARD
static BOOL x265_open(H264_CONTEXT* h264, H264_CONTEXT_X265* sys)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(sys);

	x265_close(sys);
	if ((h264->width == 0) || (h264->height == 0) || (h264->width > INT32_MAX) ||
	    (h264->height > INT32_MAX))
		return FALSE;

	sys->param = sys->api->param_alloc();
	if (!sys->param ||
	    (sys->api->param_default_preset(sys->param, "ultrafast", "zerolatency") != 0))
		return FALSE;

	const UINT32 frameRate = (h264->FrameRate > 0) ? h264->FrameRate : 30;
	const UINT32 threads = (h264->NumberOfThreads > 0) ? h264->NumberOfThreads : 4;
	char pools[16] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(pools, sizeof(pools), "%" PRIu32, threads);

	x265_param* p = sys->param;
	p->sourceWidth = (int)h264->width;
	p->sourceHeight = (int)h264->height;
	p->internalCsp = h264->hevc444 ? X265_CSP_I444 : X265_CSP_I420;
	p->fpsNum = frameRate;
	p->fpsDenom = 1;
	p->bRepeatHeaders = 1;
	p->bAnnexB = 1;
	p->keyframeMax = -1; /* the first picture only; a new key picture is a new encoder */
	p->bframes = 0;
	p->lookaheadDepth = 0;
	p->frameNumThreads = 1;
	p->vui.bEnableVideoSignalTypePresentFlag = 1;
	p->vui.bEnableVideoFullRangeFlag = 1;
	p->vui.bEnableColorDescriptionPresentFlag = 1;
	p->vui.colorPrimaries = 1; /* BT.709 */
	p->vui.transferCharacteristics = 1;
	p->vui.matrixCoeffs = 1;
	if (!x265_set(h264, sys, "pools", pools))
		return FALSE;

	/* constant quality by default; a bit rate (kbit/s) for VBR */
	if (h264->RateControlMode == H264_RATECONTROL_VBR)
	{
		p->rc.rateControlMode = X265_RC_ABR;
		p->rc.bitrate = (int)MAX(1u, MIN(h264->BitRate / 1000u, (UINT32)INT32_MAX));
	}
	else
	{
		p->rc.rateControlMode = X265_RC_CQP;
		p->rc.qp = (int)MIN(h264->QP, 51);
	}

	const char* profile = h264->hevc444 ? ((h264->hevcBitDepth > 8) ? "main444-10" : "main444-8")
	                                    : ((h264->hevcBitDepth > 8) ? "main10" : "main");
	if (sys->api->param_apply_profile(p, profile) != 0)
	{
		WLog_Print(h264->log, WLOG_ERROR, "x265 refuses the profile %s", profile);
		return FALSE;
	}

	sys->enc = sys->api->encoder_open(p);
	sys->pic = sys->api->picture_alloc();
	if (!sys->enc || !sys->pic)
	{
		WLog_Print(h264->log, WLOG_ERROR,
		           "x265 cannot encode %s %" PRIu32 "-bit HEVC at %" PRIu32 "x%" PRIu32, profile,
		           h264->hevcBitDepth, h264->width, h264->height);
		return FALSE;
	}
	sys->api->picture_init(p, sys->pic);

	sys->width = h264->width;
	sys->height = h264->height;
	sys->bitDepth = h264->hevcBitDepth;
	sys->i444 = h264->hevc444;
	sys->rateControl = h264->RateControlMode;
	sys->qp = h264->QP;
	sys->bitRate = h264->BitRate;
	sys->frameRate = h264->FrameRate;
	sys->pts = 0;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL x265_changed(const H264_CONTEXT* h264, const H264_CONTEXT_X265* sys)
{
	if (!sys->enc)
		return TRUE;
	if ((sys->width != h264->width) || (sys->height != h264->height) ||
	    (sys->bitDepth != h264->hevcBitDepth) || (sys->i444 != h264->hevc444) ||
	    (sys->rateControl != h264->RateControlMode) || (sys->frameRate != h264->FrameRate))
		return TRUE;
	if (h264->RateControlMode == H264_RATECONTROL_VBR)
		return sys->bitRate != h264->BitRate;
	return sys->qp != h264->QP;
}

WINPR_ATTR_NODISCARD
static int x265_compress(H264_CONTEXT* WINPR_RESTRICT h264, const BYTE** WINPR_RESTRICT pSrcYuv,
                         const UINT32* WINPR_RESTRICT pStride, BYTE** WINPR_RESTRICT ppDstData,
                         UINT32* WINPR_RESTRICT pDstSize)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(pSrcYuv);
	WINPR_ASSERT(pStride);
	WINPR_ASSERT(ppDstData);
	WINPR_ASSERT(pDstSize);

	H264_CONTEXT_X265* sys = h264->pSystemData;
	WINPR_ASSERT(sys);

	if (x265_changed(h264, sys) && !x265_open(h264, sys))
		return -1;

	/* x265 reads the planes where they are; it pads to its blocks itself */
	x265_picture* pic = sys->pic;
	pic->bitDepth = (int)sys->bitDepth;
	pic->colorSpace = sys->i444 ? X265_CSP_I444 : X265_CSP_I420;
	for (size_t x = 0; x < 3; x++)
	{
		union
		{
			const BYTE* cpv;
			void* pv;
		} plane = { .cpv = pSrcYuv[x] };
		pic->planes[x] = plane.pv;
		pic->stride[x] = (int)pStride[x];
	}
	pic->pts = sys->pts++;

	x265_nal* nals = nullptr;
	uint32_t count = 0;
	const int rc = sys->api->encoder_encode(sys->enc, &nals, &count, pic, nullptr);
	if ((rc < 0) || (count == 0) || !nals)
	{
		/* zerolatency: every picture comes out at once */
		WLog_Print(h264->log, WLOG_ERROR, "x265 returned no bitstream for a picture (%d)", rc);
		return -1;
	}

	size_t length = 0;
	for (uint32_t x = 0; x < count; x++)
		length += nals[x].sizeBytes;
	if ((length == 0) || (length > UINT32_MAX))
		return -1;
	if (sys->size < length)
	{
		BYTE* data = realloc(sys->data, length);
		if (!data)
			return -1;
		sys->data = data;
		sys->size = length;
	}
	size_t offset = 0;
	for (uint32_t x = 0; x < count; x++)
	{
		memcpy(&sys->data[offset], nals[x].payload, nals[x].sizeBytes);
		offset += nals[x].sizeBytes;
	}

	if (!sys->named)
	{
		sys->named = TRUE;
		/* the server names the encoder of a connection once (one context per monitor) */
		WLog_Print(h264->log, WLOG_DEBUG, "HEVC%s %" PRIu32 "-bit encoder: x265 (software)",
		           sys->i444 ? " 4:4:4" : "", sys->bitDepth);
	}
	*ppDstData = sys->data;
	*pDstSize = (UINT32)length;
	return 1;
}

static void x265_uninit(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	H264_CONTEXT_X265* sys = h264->pSystemData;
	if (!sys)
		return;
	x265_close(sys);
	free(sys->data);
	free(sys);
	h264->pSystemData = nullptr;
}

WINPR_ATTR_NODISCARD
static BOOL x265_init(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);

	/* an HEVC encoder only */
	if (!h264->Compressor || !h264->hevc)
		return FALSE;

	const x265_api* api = x265_api_get((int)h264->hevcBitDepth);
	if (!api || (api->bit_depth != (int)h264->hevcBitDepth))
	{
		WLog_Print(h264->log, WLOG_DEBUG, "x265 was built without %" PRIu32 "-bit encoding",
		           h264->hevcBitDepth);
		h264_decoder_text(h264, "built without %" PRIu32 "-bit", h264->hevcBitDepth);
		return FALSE;
	}

	H264_CONTEXT_X265* sys = calloc(1, sizeof(H264_CONTEXT_X265));
	if (!sys)
		return FALSE;
	sys->api = api;
	h264->pSystemData = sys;
	h264->encoderHardware = FREERDP_DECODE_HARDWARE_NO;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static int x265_decompress(WINPR_ATTR_UNUSED H264_CONTEXT* WINPR_RESTRICT h264,
                           WINPR_ATTR_UNUSED const BYTE* WINPR_RESTRICT pSrcData,
                           WINPR_ATTR_UNUSED UINT32 SrcSize)
{
	return -1;
}

const H264_CONTEXT_SUBSYSTEM g_Subsystem_x265 = { "x265", x265_init, x265_uninit, x265_decompress,
	                                              x265_compress };
