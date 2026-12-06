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
 * stream h264_subsystem_compress() hands the stream to the next subsystem, from a key picture.
 *
 * The same for H.264 (g_Subsystem_MF_H264, "Media Foundation hardware"): the GPU's H.264 encoder
 * MFT, registered before Microsoft's software H.264 MFT (h264_mf.c), as VA-API's h264_vaapi is
 * before OpenH264 on Linux. It is used only when the stream asks for hardware
 * (H264_CONTEXT_OPTION_HW_ACCEL: video.c's encoders turn it off), and named when passed by. */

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
	BOOL i444;       /* the open encoder makes HEVC 4:4:4 */
	BOOL picked;     /* the encoder is chosen: a reopen (a new size, a new rate) stays on it */
	INT32 device;    /* its id in hevc_mf_enc_list() */
} H264_CONTEXT_MF_HEVC;

static HEVC_MF_ENC_CODEC mfhevc_codec(const H264_CONTEXT* h264)
{
	return h264->hevc ? HEVC_MF_ENC_HEVC : HEVC_MF_ENC_H264;
}

/* the form in the log lines */
static const char* mfhevc_form(const H264_CONTEXT* h264)
{
	return !h264->hevc ? "H.264" : h264->hevc444 ? "HEVC 4:4:4" : "HEVC 4:2:0";
}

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
	if ((sys->i444 != (h264->hevc && h264->hevc444)) || (sys->width != h264->width) ||
	    (sys->height != h264->height) || (sys->rateControl != h264->RateControlMode))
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
	/* every GPU's encoders, the high-performance GPU's first (docs/codec-system.md rule 2): the
	 * first that opens for this size and rate control */
	char names[16][256] = WINPR_C_ARRAY_INIT;
	const size_t count = hevc_mf_enc_list(mfhevc_codec(h264), names, ARRAYSIZE(names));
	const INT32 first = sys->picked ? sys->device : 0;
	const INT32 end = sys->picked ? (sys->device + 1) : (INT32)count;
	for (INT32 d = first; !sys->enc && (d < end); d++)
	{
		sys->enc = hevc_mf_enc_new(
		    h264->log, mfhevc_codec(h264), h264->hevc && h264->hevc444, h264->width, h264->height,
		    vbr ? HEVC_MF_ENC_VBR : HEVC_MF_ENC_CQP, kbps, mfhevc_qp(h264), d);
		if (sys->enc)
		{
			sys->picked = TRUE;
			sys->device = d;
		}
		else
			WLog_Print(h264->log, WLOG_DEBUG,
			           "%s encoder: Media Foundation %s refuses %" PRIu32 "x%" PRIu32 ", the next",
			           mfhevc_form(h264), names[d], h264->width, h264->height);
	}
	if (!sys->enc)
		return FALSE;
	sys->i444 = h264->hevc && h264->hevc444;
	sys->width = h264->width;
	sys->height = h264->height;
	sys->rateControl = h264->RateControlMode;
	sys->qp = mfhevc_qp(h264);
	sys->bitRate = h264->BitRate;
	sys->lastTick = 0;
	WLog_Print(h264->log, WLOG_DEBUG,
	           "%s encoder: Media Foundation %s (hardware, %" PRIu32 "x%" PRIu32 ", %s %" PRIu32
	           ")",
	           mfhevc_form(h264), hevc_mf_enc_name(sys->enc), sys->width, sys->height,
	           vbr ? "kbit/s" : "QP", vbr ? kbps : sys->qp);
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

/* the decline of a stream it could make, said once a process per codec (one context per monitor
 * and probe) */
