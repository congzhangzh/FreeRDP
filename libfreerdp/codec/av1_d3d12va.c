/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * AV1 encoding on the GPU through D3D12 Video Encode (FFmpeg's av1_d3d12va)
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

#include <freerdp/config.h>

#include <string.h>

#include <winpr/assert.h>
#include <winpr/string.h>
#include <winpr/synch.h>
#include <freerdp/log.h>
#include <freerdp/types.h>

#define COBJMACROS
#include <windows.h>
#include <dxgi.h>

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>

#include "av1_d3d12va.h"

#define AV1_D3D12VA_GOP 16384 /* key frames when asked for, not by count */
#define AV1_D3D12VA_FRAME_RATE 30

struct S_AV1_D3D12VA
{
	wLog* log;
	AVBufferRef* device;
	AVBufferRef* frames;
	AVCodecContext* ctx;
	AVFrame* sw; /* NV12 in system memory */
	AVPacket* pkt;
	BYTE* out;
	size_t outCapacity;
	UINT32 width;
	UINT32 height;
	INT64 pts; /* ms */
	UINT64 framesEncoded;
};

/* the adapter FFmpeg's D3D12 device takes (its default: the first one), once a process */
static INIT_ONCE adapterOnce = INIT_ONCE_STATIC_INIT;
static char adapterName[256] = "D3D12 adapter 0";
static char unavailable[256];

static BOOL CALLBACK av1_d3d12va_find_adapter(WINPR_ATTR_UNUSED PINIT_ONCE once,
                                              WINPR_ATTR_UNUSED PVOID param,
                                              WINPR_ATTR_UNUSED PVOID* context)
{
	if (!avcodec_find_encoder_by_name("av1_d3d12va"))
	{
		(void)_snprintf(unavailable, sizeof(unavailable),
		                "this build's FFmpeg has no av1_d3d12va encoder");
		return TRUE;
	}
	IDXGIFactory1* factory = nullptr;
	if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void**)&factory)))
	{
		(void)_snprintf(unavailable, sizeof(unavailable), "no DXGI factory");
		return TRUE;
	}
	IDXGIAdapter1* adapter = nullptr;
	if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, 0, &adapter)))
	{
		DXGI_ADAPTER_DESC1 desc = WINPR_C_ARRAY_INIT;
		if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc)) &&
		    (WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, adapterName,
		                         (int)sizeof(adapterName), nullptr, nullptr) <= 0))
			(void)_snprintf(adapterName, sizeof(adapterName), "D3D12 adapter 0");
		if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			(void)_snprintf(unavailable, sizeof(unavailable), "the first adapter is %s, no GPU",
			                adapterName);
		IDXGIAdapter1_Release(adapter);
	}
	else
		(void)_snprintf(unavailable, sizeof(unavailable), "no graphics adapter");
	IDXGIFactory1_Release(factory);
	return TRUE;
}

static const char* av1_d3d12va_err(int err, char* buf, size_t size)
{
	if (av_strerror(err, buf, size) < 0)
		(void)_snprintf(buf, size, "error %d", err);
	return buf;
}

void av1_d3d12va_free(AV1_D3D12VA* enc)
{
	if (!enc)
		return;
	avcodec_free_context(&enc->ctx);
	av_frame_free(&enc->sw);
	av_packet_free(&enc->pkt);
	av_buffer_unref(&enc->frames);
	av_buffer_unref(&enc->device);
	free(enc->out);
	free(enc);
}

const char* av1_d3d12va_name(WINPR_ATTR_UNUSED const AV1_D3D12VA* enc)
{
	return adapterName;
}

