/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC 8-bit (4:2:0, 4:4:4) encoding on the GPU through D3D12 Video Encode (Windows, FFmpeg's
 * hevc_d3d12va)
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

/* The thin path to the GPU's encoder: D3D12 Video Encode through FFmpeg's hevc_d3d12va, the first
 * hardware HEVC encoder on Windows (Boss Cong, 2026-12-03: Media Foundation buffers and is slow;
 * it stays as the fallback). An encoder only, for HEVC 8-bit: 4:2:0 (Main) and 4:4:4 (Main 4:4:4,
 * RExt, from AYUV; FFmpeg 8.1 has Main and Main10 only, the kit's FFmpeg patch adds it), registered
 * before Media Foundation; 10-bit stays with the software encoders. A stream with no usable D3D12
 * encoder (a GPU without Main 4:4:4, an FFmpeg without the patch) is declined with the reason,
 * once a process for each form, and the next subsystem (Media Foundation for 4:2:0, then Kvazaar)
 * takes it. The encoder opens at the
 * context's reset, at the frame's size; when it fails during the stream
 * h264_subsystem_compress() hands the stream to the next subsystem, from a key picture.
 *
 * Latency: one picture in flight (async_depth 1), no B pictures, so every frame's access unit
 * comes back before the next frame goes in. The picture goes up as NV12, or AYUV for 4:4:4 (one
 * copy into a D3D12 texture, av_hwframe_transfer_data). */

#include <freerdp/config.h>

#include <winpr/assert.h>
#include <winpr/environment.h>
#include <winpr/interlocked.h>
#include <winpr/string.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <freerdp/log.h>
#include <freerdp/types.h>

#define COBJMACROS
#include <windows.h>
#include <dxgi.h>

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>

#include "h264.h"
#include "dxgi_adapters.h"

#define D3D12VA_HEVC_GOP 16384 /* IDR pictures when asked for, not by count */
#define D3D12VA_HEVC_FRAME_RATE 30

typedef struct
{
	BOOL picked;    /* the GPU is chosen: a reopen (a new size, a new rate) stays on it */
	size_t adapter; /* its place in adapters[] */
	char adapterName[128];
	AVBufferRef* device;
	AVBufferRef* frames;
	AVCodecContext* ctx;
	AVFrame* sw; /* NV12 (4:2:0) or VUYX (4:4:4) in system memory */
	AVPacket* pkt;
	BYTE* out;
	size_t outCapacity;
	UINT32 width;
	UINT32 height;
	BOOL i444;
	H264_RATECONTROL_MODE rateControl;
	UINT32 qp;
	UINT32 bitRate;
	INT64 pts; /* ms since the first picture */
	UINT64 firstTick;
	UINT64 framesEncoded;
	BOOL named; /* the log has named the encoder */
} H264_CONTEXT_D3D12VA_HEVC;

/* the GPUs, the high-performance one first (docs/codec-system.md rule 2: every GPU is tried),
 * once a process */
static INIT_ONCE adapterOnce = INIT_ONCE_STATIC_INIT;
static FREERDP_DXGI_ADAPTER adapters[FREERDP_DXGI_ADAPTERS_MAX];
static size_t adapterCount;
static char unavailable[256];

static BOOL CALLBACK find_adapter(PINIT_ONCE once, PVOID param, PVOID* context)
{
	WINPR_UNUSED(once);
	WINPR_UNUSED(param);
	WINPR_UNUSED(context);
	if (!avcodec_find_encoder_by_name("hevc_d3d12va"))
	{
		(void)_snprintf(unavailable, sizeof(unavailable),
		                "this build's FFmpeg has no hevc_d3d12va encoder");
		return TRUE;
	}
	adapterCount = freerdp_dxgi_adapters(adapters, ARRAYSIZE(adapters));
	if (adapterCount == 0)
		(void)_snprintf(unavailable, sizeof(unavailable),
		                "no graphics adapter, only software ones");
	return TRUE;
}

