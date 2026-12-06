/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * AV1 decoding through FFmpeg (libavcodec)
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

#if defined(_WIN32) && defined(__has_include)
#if __has_include(<libavutil/hwcontext_d3d11va.h>)
/* D3D11VA pictures are read straight from the decoder's texture (d3d11_picture) */
#define AV1_FFMPEG_D3D11
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <d3d11.h>
#endif
#endif

#include <stdlib.h>
#include <string.h>

#include <winpr/string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#if defined(AV1_FFMPEG_D3D11)
#include <libavutil/hwcontext_d3d11va.h>
#endif

#include "av1_ffmpeg.h"

struct S_AV1_FFMPEG
{
	wLog* log;
	AVCodecContext* c;
	AVBufferRef* hw;
	enum AVPixelFormat hwFormat; /* AV_PIX_FMT_NONE: software */
	AVPacket* pkt;
	AVFrame* frame; /* out of the decoder */
	AVFrame* next;  /* receive_frame's target */
	AVFrame* sw;    /* a hardware frame in system memory (av_hwframe_transfer_data) */
	BYTE* padded;   /* the packet with FFmpeg's input padding */
	size_t paddedSize;
	BYTE* u; /* NV12/P010 chroma split into planes, as av1_d3d11va.c does */
	BYTE* v;
	size_t chromaSize;
	char name[64];
#if defined(AV1_FFMPEG_D3D11)
	/* the shown picture's texture slice is copied here and read in place while it is mapped
	 * (until the next decode), as av1_d3d11va.c reads its own surfaces: one copy on the GPU,
	 * none in system memory but the chroma split */
	ID3D11Texture2D* staging;
	UINT32 stagingWidth;
	UINT32 stagingHeight;
	DXGI_FORMAT stagingFormat;
	BOOL mapped;
#endif
};

#if defined(AV1_FFMPEG_D3D11)
static void d3d11_unmap(AV1_FFMPEG* dec);
#endif

static enum AVPixelFormat get_format(AVCodecContext* c, const enum AVPixelFormat* fmts)
{
	const AV1_FFMPEG* dec = c->opaque;
	for (const enum AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; p++)
		if (*p == dec->hwFormat)
			return *p;
	/* strict: the hwaccel refused this stream (e.g. AV1 4:4:4); no quiet software decode */
	WLog_Print(dec->log, WLOG_WARN, "%s: the GPU refuses this stream", dec->name);
	return AV_PIX_FMT_NONE;
}

void av1_ffmpeg_free(AV1_FFMPEG* dec)
{
	if (!dec)
		return;
#if defined(AV1_FFMPEG_D3D11)
	if (dec->hw)
		d3d11_unmap(dec);
	if (dec->staging)
		ID3D11Texture2D_Release(dec->staging);
#endif
	avcodec_free_context(&dec->c);
	av_buffer_unref(&dec->hw);
	av_packet_free(&dec->pkt);
	av_frame_free(&dec->frame);
	av_frame_free(&dec->next);
	av_frame_free(&dec->sw);
	free(dec->padded);
	free(dec->u);
	free(dec->v);
	free(dec);
}

