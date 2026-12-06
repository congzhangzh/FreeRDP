/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * YUV 4:2:0 to RGB through libswscale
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

#include "yuv_swscale.h"

/* built only with libswscale (CMakeLists.txt); empty otherwise, whoever compiles it */
#if defined(FREERDP_YUV_SWSCALE)

#include <stdlib.h>
#include <string.h>

#include <winpr/assert.h>
#include <freerdp/log.h>
#include <freerdp/codec/color.h>

#include "image_ffmpeg.h"

#define TAG FREERDP_TAG("codec.yuv")

struct S_YUV_SWSCALE
{
	struct SwsContext* ctx;
	int width;
	int height;
	int dstFormat; /* AVPixelFormat */
};

/* FreeRDP's 32-bit formats name the bytes in memory order, as FFmpeg's packed formats do.
 * Formats without alpha only: the primitives keep the destination's fourth byte (an ARGB
 * surface's alpha, set by the Alpha codec), swscale writes 0xFF there. A desktop surface is
 * XRGB, i.e. BGRX32 (gdi/gfx.c); an ARGB or RemoteApp surface (BGRA32) keeps the primitives. */
static int av_format(DWORD DstFormat)
{
	switch (DstFormat)
	{
		case PIXEL_FORMAT_BGRX32:
			return AV_PIX_FMT_BGR0;
		case PIXEL_FORMAT_RGBX32:
			return AV_PIX_FMT_RGB0;
		default:
			return AV_PIX_FMT_NONE;
	}
}

BOOL yuv_swscale_takes(DWORD DstFormat)
{
	return av_format(DstFormat) != AV_PIX_FMT_NONE;
}

YUV_SWSCALE* yuv_swscale_new(void)
{
	static BOOL said = FALSE;
	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	const char* env = getenv("FREERDP_YUV_SWSCALE");
	if (env && (strcmp(env, "0") == 0))
	{
		if (!said)
			WLog_INFO(TAG, "4:2:0 to RGB: the primitives (FREERDP_YUV_SWSCALE=0)");
		said = TRUE;
		return nullptr;
	}
	if (!freerdp_swscale_available())
		return nullptr;
	YUV_SWSCALE* sws = calloc(1, sizeof(YUV_SWSCALE));
	if (sws)
		sws->dstFormat = AV_PIX_FMT_NONE;
	return sws;
}

void yuv_swscale_free(YUV_SWSCALE* sws)
{
	if (!sws)
		return;
	freerdp_sws_freeContext(sws->ctx);
	free(sws);
}

/* the context for this size and format: a new one costs about 0.02 ms (x86-64), so the region
 * rectangles of a frame may each have their own size */
static struct SwsContext* context_for(YUV_SWSCALE* sws, int w, int h, int fmt)
{
	if (sws->ctx && (sws->width == w) && (sws->height == h) && (sws->dstFormat == fmt))
		return sws->ctx;
	freerdp_sws_freeContext(sws->ctx);
	sws->ctx = freerdp_sws_getContext(w, h, AV_PIX_FMT_YUV420P, w, h, fmt, SWS_POINT, nullptr,
	                                  nullptr, nullptr);
	if (sws->ctx && !freerdp_sws_set_bt709_full(sws->ctx))
	{
		freerdp_sws_freeContext(sws->ctx);
		sws->ctx = nullptr;
	}
	sws->width = w;
	sws->height = h;
	sws->dstFormat = fmt;
	return sws->ctx;
}

BOOL yuv_swscale_420(YUV_SWSCALE* sws, const BYTE* const planes[3], const UINT32 strides[3],
                     const RECTANGLE_16* rect, BYTE* pDst, UINT32 nDstStep, DWORD DstFormat)
{
	WINPR_ASSERT(planes);
	WINPR_ASSERT(strides);
	WINPR_ASSERT(rect);
	WINPR_ASSERT(pDst);

	if (!sws)
		return FALSE;
	const int fmt = av_format(DstFormat);
	if (fmt == AV_PIX_FMT_NONE)
		return FALSE;
	/* a chroma sample covers 2x2 pixels: an odd left or top edge would start between two, which
	 * the primitives handle per pixel and swscale cannot be told */
	if ((rect->left & 1) || (rect->top & 1) || (rect->right <= rect->left) ||
	    (rect->bottom <= rect->top))
		return FALSE;

	const int w = rect->right - rect->left;
	const int h = rect->bottom - rect->top;
	struct SwsContext* ctx = context_for(sws, w, h, fmt);
	if (!ctx)
		return FALSE;

	const uint8_t* src[4] = { &planes[0][1ull * rect->top * strides[0] + rect->left],
		                      &planes[1][1ull * (rect->top / 2) * strides[1] + rect->left / 2],
		                      &planes[2][1ull * (rect->top / 2) * strides[2] + rect->left / 2],
		                      nullptr };
	const int srcStride[4] = { (int)strides[0], (int)strides[1], (int)strides[2], 0 };
	uint8_t* dst[4] = { &pDst[1ull * rect->top * nDstStep + 4ull * rect->left], nullptr, nullptr,
		                nullptr };
	const int dstStride[4] = { (int)nDstStep, 0, 0, 0 };
	if (freerdp_sws_scale(ctx, src, srcStride, 0, h, dst, dstStride) != h)
	{
		WLog_DBG(TAG, "sws_scale %dx%d failed: the primitives convert it", w, h);
		return FALSE;
	}
	return TRUE;
}

#endif /* FREERDP_YUV_SWSCALE */
