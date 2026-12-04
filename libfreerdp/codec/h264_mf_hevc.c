/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC 4:2:0 8-bit encoding on the GPU through Media Foundation (Windows)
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

/* An encoder only, for HEVC 4:2:0 8-bit only, registered before Kvazaar: hardware first for the
 * form the codec choice made, as VA-API on Linux (h264_vaapi_hevc.c). 4:4:4 and 10 bits are
 * declined without a word (Media Foundation's HEVC encoders take NV12 only; the server's "HEVC
 * open chroma" line says that); a 4:2:0 8-bit stream with no usable GPU encoder is declined with
 * the reason, once a process, and the next subsystem (Kvazaar) takes it. An odd size is declined
 * too (NV12 has a chroma sample per 2x2 block). The encoder opens at the context's reset, at the
 * frame's size, so a GPU that refuses the size declines there too; when it fails during the
 * stream h264_subsystem_compress() hands the stream to the next subsystem, from a key picture. */

#include <freerdp/config.h>

#include <winpr/assert.h>
#include <winpr/interlocked.h>
#include <winpr/environment.h>
#include <winpr/string.h>
#include <winpr/sysinfo.h>
#include <freerdp/log.h>

#include "h264.h"
#include "hevc_mf_enc.h"

typedef struct
{
	HEVC_MF_ENC* enc;
	UINT32 width;
	UINT32 height;
	H264_RATECONTROL_MODE rateControl;
	UINT32 qp;
	UINT32 bitRate;
	UINT64 lastTick; /* of the last picture, for the driver's rate control */
	BOOL named;      /* the log has named the encoder */
} H264_CONTEXT_MF_HEVC;

static UINT32 mfhevc_qp(const H264_CONTEXT* h264)
{
	/* the server's default (shadow_server.c) when none was set: Kvazaar's QP 22 */
	if (h264->QP == 0)
		return 22;
	return MIN(h264->QP, 51);
}

static BOOL mfhevc_changed(const H264_CONTEXT* h264, const H264_CONTEXT_MF_HEVC* sys)
{
	if (!sys->enc)
		return TRUE;
	if ((sys->width != h264->width) || (sys->height != h264->height) ||
	    (sys->rateControl != h264->RateControlMode))
		return TRUE;
	if (h264->RateControlMode == H264_RATECONTROL_VBR)
		return sys->bitRate != h264->BitRate;
	return sys->qp != mfhevc_qp(h264);
}

/* a new encoder (an IDR picture next) for the context's size and rate control */
static BOOL mfhevc_open(H264_CONTEXT* h264, H264_CONTEXT_MF_HEVC* sys)
{
	hevc_mf_enc_free(sys->enc);
	sys->enc = nullptr;
	const BOOL vbr = (h264->RateControlMode == H264_RATECONTROL_VBR);
	const UINT32 kbps = vbr ? MAX(h264->BitRate / 1000u, 1u) : 0;
	sys->enc = hevc_mf_enc_new(h264->log, h264->width, h264->height,
	                           vbr ? HEVC_MF_ENC_VBR : HEVC_MF_ENC_CQP, kbps, mfhevc_qp(h264), -1);
	if (!sys->enc)
		return FALSE;
	sys->width = h264->width;
	sys->height = h264->height;
	sys->rateControl = h264->RateControlMode;
	sys->qp = mfhevc_qp(h264);
	sys->bitRate = h264->BitRate;
	sys->lastTick = 0;
	WLog_Print(h264->log, WLOG_DEBUG,
	           "HEVC 4:2:0 encoder: Media Foundation %s (hardware, %" PRIu32 "x%" PRIu32
	           ", %s %" PRIu32 ")",
	           hevc_mf_enc_name(sys->enc), sys->width, sys->height, vbr ? "kbit/s" : "QP",
	           vbr ? kbps : sys->qp);
	return TRUE;
}

static void mfhevc_uninit(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	H264_CONTEXT_MF_HEVC* sys = h264->pSystemData;
	if (!sys)
		return;
	hevc_mf_enc_free(sys->enc);
	free(sys);
	h264->pSystemData = nullptr;
}

/* the decline of a 4:2:0 8-bit stream, said once a process (one context per monitor and probe) */
static void mfhevc_declined(H264_CONTEXT* h264, const char* why)
{
	h264_decoder_text(h264, "%s", why);
	static LONG said = 0;
	if (InterlockedCompareExchange(&said, 1, 0) == 0)
		WLog_Print(h264->log, WLOG_INFO,
		           "HEVC 4:2:0 encoder: Media Foundation not used (%s), the next encoder takes it",
		           why);
	else
		WLog_Print(h264->log, WLOG_DEBUG, "HEVC 4:2:0 encoder: Media Foundation not used (%s)",
		           why);
}