AV1_FFMPEG* av1_ffmpeg_new(wLog* log, const char* spec)
{
	AV1_FFMPEG* dec = calloc(1, sizeof(AV1_FFMPEG));
	if (!dec)
		return nullptr;
	dec->log = log;
	dec->hwFormat = AV_PIX_FMT_NONE;

	char type[32] = WINPR_C_ARRAY_INIT;
	const char* device = nullptr;
	(void)_snprintf(type, sizeof(type), "%s", spec ? spec : "sw");
	char* colon = strchr(type, ':');
	if (colon)
	{
		*colon = '\0';
		device = &spec[colon - type + 1];
	}

	const AVCodec* codec = nullptr;
	enum AVHWDeviceType hwType = AV_HWDEVICE_TYPE_NONE;
	if (strcmp(type, "sw") == 0)
	{
		codec = avcodec_find_decoder_by_name("libdav1d");
		(void)_snprintf(dec->name, sizeof(dec->name), "FFmpeg libdav1d");
	}
	else
	{
		hwType = av_hwdevice_find_type_by_name(type);
		codec = avcodec_find_decoder_by_name("av1"); /* the hwaccel one */
		(void)_snprintf(dec->name, sizeof(dec->name), "FFmpeg av1+%s", type);
	}
	if (!codec || ((strcmp(type, "sw") != 0) && (hwType == AV_HWDEVICE_TYPE_NONE)))
	{
		WLog_Print(log, WLOG_ERROR, "%s: not in this FFmpeg", dec->name);
		goto fail;
	}

	if (hwType != AV_HWDEVICE_TYPE_NONE)
	{
		for (int i = 0;; i++)
		{
			const AVCodecHWConfig* cfg = avcodec_get_hw_config(codec, i);
			if (!cfg)
				break;
			if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
			    (cfg->device_type == hwType))
			{
				dec->hwFormat = cfg->pix_fmt;
				break;
			}
		}
		if (dec->hwFormat == AV_PIX_FMT_NONE)
		{
			WLog_Print(log, WLOG_ERROR, "%s: the av1 decoder has no such hwaccel", dec->name);
			goto fail;
		}
		const int rc = av_hwdevice_ctx_create(&dec->hw, hwType, device, nullptr, 0);
		if (rc < 0)
		{
			WLog_Print(log, WLOG_ERROR, "%s: no device (%d)", dec->name, rc);
			goto fail;
		}
	}

	dec->c = avcodec_alloc_context3(codec);
	dec->pkt = av_packet_alloc();
	dec->frame = av_frame_alloc();
	dec->next = av_frame_alloc();
	dec->sw = av_frame_alloc();
	if (!dec->c || !dec->pkt || !dec->frame || !dec->next || !dec->sw)
		goto fail;
	dec->c->opaque = dec;
	/* as av1.c opens dav1d: one thread, one frame of delay (av1.c dav1d_open) */
	dec->c->thread_count = 1;
	dec->c->flags |= AV_CODEC_FLAG_LOW_DELAY;
	if (dec->hw)
	{
		dec->c->hw_device_ctx = av_buffer_ref(dec->hw);
		dec->c->get_format = get_format;
	}
	if (avcodec_open2(dec->c, codec, nullptr) < 0)
	{
		WLog_Print(log, WLOG_ERROR, "%s: avcodec_open2 failed", dec->name);
		goto fail;
	}
	WLog_Print(log, WLOG_INFO, "AV1 decoder: %s (FREERDP_AV1_FFMPEG)", dec->name);
	return dec;
fail:
	av1_ffmpeg_free(dec);
	return nullptr;
}

const char* av1_ffmpeg_name(const AV1_FFMPEG* dec)
{
	return dec ? dec->name : "FFmpeg";
}

/* NV12 or P010 in @p f: Y in place, chroma split into two planes for the planar conversion */
/* NV12/P010: the luma plane as it is, the interleaved chroma split into two planes */
static BOOL split_chroma(AV1_FFMPEG* dec, const BYTE* y, size_t yPitch, const BYTE* uv,
                         size_t uvPitch, UINT32 w, UINT32 h, BOOL p010, AV1_FFMPEG_PICTURE* pic)
{
	const UINT32 cw = (w + 1) / 2;
	const UINT32 ch = (h + 1) / 2;
	const size_t bytes = p010 ? 2 : 1;
	const size_t need = (size_t)cw * ch * bytes;
	if (need > dec->chromaSize)
	{
		BYTE* u = realloc(dec->u, need);
		if (u)
			dec->u = u;
		BYTE* v = realloc(dec->v, need);
		if (v)
			dec->v = v;
		if (!u || !v)
			return FALSE;
		dec->chromaSize = need;
	}
	for (UINT32 r = 0; r < ch; r++)
	{
		const BYTE* src = &uv[uvPitch * r];
		if (p010)
		{
			const UINT16* s16 = (const UINT16*)src;
			UINT16* du = (UINT16*)&dec->u[2ull * cw * r];
			UINT16* dv = (UINT16*)&dec->v[2ull * cw * r];
			for (UINT32 c = 0; c < cw; c++)
			{
				du[c] = s16[2 * c];
				dv[c] = s16[2 * c + 1];
			}
			continue;
		}
		BYTE* du = &dec->u[(size_t)cw * r];
		BYTE* dv = &dec->v[(size_t)cw * r];
		for (UINT32 c = 0; c < cw; c++)
		{
			du[c] = src[2 * c];
			dv[c] = src[2 * c + 1];
		}
	}
	pic->planes[0] = y;
	pic->planes[1] = dec->u;
	pic->planes[2] = dec->v;
	pic->strides[0] = (UINT32)yPitch;
	pic->strides[1] = pic->strides[2] = (UINT32)(cw * bytes);
	pic->bitDepth = p010 ? 10 : 8;
	pic->sampleBits = p010 ? 16 : 8;
	return TRUE;
}

