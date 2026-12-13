/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC encoding in software with Kvazaar (BSD-3-Clause): 4:2:0 and 4:4:4, 8 and 10 bit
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

/* An encoder only, for HEVC only, registered after the hardware ones: a server without an HEVC
 * encoder in its GPU still sends HEVC, in any of the four modes.
 *
 * Kvazaar holds one API per bit depth (kvz_api_get(8), kvz_api_get(10)); h264->hevcBitDepth
 * picks it. Its pictures have samples of that depth, so the planes handed to Compress have 8
 * bit samples for 8 bits and 16 bit words (the value in the low bits) for 10. kvazaar.h's own
 * kvz_pixel is 8 bits here: the 10 bit planes are written through UINT16 pointers.
 *
 * Low delay: one picture in, its bitstream out (no B pictures, --gop 0; no frames in flight,
 * --owf 0; no lookahead). Only the first picture of a session is a key picture; a new key
 * picture is a new encoder (h264_context_reset). The VUI says BT.709 full range, as the YUV
 * conversions in libfreerdp/primitives compute it. */

#include <freerdp/config.h>

#include <stdio.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/string.h>
#include <freerdp/log.h>

/* a static Kvazaar on Windows: without it kvazaar.h declares its functions __declspec(dllimport) */
#if defined(WITH_KVAZAAR_STATIC) && !defined(KVZ_STATIC_LIB)
#define KVZ_STATIC_LIB
#endif
#include <kvazaar.h>

#include "h264.h"

typedef struct
{
	const kvz_api* api;
	kvz_config* cfg;
	kvz_encoder* enc;
	UINT32 width;
	UINT32 height;
	UINT32 bitDepth;
	BOOL i444;
	H264_RATECONTROL_MODE rateControl;
	UINT32 qp;
	UINT32 bitRate;
	UINT32 frameRate;
	int64_t pts;
	BOOL qpOffsets; /**< every picture carries a delta QP map (H264_CONTEXT_OPTION_QP_OFFSETS) */
	BYTE* data;     /**< the last picture's bitstream, owned here until the next Compress */
	size_t size;
	BOOL named; /**< the log has named the encoder */
} H264_CONTEXT_KVAZAAR;

static void kvazaar_close(H264_CONTEXT_KVAZAAR* sys)
{
	WINPR_ASSERT(sys);
	if (sys->enc)
		sys->api->encoder_close(sys->enc);
	sys->enc = nullptr;
	if (sys->cfg)
		(void)sys->api->config_destroy(sys->cfg);
	sys->cfg = nullptr;
}

WINPR_ATTR_NODISCARD
static BOOL kvazaar_set(H264_CONTEXT* h264, H264_CONTEXT_KVAZAAR* sys, const char* name,
                        const char* value)
{
	if (sys->api->config_parse(sys->cfg, name, value))
		return TRUE;
	WLog_Print(h264->log, WLOG_ERROR, "Kvazaar refuses --%s %s", name, value);
	return FALSE;
}

WINPR_ATTR_NODISCARD
static BOOL kvazaar_set_uint(H264_CONTEXT* h264, H264_CONTEXT_KVAZAAR* sys, const char* name,
                             UINT32 value)
{
	char buffer[32] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(buffer, sizeof(buffer), "%" PRIu32, value);
	return kvazaar_set(h264, sys, name, buffer);
}