static const char* d3d12va_unavailable(void)
{
	(void)InitOnceExecuteOnce(&adapterOnce, find_adapter, nullptr, nullptr);
	return unavailable;
}

size_t hevc_d3d12va_list(char names[][256], size_t max)
{
	const char* why = d3d12va_unavailable();
	if ((max == 0) || (why && (why[0] != '\0')))
		return 0;
	size_t n = 0;
	for (; (n < adapterCount) && (n < max); n++)
		(void)_snprintf(names[n], 256, "%s", adapters[n].name);
	return n;
}

static UINT32 d3d12va_qp(const H264_CONTEXT* h264)
{
	/* the server's default (shadow_server.c) when none was set: Kvazaar's QP 22 */
	if (h264->QP == 0)
		return 22;
	return MIN(h264->QP, 51);
}

static BOOL d3d12va_changed(const H264_CONTEXT* h264, const H264_CONTEXT_D3D12VA_HEVC* sys)
{
	if (!sys->ctx)
		return TRUE;
	if ((sys->width != h264->width) || (sys->height != h264->height) ||
	    (sys->i444 != h264->hevc444) || (sys->rateControl != h264->RateControlMode))
		return TRUE;
	if (h264->RateControlMode == H264_RATECONTROL_VBR)
		return sys->bitRate != h264->BitRate;
	return sys->qp != d3d12va_qp(h264);
}

static void d3d12va_close(H264_CONTEXT_D3D12VA_HEVC* sys)
{
	avcodec_free_context(&sys->ctx);
	av_frame_free(&sys->sw);
	av_packet_free(&sys->pkt);
	av_buffer_unref(&sys->frames);
	av_buffer_unref(&sys->device);
}

static const char* d3d12va_form(BOOL i444)
{
	return i444 ? "4:4:4" : "4:2:0";
}

static const char* d3d12va_err(int err, char* buf, size_t size)
{
	if (av_strerror(err, buf, size) < 0)
		(void)_snprintf(buf, size, "error %d", err);
	return buf;
}

/* a new encoder (an IDR picture next) for the context's size and rate control; why it can't in
 * @p why */