static void mfhevc_declined(H264_CONTEXT* h264, const char* why)
{
	h264_decoder_text(h264, "%s", why);
	static LONG said[3] = WINPR_C_ARRAY_INIT;
	if (InterlockedCompareExchange(&said[!h264->hevc ? 1 : h264->hevc444 ? 2 : 0], 1, 0) == 0)
		WLog_Print(h264->log, WLOG_INFO,
		           "%s encoder: Media Foundation not used (%s), the next encoder takes it",
		           mfhevc_form(h264), why);
	else
		WLog_Print(h264->log, WLOG_DEBUG, "%s encoder: Media Foundation not used (%s)",
		           mfhevc_form(h264), why);
}

/* the GPU's encoder off by hand (a driver that misbehaves, a comparison with the software
 * encoder), as LIBVA_DRIVER_NAME=none does for VA-API: FREERDP_HEVC_MF=off, FREERDP_H264_MF=off */
static BOOL mfhevc_off(H264_CONTEXT* h264)
{
	const char* var = h264->hevc ? "FREERDP_HEVC_MF" : "FREERDP_H264_MF";
	char off[8] = WINPR_C_ARRAY_INIT;
	if ((GetEnvironmentVariableA(var, off, sizeof(off)) > 0) && (_stricmp(off, "off") == 0))
	{
		char why[32] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(why, sizeof(why), "%s=off", var);
		mfhevc_declined(h264, why);
		return TRUE;
	}
	return FALSE;
}

/* the steps both codecs share, after the codec's own checks */
WINPR_ATTR_NODISCARD
static BOOL mfhevc_open_first(H264_CONTEXT* h264)
{
	const char* why = hevc_mf_enc_unavailable(mfhevc_codec(h264));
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
		mfhevc_declined(h264, "no GPU's encoder takes this size or rate control, said above");
		return FALSE;
	}
	h264->encoderHardware = FREERDP_DECODE_HARDWARE_YES;
	/* the encoder and its GPU, for /codec-list ("hardware, <GPU>") */
	if (sys->enc)
		h264_decoder_text(h264, "%s", hevc_mf_enc_name(sys->enc));
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL mfhevc_init(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);

	/* an HEVC 8-bit encoder only: 4:2:0 (NV12 in), or 4:4:4 where the GPU's MFT takes AYUV */
	if (!h264->Compressor || !h264->hevc)
		return FALSE;
	if (h264->hevcBitDepth != 8)
	{
		h264_decoder_text(h264, "8-bit only");
		return FALSE;
	}
	if (mfhevc_off(h264))
		return FALSE;
	return mfhevc_open_first(h264);
}

WINPR_ATTR_NODISCARD
static BOOL mfh264_init(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);

	/* an H.264 encoder only (4:2:0; AVC444 is two 4:2:0 pictures through it) */
	if (!h264->Compressor || h264->hevc)
		return FALSE;
	/* not asked for (video.c's encoders): named, as VA-API's h264_vaapi does */
	if (!h264->hwAccel)
	{
		h264_decoder_text(h264, "hardware not asked for this stream");
		return FALSE;
	}
	if (mfhevc_off(h264))
		return FALSE;
	return mfhevc_open_first(h264);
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
		static LONG said[3] = WINPR_C_ARRAY_INIT;
		sys->named = TRUE;
		/* the encoder once a process; the server names the encoder of each connection */
		if (InterlockedCompareExchange(&said[!h264->hevc ? 1 : h264->hevc444 ? 2 : 0], 1, 0) == 0)
			WLog_Print(h264->log, WLOG_INFO, "%s encoder: Media Foundation %s (hardware)",
			           mfhevc_form(h264), hevc_mf_enc_name(sys->enc));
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
		WLog_Print(h264->log, WLOG_WARN, "%s encoder: Media Foundation %s failed (%" PRId32 ")",
		           mfhevc_form(h264), hevc_mf_enc_name(sys->enc), rc);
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

const H264_CONTEXT_SUBSYSTEM g_Subsystem_MF_H264 = { "Media Foundation hardware", mfh264_init,
	                                                 mfhevc_uninit, mfhevc_decompress,
	                                                 mfhevc_compress };