WINPR_ATTR_NODISCARD
static BOOL mfhevc_init(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);

	/* an HEVC 4:2:0 8-bit encoder only */
	if (!h264->Compressor || !h264->hevc)
		return FALSE;
	if (h264->hevc444 || (h264->hevcBitDepth != 8))
	{
		h264_decoder_text(h264, "4:2:0 8-bit only");
		return FALSE;
	}
	/* the GPU's encoder off by hand (a driver that misbehaves, a comparison with the software
	 * encoder), as LIBVA_DRIVER_NAME=none does for VA-API */
	char off[8] = WINPR_C_ARRAY_INIT;
	if ((GetEnvironmentVariableA("FREERDP_HEVC_MF", off, sizeof(off)) > 0) &&
	    (_stricmp(off, "off") == 0))
	{
		mfhevc_declined(h264, "FREERDP_HEVC_MF=off");
		return FALSE;
	}
	const char* why = hevc_mf_enc_unavailable();
	if (why && (why[0] != '\0'))
	{
		mfhevc_declined(h264, why);
		return FALSE;
	}
	if ((h264->width % 2) || (h264->height % 2))
	{
		mfhevc_declined(h264, "an odd size");
		return FALSE;
	}

	H264_CONTEXT_MF_HEVC* sys = calloc(1, sizeof(H264_CONTEXT_MF_HEVC));
	if (!sys)
		return FALSE;
	h264->pSystemData = sys;
	/* no size before the first reset (h264_context_new_ex): the encoder opens there */
	if ((h264->width > 0) && (h264->height > 0) && !mfhevc_open(h264, sys))
	{
		mfhevc_uninit(h264);
		mfhevc_declined(h264, "the GPU refuses this size or rate control, said above");
		return FALSE;
	}
	h264->encoderHardware = FREERDP_DECODE_HARDWARE_YES;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static int mfhevc_compress(H264_CONTEXT* WINPR_RESTRICT h264, const BYTE** WINPR_RESTRICT pSrcYuv,
                           const UINT32* WINPR_RESTRICT pStride, BYTE** WINPR_RESTRICT ppDstData,
                           UINT32* WINPR_RESTRICT pDstSize)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(pSrcYuv);
	WINPR_ASSERT(pStride);
	WINPR_ASSERT(ppDstData);
	WINPR_ASSERT(pDstSize);

	H264_CONTEXT_MF_HEVC* sys = h264->pSystemData;
	WINPR_ASSERT(sys);
	if (mfhevc_changed(h264, sys) && !mfhevc_open(h264, sys))
		return -1;
	if (!sys->named)
	{
		static LONG said = 0;
		sys->named = TRUE;
		/* the encoder once a process; the server names the encoder of each connection */
		if (InterlockedCompareExchange(&said, 1, 0) == 0)
			WLog_Print(h264->log, WLOG_INFO, "HEVC 4:2:0 encoder: Media Foundation %s (hardware)",
			           hevc_mf_enc_name(sys->enc));
	}

	const UINT64 now = GetTickCount64();
	const UINT32 durationMs = (sys->lastTick > 0) ? (UINT32)MIN(now - sys->lastTick, 10000ull) : 0;
	sys->lastTick = now;

	const BYTE* const planes[3] = { pSrcYuv[0], pSrcYuv[1], pSrcYuv[2] };
	const UINT32 strides[3] = { pStride[0], pStride[1], pStride[2] };
	const BYTE* data = nullptr;
	UINT32 size = 0;
	const INT32 rc = hevc_mf_enc_encode(sys->enc, planes, strides, durationMs, FALSE, &data, &size);
	if (rc < 0)
	{
		WLog_Print(h264->log, WLOG_WARN,
		           "HEVC 4:2:0 encoder: Media Foundation %s failed (%" PRId32 ")",
		           hevc_mf_enc_name(sys->enc), rc);
		return -1;
	}
	*ppDstData = WINPR_CAST_CONST_PTR_AWAY(data, BYTE*);
	*pDstSize = size;
	return 1;
}

WINPR_ATTR_NODISCARD
static int mfhevc_decompress(WINPR_ATTR_UNUSED H264_CONTEXT* WINPR_RESTRICT h264,
                             WINPR_ATTR_UNUSED const BYTE* WINPR_RESTRICT pSrcData,
                             WINPR_ATTR_UNUSED UINT32 SrcSize)
{
	return -1;
}

const H264_CONTEXT_SUBSYSTEM g_Subsystem_MF_HEVC = { "Media Foundation", mfhevc_init, mfhevc_uninit,
	                                                 mfhevc_decompress, mfhevc_compress };