/* a new encoder for the context's size, depth, chroma format and rate control */
WINPR_ATTR_NODISCARD
static BOOL kvazaar_open(H264_CONTEXT* h264, H264_CONTEXT_KVAZAAR* sys)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(sys);

	kvazaar_close(sys);
	if ((h264->width == 0) || (h264->height == 0) || (h264->width > INT32_MAX) ||
	    (h264->height > INT32_MAX))
		return FALSE;

	sys->cfg = sys->api->config_alloc();
	if (!sys->cfg || !sys->api->config_init(sys->cfg))
		return FALSE;

	const UINT32 frameRate = (h264->FrameRate > 0) ? h264->FrameRate : 30;
	const UINT32 threads = (h264->NumberOfThreads > 0) ? h264->NumberOfThreads : 4;
	char res[32] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(res, sizeof(res), "%" PRIu32 "x%" PRIu32, h264->width, h264->height);

	/* the preset first: what follows overrides it */
	if (!kvazaar_set(h264, sys, "preset", "ultrafast") ||
	    !kvazaar_set(h264, sys, "input-res", res) ||
	    !kvazaar_set(h264, sys, "input-format", h264->hevc444 ? "P444" : "P420") ||
	    !kvazaar_set_uint(h264, sys, "input-bitdepth", h264->hevcBitDepth) ||
	    !kvazaar_set_uint(h264, sys, "input-fps", frameRate) ||
	    !kvazaar_set(h264, sys, "gop", "0") || !kvazaar_set(h264, sys, "owf", "0") ||
	    !kvazaar_set(h264, sys, "period", "0") || !kvazaar_set(h264, sys, "vps-period", "1") ||
	    !kvazaar_set_uint(h264, sys, "threads", threads) ||
	    !kvazaar_set(h264, sys, "range", "pc") || !kvazaar_set(h264, sys, "colorprim", "bt709") ||
	    !kvazaar_set(h264, sys, "transfer", "bt709") ||
	    !kvazaar_set(h264, sys, "colormatrix", "bt709"))
		return FALSE;

	/* constant quality by default. A bit rate alone picks Kvazaar's ABR rate control, which
	 * sets --lookahead 20 whatever we ask (kvazaar 9657b0ba, encoder.c: "explicit_tools"): 20
	 * pictures held back, none out with --owf 0. The lambda rate control works picture by
	 * picture. */
	if (h264->RateControlMode == H264_RATECONTROL_VBR)
	{
		if (!kvazaar_set_uint(h264, sys, "bitrate", h264->BitRate) ||
		    !kvazaar_set(h264, sys, "rc-algorithm", "lambda") ||
		    !kvazaar_set(h264, sys, "lookahead", "0"))
			return FALSE;
	}
	else if (!kvazaar_set_uint(h264, sys, "qp", MIN(h264->QP, 51)))
		return FALSE;

	sys->enc = sys->api->encoder_open(sys->cfg);
	if (!sys->enc)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Kvazaar cannot encode %s %" PRIu32 "-bit HEVC at %s",
		           h264->hevc444 ? "4:4:4" : "4:2:0", h264->hevcBitDepth, res);
		return FALSE;
	}

	sys->width = h264->width;
	sys->height = h264->height;
	sys->bitDepth = h264->hevcBitDepth;
	sys->i444 = h264->hevc444;
	sys->rateControl = h264->RateControlMode;
	sys->qp = h264->QP;
	sys->bitRate = h264->BitRate;
	sys->frameRate = h264->FrameRate;
	sys->qpOffsets = h264->qpOffsetsOn;
	sys->pts = 0;
	WLog_Print(h264->log, WLOG_DEBUG,
	           "Kvazaar: %s, %" PRIu32 "-bit HEVC %s, %" PRIu32 " fps, %" PRIu32
	           " threads, %s %" PRIu32,
	           res, h264->hevcBitDepth, h264->hevc444 ? "4:4:4" : "4:2:0", frameRate, threads,
	           (h264->RateControlMode == H264_RATECONTROL_VBR) ? "bit rate" : "QP",
	           (h264->RateControlMode == H264_RATECONTROL_VBR) ? h264->BitRate : h264->QP);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL kvazaar_changed(const H264_CONTEXT* h264, const H264_CONTEXT_KVAZAAR* sys)
{
	if (!sys->enc)
		return TRUE;
	if ((sys->width != h264->width) || (sys->height != h264->height) ||
	    (sys->bitDepth != h264->hevcBitDepth) || (sys->i444 != h264->hevc444) ||
	    (sys->rateControl != h264->RateControlMode) || (sys->frameRate != h264->FrameRate) ||
	    (sys->qpOffsets != h264->qpOffsetsOn))
		return TRUE;
	if (h264->RateControlMode == H264_RATECONTROL_VBR)
		return sys->bitRate != h264->BitRate;
	return sys->qp != h264->QP;
}