static BOOL d3d12va_open_on(H264_CONTEXT* h264, H264_CONTEXT_D3D12VA_HEVC* sys,
                            const FREERDP_DXGI_ADAPTER* adapter, char* why, size_t whySize)
{
	const char* adapterName = adapter->name;
	char device[16] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(device, sizeof(device), "%u", adapter->index);
	char err[64] = WINPR_C_ARRAY_INIT;
	d3d12va_close(sys);
	const UINT32 w = h264->width;
	const UINT32 h = h264->height;
	const BOOL vbr = (h264->RateControlMode == H264_RATECONTROL_VBR);
	const BOOL i444 = h264->hevc444;
	/* 4:4:4: one packed plane, V U Y X bytes (DXGI_FORMAT_AYUV) */
	const enum AVPixelFormat swFormat = i444 ? AV_PIX_FMT_VUYX : AV_PIX_FMT_NV12;
	if ((w % 2) || (h % 2))
	{
		(void)_snprintf(why, whySize, "an odd size %" PRIu32 "x%" PRIu32, w, h);
		return FALSE;
	}

	int rc = av_hwdevice_ctx_create(&sys->device, AV_HWDEVICE_TYPE_D3D12VA, device, nullptr, 0);
	if (rc < 0)
	{
		(void)_snprintf(why, whySize, "no D3D12 device: %s", d3d12va_err(rc, err, sizeof(err)));
		goto fail;
	}
	sys->frames = av_hwframe_ctx_alloc(sys->device);
	if (!sys->frames)
		goto fail;
	{
		AVHWFramesContext* fc = (AVHWFramesContext*)sys->frames->data;
		fc->format = AV_PIX_FMT_D3D12;
		fc->sw_format = swFormat;
		fc->width = (int)w;
		fc->height = (int)h;
		fc->initial_pool_size = 4;
	}
	rc = av_hwframe_ctx_init(sys->frames);
	if (rc < 0)
	{
		(void)_snprintf(why, whySize, "no %s D3D12 frames: %s", i444 ? "AYUV" : "NV12",
		                d3d12va_err(rc, err, sizeof(err)));
		goto fail;
	}

	const AVCodec* codec = avcodec_find_encoder_by_name("hevc_d3d12va");
	sys->ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
	sys->sw = av_frame_alloc();
	sys->pkt = av_packet_alloc();
	if (!sys->ctx || !sys->sw || !sys->pkt)
		goto fail;
	AVCodecContext* c = sys->ctx;
	c->width = (int)w;
	c->height = (int)h;
	c->pix_fmt = AV_PIX_FMT_D3D12;
	c->sw_pix_fmt = swFormat;
	c->time_base = (AVRational){ 1, 1000 };
	c->framerate = (AVRational){ D3D12VA_HEVC_FRAME_RATE, 1 };
	c->gop_size = D3D12VA_HEVC_GOP;
	c->max_b_frames = 0;
	c->profile = i444 ? AV_PROFILE_HEVC_REXT : AV_PROFILE_HEVC_MAIN;
	/* what libfreerdp/primitives makes, as the other HEVC encoders' VUI says */
	c->color_range = AVCOL_RANGE_JPEG;
	c->colorspace = AVCOL_SPC_BT709;
	c->color_primaries = AVCOL_PRI_BT709;
	c->color_trc = AVCOL_TRC_BT709;
	c->hw_frames_ctx = av_buffer_ref(sys->frames);
	if (!c->hw_frames_ctx)
		goto fail;
	(void)av_opt_set_int(c->priv_data, "async_depth", 1, 0);
	if (vbr)
	{
		const INT64 bitRate = MAX(h264->BitRate, 1000u);
		(void)av_opt_set(c->priv_data, "rc_mode", "VBR", 0);
		c->bit_rate = bitRate;
		c->rc_max_rate = 2 * bitRate;
		c->rc_buffer_size = (int)MIN(bitRate, INT32_MAX);
	}
	else
	{
		(void)av_opt_set(c->priv_data, "rc_mode", "CQP", 0);
		(void)av_opt_set_int(c->priv_data, "qp", d3d12va_qp(h264), 0);
	}
	rc = avcodec_open2(c, codec, nullptr);
	if (rc < 0)
	{
		(void)_snprintf(why, whySize, "%s refuses HEVC %s %" PRIu32 "x%" PRIu32 ": %s",
		                adapterName, i444 ? "Main 4:4:4" : "Main", w, h,
		                d3d12va_err(rc, err, sizeof(err)));
		goto fail;
	}

	sys->sw->format = swFormat;
	sys->sw->width = (int)w;
	sys->sw->height = (int)h;
	if (av_frame_get_buffer(sys->sw, 0) < 0)
		goto fail;

	sys->width = w;
	sys->height = h;
	sys->i444 = i444;
	sys->rateControl = h264->RateControlMode;
	sys->qp = d3d12va_qp(h264);
	sys->bitRate = h264->BitRate;
	sys->pts = 0;
	sys->firstTick = 0;
	sys->framesEncoded = 0;
	WLog_Print(h264->log, WLOG_DEBUG,
	           "HEVC %s encoder: D3D12VA %s (hardware, %" PRIu32 "x%" PRIu32 ", %s %" PRIu32 ")",
	           d3d12va_form(i444), adapterName, w, h, vbr ? "kbit/s" : "QP", vbr ? h264->BitRate / 1000u : sys->qp);
	return TRUE;

fail:
	if (!why[0])
		(void)_snprintf(why, whySize, "out of memory");
	d3d12va_close(sys);
	return FALSE;
}

/* the first GPU whose encoder opens for this form, size and rate; once one has, a reopen stays
 * on it. Declined: each GPU's reason. */
