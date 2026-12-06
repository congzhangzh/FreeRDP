/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC 4:2:0 8-bit encoding on the GPU through VA-API (Linux)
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
 * form the codec choice made (the owner's level 4, 2026-12-03). 4:4:4 and 10 bits are declined
 * without a word (no GPU encoder here makes them; the server's "HEVC open chroma" line says
 * that); a 4:2:0 8-bit stream with no usable GPU is declined with the reason, once a process, and
 * the next subsystem (Kvazaar) takes it. The encoder opens at the context's reset, at the
 * frame's size, so a GPU that refuses the size declines there too; when it fails during the
 * stream h264_subsystem_compress() hands the stream to the next subsystem, from a key picture.
 *
 * The frame's colours: avc420_compress gives this subsystem the BGRX frame first
 * (h264_vaapi_hevc_compress_bgrx), which the GPU's video processor converts to NV12; only when
 * it cannot (no VAEntrypointVideoProc, another pixel format) does the CPU convert the frame to
 * I420 for vaapi_compress, and the log says so once a process. */

#include <freerdp/config.h>

#include <winpr/assert.h>
#include <winpr/interlocked.h>
#include <winpr/sysinfo.h>
#include <freerdp/log.h>
#include <freerdp/codec/color.h>

#include "h264.h"
#include "hevc_vaapi_enc.h"
#include "render_node.h"

typedef struct
{
	HEVC_VAAPI_ENC* enc;
	UINT32 width;
	UINT32 height;
	H264_RATECONTROL_MODE rateControl;
	UINT32 qp;
	UINT32 bitRate;
	UINT64 lastTick; /* of the last picture, for the driver's rate control */
	BOOL named;      /* the log has named the device */
	BOOL toldVpp;    /* the log has said where this encoder converts the colours */
} H264_CONTEXT_VAAPI;

static UINT32 vaapi_qp(const H264_CONTEXT* h264)
{
	/* the server's default (shadow_server.c) when none was set: Kvazaar's QP 22 */
	if (h264->QP == 0)
		return 22;
	return MIN(h264->QP, 51);
}

static BOOL vaapi_changed(const H264_CONTEXT* h264, const H264_CONTEXT_VAAPI* sys)
{
	if (!sys->enc)
		return TRUE;
	if ((sys->width != h264->width) || (sys->height != h264->height) ||
	    (sys->rateControl != h264->RateControlMode))
		return TRUE;
	if (h264->RateControlMode == H264_RATECONTROL_VBR)
		return sys->bitRate != h264->BitRate;
	return sys->qp != vaapi_qp(h264);
}

/* a new encoder (an IDR picture next) for the context's size and rate control */
static BOOL vaapi_open(H264_CONTEXT* h264, H264_CONTEXT_VAAPI* sys)
{
	hevc_vaapi_enc_free(sys->enc);
	sys->enc = nullptr;
	const BOOL vbr = (h264->RateControlMode == H264_RATECONTROL_VBR);
	const UINT32 kbps = vbr ? MAX(h264->BitRate / 1000u, 1u) : 0;
	sys->enc =
	    hevc_vaapi_enc_new(h264->log, h264->width, h264->height,
	                       vbr ? HEVC_VAAPI_ENC_VBR : HEVC_VAAPI_ENC_CQP, kbps, vaapi_qp(h264), -1);
	if (!sys->enc)
		return FALSE;
	sys->width = h264->width;
	sys->height = h264->height;
	sys->rateControl = h264->RateControlMode;
	sys->qp = vaapi_qp(h264);
	sys->bitRate = h264->BitRate;
	sys->lastTick = 0;
	sys->toldVpp = FALSE;
	WLog_Print(h264->log, WLOG_DEBUG,
	           "HEVC 4:2:0 encoder: VA-API %s (hardware, %" PRIu32 "x%" PRIu32 ", %s %" PRIu32 ")",
	           hevc_vaapi_enc_name(sys->enc), sys->width, sys->height, vbr ? "kbit/s" : "QP",
	           vbr ? kbps : sys->qp);
	return TRUE;
}

static void vaapi_uninit(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	H264_CONTEXT_VAAPI* sys = h264->pSystemData;
	if (!sys)
		return;
	hevc_vaapi_enc_free(sys->enc);
	free(sys);
	h264->pSystemData = nullptr;
}

/* the decline of a 4:2:0 8-bit stream, said once a process (one context per monitor and probe) */
static void vaapi_declined(H264_CONTEXT* h264, const char* why)
{
	h264_decoder_text(h264, "%s", why);
	static LONG said = 0;
	if (InterlockedCompareExchange(&said, 1, 0) == 0)
		WLog_Print(h264->log, WLOG_INFO,
		           "HEVC 4:2:0 encoder: VA-API not used (%s), the next encoder takes it", why);
	else
		WLog_Print(h264->log, WLOG_DEBUG, "HEVC 4:2:0 encoder: VA-API not used (%s)", why);
}

WINPR_ATTR_NODISCARD
static BOOL vaapi_init(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);

	/* an HEVC 4:2:0 8-bit encoder only */
	if (!h264->Compressor || !h264->hevc)
		return FALSE;
	/* the device before the form: without a GPU, a form limit would imply one */
	char node[64] = WINPR_C_ARRAY_INIT;
	if (!freerdp_render_node_present(node, sizeof(node)))
	{
		vaapi_declined(h264, node);
		return FALSE;
	}
	if (h264->hevc444 || (h264->hevcBitDepth != 8))
	{
		h264_decoder_text(h264, "4:2:0 8-bit only");
		return FALSE;
	}
	const char* why = hevc_vaapi_enc_unavailable();
	if (why && (why[0] != '\0'))
	{
		vaapi_declined(h264, why);
		return FALSE;
	}

	H264_CONTEXT_VAAPI* sys = calloc(1, sizeof(H264_CONTEXT_VAAPI));
	if (!sys)
		return FALSE;
	h264->pSystemData = sys;
	/* no size before the first reset (h264_context_new_ex): the encoder opens there */
	if ((h264->width > 0) && (h264->height > 0) && !vaapi_open(h264, sys))
	{
		vaapi_uninit(h264);
		vaapi_declined(h264, "the GPU refuses this size or rate control, said above");
		return FALSE;
	}
	h264->encoderHardware = FREERDP_DECODE_HARDWARE_YES;
	return TRUE;
}