/* One plane into the picture, which is larger by up to 7 samples to the right and below (the
 * encoder's block size): the last column and row are repeated there. bps: bytes per sample. */
static void kvazaar_copy_plane(BYTE* WINPR_RESTRICT dst, size_t dstStride, size_t dstWidth,
                               size_t dstHeight, const BYTE* WINPR_RESTRICT src, size_t srcStride,
                               size_t width, size_t height, size_t bps)
{
	for (size_t y = 0; y < dstHeight; y++)
	{
		const BYTE* line = &src[MIN(y, height - 1) * srcStride];
		BYTE* out = &dst[y * dstStride * bps];
		memcpy(out, line, width * bps);
		for (size_t x = width; x < dstWidth; x++)
			memcpy(&out[x * bps], &line[(width - 1) * bps], bps);
	}
}

/* The picture's delta QP map (Kvazaar's ROI map, kvz_picture.roi: one int8 per part of a grid
 * over the picture, added to the picture's QP for each 64x64 block in it; rate_control.c
 * kvz_set_lcu_lambda_and_qp). Every picture has one while the option is on, zeros when no offsets
 * were set: Kvazaar turns cu_qp_delta on in the parameter sets only when their picture has a map,
 * and writes those only with a key frame (--period 0: the first picture), so a map that came later
 * would need a new key frame. Kvazaar frees it with the picture (image.c), so it is malloc()ed. */
WINPR_ATTR_NODISCARD
static BOOL kvazaar_attach_qp_offsets(H264_CONTEXT* h264, kvz_picture* pic)
{
	const BOOL set = h264->qpOffsetsSet && h264->qpOffsets;
	const UINT32 cols = set ? h264->qpOffsetCols : 1;
	const UINT32 rows = set ? h264->qpOffsetRows : 1;
	int8_t* map = calloc(1ull * cols * rows, sizeof(int8_t));
	if (!map)
		return FALSE;
	if (set)
	{
		for (size_t i = 0; i < 1ull * cols * rows; i++)
			map[i] = (int8_t)MAX(-51, MIN(51, h264->qpOffsets[i]));
	}
	h264->qpOffsetsSet = FALSE;
	pic->roi.width = (int)cols;
	pic->roi.height = (int)rows;
	pic->roi.roi_array = map;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static int kvazaar_compress(H264_CONTEXT* WINPR_RESTRICT h264, const BYTE** WINPR_RESTRICT pSrcYuv,
                            const UINT32* WINPR_RESTRICT pStride, BYTE** WINPR_RESTRICT ppDstData,
                            UINT32* WINPR_RESTRICT pDstSize)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(pSrcYuv);
	WINPR_ASSERT(pStride);
	WINPR_ASSERT(ppDstData);
	WINPR_ASSERT(pDstSize);

	H264_CONTEXT_KVAZAAR* sys = h264->pSystemData;
	WINPR_ASSERT(sys);

	if (kvazaar_changed(h264, sys) && !kvazaar_open(h264, sys))
		return -1;

	/* padded to the encoder's 8 pixel blocks, as its own command line does */
	const int32_t width = (int32_t)((sys->width + 7) & ~7u);
	const int32_t height = (int32_t)((sys->height + 7) & ~7u);
	kvz_picture* pic =
	    sys->api->picture_alloc_csp(sys->i444 ? KVZ_CSP_444 : KVZ_CSP_420, width, height);
	if (!pic)
		return -1;

	const size_t bps = (sys->bitDepth > 8) ? 2 : 1;
	const size_t shift = sys->i444 ? 0 : 1;
	BYTE* planes[3] = { (BYTE*)pic->y, (BYTE*)pic->u, (BYTE*)pic->v };
	for (size_t p = 0; p < 3; p++)
	{
		const size_t s = (p == 0) ? 0 : shift;
		const size_t dstStride = (size_t)((p == 0) ? pic->stride : pic->stride_c);
		kvazaar_copy_plane(planes[p], dstStride, (size_t)width >> s, (size_t)height >> s,
		                   pSrcYuv[p], pStride[p], (sys->width + s) >> s, (sys->height + s) >> s,
		                   bps);
	}
	pic->pts = sys->pts++;
	if (sys->qpOffsets && !kvazaar_attach_qp_offsets(h264, pic))
	{
		sys->api->picture_free(pic);
		return -1;
	}

	kvz_data_chunk* chunks = nullptr;
	uint32_t length = 0;
	const int ok =
	    sys->api->encoder_encode(sys->enc, pic, &chunks, &length, nullptr, nullptr, nullptr);
	sys->api->picture_free(pic);
	if (!ok)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Kvazaar failed to encode a picture");
		sys->api->chunk_free(chunks);
		return -1;
	}
	if (!chunks || (length == 0))
	{
		/* with --owf 0 every picture comes out at once */
		WLog_Print(h264->log, WLOG_ERROR, "Kvazaar returned no bitstream for a picture");
		sys->api->chunk_free(chunks);
		return -1;
	}

	if (sys->size < length)
	{
		BYTE* data = realloc(sys->data, length);
		if (!data)
		{
			sys->api->chunk_free(chunks);
			return -1;
		}
		sys->data = data;
		sys->size = length;
	}
	size_t offset = 0;
	for (const kvz_data_chunk* chunk = chunks; chunk; chunk = chunk->next)
	{
		if (chunk->len > length - offset)
			break;
		memcpy(&sys->data[offset], chunk->data, chunk->len);
		offset += chunk->len;
	}
	sys->api->chunk_free(chunks);
	if (offset != length)
		return -1;

	if (!sys->named)
	{
		sys->named = TRUE;
		/* the server names the encoder of a connection once (one context per monitor) */
		WLog_Print(h264->log, WLOG_DEBUG, "HEVC%s %" PRIu32 "-bit encoder: Kvazaar (software)",
		           sys->i444 ? " 4:4:4" : "", sys->bitDepth);
	}
	*ppDstData = sys->data;
	*pDstSize = length;
	return 1;
}