static BOOL d3d12va_open(H264_CONTEXT* h264, H264_CONTEXT_D3D12VA_HEVC* sys, char* why,
                         size_t whySize)
{
	why[0] = '\0';
	const size_t first = sys->picked ? sys->adapter : 0;
	const size_t end = sys->picked ? (sys->adapter + 1) : adapterCount;
	for (size_t x = first; x < end; x++)
	{
		char one[256] = WINPR_C_ARRAY_INIT;
		if (d3d12va_open_on(h264, sys, &adapters[x], one, sizeof(one)))
		{
			sys->picked = TRUE;
			sys->adapter = x;
			(void)_snprintf(sys->adapterName, sizeof(sys->adapterName), "%s", adapters[x].name);
			why[0] = '\0';
			return TRUE;
		}
		char entry[400] = WINPR_C_ARRAY_INIT;
		/* "<GPU> refuses …" names it already */
		if (strstr(one, adapters[x].name))
			(void)_snprintf(entry, sizeof(entry), "%s", one);
		else
			(void)_snprintf(entry, sizeof(entry), "%s: %s", adapters[x].name, one);
		(void)winpr_str_append(entry, why, whySize, "; ");
	}
	if (!why[0])
		(void)_snprintf(why, whySize, "no graphics adapter");
	return FALSE;
}

static void d3d12va_uninit(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	H264_CONTEXT_D3D12VA_HEVC* sys = h264->pSystemData;
	if (!sys)
		return;
	d3d12va_close(sys);
	free(sys->out);
	free(sys);
	h264->pSystemData = nullptr;
}

/* the decline of an 8-bit stream, said once a process for each form (one context per monitor
 * and probe) */
static void d3d12va_declined(H264_CONTEXT* h264, const char* why)
{
	h264_decoder_text(h264, "%s", why);
	static LONG said[2] = { 0, 0 };
	const BOOL i444 = h264->hevc444;
	if (InterlockedCompareExchange(&said[i444 ? 1 : 0], 1, 0) == 0)
		WLog_Print(h264->log, WLOG_INFO,
		           "HEVC %s encoder: D3D12VA not used (%s), the next encoder takes it",
		           d3d12va_form(i444), why);
	else
		WLog_Print(h264->log, WLOG_DEBUG, "HEVC %s encoder: D3D12VA not used (%s)",
		           d3d12va_form(i444), why);
}

WINPR_ATTR_NODISCARD
static BOOL d3d12va_init(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);

	/* an HEVC 8-bit encoder only (4:2:0 or 4:4:4) */
	if (!h264->Compressor || !h264->hevc)
		return FALSE;
	if (h264->hevcBitDepth != 8)
	{
		h264_decoder_text(h264, "8-bit only");
		return FALSE;
	}
	/* off by hand (a driver that misbehaves, a comparison with the next encoder) */
	char off[8] = WINPR_C_ARRAY_INIT;
	if ((GetEnvironmentVariableA("FREERDP_HEVC_D3D12", off, sizeof(off)) > 0) &&
	    (_stricmp(off, "off") == 0))
	{
		d3d12va_declined(h264, "FREERDP_HEVC_D3D12=off");
		return FALSE;
	}
	const char* why = d3d12va_unavailable();
	if (why && (why[0] != '\0'))
	{
		d3d12va_declined(h264, why);
		return FALSE;
	}

	H264_CONTEXT_D3D12VA_HEVC* sys = calloc(1, sizeof(H264_CONTEXT_D3D12VA_HEVC));
	if (!sys)
		return FALSE;
	h264->pSystemData = sys;
	/* no size before the first reset (h264_context_new_ex): the encoder opens there */
	char reason[256] = WINPR_C_ARRAY_INIT;
	if ((h264->width > 0) && (h264->height > 0) && !d3d12va_open(h264, sys, reason, sizeof(reason)))
	{
		d3d12va_uninit(h264);
		d3d12va_declined(h264, reason);
		return FALSE;
	}
	h264->encoderHardware = FREERDP_DECODE_HARDWARE_YES;
	/* the GPU that takes it, for /codec-list ("hardware, <GPU>") */
	if (sys->picked)
		h264_decoder_text(h264, "%s", sys->adapterName);
	return TRUE;
}