/* the encoder for the context's size and rate control, open */
static BOOL vaapi_ready(H264_CONTEXT* h264, H264_CONTEXT_VAAPI* sys)
{
	if (vaapi_changed(h264, sys) && !vaapi_open(h264, sys))
		return FALSE;
	if (!sys->named)
	{
		static LONG said = 0;
		sys->named = TRUE;
		/* the device once a process; the server names the encoder of each connection */
		if (InterlockedCompareExchange(&said, 1, 0) == 0)
			WLog_Print(h264->log, WLOG_INFO, "HEVC 4:2:0 encoder: VA-API %s (hardware)",
			           hevc_vaapi_enc_name(sys->enc));
	}
	return TRUE;
}

/* the time since the last picture, for the driver's rate control */
static UINT32 vaapi_duration(H264_CONTEXT_VAAPI* sys)
{
	const UINT64 now = GetTickCount64();
	const UINT32 durationMs = (sys->lastTick > 0) ? (UINT32)MIN(now - sys->lastTick, 10000ull) : 0;
	sys->lastTick = now;
	return durationMs;
}

/* where the colours are converted, once a process at INFO (each encoder at DEBUG) */
static void vaapi_tell_conversion(H264_CONTEXT* h264, H264_CONTEXT_VAAPI* sys, BOOL gpu,
                                  const char* why)
{
	static LONG said = 0;
	if (sys->toldVpp)
		return;
	sys->toldVpp = TRUE;
	const DWORD level = (InterlockedCompareExchange(&said, 1, 0) == 0) ? WLOG_INFO : WLOG_DEBUG;
	if (gpu)
		WLog_Print(h264->log, level,
		           "HEVC 4:2:0 encoder: VA-API %s converts BGRX to NV12 on the GPU (video "
		           "processing, the frame through %s)",
		           hevc_vaapi_enc_name(sys->enc), hevc_vaapi_enc_vpp_input(sys->enc));
	else
		WLog_Print(h264->log, level,
		           "HEVC 4:2:0 encoder: VA-API %s: no GPU colour conversion (%s), the CPU "
		           "converts the frames to YUV",
		           hevc_vaapi_enc_name(sys->enc), why);
}