#if defined(AV1_FFMPEG_D3D11)
static void d3d11_unmap(AV1_FFMPEG* dec)
{
	if (!dec->mapped)
		return;
	AVHWDeviceContext* devc = (AVHWDeviceContext*)dec->hw->data;
	AVD3D11VADeviceContext* d3d = devc->hwctx;
	d3d->lock(d3d->lock_ctx);
	ID3D11DeviceContext_Unmap(d3d->device_context, (ID3D11Resource*)dec->staging, 0);
	d3d->unlock(d3d->lock_ctx);
	dec->mapped = FALSE;
}

/* The decoder's picture is a slice of FFmpeg's texture array (data[0] the texture, data[1] the
 * slice). av_hwframe_transfer_data would copy it to a staging texture and then the whole frame
 * once more into system memory; here the luma is read straight from the mapped staging texture
 * and only the chroma is split, as av1_d3d11va.c's copy_back does. -2: not NV12/P010, the
 * caller transfers it. */
static INT32 d3d11_picture(AV1_FFMPEG* dec, const AVFrame* f, AV1_FFMPEG_PICTURE* pic)
{
	AVHWDeviceContext* devc = (AVHWDeviceContext*)dec->hw->data;
	AVD3D11VADeviceContext* d3d = devc->hwctx;
	ID3D11Texture2D* tex = (ID3D11Texture2D*)f->data[0];
	const UINT slice = (UINT)(intptr_t)f->data[1];
	D3D11_TEXTURE2D_DESC desc = WINPR_C_ARRAY_INIT;
	ID3D11Texture2D_GetDesc(tex, &desc);
	if ((desc.Format != DXGI_FORMAT_NV12) && (desc.Format != DXGI_FORMAT_P010))
		return -2;
	const BOOL p010 = desc.Format == DXGI_FORMAT_P010;
	const UINT32 w = (UINT32)f->width;
	const UINT32 h = (UINT32)f->height;
	const UINT32 w2 = (w + 1) & ~1u;
	const UINT32 h2 = (h + 1) & ~1u;

	if (!dec->staging || (dec->stagingWidth != w2) || (dec->stagingHeight != h2) ||
	    (dec->stagingFormat != desc.Format))
	{
		if (dec->staging)
			ID3D11Texture2D_Release(dec->staging);
		dec->staging = nullptr;
		D3D11_TEXTURE2D_DESC td = { .Width = w2,
			                        .Height = h2,
			                        .MipLevels = 1,
			                        .ArraySize = 1,
			                        .Format = desc.Format,
			                        .SampleDesc = { .Count = 1 },
			                        .Usage = D3D11_USAGE_STAGING,
			                        .CPUAccessFlags = D3D11_CPU_ACCESS_READ };
		const HRESULT hr = ID3D11Device_CreateTexture2D(d3d->device, &td, nullptr, &dec->staging);
		if (FAILED(hr))
		{
			WLog_Print(dec->log, WLOG_ERROR, "%s: staging texture: 0x%08lx", dec->name,
			           (unsigned long)hr);
			dec->staging = nullptr;
			return -1;
		}
		dec->stagingWidth = w2;
		dec->stagingHeight = h2;
		dec->stagingFormat = desc.Format;
	}

	const D3D11_BOX box = { 0, 0, 0, w2, h2, 1 };
	D3D11_MAPPED_SUBRESOURCE m = WINPR_C_ARRAY_INIT;
	d3d->lock(d3d->lock_ctx);
	ID3D11DeviceContext_CopySubresourceRegion(d3d->device_context, (ID3D11Resource*)dec->staging, 0,
	                                          0, 0, 0, (ID3D11Resource*)tex, slice, &box);
	const HRESULT hr = ID3D11DeviceContext_Map(d3d->device_context, (ID3D11Resource*)dec->staging,
	                                           0, D3D11_MAP_READ, 0, &m);
	d3d->unlock(d3d->lock_ctx);
	if (FAILED(hr))
	{
		WLog_Print(dec->log, WLOG_ERROR, "%s: Map: 0x%08lx", dec->name, (unsigned long)hr);
		return -1;
	}
	dec->mapped = TRUE;
	const BYTE* y = m.pData;
	const BYTE* uv = &y[(size_t)m.RowPitch * h2];
	pic->i444 = FALSE;
	return split_chroma(dec, y, m.RowPitch, uv, m.RowPitch, w, h, p010, pic) ? TRUE : -1;
}
#endif