/* the NAL unit types of an Annex B access unit: bit n for type n */
static UINT64 nal_types(const BYTE* data, size_t size)
{
	UINT64 types = 0;
	for (size_t i = 0; i + 3 < size; i++)
	{
		if ((data[i] == 0) && (data[i + 1] == 0) && (data[i + 2] == 1))
		{
			types |= 1ull << ((data[i + 3] >> 1) & 0x3f);
			i += 2;
		}
	}
	return types;
}

/* I444 planes into the VUYX frame (DXGI_FORMAT_AYUV: V U Y A bytes; A unused) */
static void d3d12va_fill444(AVFrame* sw, const BYTE** pSrcYuv, const UINT32* pStride, UINT32 w,
                            UINT32 h)
{
	for (UINT32 y = 0; y < h; y++)
	{
		const BYTE* py = &pSrcYuv[0][1ull * y * pStride[0]];
		const BYTE* pu = &pSrcYuv[1][1ull * y * pStride[1]];
		const BYTE* pv = &pSrcYuv[2][1ull * y * pStride[2]];
		BYTE* d = &sw->data[0][1ull * y * (size_t)sw->linesize[0]];
		for (UINT32 x = 0; x < w; x++)
		{
			d[4 * x] = pv[x];
			d[4 * x + 1] = pu[x];
			d[4 * x + 2] = py[x];
			d[4 * x + 3] = 0xFF;
		}
	}
}

/* I420 planes into the NV12 frame */
static void d3d12va_fill(AVFrame* sw, const BYTE** pSrcYuv, const UINT32* pStride, UINT32 w,
                         UINT32 h)
{
	for (UINT32 y = 0; y < h; y++)
		memcpy(&sw->data[0][1ull * y * (size_t)sw->linesize[0]], &pSrcYuv[0][1ull * y * pStride[0]],
		       w);
	for (UINT32 y = 0; y < h / 2; y++)
	{
		const BYTE* u = &pSrcYuv[1][1ull * y * pStride[1]];
		const BYTE* v = &pSrcYuv[2][1ull * y * pStride[2]];
		BYTE* d = &sw->data[1][1ull * y * (size_t)sw->linesize[1]];
		for (UINT32 x = 0; x < w / 2; x++)
		{
			d[2 * x] = u[x];
			d[2 * x + 1] = v[x];
		}
	}
}

#define NAL_PARAMETER_SETS ((1ull << 32) | (1ull << 33) | (1ull << 34))
#define NAL_IRAP (0x3full << 16) /* types 16..21 */