static void kvazaar_uninit(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	H264_CONTEXT_KVAZAAR* sys = h264->pSystemData;
	if (!sys)
		return;
	kvazaar_close(sys);
	free(sys->data);
	free(sys);
	h264->pSystemData = nullptr;
}

WINPR_ATTR_NODISCARD
static BOOL kvazaar_init(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);

	/* an HEVC encoder only */
	if (!h264->Compressor || !h264->hevc)
		return FALSE;

	const kvz_api* api = kvz_api_get((int)h264->hevcBitDepth);
	if (!api)
	{
		WLog_Print(h264->log, WLOG_DEBUG, "Kvazaar was built without %" PRIu32 "-bit encoding",
		           h264->hevcBitDepth);
		h264_decoder_text(h264, "built without %" PRIu32 "-bit", h264->hevcBitDepth);
		return FALSE;
	}

	H264_CONTEXT_KVAZAAR* sys = calloc(1, sizeof(H264_CONTEXT_KVAZAAR));
	if (!sys)
		return FALSE;
	sys->api = api;
	h264->pSystemData = sys;
	h264->encoderHardware = FREERDP_DECODE_HARDWARE_NO;
	h264->qpOffsetsHonoured = TRUE; /* kvazaar_attach_qp_offsets */
	return TRUE;
}

WINPR_ATTR_NODISCARD
static int kvazaar_decompress(WINPR_ATTR_UNUSED H264_CONTEXT* WINPR_RESTRICT h264,
                              WINPR_ATTR_UNUSED const BYTE* WINPR_RESTRICT pSrcData,
                              WINPR_ATTR_UNUSED UINT32 SrcSize)
{
	return -1;
}

const H264_CONTEXT_SUBSYSTEM g_Subsystem_Kvazaar = { "Kvazaar", kvazaar_init, kvazaar_uninit,
	                                                 kvazaar_decompress, kvazaar_compress };