AV1_D3D12VA* av1_d3d12va_new(wLog* log, UINT32 width, UINT32 height, AV1_D3D12VA_RATE rate,
                             UINT32 kbps, UINT32 qindex, char* why, size_t whySize)
{
	WINPR_ASSERT(why);
	WINPR_ASSERT(whySize > 0);
	char err[64] = WINPR_C_ARRAY_INIT;
	why[0] = '\0';

	(void)InitOnceExecuteOnce(&adapterOnce, av1_d3d12va_find_adapter, nullptr, nullptr);
	if (unavailable[0])
	{
		(void)_snprintf(why, whySize, "%s", unavailable);
		return nullptr;
	}
	if ((width % 2) || (height % 2) || (width == 0) || (height == 0))
	{
		(void)_snprintf(why, whySize, "a size of %" PRIu32 "x%" PRIu32, width, height);
		return nullptr;
	}

	AV1_D3D12VA* enc = calloc(1, sizeof(AV1_D3D12VA));
	if (!enc)
		return nullptr;
	enc->log = log;
	enc->width = width;
	enc->height = height;

	int rc = av_hwdevice_ctx_create(&enc->device, AV_HWDEVICE_TYPE_D3D12VA, nullptr, nullptr, 0);
	if (rc < 0)
	{
		(void)_snprintf(why, whySize, "no D3D12 device: %s", av1_d3d12va_err(rc, err, sizeof(err)));
		goto fail;
	}
	enc->frames = av_hwframe_ctx_alloc(enc->device);
	if (!enc->frames)
		goto fail;
	{
		AVHWFramesContext* fc = (AVHWFramesContext*)enc->frames->data;
		fc->format = AV_PIX_FMT_D3D12;
		fc->sw_format = AV_PIX_FMT_NV12;
		fc->width = (int)width;
		fc->height = (int)height;
		fc->initial_pool_size = 4;
	}
	rc = av_hwframe_ctx_init(enc->frames);
	if (rc < 0)
	{
		(void)_snprintf(why, whySize, "no NV12 D3D12 frames: %s",
		                av1_d3d12va_err(rc, err, sizeof(err)));
		goto fail;
	}

	const AVCodec* codec = avcodec_find_encoder_by_name("av1_d3d12va");
	enc->ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
	enc->sw = av_frame_alloc();
	enc->pkt = av_packet_alloc();
	if (!enc->ctx || !enc->sw || !enc->pkt)
		goto fail;
	AVCodecContext* c = enc->ctx;
	c->width = (int)width;
	c->height = (int)height;
	c->pix_fmt = AV_PIX_FMT_D3D12;
	c->sw_pix_fmt = AV_PIX_FMT_NV12;
	c->time_base = (AVRational){ 1, 1000 };
	c->framerate = (AVRational){ AV1_D3D12VA_FRAME_RATE, 1 };
	c->gop_size = AV1_D3D12VA_GOP;
	c->max_b_frames = 0;
	c->profile = AV_PROFILE_AV1_MAIN;
	/* what libfreerdp/primitives makes, as libaom's stream says */
	c->color_range = AVCOL_RANGE_JPEG;
	c->colorspace = AVCOL_SPC_BT709;
	c->color_primaries = AVCOL_PRI_BT709;
	c->color_trc = AVCOL_TRC_BT709;
	c->hw_frames_ctx = av_buffer_ref(enc->frames);
	if (!c->hw_frames_ctx)
		goto fail;
	(void)av_opt_set_int(c->priv_data, "async_depth", 1, 0);
	const INT64 bitRate = 1000ll * MAX(kbps, 1u);
	const char* mode = "CQP";
	switch (rate)
	{
		case AV1_D3D12VA_CBR:
			mode = "CBR";
			c->bit_rate = bitRate;
			c->rc_max_rate = bitRate;
			c->rc_buffer_size = (int)MIN(bitRate, INT32_MAX);
			break;
		case AV1_D3D12VA_VBR:
			mode = "VBR";
			c->bit_rate = bitRate;
			c->rc_max_rate = 2 * bitRate;
			c->rc_buffer_size = (int)MIN(bitRate, INT32_MAX);
			break;
		case AV1_D3D12VA_CQP:
		default:
			/* the AV1 qindex (0-255) as global_quality, which FFmpeg's AV1 D3D12 encoder takes
			 * as is (d3d12va_encode.c, without AV_CODEC_FLAG_QSCALE): its "qp" option stops at
			 * 52, HEVC's range, and a larger value was refused and replaced by its default */
			c->global_quality = (int)MIN(MAX(qindex, 1u), 255u);
			break;
	}
	rc = av_opt_set(c->priv_data, "rc_mode", mode, 0);
	if (rc < 0)
	{
		(void)_snprintf(why, whySize, "rate control %s not taken: %s", mode,
		                av1_d3d12va_err(rc, err, sizeof(err)));
		goto fail;
	}
	if (rate == AV1_D3D12VA_CQP)
		WLog_Print(log, WLOG_DEBUG, "AV1 D3D12VA: CQP at qindex %d", c->global_quality);
	rc = avcodec_open2(c, codec, nullptr);
	if (rc < 0)
	{
		(void)_snprintf(why, whySize, "%s refuses AV1 Main %" PRIu32 "x%" PRIu32 ": %s",
		                adapterName, width, height, av1_d3d12va_err(rc, err, sizeof(err)));
		goto fail;
	}

	enc->sw->format = AV_PIX_FMT_NV12;
	enc->sw->width = (int)width;
	enc->sw->height = (int)height;
	if (av_frame_get_buffer(enc->sw, 0) < 0)
		goto fail;
	return enc;

fail:
	if (!why[0])
		(void)_snprintf(why, whySize, "out of memory");
	av1_d3d12va_free(enc);
	return nullptr;
}