INT32 h264_vaapi_hevc_compress_bgrx(H264_CONTEXT* h264, const BYTE* pSrcData, DWORD SrcFormat,
                                    UINT32 nSrcStep, const RECTANGLE_16* changed, BYTE** ppDstData,
                                    UINT32* pDstSize)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(pSrcData);
	WINPR_ASSERT(ppDstData);
	WINPR_ASSERT(pDstSize);

	H264_CONTEXT_VAAPI* sys = h264->pSystemData;
	WINPR_ASSERT(sys);
	if (!vaapi_ready(h264, sys))
		return -1;
	const char* why = nullptr;
	if (!hevc_vaapi_enc_has_vpp(sys->enc, &why))
	{
		vaapi_tell_conversion(h264, sys, FALSE, why);
		return 0;
	}
	/* the 4th byte is not read: BGRX and BGRA have the same layout for it */
	if ((SrcFormat != PIXEL_FORMAT_BGRX32) && (SrcFormat != PIXEL_FORMAT_BGRA32))
	{
		char name[64] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(name, sizeof(name), "frames in %s, not BGRX",
		                FreeRDPGetColorFormatName(SrcFormat));
		vaapi_tell_conversion(h264, sys, FALSE, name);
		return 0;
	}
	vaapi_tell_conversion(h264, sys, TRUE, nullptr);

	const UINT32 durationMs = vaapi_duration(sys);
	const BYTE* data = nullptr;
	UINT32 size = 0;
	const INT32 rc = hevc_vaapi_enc_encode_bgrx(sys->enc, pSrcData, nSrcStep, changed, durationMs,
	                                            FALSE, &data, &size);
	if (rc < 0)
	{
		WLog_Print(h264->log, WLOG_WARN, "HEVC 4:2:0 encoder: VA-API %s failed (%" PRId32 ")",
		           hevc_vaapi_enc_name(sys->enc), rc);
		return -1;
	}
	*ppDstData = WINPR_CAST_CONST_PTR_AWAY(data, BYTE*);
	*pDstSize = size;
	return 1;
}

WINPR_ATTR_NODISCARD
static int vaapi_compress(H264_CONTEXT* WINPR_RESTRICT h264, const BYTE** WINPR_RESTRICT pSrcYuv,
                          const UINT32* WINPR_RESTRICT pStride, BYTE** WINPR_RESTRICT ppDstData,
                          UINT32* WINPR_RESTRICT pDstSize)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(pSrcYuv);
	WINPR_ASSERT(pStride);
	WINPR_ASSERT(ppDstData);
	WINPR_ASSERT(pDstSize);

	H264_CONTEXT_VAAPI* sys = h264->pSystemData;
	WINPR_ASSERT(sys);
	if (!vaapi_ready(h264, sys))
		return -1;
	const UINT32 durationMs = vaapi_duration(sys);

	const BYTE* const planes[3] = { pSrcYuv[0], pSrcYuv[1], pSrcYuv[2] };
	const UINT32 strides[3] = { pStride[0], pStride[1], pStride[2] };
	const BYTE* data = nullptr;
	UINT32 size = 0;
	const INT32 rc =
	    hevc_vaapi_enc_encode(sys->enc, planes, strides, durationMs, FALSE, &data, &size);
	if (rc < 0)
	{
		WLog_Print(h264->log, WLOG_WARN, "HEVC 4:2:0 encoder: VA-API %s failed (%" PRId32 ")",
		           hevc_vaapi_enc_name(sys->enc), rc);
		return -1;
	}
	*ppDstData = WINPR_CAST_CONST_PTR_AWAY(data, BYTE*);
	*pDstSize = size;
	return 1;
}

WINPR_ATTR_NODISCARD
static int vaapi_decompress(WINPR_ATTR_UNUSED H264_CONTEXT* WINPR_RESTRICT h264,
                            WINPR_ATTR_UNUSED const BYTE* WINPR_RESTRICT pSrcData,
                            WINPR_ATTR_UNUSED UINT32 SrcSize)
{
	return -1;
}

const H264_CONTEXT_SUBSYSTEM g_Subsystem_VAAPI_HEVC = { "VA-API", vaapi_init, vaapi_uninit,
	                                                    vaapi_decompress, vaapi_compress };