static int d3d12va_encode(H264_CONTEXT* h264, H264_CONTEXT_D3D12VA_HEVC* sys, const BYTE** pSrcYuv,
                          const UINT32* pStride, BYTE** ppDstData, UINT32* pDstSize)
{
	char err[64] = WINPR_C_ARRAY_INIT;
	AVFrame* hw = av_frame_alloc();
	if (!hw)
		return -1;
	int rc = av_frame_make_writable(sys->sw);
	if (rc >= 0)
	{
		if (sys->i444)
			d3d12va_fill444(sys->sw, pSrcYuv, pStride, sys->width, sys->height);
		else
			d3d12va_fill(sys->sw, pSrcYuv, pStride, sys->width, sys->height);
		rc = av_hwframe_get_buffer(sys->frames, hw, 0);
	}
	if (rc >= 0)
		rc = av_hwframe_transfer_data(hw, sys->sw, 0);
	if (rc < 0)
	{
		WLog_Print(h264->log, WLOG_WARN, "HEVC %s encoder: D3D12VA upload failed: %s",
		           d3d12va_form(sys->i444), d3d12va_err(rc, err, sizeof(err)));
		av_frame_free(&hw);
		return -1;
	}

	/* the picture's time: frames come on damage, at any rate */
	const UINT64 now = GetTickCount64();
	if (sys->framesEncoded == 0)
		sys->firstTick = now;
	hw->pts = MAX((INT64)(now - sys->firstTick), sys->pts + (sys->framesEncoded ? 1 : 0));
	sys->pts = hw->pts;
	rc = avcodec_send_frame(sys->ctx, hw);
	av_frame_free(&hw);
	if (rc >= 0)
		rc = avcodec_receive_packet(sys->ctx, sys->pkt);
	if (rc < 0)
	{
		/* EAGAIN too: one picture in flight, so every frame has its access unit now */
		WLog_Print(h264->log, WLOG_WARN, "HEVC %s encoder: D3D12VA %s failed: %s",
		           d3d12va_form(sys->i444), sys->adapterName, d3d12va_err(rc, err, sizeof(err)));
		return -1;
	}

	const size_t size = (size_t)sys->pkt->size;
	const UINT64 types = nal_types(sys->pkt->data, size);
	if ((sys->framesEncoded == 0) &&
	    (((types & NAL_PARAMETER_SETS) != NAL_PARAMETER_SETS) || ((types & NAL_IRAP) == 0)))
	{
		WLog_Print(h264->log, WLOG_WARN,
		           "HEVC %s encoder: D3D12VA's first access unit is no IDR picture with VPS, "
		           "SPS and PPS (NAL types 0x%016" PRIX64 ")",
		           d3d12va_form(sys->i444), types);
		av_packet_unref(sys->pkt);
		return -1;
	}
	if ((size == 0) || (size > UINT32_MAX))
	{
		av_packet_unref(sys->pkt);
		return -1;
	}
	if (size > sys->outCapacity)
	{
		BYTE* p = realloc(sys->out, size);
		if (!p)
		{
			av_packet_unref(sys->pkt);
			return -1;
		}
		sys->out = p;
		sys->outCapacity = size;
	}
	memcpy(sys->out, sys->pkt->data, size);
	av_packet_unref(sys->pkt);
	sys->framesEncoded++;
	*ppDstData = sys->out;
	*pDstSize = (UINT32)size;
	return 1;
}

WINPR_ATTR_NODISCARD
static int d3d12va_compress(H264_CONTEXT* WINPR_RESTRICT h264, const BYTE** WINPR_RESTRICT pSrcYuv,
                            const UINT32* WINPR_RESTRICT pStride, BYTE** WINPR_RESTRICT ppDstData,
                            UINT32* WINPR_RESTRICT pDstSize)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(pSrcYuv);
	WINPR_ASSERT(pStride);
	WINPR_ASSERT(ppDstData);
	WINPR_ASSERT(pDstSize);

	H264_CONTEXT_D3D12VA_HEVC* sys = h264->pSystemData;
	WINPR_ASSERT(sys);
	if (d3d12va_changed(h264, sys))
	{
		char why[256] = WINPR_C_ARRAY_INIT;
		if (!d3d12va_open(h264, sys, why, sizeof(why)))
		{
			WLog_Print(h264->log, WLOG_WARN, "HEVC %s encoder: D3D12VA: %s",
			           d3d12va_form(h264->hevc444), why);
			return -1;
		}
	}
	if (!sys->named)
	{
		static LONG said[2] = { 0, 0 };
		sys->named = TRUE;
		/* the encoder once a process for each form; the server names the encoder of each
		 * connection */
		if (InterlockedCompareExchange(&said[sys->i444 ? 1 : 0], 1, 0) == 0)
			WLog_Print(h264->log, WLOG_INFO, "HEVC %s encoder: D3D12VA %s (hardware)",
			           d3d12va_form(sys->i444), sys->adapterName);
	}
	return d3d12va_encode(h264, sys, pSrcYuv, pStride, ppDstData, pDstSize);
}

WINPR_ATTR_NODISCARD
static int d3d12va_decompress(WINPR_ATTR_UNUSED H264_CONTEXT* WINPR_RESTRICT h264,
                              WINPR_ATTR_UNUSED const BYTE* WINPR_RESTRICT pSrcData,
                              WINPR_ATTR_UNUSED UINT32 SrcSize)
{
	return -1;
}

const H264_CONTEXT_SUBSYSTEM g_Subsystem_D3D12VA_HEVC = { "D3D12VA", d3d12va_init, d3d12va_uninit,
	                                                      d3d12va_decompress, d3d12va_compress };