static INT32 picture_from(AV1_FFMPEG* dec, AVFrame* f, AV1_FFMPEG_PICTURE* pic)
{
	pic->width = (UINT32)f->width;
	pic->height = (UINT32)f->height;
	pic->hardware = (f->format == dec->hwFormat);
	if (pic->hardware)
	{
#if defined(AV1_FFMPEG_D3D11)
		if (f->format == AV_PIX_FMT_D3D11)
		{
			const INT32 drc = d3d11_picture(dec, f, pic);
			if (drc != -2)
				return drc;
		}
#endif
		av_frame_unref(dec->sw);
		const int rc = av_hwframe_transfer_data(dec->sw, f, 0);
		if (rc < 0)
		{
			WLog_Print(dec->log, WLOG_ERROR, "%s: copy back failed (%d)", dec->name, rc);
			return -1;
		}
		f = dec->sw;
	}

	switch (f->format)
	{
		case AV_PIX_FMT_NV12:
		case AV_PIX_FMT_P010:
			pic->i444 = FALSE;
			return split_chroma(dec, f->data[0], (size_t)f->linesize[0], f->data[1],
			                    (size_t)f->linesize[1], (UINT32)f->width, (UINT32)f->height,
			                    f->format == AV_PIX_FMT_P010, pic)
			           ? TRUE
			           : -1;
		case AV_PIX_FMT_YUV420P:
		case AV_PIX_FMT_YUV444P:
		case AV_PIX_FMT_YUV420P10:
		case AV_PIX_FMT_YUV444P10:
		{
			const BOOL ten =
			    (f->format == AV_PIX_FMT_YUV420P10) || (f->format == AV_PIX_FMT_YUV444P10);
			pic->i444 = (f->format == AV_PIX_FMT_YUV444P) || (f->format == AV_PIX_FMT_YUV444P10);
			for (size_t i = 0; i < 3; i++)
			{
				pic->planes[i] = f->data[i];
				pic->strides[i] = (UINT32)f->linesize[i];
			}
			pic->bitDepth = ten ? 10 : 8;
			pic->sampleBits = ten ? 10 : 8;
			return TRUE;
		}
		default:
			WLog_Print(dec->log, WLOG_ERROR, "%s: picture format %s not handled", dec->name,
			           av_get_pix_fmt_name((enum AVPixelFormat)f->format));
			return -1;
	}
}

INT32 av1_ffmpeg_decode(AV1_FFMPEG* dec, const BYTE* pSrcData, UINT32 SrcSize,
                        AV1_FFMPEG_PICTURE* pic)
{
	WINPR_ASSERT(dec);
	WINPR_ASSERT(pic);
#if defined(AV1_FFMPEG_D3D11)
	if (dec->hw)
		d3d11_unmap(dec); /* the previous picture is no longer read */
#endif
	const size_t need = (size_t)SrcSize + AV_INPUT_BUFFER_PADDING_SIZE;
	if (need > dec->paddedSize)
	{
		BYTE* p = realloc(dec->padded, need);
		if (!p)
			return -1;
		dec->padded = p;
		dec->paddedSize = need;
	}
	memcpy(dec->padded, pSrcData, SrcSize);
	memset(&dec->padded[SrcSize], 0, AV_INPUT_BUFFER_PADDING_SIZE);

	av_packet_unref(dec->pkt);
	dec->pkt->data = dec->padded;
	dec->pkt->size = (int)SrcSize;
	int rc = avcodec_send_packet(dec->c, dec->pkt);
	if (rc < 0)
	{
		WLog_Print(dec->log, WLOG_ERROR, "%s: send_packet %d", dec->name, rc);
		return -1;
	}

	/* one temporal unit in, its shown frame out (no reordering in a low-delay stream); keep the
	 * newest if the decoder hands out more than one */
	BOOL got = FALSE;
	for (;;)
	{
		rc = avcodec_receive_frame(dec->c, dec->next);
		if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF)
			break;
		if (rc < 0)
		{
			WLog_Print(dec->log, WLOG_ERROR, "%s: receive_frame %d", dec->name, rc);
			return -1;
		}
		av_frame_unref(dec->frame);
		av_frame_move_ref(dec->frame, dec->next);
		got = TRUE;
	}
	if (!got)
		return FALSE;
	return picture_from(dec, dec->frame, pic);
}