/* I420 into the NV12 picture: Y as it is, U and V interleaved */
static void av1_d3d12va_fill(AVFrame* sw, const BYTE* const planes[3], const UINT32 strides[3],
                             UINT32 w, UINT32 h)
{
	for (UINT32 y = 0; y < h; y++)
		memcpy(sw->data[0] + 1ll * y * sw->linesize[0], planes[0] + 1ull * y * strides[0], w);
	for (UINT32 y = 0; y < h / 2; y++)
	{
		const BYTE* u = planes[1] + 1ull * y * strides[1];
		const BYTE* v = planes[2] + 1ull * y * strides[2];
		BYTE* uv = sw->data[1] + 1ll * y * sw->linesize[1];
		for (UINT32 x = 0; x < w / 2; x++)
		{
			uv[2 * x] = u[x];
			uv[2 * x + 1] = v[x];
		}
	}
}

INT32 av1_d3d12va_encode(AV1_D3D12VA* enc, const BYTE* const planes[3], const UINT32 strides[3],
                         UINT32 durationMs, BOOL keyFrame, const BYTE** ppData, UINT32* pSize)
{
	WINPR_ASSERT(enc);
	WINPR_ASSERT(ppData);
	WINPR_ASSERT(pSize);
	char err[64] = WINPR_C_ARRAY_INIT;
	AVFrame* hw = av_frame_alloc();
	if (!hw)
		return -1;
	int rc = av_frame_make_writable(enc->sw);
	if (rc >= 0)
	{
		av1_d3d12va_fill(enc->sw, planes, strides, enc->width, enc->height);
		rc = av_hwframe_get_buffer(enc->frames, hw, 0);
	}
	if (rc >= 0)
		rc = av_hwframe_transfer_data(hw, enc->sw, 0);
	if (rc < 0)
	{
		WLog_Print(enc->log, WLOG_WARN, "AV1 encoder: D3D12VA upload failed: %s",
		           av1_d3d12va_err(rc, err, sizeof(err)));
		av_frame_free(&hw);
		return -1;
	}

	if (enc->framesEncoded > 0)
		enc->pts += MAX(durationMs, 1u);
	hw->pts = enc->pts;
	if (keyFrame)
		hw->pict_type = AV_PICTURE_TYPE_I;
	rc = avcodec_send_frame(enc->ctx, hw);
	av_frame_free(&hw);
	if (rc >= 0)
		rc = avcodec_receive_packet(enc->ctx, enc->pkt);
	if (rc < 0)
	{
		/* EAGAIN too: one picture in flight, so every frame has its temporal unit now */
		WLog_Print(enc->log, WLOG_WARN, "AV1 encoder: D3D12VA %s failed: %s", adapterName,
		           av1_d3d12va_err(rc, err, sizeof(err)));
		return -1;
	}

	const size_t size = (size_t)enc->pkt->size;
	if ((size == 0) || (size > UINT32_MAX) ||
	    ((enc->framesEncoded == 0) && !(enc->pkt->flags & AV_PKT_FLAG_KEY)))
	{
		WLog_Print(enc->log, WLOG_WARN,
		           "AV1 encoder: D3D12VA gave %" PRIuz " bytes%s for frame %" PRIu64, size,
		           (enc->pkt->flags & AV_PKT_FLAG_KEY) ? "" : ", no key frame", enc->framesEncoded);
		av_packet_unref(enc->pkt);
		return -1;
	}
	if (size > enc->outCapacity)
	{
		BYTE* p = realloc(enc->out, size);
		if (!p)
		{
			av_packet_unref(enc->pkt);
			return -1;
		}
		enc->out = p;
		enc->outCapacity = size;
	}
	memcpy(enc->out, enc->pkt->data, size);
	av_packet_unref(enc->pkt);
	enc->framesEncoded++;
	*ppData = enc->out;
	*pSize = (UINT32)size;
	return 1;
}
