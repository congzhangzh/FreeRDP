/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * GDI Graphics Pipeline
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
 * Copyright 2016 Armin Novak <armin.novak@thincast.com>
 * Copyright 2016 Thincast Technologies GmbH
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

#include "../core/update.h"

#include <winpr/assert.h>
#include <winpr/cast.h>
#include <winpr/sysinfo.h>

#include <freerdp/api.h>
#include <freerdp/log.h>
#include <freerdp/gdi/gfx.h>
#include <freerdp/gdi/region.h>
#include <freerdp/utils/gfx.h>

#include "gfx_strict.h"
#include "gfx_key.h"
#include <freerdp/event.h>
#include <math.h>

#define TAG FREERDP_TAG("gdi")

/* /gfx-codec-strict ends the session: its own error code, so a script tells it from a network
 * error (the SDL client's exit code 162), and its reason in the log and in
 * FreeRDP_GfxCodecStrictReason, for the client's error dialog (the first reason wins). A phone says
 * it in its user's language, by how it starts (client/SDL/SDL3/sdl_shell_model.cpp, codecEnd()):
 * "This server can't send", "This server doesn't send", "The server switched from" */
WINPR_ATTR_FORMAT_ARG(2, 3)
static void gdi_strict_end(rdpGdi* gdi, WINPR_FORMAT_ARG const char* fmt, ...)
{
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(fmt);
	char reason[512] = WINPR_C_ARRAY_INIT;
	va_list ap = WINPR_C_ARRAY_INIT;
	va_start(ap, fmt);
	(void)vsnprintf(reason, sizeof(reason), fmt, ap);
	va_end(ap);
	WLog_ERR(TAG, "%s", reason);
	rdpSettings* settings = gdi->context->settings;
	if (!freerdp_settings_get_string(settings, FreeRDP_GfxCodecStrictReason) &&
	    !freerdp_settings_set_string(settings, FreeRDP_GfxCodecStrictReason, reason))
		WLog_WARN(TAG, "the reason was not kept for the error dialog");
	freerdp_set_last_error_if_not(gdi->context, FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT);
	(void)freerdp_abort_connect_context(gdi->context);
}

/* the strict check, nullptr while no codec is named */
static GFX_STRICT* gdi_strict(const rdpGdi* gdi)
{
	GFX_STRICT* strict = gdi ? (GFX_STRICT*)gdi->gfxStrict : nullptr;
	return (strict && (strict->codecs != 0)) ? strict : nullptr;
}

/* The server refused the session because it can't send the form /gfx named (its
 * ERRINFO_GRAPHICS_MODE_NOT_SUPPORTED, the shadow server's shadow_client_refuse): the user reads
 * which form and what to do, in the strict dialog, with the strict exit code; a refusal is final,
 * it never reconnects (client_auto_reconnect_ex retries a network loss only) */
static void gdi_strict_on_error_info(void* ctx, const ErrorInfoEventArgs* e)
{
	rdpContext* context = ctx;
	if (!context || !e || (e->code != ERRINFO_GRAPHICS_MODE_NOT_SUPPORTED))
		return;
	rdpGdi* gdi = context->gdi;
	const GFX_STRICT* strict = gdi_strict(gdi);
	if (!strict)
		return;
	gdi_strict_end(gdi,
	               "This server can't send %s, which you asked for with /gfx, so it refused the "
	               "session (its log says why). Connect without naming it, or use another server.",
	               strict->asked);
	/* the error info set the last error first: the strict one tells the exit code (cleared
	 * first, so the change is not logged as a clash) */
	freerdp_set_last_error_log(context, FREERDP_ERROR_SUCCESS);
	freerdp_set_last_error_log(context, FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT);
}

/* the confirmed caps carry none of the codecs asked for: the session does not start */
WINPR_ATTR_NODISCARD
static UINT gdi_CapsConfirm(RdpgfxClientContext* context, const RDPGFX_CAPS_CONFIRM_PDU* confirm)
{
	WINPR_ASSERT(context);
	rdpGdi* gdi = (rdpGdi*)context->custom;
	if (gdi && gdi->gfxStrict && gdi->context)
	{
		/* what is asked for now: the user may have changed it in the running session */
		GFX_STRICT now = WINPR_C_ARRAY_INIT;
		(void)gfx_strict_init(&now, gdi->context->settings);
		*(GFX_STRICT*)gdi->gfxStrict = now;
	}
	GFX_STRICT* strict = gdi_strict(gdi);
	if (!strict || !confirm || !confirm->capsSet)
		return CHANNEL_RC_OK;

	char offers[160] = WINPR_C_ARRAY_INIT;
	if (gfx_strict_caps(strict, confirm->capsSet->version, confirm->capsSet->flags,
	                    GetTickCount64(), offers, sizeof(offers)) != GFX_STRICT_MISMATCH)
		return CHANNEL_RC_OK;
	gdi_strict_end(
	    gdi,
	    "This server can't send %s (it offers %s), so the session did not start: a codec "
	    "you name is never swapped for another. Name one it offers, or leave the codec out "
	    "to let the server choose.",
	    strict->asked, offers);
	return ERROR_CANCELLED;
}

/* a frame in another codec, or a lossless fallback: the session ends */
WINPR_ATTR_NODISCARD
static BOOL gdi_strict_frame(rdpGdi* gdi, const RDPGFX_SURFACE_COMMAND* cmd,
                             const gdiGfxSurface* surface)
{
	GFX_STRICT* strict = gdi_strict(gdi);
	if (!strict)
		return TRUE;
	char came[64] = WINPR_C_ARRAY_INIT;
	const UINT64 area = 1ull * cmd->width * cmd->height;
	const UINT64 surfaceArea = surface ? 1ull * surface->width * surface->height : 0;
	switch (gfx_strict_frame(strict, cmd->codecId, area, surfaceArea, GetTickCount64(), came,
	                         sizeof(came)))
	{
		case GFX_STRICT_NEAR_MISS:
			WLog_DBG(TAG,
			         "the named codec: a lossless %s frame over %" PRIu64 " of %" PRIu64
			         " pixels, %" PRIu32 " in a row: not a fallback yet",
			         rdpgfx_get_codec_id_string(WINPR_ASSERTING_INT_CAST(UINT16, cmd->codecId)),
			         area, surfaceArea, strict->losslessRun);
			return TRUE;
		case GFX_STRICT_MISMATCH:
			gdi_strict_end(
			    gdi,
			    "The server switched from %s to %s (for example after a resize), so the "
			    "session ended: you named %s with /gfx. Reconnect, or leave the codec out to "
			    "let the server choose.",
			    strict->inUse ? strict->inUse : strict->asked, came, strict->asked);
			return FALSE;
		case GFX_STRICT_NOT_SENT:
		{
			const char* ask = gfx_strict_ask_for(cmd->codecId, came);
			if (ask)
				gdi_strict_end(
				    gdi,
				    "This server doesn't send %s (it sends %s), so the session was ended "
				    "because /gfx-codec-strict is on. Ask for /gfx:%s, or connect without "
				    "/gfx-codec-strict.",
				    strict->asked, came, ask);
			else
				gdi_strict_end(
				    gdi,
				    "This server doesn't send %s (it sends %s), so the session was ended "
				    "because /gfx-codec-strict is on. Ask for a codec it sends, or connect "
				    "without /gfx-codec-strict.",
				    strict->asked, came);
			return FALSE;
		}
		case GFX_STRICT_OK:
		default:
			return TRUE;
	}
}

/* Maximum number of rectangles kept in gdiGfxSurface::invalidRegion before it is replaced by its
 * bounding box. */
#define GDI_GFX_MAX_INVALID_RECTS 256

/* The video a client draws from the GPU (gdi_graphics_pipeline_set_gpu_video). With
 * H264_GPU_PICTURE_ONLY a surface's data misses what was drawn on the GPU only (gpuOnly): a CPU
 * reader has it read back first, a CPU writer takes it out, the output shows it from the GPU. */
typedef enum
{
	GDI_GPU_READ_ALPHA,
	GDI_GPU_READ_SURFACE_TO_SURFACE,
	GDI_GPU_READ_SURFACE_TO_CACHE,
	GDI_GPU_READ_WINDOW,
	GDI_GPU_READ_OUTPUT_SCALED,
	GDI_GPU_READ_FALLBACK,
	GDI_GPU_READ_COUNT
} GDI_GPU_READER;

static const char* const gdi_gpu_reader_names[GDI_GPU_READ_COUNT] = {
	"alpha", "surface-to-surface", "surface-to-cache", "window (RAIL)", "scaled output", "fallback"
};

typedef struct
{
	gdiGfxGpuVideo hooks;
	UINT64 readbacks[GDI_GPU_READ_COUNT]; /* read backs per CPU reader */
	UINT64 readbackPx[GDI_GPU_READ_COUNT];
	UINT64 readbackFailed;
	UINT64 fallbacks; /* pictures the client could not take, converted on the CPU */
	UINT64 lastLog;
} GDI_GPU_VIDEO;

typedef struct
{
	REGION16 gpuOnly;
} GDI_GPU_SURFACE;

static const gdiGfxGpuVideo* gdi_gpu_hooks(const rdpGdi* gdi)
{
	const GDI_GPU_VIDEO* video = gdi ? (const GDI_GPU_VIDEO*)gdi->gpuVideo : nullptr;
	return video ? &video->hooks : nullptr;
}

static BOOL gdi_gpu_only_mode(const rdpGdi* gdi)
{
	const gdiGfxGpuVideo* hooks = gdi_gpu_hooks(gdi);
	return hooks && (hooks->mode == H264_GPU_PICTURE_ONLY);
}

static void gdi_gpu_surface_free(gdiGfxSurface* surface)
{
	GDI_GPU_SURFACE* gpu = surface ? (GDI_GPU_SURFACE*)surface->gpu : nullptr;
	if (!gpu)
		return;
	region16_uninit(&gpu->gpuOnly);
	free(gpu);
	surface->gpu = nullptr;
}

/* region minus rect: each rectangle of the region that the cut crosses becomes its (up to four)
 * parts outside it */
static BOOL gdi_region_subtract_rect(REGION16* region, const RECTANGLE_16* cut)
{
	if (!region16_intersects_rect(region, cut))
		return TRUE;
	REGION16 out;
	region16_init(&out);
	UINT32 n = 0;
	const RECTANGLE_16* rects = region16_rects(region, &n);
	BOOL ok = TRUE;
	for (UINT32 i = 0; ok && (i < n); i++)
	{
		const RECTANGLE_16 r = rects[i];
		RECTANGLE_16 hit = WINPR_C_ARRAY_INIT;
		if (!rectangles_intersection(&r, cut, &hit))
		{
			ok = region16_union_rect(&out, &out, &r);
			continue;
		}
		const RECTANGLE_16 parts[4] = { { r.left, r.top, r.right, hit.top },
			                            { r.left, hit.bottom, r.right, r.bottom },
			                            { r.left, hit.top, hit.left, hit.bottom },
			                            { hit.right, hit.top, r.right, hit.bottom } };
		for (size_t k = 0; ok && (k < ARRAYSIZE(parts)); k++)
		{
			if ((parts[k].left < parts[k].right) && (parts[k].top < parts[k].bottom))
				ok = region16_union_rect(&out, &out, &parts[k]);
		}
	}
	if (ok)
		ok = region16_copy(region, &out);
	region16_uninit(&out);
	return ok;
}

/* a CPU write of rect: surface->data has it, the GPU's picture there is older */
static BOOL gdi_gpu_cpu_wrote(gdiGfxSurface* surface, const RECTANGLE_16* rect)
{
	GDI_GPU_SURFACE* gpu = (GDI_GPU_SURFACE*)surface->gpu;
	if (!gpu)
		return TRUE;
	return gdi_region_subtract_rect(&gpu->gpuOnly, rect);
}

/* a picture drawn on the GPU only over rects */
static BOOL gdi_gpu_drawn(gdiGfxSurface* surface, const RECTANGLE_16* rects, UINT32 numRects)
{
	GDI_GPU_SURFACE* gpu = (GDI_GPU_SURFACE*)surface->gpu;
	if (!gpu)
	{
		gpu = calloc(1, sizeof(GDI_GPU_SURFACE));
		if (!gpu)
			return FALSE;
		region16_init(&gpu->gpuOnly);
		surface->gpu = gpu;
	}
	const RECTANGLE_16 all = { 0, 0, (UINT16)MIN(UINT16_MAX, surface->width),
		                       (UINT16)MIN(UINT16_MAX, surface->height) };
	if (numRects == 0)
		return region16_union_rect(&gpu->gpuOnly, &gpu->gpuOnly, &all);
	for (UINT32 i = 0; i < numRects; i++)
	{
		if (!region16_union_rect(&gpu->gpuOnly, &gpu->gpuOnly, &rects[i]))
			return FALSE;
	}
	return TRUE;
}

static void gdi_gpu_log(GDI_GPU_VIDEO* video)
{
	const UINT64 now = GetTickCount64();
	if (now - video->lastLog < 5000)
		return;
	video->lastLog = now;
	char text[512] = WINPR_C_ARRAY_INIT;
	size_t used = 0;
	for (size_t i = 0; i < GDI_GPU_READ_COUNT; i++)
	{
		const int rc = _snprintf(
		    &text[used], sizeof(text) - used, "%s%s %" PRIu64 " (%" PRIu64 " px)", i ? ", " : "",
		    gdi_gpu_reader_names[i], video->readbacks[i], video->readbackPx[i]);
		if ((rc < 0) || ((size_t)rc >= sizeof(text) - used))
			break;
		used += (size_t)rc;
	}
	WLog_INFO(TAG,
	          "GPUREADBACK %s | failed %" PRIu64 " | pictures the client could not take %" PRIu64,
	          text, video->readbackFailed, video->fallbacks);
}

/* before a CPU read of rect: what of it the GPU has only comes back into surface->data */
static BOOL gdi_gpu_read(rdpGdi* gdi, gdiGfxSurface* surface, const RECTANGLE_16* rect,
                         GDI_GPU_READER reader)
{
	GDI_GPU_SURFACE* gpu = surface ? (GDI_GPU_SURFACE*)surface->gpu : nullptr;
	GDI_GPU_VIDEO* video = gdi ? (GDI_GPU_VIDEO*)gdi->gpuVideo : nullptr;
	if (!gpu || !video || !rect || region16_is_empty(&gpu->gpuOnly))
		return TRUE;
	REGION16 hit;
	region16_init(&hit);
	BOOL ok = region16_intersect_rect(&hit, &gpu->gpuOnly, rect);
	UINT32 n = 0;
	const RECTANGLE_16* rects = ok ? region16_rects(&hit, &n) : nullptr;
	if (ok && (n > 0))
	{
		if (video->hooks.ReadBack && video->hooks.ReadBack(video->hooks.context, surface, rects, n))
		{
			video->readbacks[reader]++;
			for (UINT32 i = 0; i < n; i++)
				video->readbackPx[reader] += 1ull * (UINT32)(rects[i].right - rects[i].left) *
				                             (UINT32)(rects[i].bottom - rects[i].top);
			ok = gdi_region_subtract_rect(&gpu->gpuOnly, rect);
		}
		else
		{
			/* surface->data stays older there: said, counted, the GPU keeps showing it */
			video->readbackFailed++;
			WLog_ERR(TAG, "surface %" PRIu16 ": %s: the GPU's pixels could not be read back",
			         surface->surfaceId, gdi_gpu_reader_names[reader]);
		}
		gdi_gpu_log(video);
	}
	region16_uninit(&hit);
	return ok;
}

/* everything the GPU has only, back into surface->data (the GPU path ends for the surface) */
static BOOL gdi_gpu_read_all(rdpGdi* gdi, gdiGfxSurface* surface, GDI_GPU_READER reader)
{
	GDI_GPU_SURFACE* gpu = surface ? (GDI_GPU_SURFACE*)surface->gpu : nullptr;
	if (!gpu)
		return TRUE;
	const RECTANGLE_16* extents = region16_extents(&gpu->gpuOnly);
	if (!extents || region16_is_empty(&gpu->gpuOnly))
		return TRUE;
	const RECTANGLE_16 all = *extents;
	return gdi_gpu_read(gdi, surface, &all, reader);
}

/* a gfx session's GDI_GFX_KEY (gfx_key.h); FREERDP_GFX_TEST_FALLBACK_AT=<n>: the n-th decode result
 * reads as a mid-stream fall back, a test's way to see the refresh and the key picture */
typedef struct
{
	GDI_GFX_KEY key;
	UINT64 decodes;
	UINT64 testFallbackAt;
} GDI_GFX_KEY_STATE;

#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2) || defined(WITH_GFX_H264) || \
    defined(WITH_GFX_AZURE)
static void gdi_key_ask(rdpGdi* gdi, const gdiGfxSurface* surface)
{
	rdpContext* ctx = gdi->context;
	if (!ctx || !ctx->update || !freerdp_settings_get_bool(ctx->settings, FreeRDP_RefreshRect))
		return;
	RECTANGLE_16 rect = { 0 };
	if (surface->outputMapped)
	{
		const UINT32 w = surface->mappedWidth ? surface->mappedWidth : surface->width;
		const UINT32 h = surface->mappedHeight ? surface->mappedHeight : surface->height;
		rect.left = (UINT16)MIN(surface->outputOriginX, UINT16_MAX);
		rect.top = (UINT16)MIN(surface->outputOriginY, UINT16_MAX);
		rect.right = (UINT16)MIN(surface->outputOriginX + w, UINT16_MAX);
		rect.bottom = (UINT16)MIN(surface->outputOriginY + h, UINT16_MAX);
	}
	else
	{
		rect.right = (UINT16)MIN((UINT32)MAX(gdi->width, 0), UINT16_MAX);
		rect.bottom = (UINT16)MIN((UINT32)MAX(gdi->height, 0), UINT16_MAX);
	}
	if (!IFCALLRESULT(TRUE, ctx->update->RefreshRect, ctx, 1, &rect))
		WLog_WARN(TAG, "the decoder fell back: the refresh for a key picture was not sent");
}

static void gdi_key_after_decode(rdpGdi* gdi, const gdiGfxSurface* surface,
                                 const FREERDP_DECODE_RESULT* decoded)
{
	GDI_GFX_KEY_STATE* state = gdi ? (GDI_GFX_KEY_STATE*)gdi->gfxKey : nullptr;
	if (!state)
		return;
	FREERDP_DECODE_RESULT result = *decoded;
	state->decodes++;
	if ((state->testFallbackAt != 0) && (state->decodes == state->testFallbackAt))
	{
		WLog_WARN(TAG,
		          "decode %" PRIu64
		          " reads as a mid-stream fall back (FREERDP_GFX_TEST_FALLBACK_AT)",
		          state->decodes);
		result.fellBack = TRUE;
		result.keyFrame = FALSE;
		result.status = FREERDP_DECODE_FAILED;
	}
	switch (gdi_gfx_key_step(&state->key, surface->surfaceId, &result, GetTickCount64()))
	{
		case GDI_GFX_KEY_ASK:
			WLog_INFO(TAG,
			          "the decoder fell back mid-stream: refresh %" PRIu32
			          " asks the server for a key picture",
			          state->key.asks);
			gdi_key_ask(gdi, surface);
			break;
		case GDI_GFX_KEY_RECOVERED:
			WLog_INFO(TAG,
			          "the decoder that took over shows pictures again (%s, %" PRIu32 " refreshes)",
			          decoded->keyFrame ? "a key picture" : "not a key picture", state->key.asks);
			break;
		case GDI_GFX_KEY_GAVE_UP:
			WLog_WARN(TAG, "the decoder fell back and no picture came after %" PRIu32 " refreshes",
			          state->key.asks);
			break;
		default:
			break;
	}
}

/* A decoder's verdict for the channel's statistics, the time includes the colour conversion */
static void gdi_report_decode(RdpgfxClientContext* context, UINT32 codecId, UINT64 startNS,
                              const gdiGfxSurface* surface)
{
	const UINT64 decodeNS = winpr_GetTickCount64NS() - startNS;
	FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
	BOOL valid = FALSE;
#if defined(WITH_GFX_AV1)
	if ((codecId == RDPGFX_CODECID_AV1) &&
	    (context->ConfirmedCaps.version == RDPGFX_CAPVERSION_FRDP_1))
		valid = freerdp_av1_context_get_last_decode(surface->av1, &result);
#endif
#if defined(WITH_GFX_AV2)
	if ((codecId == RDPGFX_CODECID_AV1) &&
	    (context->ConfirmedCaps.version == RDPGFX_CAPVERSION_FRDP_2))
		valid = freerdp_av2_context_get_last_decode(surface->av2, &result);
#endif
#if defined(WITH_GFX_H264)
	if ((codecId == RDPGFX_CODECID_AVC420) || (codecId == RDPGFX_CODECID_AVC444) ||
	    (codecId == RDPGFX_CODECID_AVC444v2))
		valid = h264_context_get_last_decode(surface->h264, &result);
#endif
#if defined(WITH_GFX_AZURE)
	if ((codecId == RDPGFX_CODECID_HEVC420) || (codecId == RDPGFX_CODECID_HEVC444))
		valid = freerdp_hevc_context_get_last_decode(surface->hevc, &result);
#endif
	if (valid)
	{
		gdi_key_after_decode((rdpGdi*)context->custom, surface, &result);
		IFCALL(context->DecodeResult, context, WINPR_ASSERTING_INT_CAST(UINT16, codecId), &result,
		       decodeNS);
	}
}
#endif

WINPR_ATTR_NODISCARD
static BOOL is_rect_valid(const RECTANGLE_16* rect, size_t width, size_t height)
{
	if (!rect)
		return FALSE;
	if ((rect->left > rect->right) || (rect->right > width))
		return FALSE;
	if ((rect->top > rect->bottom) || (rect->bottom > height))
		return FALSE;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL is_within_surface(const gdiGfxSurface* surface, const RDPGFX_SURFACE_COMMAND* cmd)
{
	RECTANGLE_16 rect;
	if (!surface || !cmd)
		return FALSE;
	rect.left = (UINT16)MIN(UINT16_MAX, cmd->left);
	rect.top = (UINT16)MIN(UINT16_MAX, cmd->top);
	rect.right = (UINT16)MIN(UINT16_MAX, cmd->right);
	rect.bottom = (UINT16)MIN(UINT16_MAX, cmd->bottom);
	if (!is_rect_valid(&rect, surface->width, surface->height))
	{
		WLog_ERR(TAG,
		         "Command rect %" PRIu32 "x%" PRIu32 "-%" PRIu32 "x%" PRIu32
		         " not within bounds of %" PRIu32 "x%" PRIu32,
		         rect.left, rect.top, cmd->width, cmd->height, surface->width, surface->height);
		return FALSE;
	}
	if (rect.left > surface->width)
		return FALSE;
	if (rect.right > surface->width)
		return FALSE;
	if (rect.top > surface->height)
		return FALSE;
	if (rect.bottom > surface->height)
		return FALSE;

	return TRUE;
}

/**
 * Add a rectangle to the invalid region of a surface.
 *
 * region16_union_rect rebuilds the whole region on every call, so its cost grows with the number
 * of rectangles the region already holds. Both that number and the number of calls are under
 * control of the server, so bound the former: the invalid region only tells which parts of the
 * surface still have to be copied to the output, replacing a too fragmented one by its extents
 * is always safe.
 *
 * @return TRUE on success, FALSE otherwise
 */
WINPR_ATTR_NODISCARD
static BOOL gdi_surface_invalidate_rect(gdiGfxSurface* surface, const RECTANGLE_16* rect)
{
	WINPR_ASSERT(surface);

	/* every writer of surface->data comes here: what the GPU had there is older now (the GPU
	 * path adds its rects back to gpuOnly after this) */
	if (!gdi_gpu_cpu_wrote(surface, rect))
		return FALSE;

	REGION16* region = &surface->invalidRegion;
	if (!region16_union_rect(region, region, rect))
		return FALSE;

	if (region16_n_rects(region) <= GDI_GFX_MAX_INVALID_RECTS)
		return TRUE;

	const RECTANGLE_16 extents = *region16_extents(region);
	region16_clear(region);
	return region16_union_rect(region, region, &extents);
}

WINPR_ATTR_NODISCARD
static DWORD gfx_align_scanline(DWORD widthInBytes, DWORD alignment)
{
	const UINT32 align = alignment;
	const UINT32 pad = align - (widthInBytes % alignment);
	UINT32 scanline = widthInBytes;

	if (align != pad)
		scanline += pad;

	return scanline;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_ResetGraphics(RdpgfxClientContext* context,
                              const RDPGFX_RESET_GRAPHICS_PDU* resetGraphics)
{
	UINT rc = ERROR_INTERNAL_ERROR;
	UINT16 count = 0;
	UINT16* pSurfaceIds = nullptr;

	WINPR_ASSERT(context);
	WINPR_ASSERT(resetGraphics);

	rdpGdi* gdi = (rdpGdi*)context->custom;

	if (gdi_strict(gdi))
		gfx_strict_reset(gdi_strict(gdi), GetTickCount64());
	WINPR_ASSERT(gdi);

	rdpUpdate* update = gdi->context->update;
	WINPR_ASSERT(update);

	rdpSettings* settings = gdi->context->settings;
	WINPR_ASSERT(settings);
	EnterCriticalSection(&context->mux);
	const UINT32 DesktopWidth = resetGraphics->width;
	const UINT32 DesktopHeight = resetGraphics->height;

	WLog_DBG(TAG, "new size: %" PRIu32 "x%" PRIu32, DesktopWidth, DesktopHeight);

	if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, DesktopWidth))
		goto fail;
	if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, DesktopHeight))
		goto fail;

	if (update)
	{
		WINPR_ASSERT(update->DesktopResize);

		/* Keep the lock order of BeginPaint/EndPaint: update lock first, client locks second */
		rdp_update_lock(update);
		const BOOL resized = update->DesktopResize(gdi->context);
		rdp_update_unlock(update);
		if (!resized)
			goto fail;
	}

	WINPR_ASSERT(context->GetSurfaceIds);
	const UINT res = context->GetSurfaceIds(context, &pSurfaceIds, &count);
	if (res != CHANNEL_RC_OK)
	{
		rc = res;
		goto fail;
	}

	for (UINT32 index = 0; index < count; index++)
	{
		WINPR_ASSERT(context->GetSurfaceData);
		gdiGfxSurface* surface =
		    (gdiGfxSurface*)context->GetSurfaceData(context, pSurfaceIds[index]);

		if (!surface)
			continue;

		memset(surface->data, 0xFF, (size_t)surface->scanline * surface->height);
		region16_clear(&surface->invalidRegion);
		/* what the GPU had of it is gone as well */
		if (surface->gpu)
		{
			const gdiGfxGpuVideo* gpuVideo = gdi_gpu_hooks((const rdpGdi*)context->custom);
			if (gpuVideo && gpuVideo->SurfaceDeleted)
				gpuVideo->SurfaceDeleted(gpuVideo->context, surface->surfaceId);
			region16_clear(&((GDI_GPU_SURFACE*)surface->gpu)->gpuOnly);
		}
	}

	free(pSurfaceIds);

	if (!freerdp_settings_get_bool(gdi->context->settings, FreeRDP_DeactivateClientDecoding))
	{
		const UINT32 width = (UINT32)MAX(0, gdi->width);
		const UINT32 height = (UINT32)MAX(0, gdi->height);

		if (!freerdp_client_codecs_reset(
		        context->codecs, freerdp_settings_get_codecs_flags(settings), width, height))
		{
			goto fail;
		}
	}

	rc = CHANNEL_RC_OK;
fail:
	LeaveCriticalSection(&context->mux);
	return rc;
}

WINPR_ATTR_NODISCARD
/* One rectangle of a surface into the output: its place there (dst, clipped at the output's
 * edge, src cropped with it) and, with copy, its pixels into the GDI primary.
 * @return 1 shown, 0 outside the output, < 0 an error (CHANNEL_RC_*) */
static INT32 gdi_output_rect(rdpGdi* gdi, gdiGfxSurface* surface, RECTANGLE_16* src, double sx,
                             double sy, BOOL copy, RECTANGLE_16* dst)
{
	const UINT32 nXSrc = src->left;
	const UINT32 nYSrc = src->top;
	const double xDst = surface->outputOriginX + nXSrc * sx;
	const double yDst = surface->outputOriginY + nYSrc * sy;

	/* A surface can be larger than the output for a while, e.g. right after the desktop
	 * shrank and before the server sent surfaces of the new size: a part outside the
	 * output has nothing to show. */
	const UINT32 outWidth = (UINT32)MAX(0, gdi->width);
	const UINT32 outHeight = (UINT32)MAX(0, gdi->height);
	if ((xDst >= outWidth) || (yDst >= outHeight))
		return 0;

	const UINT32 nXDst = (UINT32)xDst;
	const UINT32 nYDst = (UINT32)yDst;
	UINT32 swidth = src->right - src->left;
	UINT32 sheight = src->bottom - src->top;
	UINT32 dwidth = (UINT32)(swidth * sx);
	UINT32 dheight = (UINT32)(sheight * sy);

	/* Clip at the output's edge by cropping the source as well: shrinking only the
	 * destination would turn the clip into a scale, which squeezes the picture and fails
	 * outright in a build without a scaler (no swscale, no cairo), and that failure ends
	 * the graphics channel. */
	if (dwidth > outWidth - nXDst)
	{
		dwidth = outWidth - nXDst;
		swidth = MAX(1, MIN(swidth, (UINT32)(dwidth / sx)));
	}
	if (dheight > outHeight - nYDst)
	{
		dheight = outHeight - nYDst;
		sheight = MAX(1, MIN(sheight, (UINT32)(dheight / sy)));
	}

	if (copy && !freerdp_image_scale(gdi->primary_buffer, gdi->dstFormat, gdi->stride, nXDst, nYDst,
	                                 dwidth, dheight, surface->data, surface->format,
	                                 surface->scanline, nXSrc, nYSrc, swidth, sheight))
		return -(INT32)CHANNEL_RC_NULL_DATA;

	if (!gdi_InvalidateRegion(gdi->primary->hdc, (INT32)nXDst, (INT32)nYDst, (INT32)dwidth,
	                          (INT32)dheight))
		return -(INT32)ERROR_INTERNAL_ERROR;

	src->right = (UINT16)(src->left + swidth);
	src->bottom = (UINT16)(src->top + sheight);
	dst->left = (UINT16)nXDst;
	dst->top = (UINT16)nYDst;
	dst->right = (UINT16)(nXDst + dwidth);
	dst->bottom = (UINT16)(nYDst + dheight);
	return 1;
}

static UINT gdi_OutputUpdate(rdpGdi* gdi, gdiGfxSurface* surface)
{
	UINT rc = ERROR_INTERNAL_ERROR;
	RECTANGLE_16 surfaceRect;
	const RECTANGLE_16* rects = nullptr;
	UINT32 nbRects = 0;
	rdpUpdate* update = nullptr;
	RECTANGLE_16* gpuSrc = nullptr;
	RECTANGLE_16* gpuDst = nullptr;
	RECTANGLE_16* cpuDst = nullptr;
	UINT32 numGpu = 0;
	UINT32 numCpu = 0;
	REGION16 cpuRegion;
	REGION16 gpuRegion;
	region16_init(&cpuRegion);
	region16_init(&gpuRegion);

	WINPR_ASSERT(gdi);
	WINPR_ASSERT(gdi->context);
	WINPR_ASSERT(surface);

	update = gdi->context->update;
	WINPR_ASSERT(update);

	if (gdi->suppressOutput)
	{
		rc = CHANNEL_RC_OK;
		goto fail;
	}

	surfaceRect.left = 0;
	surfaceRect.top = 0;
	surfaceRect.right = (UINT16)MIN(UINT16_MAX, surface->mappedWidth);
	surfaceRect.bottom = (UINT16)MIN(UINT16_MAX, surface->mappedHeight);
	if (!region16_intersect_rect(&(surface->invalidRegion), &(surface->invalidRegion),
	                             &surfaceRect))
		goto fail;

	const double sx = surface->outputTargetWidth / (double)surface->mappedWidth;
	const double sy = surface->outputTargetHeight / (double)surface->mappedHeight;

	if (region16_is_empty(&surface->invalidRegion))
	{
		rc = CHANNEL_RC_OK;
		goto fail;
	}

	/* the parts drawn on the GPU only are shown from there (scale 1: a scaled output reads
	 * them back and takes the CPU's way) */
	GDI_GPU_VIDEO* video = (GDI_GPU_VIDEO*)gdi->gpuVideo;
	GDI_GPU_SURFACE* gpu = (GDI_GPU_SURFACE*)surface->gpu;
	const BOOL present = gdi_gpu_only_mode(gdi) && video->hooks.PresentVideo;
	if (gpu && !region16_is_empty(&gpu->gpuOnly) && ((sx != 1.0) || (sy != 1.0) || !present))
	{
		if (!gdi_gpu_read_all(gdi, surface, GDI_GPU_READ_OUTPUT_SCALED))
			goto fail;
	}
	if (!region16_copy(&cpuRegion, &surface->invalidRegion))
		goto fail;
	if (present && gpu && !region16_is_empty(&gpu->gpuOnly))
	{
		UINT32 ng = 0;
		const RECTANGLE_16* g = region16_rects(&gpu->gpuOnly, &ng);
		for (UINT32 i = 0; i < ng; i++)
		{
			REGION16 part;
			region16_init(&part);
			const BOOL ok = region16_intersect_rect(&part, &surface->invalidRegion, &g[i]) &&
			                gdi_region_subtract_rect(&cpuRegion, &g[i]);
			UINT32 np = 0;
			const RECTANGLE_16* p = region16_rects(&part, &np);
			BOOL ok2 = ok;
			for (UINT32 k = 0; ok2 && (k < np); k++)
				ok2 = region16_union_rect(&gpuRegion, &gpuRegion, &p[k]);
			region16_uninit(&part);
			if (!ok2)
				goto fail;
		}
	}

	rects = region16_rects(&cpuRegion, &nbRects);
	UINT32 nbGpuRects = 0;
	const RECTANGLE_16* gpuRects = region16_rects(&gpuRegion, &nbGpuRects);
	if (present)
	{
		cpuDst = calloc(nbRects + 1, sizeof(RECTANGLE_16));
		gpuSrc = calloc(nbGpuRects + 1, sizeof(RECTANGLE_16));
		gpuDst = calloc(nbGpuRects + 1, sizeof(RECTANGLE_16));
		if (!cpuDst || !gpuSrc || !gpuDst)
			goto fail;
	}

	if (!update_begin_paint(update))
		goto fail;

	rc = CHANNEL_RC_OK;
	for (UINT32 i = 0; (rc == CHANNEL_RC_OK) && (i < nbRects); i++)
	{
		RECTANGLE_16 src = rects[i];
		RECTANGLE_16 dst = WINPR_C_ARRAY_INIT;
		const INT32 shown = gdi_output_rect(gdi, surface, &src, sx, sy, TRUE, &dst);
		if (shown < 0)
			rc = (UINT)-shown;
		else if ((shown > 0) && cpuDst)
			cpuDst[numCpu++] = dst;
	}
	for (UINT32 i = 0; (rc == CHANNEL_RC_OK) && (i < nbGpuRects); i++)
	{
		RECTANGLE_16 src = gpuRects[i];
		RECTANGLE_16 dst = WINPR_C_ARRAY_INIT;
		const INT32 shown = gdi_output_rect(gdi, surface, &src, sx, sy, FALSE, &dst);
		if (shown < 0)
			rc = (UINT)-shown;
		else if (shown > 0)
		{
			gpuSrc[numGpu] = src;
			gpuDst[numGpu++] = dst;
		}
	}

	/* before the end of the paint: the main thread draws both in the same pass */
	if ((rc == CHANNEL_RC_OK) && present)
		video->hooks.PresentVideo(video->hooks.context, surface, gpuSrc, gpuDst, numGpu, cpuDst,
		                          numCpu);

	if (!update_end_paint(update))
		rc = ERROR_INTERNAL_ERROR;

fail:
	free(gpuSrc);
	free(gpuDst);
	free(cpuDst);
	region16_uninit(&cpuRegion);
	region16_uninit(&gpuRegion);
	region16_clear(&(surface->invalidRegion));
	return rc;
}

WINPR_ATTR_NODISCARD
static UINT gdi_WindowUpdate(RdpgfxClientContext* context, gdiGfxSurface* surface)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(surface);
	return IFCALLRESULT(CHANNEL_RC_OK, context->UpdateWindowFromSurface, context, surface);
}

WINPR_ATTR_NODISCARD
static UINT gdi_UpdateSurfaces(RdpgfxClientContext* context)
{
	UINT16 count = 0;
	UINT16* pSurfaceIds = nullptr;

	WINPR_ASSERT(context);

	rdpGdi* gdi = (rdpGdi*)context->custom;
	WINPR_ASSERT(gdi);

	EnterCriticalSection(&context->mux);

	WINPR_ASSERT(context->GetSurfaceIds);
	UINT status = context->GetSurfaceIds(context, &pSurfaceIds, &count);
	if (status != CHANNEL_RC_OK)
		goto fail;

	for (UINT32 index = 0; index < count; index++)
	{
		WINPR_ASSERT(context->GetSurfaceData);
		gdiGfxSurface* surface =
		    (gdiGfxSurface*)context->GetSurfaceData(context, pSurfaceIds[index]);

		if (!surface)
			continue;

		/* Already handled in UpdateSurfaceArea callbacks */
		if (context->UpdateSurfaceArea)
		{
			if (surface->handleInUpdateSurfaceArea)
				continue;
		}

		if (surface->outputMapped)
			status = gdi_OutputUpdate(gdi, surface);
		else if (surface->windowMapped)
		{
			/* RemoteApp windows draw from surface->data: the GPU's part comes back first */
			if (!gdi_gpu_read_all(gdi, surface, GDI_GPU_READ_WINDOW))
				status = ERROR_INTERNAL_ERROR;
			else
				status = gdi_WindowUpdate(context, surface);
		}

		if (status != CHANNEL_RC_OK)
			break;
	}

fail:
	free(pSurfaceIds);
	LeaveCriticalSection(&context->mux);
	return status;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_StartFrame(RdpgfxClientContext* context, const RDPGFX_START_FRAME_PDU* startFrame)
{
	rdpGdi* gdi = nullptr;

	WINPR_ASSERT(context);
	WINPR_ASSERT(startFrame);

	gdi = (rdpGdi*)context->custom;
	WINPR_ASSERT(gdi);
	gdi->inGfxFrame = TRUE;
	gdi->frameId = startFrame->frameId;
	return CHANNEL_RC_OK;
}

WINPR_ATTR_NODISCARD
static UINT gdi_call_update_surfaces(RdpgfxClientContext* context)
{
	WINPR_ASSERT(context);
	return IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaces, context);
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_EndFrame(RdpgfxClientContext* context,
                         WINPR_ATTR_UNUSED const RDPGFX_END_FRAME_PDU* endFrame)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(endFrame);

	rdpGdi* gdi = (rdpGdi*)context->custom;
	WINPR_ASSERT(gdi);
	const UINT status = gdi_call_update_surfaces(context);
	gdi->inGfxFrame = FALSE;
	return status;
}

WINPR_ATTR_NODISCARD
static UINT gdi_interFrameUpdate(rdpGdi* gdi, RdpgfxClientContext* context)
{
	WINPR_ASSERT(gdi);
	UINT status = CHANNEL_RC_OK;
	if (!gdi->inGfxFrame)
		status = gdi_call_update_surfaces(context);
	return status;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_Uncompressed(rdpGdi* gdi, RdpgfxClientContext* context,
                                            const RDPGFX_SURFACE_COMMAND* cmd)
{
	UINT status = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	RECTANGLE_16 invalidRect;
	DWORD bpp = 0;
	size_t size = 0;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	WINPR_ASSERT(context->GetSurfaceData);
	surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	bpp = FreeRDPGetBytesPerPixel(cmd->format);
	size = 1ull * bpp * cmd->width * cmd->height;
	if (cmd->length < size)
	{
		WLog_ERR(TAG, "Not enough data, got %" PRIu32 ", expected %" PRIuz, cmd->length, size);
		return ERROR_INVALID_DATA;
	}

	if (!freerdp_image_copy_no_overlap(surface->data, surface->format, surface->scanline, cmd->left,
	                                   cmd->top, cmd->width, cmd->height, cmd->data, cmd->format, 0,
	                                   0, 0, nullptr, FREERDP_FLIP_NONE))
		return ERROR_INTERNAL_ERROR;

	invalidRect.left = (UINT16)MIN(UINT16_MAX, cmd->left);
	invalidRect.top = (UINT16)MIN(UINT16_MAX, cmd->top);
	invalidRect.right = (UINT16)MIN(UINT16_MAX, cmd->right);
	invalidRect.bottom = (UINT16)MIN(UINT16_MAX, cmd->bottom);
	if (!gdi_surface_invalidate_rect(surface, &invalidRect))
		goto fail;
	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId, 1,
	                      &invalidRect);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = gdi_interFrameUpdate(gdi, context);

fail:
	return status;
}

#if defined(WITH_GFX_AV1)
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_AV1(rdpGdi* gdi, RdpgfxClientContext* context,
                                   const RDPGFX_SURFACE_COMMAND* cmd)
{
	INT32 rc = 0;
	UINT status = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	RDPGFX_H264_METABLOCK* meta = nullptr;
	RDPGFX_AVC420_BITMAP_STREAM* bs = nullptr;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	WINPR_ASSERT(context->GetSurfaceData);
	surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	if (!surface->av1)
	{
		surface->av1 = freerdp_av1_context_new(FALSE);

		if (!surface->av1)
		{
			WLog_ERR(TAG, "unable to create av1 context");
			return ERROR_NOT_ENOUGH_MEMORY;
		}

		/* /codec-first: hardware first (the default: any device, or those of /codec-list in
		 * order) or software first */
		if (!freerdp_av1_context_set_codec_first(
		        surface->av1,
		        freerdp_settings_get_string(gdi->context->settings, FreeRDP_GfxCodecFirst)))
			return ERROR_INVALID_PARAMETER;

		if (!freerdp_av1_context_reset(surface->av1, surface->width, surface->height))
			return ERROR_INTERNAL_ERROR;
	}

	if (!surface->av1)
		return ERROR_NOT_SUPPORTED;

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	bs = (RDPGFX_AVC420_BITMAP_STREAM*)cmd->extra;

	if (!bs)
		return ERROR_INTERNAL_ERROR;

	meta = &(bs->meta);
	const UINT64 startNS = winpr_GetTickCount64NS();
	rc = freerdp_av1_decompress(surface->av1, bs->data, bs->length, surface->data, surface->format,
	                            surface->scanline, surface->width, surface->height,
	                            meta->regionRects, meta->numRegionRects);

	gdi_report_decode(context, cmd->codecId, startNS, surface);

	if (rc < 0)
	{
		WLog_WARN(TAG, "freerdp_av1_decompress failure: %" PRId32 ", ignoring update.", rc);
		return CHANNEL_RC_OK;
	}

	/* AV1:<chroma>:8 or :10 named: the confirm said the depth (RDPGFX_CAPS_FLAG_AV1_10BIT_
	 * CONFIRMED), the stream's own sequence header says it again, and the two must agree */
	const GFX_STRICT* strict = gdi_strict(gdi);
	FREERDP_DECODE_RESULT decoded = WINPR_C_ARRAY_INIT;
	if (strict && (strict->av1Depth != 0) &&
	    freerdp_av1_context_get_last_decode(surface->av1, &decoded) &&
	    (decoded.status == FREERDP_DECODE_PICTURE) && (decoded.bitDepth != 0) &&
	    (decoded.bitDepth != strict->av1Depth))
	{
		const char* chroma = strict->av1444 ? "i444" : "i420";
		gdi_strict_end(gdi,
		               "The server sent %" PRIu32 "-bit AV1, but you asked for %" PRIu32
		               "-bit (AV1:%s:%" PRIu32
		               "), so the session ended. Connect with AV1:%s:%" PRIu32
		               ", or leave the bit depth out (AV1:%s) to let the server choose.",
		               decoded.bitDepth, strict->av1Depth, chroma, strict->av1Depth, chroma,
		               decoded.bitDepth, chroma);
		return ERROR_CANCELLED;
	}

	for (UINT32 i = 0; i < meta->numRegionRects; i++)
	{
		if (!gdi_surface_invalidate_rect(surface, &(meta->regionRects[i])))
			goto fail;
	}

	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId,
	                      meta->numRegionRects, meta->regionRects);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = gdi_interFrameUpdate(gdi, context);

fail:
	return status;
}
#endif

#if defined(WITH_GFX_AV2)
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_AV2(rdpGdi* gdi, RdpgfxClientContext* context,
                                   const RDPGFX_SURFACE_COMMAND* cmd)
{
	INT32 rc = 0;
	UINT status = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	RDPGFX_H264_METABLOCK* meta = nullptr;
	RDPGFX_AVC420_BITMAP_STREAM* bs = nullptr;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	WINPR_ASSERT(context->GetSurfaceData);
	surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	if (!surface->av2)
	{
		surface->av2 = freerdp_av2_context_new(FALSE);

		if (!surface->av2)
		{
			WLog_ERR(TAG, "unable to create av2 context");
			return ERROR_NOT_ENOUGH_MEMORY;
		}

		if (!freerdp_av2_context_reset(surface->av2, surface->width, surface->height))
			return ERROR_INTERNAL_ERROR;
	}

	if (!surface->av2)
		return ERROR_NOT_SUPPORTED;

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	bs = (RDPGFX_AVC420_BITMAP_STREAM*)cmd->extra;

	if (!bs)
		return ERROR_INTERNAL_ERROR;

	meta = &(bs->meta);
	const UINT64 startNS = winpr_GetTickCount64NS();
	rc = freerdp_av2_decompress(surface->av2, bs->data, bs->length, surface->data, surface->format,
	                            surface->scanline, surface->width, surface->height,
	                            meta->regionRects, meta->numRegionRects);

	gdi_report_decode(context, cmd->codecId, startNS, surface);

	if (rc < 0)
	{
		WLog_WARN(TAG, "freerdp_av2_decompress failure: %" PRId32 ", ignoring update.", rc);
		return CHANNEL_RC_OK;
	}

	/* AV2:<chroma>:8 or :10 named: the confirm said the depth, the decoded picture says it
	 * again, and the two must agree (as AV1) */
	const GFX_STRICT* strict = gdi_strict(gdi);
	FREERDP_DECODE_RESULT decoded = WINPR_C_ARRAY_INIT;
	if (strict && (strict->av2Depth != 0) &&
	    freerdp_av2_context_get_last_decode(surface->av2, &decoded) &&
	    (decoded.status == FREERDP_DECODE_PICTURE) && (decoded.bitDepth != 0) &&
	    (decoded.bitDepth != strict->av2Depth))
	{
		const char* chroma = strict->av2444 ? "i444" : "i420";
		gdi_strict_end(gdi,
		               "The server sent %" PRIu32 "-bit AV2, but you asked for %" PRIu32
		               "-bit (AV2:%s:%" PRIu32
		               "), so the session ended. Connect with AV2:%s:%" PRIu32
		               ", or leave the bit depth out (AV2:%s) to let the server choose.",
		               decoded.bitDepth, strict->av2Depth, chroma, strict->av2Depth, chroma,
		               decoded.bitDepth, chroma);
		return ERROR_CANCELLED;
	}

	for (UINT32 i = 0; i < meta->numRegionRects; i++)
	{
		if (!gdi_gpu_cpu_wrote(surface, &(meta->regionRects[i])) ||
		    !region16_union_rect(&(surface->invalidRegion), &(surface->invalidRegion),
		                         &(meta->regionRects[i])))
			goto fail;
	}

	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId,
	                      meta->numRegionRects, meta->regionRects);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = gdi_interFrameUpdate(gdi, context);

fail:
	return status;
}
#endif

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_RemoteFX(rdpGdi* gdi, RdpgfxClientContext* context,
                                        const RDPGFX_SURFACE_COMMAND* cmd)
{
	UINT status = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	REGION16 invalidRegion;
	const RECTANGLE_16* rects = nullptr;
	UINT32 nrRects = 0;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	WINPR_ASSERT(context->GetSurfaceData);
	surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	WINPR_ASSERT(surface->codecs);
	rfx_context_set_pixel_format(surface->codecs->rfx, cmd->format);
	region16_init(&invalidRegion);

	if (!rfx_process_message(surface->codecs->rfx, cmd->data, cmd->length, cmd->left, cmd->top,
	                         surface->data, surface->format, surface->scanline, surface->height,
	                         &invalidRegion))
	{
		WLog_ERR(TAG, "Failed to process RemoteFX message");
		goto fail;
	}

	rects = region16_rects(&invalidRegion, &nrRects);
	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId,
	                      nrRects, rects);

	if (status != CHANNEL_RC_OK)
		goto fail;
	status = ERROR_INTERNAL_ERROR;

	for (UINT32 x = 0; x < nrRects; x++)
	{
		if (!gdi_surface_invalidate_rect(surface, &rects[x]))
			goto fail;
	}

	status = gdi_interFrameUpdate(gdi, context);

fail:
	region16_uninit(&invalidRegion);
	return status;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_ClearCodec(rdpGdi* gdi, RdpgfxClientContext* context,
                                          const RDPGFX_SURFACE_COMMAND* cmd)
{
	INT32 rc = 0;
	UINT status = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	RECTANGLE_16 invalidRect;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	WINPR_ASSERT(context->GetSurfaceData);
	surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	WINPR_ASSERT(surface->codecs);
	rc = clear_decompress(surface->codecs->clear, cmd->data, cmd->length, cmd->width, cmd->height,
	                      surface->data, surface->format, surface->scanline, cmd->left, cmd->top,
	                      surface->width, surface->height, &gdi->palette);

	if (rc < 0)
	{
		WLog_ERR(TAG, "clear_decompress failure: %" PRId32 "", rc);
		return ERROR_INTERNAL_ERROR;
	}

	invalidRect.left = (UINT16)MIN(UINT16_MAX, cmd->left);
	invalidRect.top = (UINT16)MIN(UINT16_MAX, cmd->top);
	invalidRect.right = (UINT16)MIN(UINT16_MAX, cmd->right);
	invalidRect.bottom = (UINT16)MIN(UINT16_MAX, cmd->bottom);
	if (!gdi_surface_invalidate_rect(surface, &invalidRect))
		goto fail;
	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId, 1,
	                      &invalidRect);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = gdi_interFrameUpdate(gdi, context);

fail:
	return status;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_Planar(rdpGdi* gdi, RdpgfxClientContext* context,
                                      const RDPGFX_SURFACE_COMMAND* cmd)
{
	UINT status = ERROR_INTERNAL_ERROR;
	BYTE* DstData = nullptr;
	gdiGfxSurface* surface = nullptr;
	RECTANGLE_16 invalidRect;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	WINPR_ASSERT(context->GetSurfaceData);
	surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	DstData = surface->data;

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	if (!freerdp_bitmap_decompress_planar(surface->codecs->planar, cmd->data, cmd->length,
	                                      cmd->width, cmd->height, DstData, surface->format,
	                                      surface->scanline, cmd->left, cmd->top, cmd->width,
	                                      cmd->height, FALSE))
		return ERROR_INTERNAL_ERROR;

	invalidRect.left = (UINT16)MIN(UINT16_MAX, cmd->left);
	invalidRect.top = (UINT16)MIN(UINT16_MAX, cmd->top);
	invalidRect.right = (UINT16)MIN(UINT16_MAX, cmd->right);
	invalidRect.bottom = (UINT16)MIN(UINT16_MAX, cmd->bottom);
	if (!gdi_surface_invalidate_rect(surface, &invalidRect))
		goto fail;
	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId, 1,
	                      &invalidRect);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = gdi_interFrameUpdate(gdi, context);

fail:
	return status;
}

#if defined(WITH_GFX_H264) || defined(WITH_GFX_AZURE)
/* the decoders read back from the next picture on */
#if defined(WITH_GFX_H264)
static BOOL gdi_gpu_off_h264(gdiGfxSurface* surface)
{
	return h264_context_set_option(surface->h264, H264_CONTEXT_OPTION_GPU_PICTURE,
	                               H264_GPU_PICTURE_OFF);
}
#endif

#if defined(WITH_GFX_AZURE)
static BOOL gdi_gpu_off_hevc(gdiGfxSurface* surface)
{
	return freerdp_hevc_context_set_option(surface->hevc, FREERDP_HEVC_CONTEXT_OPTION_GPU_PICTURE,
	                                       H264_GPU_PICTURE_OFF);
}
#endif

/* After a decode: a picture that stayed on the GPU goes to the client that draws it there.
 * When it cannot take it, nothing is lost: GPU only, this picture is converted on the CPU and
 * what the GPU had of the surface comes back into its data; the decoder reads back from the next
 * picture on (off). @return FALSE on an error */
static BOOL gdi_gpu_hand_over(rdpGdi* gdi, gdiGfxSurface* surface, FREERDP_GPU_PICTURE* picture,
                              const RDPGFX_H264_METABLOCK* meta, BOOL (*off)(gdiGfxSurface*),
                              BOOL* drawnOnGpu)
{
	*drawnOnGpu = FALSE;
	if (!picture)
		return TRUE;
	const gdiGfxGpuVideo* gpuVideo = gdi_gpu_hooks(gdi);
	*drawnOnGpu = gpuVideo && gpuVideo->DrawVideo &&
	              gpuVideo->DrawVideo(gpuVideo->context, surface, picture, meta->regionRects,
	                                  meta->numRegionRects);
	if (*drawnOnGpu)
		return TRUE;

	WLog_WARN(TAG, "surface %" PRIu16 ": the video is read back from the GPU from now on",
	          surface->surfaceId);
	GDI_GPU_VIDEO* video = (GDI_GPU_VIDEO*)gdi->gpuVideo;
	if (video)
		video->fallbacks++;
	const BOOL only = gdi_gpu_only_mode(gdi);
	BOOL ok = !only || gdi_gpu_read_all(gdi, surface, GDI_GPU_READ_FALLBACK);
	if (ok && only)
		ok = freerdp_gpu_picture_to_rgb(picture, meta->regionRects, meta->numRegionRects,
		                                surface->data, surface->format, surface->scanline);
	freerdp_gpu_picture_free(picture);
	return ok && off(surface);
}
#endif

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_AVC420(rdpGdi* gdi, RdpgfxClientContext* context,
                                      const RDPGFX_SURFACE_COMMAND* cmd)
{
#ifdef WITH_GFX_H264
	INT32 rc = 0;
	UINT status = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	RDPGFX_H264_METABLOCK* meta = nullptr;
	RDPGFX_AVC420_BITMAP_STREAM* bs = nullptr;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	WINPR_ASSERT(context->GetSurfaceData);
	surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	const gdiGfxGpuVideo* gpuVideo = gdi_gpu_hooks(gdi);
	if (!surface->h264)
	{
		surface->h264 = h264_context_new(FALSE);

		if (!surface->h264)
		{
			WLog_ERR(TAG, "unable to create h264 context");
			return ERROR_NOT_ENOUGH_MEMORY;
		}

		if (!h264_context_set_option(surface->h264, H264_CONTEXT_OPTION_HW_ACCEL,
		                             (UINT32)freerdp_settings_get_bool(gdi->context->settings,
		                                                               FreeRDP_SoftwareGdi) == 0))
			return ERROR_INTERNAL_ERROR;

		if (gpuVideo && !h264_context_set_option(surface->h264, H264_CONTEXT_OPTION_GPU_PICTURE,
		                                         gpuVideo->mode))
			return ERROR_INTERNAL_ERROR;

		if (!h264_context_reset(surface->h264, surface->width, surface->height))
			return ERROR_INTERNAL_ERROR;
	}

	if (!surface->h264)
		return ERROR_NOT_SUPPORTED;

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	bs = (RDPGFX_AVC420_BITMAP_STREAM*)cmd->extra;

	if (!bs)
		return ERROR_INTERNAL_ERROR;

	meta = &(bs->meta);
	const UINT64 startNS = winpr_GetTickCount64NS();
	rc = avc420_decompress(surface->h264, bs->data, bs->length, surface->data, surface->format,
	                       surface->scanline, surface->width, surface->height, meta->regionRects,
	                       meta->numRegionRects);

	gdi_report_decode(context, cmd->codecId, startNS, surface);

	if (rc < 0)
	{
		WLog_WARN(TAG, "avc420_decompress failure: %" PRId32 ", ignoring update.", rc);
		return CHANNEL_RC_OK;
	}

	/* a picture that stayed on the GPU goes to the client that draws it there */
	BOOL drawnOnGpu = FALSE;
	if (!gdi_gpu_hand_over(gdi, surface, h264_context_take_gpu_picture(surface->h264), meta,
	                       gdi_gpu_off_h264, &drawnOnGpu))
		goto fail;

	for (UINT32 i = 0; i < meta->numRegionRects; i++)
	{
		if (!gdi_surface_invalidate_rect(surface, &(meta->regionRects[i])))
			goto fail;
	}

	/* GPU only: surface->data misses these rects, the output shows them from the GPU */
	if (drawnOnGpu && gdi_gpu_only_mode(gdi) &&
	    !gdi_gpu_drawn(surface, meta->regionRects, meta->numRegionRects))
		goto fail;

	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId,
	                      meta->numRegionRects, meta->regionRects);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = gdi_interFrameUpdate(gdi, context);

fail:
	return status;
#else
	return ERROR_NOT_SUPPORTED;
#endif
}

#if defined(WITH_GFX_AZURE)
/* AVC420 and HEVC420 share the bitstream layout (metablock + Annex B), only the codec differs */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_HEVC(rdpGdi* gdi, RdpgfxClientContext* context,
                                    const RDPGFX_SURFACE_COMMAND* cmd)
{
	UINT status = ERROR_INTERNAL_ERROR;

	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	WINPR_ASSERT(context->GetSurfaceData);
	gdiGfxSurface* surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	if (!surface->hevc)
	{
		surface->hevc = freerdp_hevc_context_new(FALSE);

		if (!surface->hevc)
		{
			WLog_ERR(TAG, "unable to create hevc context");
			return ERROR_NOT_ENOUGH_MEMORY;
		}

		if (!freerdp_hevc_context_set_option(surface->hevc, FREERDP_HEVC_CONTEXT_OPTION_HW_ACCEL,
		                                     (UINT32)freerdp_settings_get_bool(
		                                         gdi->context->settings, FreeRDP_SoftwareGdi) == 0))
			return ERROR_INTERNAL_ERROR;
		const gdiGfxGpuVideo* gpuVideo = gdi_gpu_hooks(gdi);
		if (gpuVideo && !freerdp_hevc_context_set_option(
		                    surface->hevc, FREERDP_HEVC_CONTEXT_OPTION_GPU_PICTURE, gpuVideo->mode))
			return ERROR_INTERNAL_ERROR;

		if (!freerdp_hevc_context_reset(surface->hevc, surface->width, surface->height))
			return ERROR_INTERNAL_ERROR;
	}

	if (!surface->hevc)
		return ERROR_NOT_SUPPORTED;

	/* HEVC 4:2:0 and 4:4:4 may need different decoders (the hardware ones and Media Foundation
	 * often lack 4:4:4), follow the codec of each command. A switch starts with a key frame.
	 * Where 10 bits are decodable the client said so (RDPGFX_CAPS_FLAG_HEVC_10BIT) and the
	 * stream may have them: open a decoder that takes them. */
	const UINT32 profile = (cmd->codecId == RDPGFX_CODECID_HEVC444) ? 1 : 0;
	const BOOL asked8 =
	    freerdp_settings_get_uint32(gdi->context->settings, FreeRDP_GfxHEVCBitDepth) == 8;
	const UINT32 bitDepth =
	    !asked8 && freerdp_codec_supported(gdi->context,
	                                       profile ? FREERDP_CODEC_HEVC_I444_10BIT
	                                               : FREERDP_CODEC_HEVC_I420_10BIT,
	                                       FALSE)
	        ? 10
	        : 8;
	if ((freerdp_hevc_context_get_option(surface->hevc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE) !=
	     profile) ||
	    (freerdp_hevc_context_get_option(surface->hevc, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH) !=
	     bitDepth))
	{
		if (!freerdp_hevc_context_set_option(surface->hevc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE,
		                                     profile) ||
		    !freerdp_hevc_context_set_option(surface->hevc, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH,
		                                     bitDepth))
		{
			WLog_ERR(TAG, "no HEVC %s %" PRIu32 "-bit decoder available",
			         profile ? "4:4:4" : "4:2:0", bitDepth);
			return ERROR_NOT_SUPPORTED;
		}
		if (!freerdp_hevc_context_reset(surface->hevc, surface->width, surface->height))
			return ERROR_INTERNAL_ERROR;
	}

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	const RDPGFX_HEVC_BITMAP_STREAM* bs = (const RDPGFX_HEVC_BITMAP_STREAM*)cmd->extra;

	if (!bs)
		return ERROR_INTERNAL_ERROR;

	const RDPGFX_H264_METABLOCK* meta = &(bs->meta);
	const UINT64 startNS = winpr_GetTickCount64NS();
	const INT32 rc = freerdp_hevc_decompress(
	    surface->hevc, bs->data, bs->length, surface->data, surface->format, surface->scanline,
	    surface->width, surface->height, meta->regionRects, meta->numRegionRects);

	gdi_report_decode(context, cmd->codecId, startNS, surface);

	if (rc < 0)
	{
		WLog_WARN(TAG, "freerdp_hevc_decompress failure: %" PRId32 ", ignoring update.", rc);
		return CHANNEL_RC_OK;
	}

	/* /gfx-codec-strict with HEVC:...:8 or :10: the decoder knows what came (a server without a
	 * 10-bit encoder sends 8-bit, FRDP_3 or not) */
	const GFX_STRICT* strict = gdi_strict(gdi);
	if (strict && (strict->hevcDepth != 0))
	{
		const UINT32 got = freerdp_hevc_context_get_option(
		    surface->hevc, FREERDP_HEVC_CONTEXT_OPTION_DECODED_BIT_DEPTH);
		if ((got != 0) && (got != strict->hevcDepth))
		{
			const char* chroma = strict->hevc444 ? "i444" : "i420";
			if (got < strict->hevcDepth)
				gdi_strict_end(
				    gdi,
				    "The server allows at most %" PRIu32 "-bit HEVC, but you asked for "
				    "%" PRIu32 "-bit (HEVC:%s:%" PRIu32 "), so the session ended. Connect "
				    "with HEVC:%s:%" PRIu32 ", or leave the bit depth out (HEVC:%s) to let "
				    "the server choose.",
				    got, strict->hevcDepth, chroma, strict->hevcDepth, chroma, got, chroma);
			else
				gdi_strict_end(
				    gdi,
				    "The server sent %" PRIu32 "-bit HEVC, but you asked for %" PRIu32
				    "-bit (HEVC:%s:%" PRIu32 "), so the session ended. Connect with "
				    "HEVC:%s:%" PRIu32 ", or leave the bit depth out (HEVC:%s) to let the "
				    "server choose.",
				    got, strict->hevcDepth, chroma, strict->hevcDepth, chroma, got, chroma);
			return ERROR_CANCELLED;
		}
	}

	/* a picture that stayed on the GPU goes to the client that draws it there */
	BOOL drawnOnGpu = FALSE;
	if (!gdi_gpu_hand_over(gdi, surface, freerdp_hevc_context_take_gpu_picture(surface->hevc), meta,
	                       gdi_gpu_off_hevc, &drawnOnGpu))
		goto fail;

	for (UINT32 i = 0; i < meta->numRegionRects; i++)
	{
		if (!gdi_surface_invalidate_rect(surface, &(meta->regionRects[i])))
			goto fail;
	}

	/* GPU only: surface->data misses these rects, the output shows them from the GPU */
	if (drawnOnGpu && gdi_gpu_only_mode(gdi) &&
	    !gdi_gpu_drawn(surface, meta->regionRects, meta->numRegionRects))
		goto fail;

	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId,
	                      meta->numRegionRects, meta->regionRects);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = gdi_interFrameUpdate(gdi, context);

fail:
	return status;
}
#endif

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_AVC444(rdpGdi* gdi, RdpgfxClientContext* context,
                                      const RDPGFX_SURFACE_COMMAND* cmd)
{
#ifdef WITH_GFX_H264
	INT32 rc = 0;
	UINT status = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	RDPGFX_AVC444_BITMAP_STREAM* bs = nullptr;
	RDPGFX_AVC420_BITMAP_STREAM* avc1 = nullptr;
	RDPGFX_H264_METABLOCK* meta1 = nullptr;
	RDPGFX_AVC420_BITMAP_STREAM* avc2 = nullptr;
	RDPGFX_H264_METABLOCK* meta2 = nullptr;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	WINPR_ASSERT(context->GetSurfaceData);
	surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	if (!surface->h264)
	{
		surface->h264 = h264_context_new(FALSE);

		if (!surface->h264)
		{
			WLog_ERR(TAG, "unable to create h264 context");
			return ERROR_NOT_ENOUGH_MEMORY;
		}

		if (!h264_context_set_option(surface->h264, H264_CONTEXT_OPTION_HW_ACCEL,
		                             (UINT32)freerdp_settings_get_bool(gdi->context->settings,
		                                                               FreeRDP_SoftwareGdi) == 0))
			return ERROR_INTERNAL_ERROR;
		if (!h264_context_reset(surface->h264, surface->width, surface->height))
			return ERROR_INTERNAL_ERROR;
	}

	if (!surface->h264)
		return ERROR_NOT_SUPPORTED;

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	bs = (RDPGFX_AVC444_BITMAP_STREAM*)cmd->extra;

	if (!bs)
		return ERROR_INTERNAL_ERROR;

	avc1 = &bs->bitstream[0];
	avc2 = &bs->bitstream[1];
	meta1 = &avc1->meta;
	meta2 = &avc2->meta;
	const UINT64 startNS = winpr_GetTickCount64NS();
	rc = avc444_decompress(surface->h264, bs->LC, meta1->regionRects, meta1->numRegionRects,
	                       avc1->data, avc1->length, meta2->regionRects, meta2->numRegionRects,
	                       avc2->data, avc2->length, surface->data, surface->format,
	                       surface->scanline, surface->width, surface->height, cmd->codecId);

	gdi_report_decode(context, cmd->codecId, startNS, surface);

	if (rc < 0)
	{
		WLog_WARN(TAG, "avc444_decompress failure: %" PRId32 ", ignoring update.", rc);
		return CHANNEL_RC_OK;
	}

	for (UINT32 i = 0; i < meta1->numRegionRects; i++)
	{
		if (!gdi_surface_invalidate_rect(surface, &(meta1->regionRects[i])))
			goto fail;
	}

	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId,
	                      meta1->numRegionRects, meta1->regionRects);

	if (status != CHANNEL_RC_OK)
		goto fail;
	status = ERROR_INTERNAL_ERROR;

	for (UINT32 i = 0; i < meta2->numRegionRects; i++)
	{
		if (!gdi_surface_invalidate_rect(surface, &(meta2->regionRects[i])))
			goto fail;
	}

	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId,
	                      meta2->numRegionRects, meta2->regionRects);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = gdi_interFrameUpdate(gdi, context);

fail:
	return status;
#else
	return ERROR_NOT_SUPPORTED;
#endif
}

WINPR_ATTR_NODISCARD
static BOOL gdi_apply_alpha(BYTE* data, UINT32 format, UINT32 stride, RECTANGLE_16* rect,
                            UINT32 startOffsetX, UINT32 count, BYTE a)
{
	UINT32 written = 0;
	BOOL first = TRUE;
	const UINT32 bpp = FreeRDPGetBytesPerPixel(format);
	WINPR_ASSERT(rect);

	for (size_t y = rect->top; y < rect->bottom; y++)
	{
		BYTE* line = &data[y * stride];

		for (size_t x = first ? rect->left + startOffsetX : rect->left; x < rect->right; x++)
		{
			BYTE r = 0;
			BYTE g = 0;
			BYTE b = 0;

			if (written == count)
				return TRUE;

			BYTE* src = &line[x * bpp];
			UINT32 color = FreeRDPReadColor(src, format);
			FreeRDPSplitColor(color, format, &r, &g, &b, nullptr, nullptr);
			color = FreeRDPGetColor(format, r, g, b, a);
			FreeRDPWriteColor(src, format, color);
			written++;
		}

		first = FALSE;
	}

	return TRUE;
}
/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_Alpha(rdpGdi* gdi, RdpgfxClientContext* context,
                                     const RDPGFX_SURFACE_COMMAND* cmd)
{
	UINT status = ERROR_INTERNAL_ERROR;
	UINT16 alphaSig = 0;
	UINT16 compressed = 0;
	RECTANGLE_16 invalidRect;
	wStream buffer = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);

	wStream* s = Stream_StaticConstInit(&buffer, cmd->data, cmd->length);

	if (!Stream_CheckAndLogRequiredLength(TAG, s, 4))
		return ERROR_INVALID_DATA;

	WINPR_ASSERT(context->GetSurfaceData);
	gdiGfxSurface* surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, alphaSig);
	Stream_Read_UINT16(s, compressed);

	if (alphaSig != 0x414C)
		return ERROR_INVALID_DATA;

	/* it changes the alpha of what is there: what the GPU has of it first */
	{
		const RECTANGLE_16 alphaRect = { (UINT16)cmd->left, (UINT16)cmd->top,
			                             (UINT16)(cmd->left + cmd->width),
			                             (UINT16)(cmd->top + cmd->height) };
		if (!gdi_gpu_read(gdi, surface, &alphaRect, GDI_GPU_READ_ALPHA))
			return ERROR_INTERNAL_ERROR;
	}

	if (compressed == 0)
	{
		if (!Stream_CheckAndLogRequiredLengthOfSize(TAG, s, cmd->height, cmd->width))
			return ERROR_INVALID_DATA;

		for (size_t y = cmd->top; y < cmd->top + cmd->height; y++)
		{
			BYTE* line = &surface->data[y * surface->scanline];

			for (size_t x = cmd->left; x < cmd->left + cmd->width; x++)
			{
				UINT32 color = 0;
				BYTE r = 0;
				BYTE g = 0;
				BYTE b = 0;
				BYTE a = 0;
				BYTE* src = &line[x * FreeRDPGetBytesPerPixel(surface->format)];
				Stream_Read_UINT8(s, a);
				color = FreeRDPReadColor(src, surface->format);
				FreeRDPSplitColor(color, surface->format, &r, &g, &b, nullptr, nullptr);
				color = FreeRDPGetColor(surface->format, r, g, b, a);
				FreeRDPWriteColor(src, surface->format, color);
			}
		}
	}
	else
	{
		UINT32 startOffsetX = 0;
		RECTANGLE_16 rect = { .left = (UINT16)MIN(UINT16_MAX, cmd->left),
			                  .top = (UINT16)MIN(UINT16_MAX, cmd->top),
			                  .right = (UINT16)MIN(UINT16_MAX, cmd->left + cmd->width),
			                  .bottom = (UINT16)MIN(UINT16_MAX, cmd->top + cmd->height) };
		UINT64 remaining = 1ull * cmd->width * cmd->height;

		while (rect.top < rect.bottom)
		{
			UINT32 count = 0;
			BYTE a = 0;

			if (!Stream_CheckAndLogRequiredLength(TAG, s, 2))
				return ERROR_INVALID_DATA;

			Stream_Read_UINT8(s, a);
			Stream_Read_UINT8(s, count);

			if (count >= 0xFF)
			{
				if (!Stream_CheckAndLogRequiredLength(TAG, s, 2))
					return ERROR_INVALID_DATA;

				Stream_Read_UINT16(s, count);

				if (count >= 0xFFFF)
				{
					if (!Stream_CheckAndLogRequiredLength(TAG, s, 4))
						return ERROR_INVALID_DATA;

					Stream_Read_UINT32(s, count);
				}
			}

			if (count > remaining)
			{
				WLog_ERR(TAG,
				         "alpha codec run length %" PRIu32 " exceeds the remaining %" PRIu64
				         " pixels of the %" PRIu32 "x%" PRIu32 " destination rectangle",
				         count, remaining, cmd->width, cmd->height);
				return ERROR_INVALID_DATA;
			}
			remaining -= count;
			if (!gdi_apply_alpha(surface->data, surface->format, surface->scanline, &rect,
			                     startOffsetX, count, a))
				return ERROR_INTERNAL_ERROR;

			startOffsetX += count;

			while (startOffsetX >= cmd->width)
			{
				startOffsetX -= cmd->width;
				rect.top++;
			}
		}
	}

	invalidRect.left = (UINT16)MIN(UINT16_MAX, cmd->left);
	invalidRect.top = (UINT16)MIN(UINT16_MAX, cmd->top);
	invalidRect.right = (UINT16)MIN(UINT16_MAX, cmd->right);
	invalidRect.bottom = (UINT16)MIN(UINT16_MAX, cmd->bottom);
	if (!gdi_surface_invalidate_rect(surface, &invalidRect))
		goto fail;
	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId, 1,
	                      &invalidRect);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = gdi_interFrameUpdate(gdi, context);

fail:
	return status;
}

#if defined(WITH_GFX_FRAME_DUMP)
static void dump_cmd(const RDPGFX_SURFACE_COMMAND* cmd, UINT32 frameId)
{
	static UINT64 xxx = 0;
	const char* path = "/tmp/dump/";
	WINPR_ASSERT(cmd);
	char fname[1024] = WINPR_C_ARRAY_INIT;

	if (_snprintf(fname, sizeof(fname), "%s/%08" PRIx64 ".raw", path, xxx++) < 0)
		return;

	FILE* fp = fopen(fname, "w");
	if (!fp)
		return;
	(void)fprintf(fp, "frameid: %" PRIu32 "\n", frameId);
	(void)fprintf(fp, "surfaceId: %" PRIu32 "\n", cmd->surfaceId);
	(void)fprintf(fp, "codecId: %" PRIu32 "\n", cmd->codecId);
	(void)fprintf(fp, "contextId: %" PRIu32 "\n", cmd->contextId);
	(void)fprintf(fp, "format: %" PRIu32 "\n", cmd->format);
	(void)fprintf(fp, "left: %" PRIu32 "\n", cmd->left);
	(void)fprintf(fp, "top: %" PRIu32 "\n", cmd->top);
	(void)fprintf(fp, "right: %" PRIu32 "\n", cmd->right);
	(void)fprintf(fp, "bottom: %" PRIu32 "\n", cmd->bottom);
	(void)fprintf(fp, "width: %" PRIu32 "\n", cmd->width);
	(void)fprintf(fp, "height: %" PRIu32 "\n", cmd->height);
	(void)fprintf(fp, "length: %" PRIu32 "\n", cmd->length);

	char* bdata = crypto_base64_encode_ex(cmd->data, cmd->length, FALSE);
	(void)fprintf(fp, "data: %s\n", bdata);
	free(bdata);
	fclose(fp);
}
#endif

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand_Progressive(rdpGdi* gdi, RdpgfxClientContext* context,
                                           const RDPGFX_SURFACE_COMMAND* cmd)
{
	INT32 rc = 0;
	UINT status = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	REGION16 invalidRegion;
	const RECTANGLE_16* rects = nullptr;
	UINT32 nrRects = 0;
	/**
	 * Note: Since this comes via a Wire-To-Surface-2 PDU the
	 * cmd's top/left/right/bottom/width/height members are always zero!
	 * The update region is determined during decompression.
	 */
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);
	const UINT16 surfaceId = (UINT16)MIN(UINT16_MAX, cmd->surfaceId);

	WINPR_ASSERT(context->GetSurfaceData);
	surface = (gdiGfxSurface*)context->GetSurfaceData(context, surfaceId);

	if (!surface)
	{
		WLog_ERR(TAG, "unable to retrieve surfaceData for surfaceId=%" PRIu32 "", cmd->surfaceId);
		return ERROR_NOT_FOUND;
	}

	if (!is_within_surface(surface, cmd))
		return ERROR_INVALID_DATA;

	WINPR_ASSERT(surface->codecs);
	rc = progressive_create_surface_context(surface->codecs->progressive, surfaceId, surface->width,
	                                        surface->height);

	if (rc < 0)
	{
		WLog_ERR(TAG, "progressive_create_surface_context failure: %" PRId32 "", rc);
		return ERROR_INTERNAL_ERROR;
	}

	region16_init(&invalidRegion);

	rc = progressive_decompress(surface->codecs->progressive, cmd->data, cmd->length, surface->data,
	                            surface->format, surface->scanline, cmd->left, cmd->top,
	                            &invalidRegion, surfaceId, gdi->frameId);

	if (rc < 0)
	{
		WLog_ERR(TAG, "progressive_decompress failure: %" PRId32 "", rc);
		goto fail;
	}

	rects = region16_rects(&invalidRegion, &nrRects);
	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId,
	                      nrRects, rects);

	if (status != CHANNEL_RC_OK)
		goto fail;

	status = ERROR_INTERNAL_ERROR;
	for (UINT32 x = 0; x < nrRects; x++)
	{
		if (!gdi_surface_invalidate_rect(surface, &rects[x]))
			goto fail;
	}

	status = gdi_interFrameUpdate(gdi, context);

fail:

	region16_uninit(&invalidRegion);
	return status;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceCommand(RdpgfxClientContext* context, const RDPGFX_SURFACE_COMMAND* cmd)
{
	UINT status = CHANNEL_RC_OK;
	rdpGdi* gdi = nullptr;

	if (!context || !cmd)
		return ERROR_INVALID_PARAMETER;

	gdi = (rdpGdi*)context->custom;

	EnterCriticalSection(&context->mux);
	const UINT16 codecId = WINPR_ASSERTING_INT_CAST(UINT16, cmd->codecId);
	WLog_Print(gdi->log, WLOG_TRACE,
	           "surfaceId=%" PRIu32 ", codec=%s [%" PRIu32 "], contextId=%" PRIu32 ", format=%s, "
	           "left=%" PRIu32 ", top=%" PRIu32 ", right=%" PRIu32 ", bottom=%" PRIu32
	           ", width=%" PRIu32 ", height=%" PRIu32 " "
	           "length=%" PRIu32 ", data=%p, extra=%p",
	           cmd->surfaceId, rdpgfx_get_codec_id_string(codecId), cmd->codecId, cmd->contextId,
	           FreeRDPGetColorFormatName(cmd->format), cmd->left, cmd->top, cmd->right, cmd->bottom,
	           cmd->width, cmd->height, cmd->length, (void*)cmd->data, (void*)cmd->extra);
#if defined(WITH_GFX_FRAME_DUMP)
	dump_cmd(cmd, gdi->frameId);
#endif

	{
		gdiGfxSurface* surface = (gdiGfxSurface*)context->GetSurfaceData(
		    context, (UINT16)MIN(UINT16_MAX, cmd->surfaceId));
		if (surface)
			surface->codecId = codecId;
		if (!gdi_strict_frame(gdi, cmd, surface))
		{
			LeaveCriticalSection(&context->mux);
			return ERROR_CANCELLED;
		}
	}

	switch (codecId)
	{
		case RDPGFX_CODECID_UNCOMPRESSED:
			status = gdi_SurfaceCommand_Uncompressed(gdi, context, cmd);
			break;

#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
		case RDPGFX_CODECID_AV1:
			/* the codec ID is shared, the confirmed caps version tells AV1 from AV2 */
			switch (context->ConfirmedCaps.version)
			{
#if defined(WITH_GFX_AV1)
				case RDPGFX_CAPVERSION_FRDP_1:
					status = gdi_SurfaceCommand_AV1(gdi, context, cmd);
					break;
#endif
#if defined(WITH_GFX_AV2)
				case RDPGFX_CAPVERSION_FRDP_2:
					status = gdi_SurfaceCommand_AV2(gdi, context, cmd);
					break;
#endif
				default:
					WLog_ERR(TAG,
					         "SurfaceCommand %s [0x%08" PRIX16 "] not valid with caps 0x%08" PRIX32,
					         rdpgfx_get_codec_id_string(codecId), codecId,
					         context->ConfirmedCaps.version);
					status = ERROR_INVALID_DATA;
					break;
			}
			break;
#endif

		case RDPGFX_CODECID_CAVIDEO:
			status = gdi_SurfaceCommand_RemoteFX(gdi, context, cmd);
			break;

		case RDPGFX_CODECID_CLEARCODEC:
			status = gdi_SurfaceCommand_ClearCodec(gdi, context, cmd);
			break;

		case RDPGFX_CODECID_PLANAR:
			status = gdi_SurfaceCommand_Planar(gdi, context, cmd);
			break;

		case RDPGFX_CODECID_AVC420:
			status = gdi_SurfaceCommand_AVC420(gdi, context, cmd);
			break;

		case RDPGFX_CODECID_AVC444v2:
		case RDPGFX_CODECID_AVC444:
			status = gdi_SurfaceCommand_AVC444(gdi, context, cmd);
			break;

#if defined(WITH_GFX_AZURE)
		case RDPGFX_CODECID_HEVC444:
		case RDPGFX_CODECID_HEVC420:
			status = gdi_SurfaceCommand_HEVC(gdi, context, cmd);
			break;
#endif

		case RDPGFX_CODECID_ALPHA:
			status = gdi_SurfaceCommand_Alpha(gdi, context, cmd);
			break;

		case RDPGFX_CODECID_CAPROGRESSIVE:
			status = gdi_SurfaceCommand_Progressive(gdi, context, cmd);
			break;

		case RDPGFX_CODECID_CAPROGRESSIVE_V2:
			WLog_WARN(TAG, "SurfaceCommand %s [0x%08" PRIX16 "] not implemented",
			          rdpgfx_get_codec_id_string(codecId), codecId);
			break;

		default:
			WLog_WARN(TAG, "Invalid SurfaceCommand %s [0x%08" PRIX16 "]",
			          rdpgfx_get_codec_id_string(codecId), codecId);
			break;
	}

	LeaveCriticalSection(&context->mux);
	return status;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT
gdi_DeleteEncodingContext(RdpgfxClientContext* context,
                          const RDPGFX_DELETE_ENCODING_CONTEXT_PDU* deleteEncodingContext)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(deleteEncodingContext);
	WINPR_UNUSED(context);
	WINPR_UNUSED(deleteEncodingContext);
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_CreateSurface(RdpgfxClientContext* context,
                              const RDPGFX_CREATE_SURFACE_PDU* createSurface)
{
	UINT rc = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	rdpGdi* gdi = nullptr;
	WINPR_ASSERT(context);
	WINPR_ASSERT(createSurface);
	gdi = (rdpGdi*)context->custom;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(gdi->context);
	EnterCriticalSection(&context->mux);
	surface = (gdiGfxSurface*)calloc(1, sizeof(gdiGfxSurface));

	if (!surface)
		goto fail;

	if (!freerdp_settings_get_bool(gdi->context->settings, FreeRDP_DeactivateClientDecoding))
	{
		WINPR_ASSERT(context->codecs);
		surface->codecs = context->codecs;

		if (!surface->codecs)
		{
			free(surface);
			goto fail;
		}
	}

	surface->surfaceId = createSurface->surfaceId;
	surface->codecId = UINT32_MAX; /* no command yet: 0 is RDPGFX_CODECID_UNCOMPRESSED */
	surface->width = gfx_align_scanline(createSurface->width, 16);
	surface->height = gfx_align_scanline(createSurface->height, 16);
	surface->mappedWidth = createSurface->width;
	surface->mappedHeight = createSurface->height;
	surface->outputTargetWidth = createSurface->width;
	surface->outputTargetHeight = createSurface->height;

	const BOOL rails =
	    freerdp_settings_get_bool(gdi->context->settings, FreeRDP_RemoteApplicationMode);
	switch (createSurface->pixelFormat)
	{
		case GFX_PIXEL_FORMAT_ARGB_8888:
			surface->format = PIXEL_FORMAT_BGRA32;
			break;

		case GFX_PIXEL_FORMAT_XRGB_8888:
			surface->format = rails ? PIXEL_FORMAT_BGRA32 : PIXEL_FORMAT_BGRX32;
			break;

		default:
			free(surface);
			goto fail;
	}

	if ((surface->width > UINT32_MAX / 4 - 64) || (surface->height > UINT32_MAX - 64))
	{
		free(surface);
		goto fail;
	}

	/* Align to multiples of 16, but also add additional 64 bytes so SIMD implementations do not
	 * accidentally read out of bound.
	 * Also add 4 extra lines for the same reason */
	surface->scanline = gfx_align_scanline(surface->width * 4UL, 16) + 64ul;
	surface->data = (BYTE*)winpr_aligned_calloc(surface->scanline, surface->height + 4ull, 16);

	if (!surface->data)
	{
		free(surface);
		goto fail;
	}

	for (UINT64 y = 0; y < surface->height; y++)
		memset(&surface->data[surface->scanline * y], 0xFF, surface->scanline);
	region16_init(&surface->invalidRegion);

	WINPR_ASSERT(context->SetSurfaceData);
	rc = context->SetSurfaceData(context, surface->surfaceId, (void*)surface);
fail:
	LeaveCriticalSection(&context->mux);
	return rc;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_DeleteSurface(RdpgfxClientContext* context,
                              const RDPGFX_DELETE_SURFACE_PDU* deleteSurface)
{
	UINT rc = CHANNEL_RC_OK;
	UINT res = ERROR_INTERNAL_ERROR;
	rdpCodecs* codecs = nullptr;
	gdiGfxSurface* surface = nullptr;
	EnterCriticalSection(&context->mux);

	WINPR_ASSERT(context->GetSurfaceData);
	surface = (gdiGfxSurface*)context->GetSurfaceData(context, deleteSurface->surfaceId);

	if (surface)
	{
		if (surface->windowMapped)
			rc = IFCALLRESULT(CHANNEL_RC_OK, context->UnmapWindowForSurface, context,
			                  surface->windowId);

		const rdpGdi* gdi = (const rdpGdi*)context->custom;
		const gdiGfxGpuVideo* gpuVideo = gdi_gpu_hooks(gdi);
		if (gpuVideo && gpuVideo->SurfaceDeleted)
			gpuVideo->SurfaceDeleted(gpuVideo->context, surface->surfaceId);
		gdi_gpu_surface_free(surface);

#ifdef WITH_GFX_H264
		h264_context_free(surface->h264);
#if defined(WITH_GFX_AZURE)
		freerdp_hevc_context_free(surface->hevc);
#endif
#endif
#if defined(WITH_GFX_AV1)
		freerdp_av1_context_free(surface->av1);
#endif
#if defined(WITH_GFX_AV2)
		freerdp_av2_context_free(surface->av2);
#endif
		region16_uninit(&surface->invalidRegion);
		codecs = surface->codecs;
		winpr_aligned_free(surface->data);
		free(surface);
	}

	WINPR_ASSERT(context->SetSurfaceData);
	res = context->SetSurfaceData(context, deleteSurface->surfaceId, nullptr);
	if (res)
		rc = res;

	if (codecs && codecs->progressive)
		progressive_delete_surface_context(codecs->progressive, deleteSurface->surfaceId);

	LeaveCriticalSection(&context->mux);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL intersect_rect(const RECTANGLE_16* rect, const gdiGfxSurface* surface,
                           RECTANGLE_16* prect)
{
	WINPR_ASSERT(rect);
	WINPR_ASSERT(surface);
	WINPR_ASSERT(prect);

	if (rect->left > rect->right)
		return FALSE;
	if (rect->left > surface->width)
		return FALSE;
	if (rect->top > rect->bottom)
		return FALSE;
	if (rect->top > surface->height)
		return FALSE;
	prect->left = rect->left;
	prect->top = rect->top;

	prect->right = MIN(rect->right, WINPR_ASSERTING_INT_CAST(UINT16, surface->width));
	prect->bottom = MIN(rect->bottom, WINPR_ASSERTING_INT_CAST(UINT16, surface->height));
	return TRUE;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SolidFill(RdpgfxClientContext* context, const RDPGFX_SOLID_FILL_PDU* solidFill)
{
	UINT status = ERROR_INTERNAL_ERROR;
	BYTE a = 0xff;
	RECTANGLE_16 invalidRect = WINPR_C_ARRAY_INIT;
	rdpGdi* gdi = (rdpGdi*)context->custom;

	EnterCriticalSection(&context->mux);

	WINPR_ASSERT(context->GetSurfaceData);
	gdiGfxSurface* surface = (gdiGfxSurface*)context->GetSurfaceData(context, solidFill->surfaceId);

	if (!surface)
		goto fail;

	{
		const BYTE b = solidFill->fillPixel.B;
		const BYTE g = solidFill->fillPixel.G;
		const BYTE r = solidFill->fillPixel.R;

		/* [MS-RDPEGFX] 3.3.5.4 Processing an RDPGFX_SOLIDFILL_PDU message
		 * https://learn.microsoft.com/en-us/windows/win32/gdi/binary-raster-operations
		 *
		 * this sounds like the alpha value is always ignored.
		 */
		const UINT32 color = FreeRDPGetColor(surface->format, r, g, b, a);
		for (UINT16 index = 0; index < solidFill->fillRectCount; index++)
		{
			const RECTANGLE_16* rect = &(solidFill->fillRects[index]);

			if (!intersect_rect(rect, surface, &invalidRect))
				goto fail;

			const UINT32 nWidth = invalidRect.right - invalidRect.left;
			const UINT32 nHeight = invalidRect.bottom - invalidRect.top;

			if (!freerdp_image_fill(surface->data, surface->format, surface->scanline,
			                        invalidRect.left, invalidRect.top, nWidth, nHeight, color))
				goto fail;

			if (!gdi_surface_invalidate_rect(surface, &invalidRect))
				goto fail;
		}
	}

	status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context, surface->surfaceId,
	                      solidFill->fillRectCount, solidFill->fillRects);

	if (status != CHANNEL_RC_OK)
		goto fail;

	LeaveCriticalSection(&context->mux);

	return gdi_interFrameUpdate(gdi, context);
fail:
	LeaveCriticalSection(&context->mux);
	return status;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceToSurface(RdpgfxClientContext* context,
                                 const RDPGFX_SURFACE_TO_SURFACE_PDU* surfaceToSurface)
{
	UINT status = ERROR_INTERNAL_ERROR;
	BOOL sameSurface = 0;
	const RECTANGLE_16* rectSrc = nullptr;
	RECTANGLE_16 invalidRect;
	gdiGfxSurface* surfaceSrc = nullptr;
	gdiGfxSurface* surfaceDst = nullptr;
	rdpGdi* gdi = (rdpGdi*)context->custom;
	EnterCriticalSection(&context->mux);
	rectSrc = &(surfaceToSurface->rectSrc);

	WINPR_ASSERT(context->GetSurfaceData);
	surfaceSrc = (gdiGfxSurface*)context->GetSurfaceData(context, surfaceToSurface->surfaceIdSrc);
	sameSurface = (surfaceToSurface->surfaceIdSrc == surfaceToSurface->surfaceIdDest);

	if (!sameSurface)
		surfaceDst =
		    (gdiGfxSurface*)context->GetSurfaceData(context, surfaceToSurface->surfaceIdDest);
	else
		surfaceDst = surfaceSrc;

	if (!surfaceSrc || !surfaceDst)
		goto fail;

	if (!is_rect_valid(rectSrc, surfaceSrc->width, surfaceSrc->height))
		goto fail;

	/* the source as the GPU has it (the destinations are CPU writes) */
	if (!gdi_gpu_read(gdi, surfaceSrc, rectSrc, GDI_GPU_READ_SURFACE_TO_SURFACE))
		goto fail;

	{
		const UINT32 nWidth = rectSrc->right - rectSrc->left;
		const UINT32 nHeight = rectSrc->bottom - rectSrc->top;

		for (UINT16 index = 0; index < surfaceToSurface->destPtsCount; index++)
		{
			const RDPGFX_POINT16* destPt = &surfaceToSurface->destPts[index];
			const RECTANGLE_16 rect = { destPt->x, destPt->y,
				                        (UINT16)MIN(UINT16_MAX, destPt->x + nWidth),
				                        (UINT16)MIN(UINT16_MAX, destPt->y + nHeight) };
			if (!is_rect_valid(&rect, surfaceDst->width, surfaceDst->height))
				goto fail;

			const UINT32 rwidth = rect.right - rect.left;
			const UINT32 rheight = rect.bottom - rect.top;
			if (!freerdp_image_copy(surfaceDst->data, surfaceDst->format, surfaceDst->scanline,
			                        destPt->x, destPt->y, rwidth, rheight, surfaceSrc->data,
			                        surfaceSrc->format, surfaceSrc->scanline, rectSrc->left,
			                        rectSrc->top, nullptr, FREERDP_FLIP_NONE))
				goto fail;

			invalidRect = rect;
			if (!gdi_surface_invalidate_rect(surfaceDst, &invalidRect))
				goto fail;
			status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context,
			                      surfaceDst->surfaceId, 1, &invalidRect);

			if (status != CHANNEL_RC_OK)
				goto fail;
			status = ERROR_INTERNAL_ERROR;
		}
	}

	LeaveCriticalSection(&context->mux);

	return gdi_interFrameUpdate(gdi, context);
fail:
	LeaveCriticalSection(&context->mux);
	return status;
}

static void gdi_GfxCacheEntryFree(gdiGfxCacheEntry* entry)
{
	if (!entry)
		return;
	free(entry->data);
	free(entry);
}

WINPR_ATTR_MALLOC(gdi_GfxCacheEntryFree, 1)
static gdiGfxCacheEntry* gdi_GfxCacheEntryNew(UINT64 cacheKey, UINT32 width, UINT32 height,
                                              UINT32 format)
{
	gdiGfxCacheEntry* cacheEntry = (gdiGfxCacheEntry*)calloc(1, sizeof(gdiGfxCacheEntry));
	if (!cacheEntry)
		goto fail;

	cacheEntry->cacheKey = cacheKey;
	cacheEntry->width = width;
	cacheEntry->height = height;
	cacheEntry->format = format;

	const UINT32 bpp = MAX(4, FreeRDPGetBytesPerPixel(format));
	cacheEntry->scanline = gfx_align_scanline(cacheEntry->width * bpp, 16);

	if ((cacheEntry->width > 0) && (cacheEntry->height > 0))
	{
		cacheEntry->data = (BYTE*)calloc(cacheEntry->height, cacheEntry->scanline);

		if (!cacheEntry->data)
			goto fail;
	}
	return cacheEntry;
fail:
	gdi_GfxCacheEntryFree(cacheEntry);
	return nullptr;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_SurfaceToCache(RdpgfxClientContext* context,
                               const RDPGFX_SURFACE_TO_CACHE_PDU* surfaceToCache)
{
	gdiGfxCacheEntry* cacheEntry = nullptr;
	UINT rc = ERROR_INTERNAL_ERROR;
	EnterCriticalSection(&context->mux);
	const RECTANGLE_16* rect = &(surfaceToCache->rectSrc);

	WINPR_ASSERT(context->GetSurfaceData);
	gdiGfxSurface* surface =
	    (gdiGfxSurface*)context->GetSurfaceData(context, surfaceToCache->surfaceId);

	if (!surface)
		goto fail;

	if (!is_rect_valid(rect, surface->width, surface->height))
		goto fail;

	if (!gdi_gpu_read((rdpGdi*)context->custom, surface, rect, GDI_GPU_READ_SURFACE_TO_CACHE))
		goto fail;

	cacheEntry = gdi_GfxCacheEntryNew(surfaceToCache->cacheKey, (UINT32)(rect->right - rect->left),
	                                  (UINT32)(rect->bottom - rect->top), surface->format);

	if (!cacheEntry)
		goto fail;

	if (!cacheEntry->data)
		goto fail;

	if (!freerdp_image_copy_no_overlap(cacheEntry->data, cacheEntry->format, cacheEntry->scanline,
	                                   0, 0, cacheEntry->width, cacheEntry->height, surface->data,
	                                   surface->format, surface->scanline, rect->left, rect->top,
	                                   nullptr, FREERDP_FLIP_NONE))
		goto fail;

	{
		RDPGFX_EVICT_CACHE_ENTRY_PDU evict = { surfaceToCache->cacheSlot };
		WINPR_ASSERT(context->EvictCacheEntry);
		rc = context->EvictCacheEntry(context, &evict);
		if (rc != CHANNEL_RC_OK)
			goto fail;
	}

	WINPR_ASSERT(context->SetCacheSlotData);
	rc = context->SetCacheSlotData(context, surfaceToCache->cacheSlot, (void*)cacheEntry);
fail:
	if (rc != CHANNEL_RC_OK)
		gdi_GfxCacheEntryFree(cacheEntry);
	LeaveCriticalSection(&context->mux);
	return rc;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_CacheToSurface(RdpgfxClientContext* context,
                               const RDPGFX_CACHE_TO_SURFACE_PDU* cacheToSurface)
{
	UINT status = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	gdiGfxCacheEntry* cacheEntry = nullptr;
	RECTANGLE_16 invalidRect;
	rdpGdi* gdi = (rdpGdi*)context->custom;

	EnterCriticalSection(&context->mux);

	WINPR_ASSERT(context->GetSurfaceData);
	surface = (gdiGfxSurface*)context->GetSurfaceData(context, cacheToSurface->surfaceId);

	WINPR_ASSERT(context->GetCacheSlotData);
	cacheEntry = (gdiGfxCacheEntry*)context->GetCacheSlotData(context, cacheToSurface->cacheSlot);

	if (!surface || !cacheEntry)
		goto fail;

	for (UINT16 index = 0; index < cacheToSurface->destPtsCount; index++)
	{
		const RDPGFX_POINT16* destPt = &cacheToSurface->destPts[index];
		const RECTANGLE_16 rect = { destPt->x, destPt->y,
			                        (UINT16)MIN(UINT16_MAX, destPt->x + cacheEntry->width),
			                        (UINT16)MIN(UINT16_MAX, destPt->y + cacheEntry->height) };

		if (rectangle_is_empty(&rect))
			continue;

		if (!is_rect_valid(&rect, surface->width, surface->height))
			goto fail;

		const UINT32 w = rect.right - rect.left;
		const UINT32 h = rect.bottom - rect.top;
		if (!freerdp_image_copy_no_overlap(surface->data, surface->format, surface->scanline,
		                                   destPt->x, destPt->y, w, h, cacheEntry->data,
		                                   cacheEntry->format, cacheEntry->scanline, 0, 0, nullptr,
		                                   FREERDP_FLIP_NONE))
			goto fail;

		invalidRect = rect;
		if (!gdi_surface_invalidate_rect(surface, &invalidRect))
			goto fail;
		status = IFCALLRESULT(CHANNEL_RC_OK, context->UpdateSurfaceArea, context,
		                      surface->surfaceId, 1, &invalidRect);

		if (status != CHANNEL_RC_OK)
			goto fail;
		status = ERROR_INTERNAL_ERROR;
	}

	LeaveCriticalSection(&context->mux);

	return gdi_interFrameUpdate(gdi, context);

fail:
	LeaveCriticalSection(&context->mux);
	return status;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_CacheImportReply(RdpgfxClientContext* context,
                                 const RDPGFX_CACHE_IMPORT_REPLY_PDU* cacheImportReply)
{
	UINT16 count = 0;
	const UINT16* slots = nullptr;
	UINT error = CHANNEL_RC_OK;

	slots = cacheImportReply->cacheSlots;
	count = cacheImportReply->importedEntriesCount;

	for (UINT16 index = 0; index < count; index++)
	{
		UINT16 cacheSlot = slots[index];

		if (cacheSlot == 0)
			continue;

		WINPR_ASSERT(context->GetCacheSlotData);
		gdiGfxCacheEntry* cacheEntry =
		    (gdiGfxCacheEntry*)context->GetCacheSlotData(context, cacheSlot);

		if (cacheEntry)
			continue;

		cacheEntry = gdi_GfxCacheEntryNew(cacheSlot, 0, 0, PIXEL_FORMAT_BGRX32);

		if (!cacheEntry)
			return ERROR_INTERNAL_ERROR;

		WINPR_ASSERT(context->SetCacheSlotData);
		error = context->SetCacheSlotData(context, cacheSlot, (void*)cacheEntry);

		if (error)
		{
			WLog_ERR(TAG, "CacheImportReply: SetCacheSlotData failed with error %" PRIu32 "",
			         error);
			gdi_GfxCacheEntryFree(cacheEntry);
			break;
		}
	}

	return error;
}

WINPR_ATTR_NODISCARD
static UINT gdi_ImportCacheEntry(RdpgfxClientContext* context, UINT16 cacheSlot,
                                 const PERSISTENT_CACHE_ENTRY* importCacheEntry)
{
	UINT error = ERROR_INTERNAL_ERROR;
	gdiGfxCacheEntry* cacheEntry = nullptr;

	if (cacheSlot == 0)
		return CHANNEL_RC_OK;

	cacheEntry = gdi_GfxCacheEntryNew(importCacheEntry->key64, importCacheEntry->width,
	                                  importCacheEntry->height, PIXEL_FORMAT_BGRX32);

	if (!cacheEntry)
		goto fail;

	if (!freerdp_image_copy_no_overlap(cacheEntry->data, cacheEntry->format, cacheEntry->scanline,
	                                   0, 0, cacheEntry->width, cacheEntry->height,
	                                   importCacheEntry->data, PIXEL_FORMAT_BGRX32, 0, 0, 0,
	                                   nullptr, FREERDP_FLIP_NONE))
		goto fail;

	{
		RDPGFX_EVICT_CACHE_ENTRY_PDU evict = { cacheSlot };
		WINPR_ASSERT(context->EvictCacheEntry);
		error = context->EvictCacheEntry(context, &evict);
	}
	if (error != CHANNEL_RC_OK)
		goto fail;

	WINPR_ASSERT(context->SetCacheSlotData);
	error = context->SetCacheSlotData(context, cacheSlot, (void*)cacheEntry);

fail:
	if (error)
	{
		gdi_GfxCacheEntryFree(cacheEntry);
		WLog_ERR(TAG, "ImportCacheEntry: SetCacheSlotData failed with error %" PRIu32 "", error);
	}

	return error;
}

WINPR_ATTR_NODISCARD
static UINT gdi_ExportCacheEntry(RdpgfxClientContext* context, UINT16 cacheSlot,
                                 PERSISTENT_CACHE_ENTRY* exportCacheEntry)
{
	WINPR_ASSERT(context->GetCacheSlotData);
	gdiGfxCacheEntry* cacheEntry = (gdiGfxCacheEntry*)context->GetCacheSlotData(context, cacheSlot);

	if (cacheEntry)
	{
		exportCacheEntry->key64 = cacheEntry->cacheKey;
		exportCacheEntry->width = (UINT16)MIN(UINT16_MAX, cacheEntry->width);
		exportCacheEntry->height = (UINT16)MIN(UINT16_MAX, cacheEntry->height);
		const UINT64 size = 4ull * cacheEntry->width * cacheEntry->height;
		if (size > UINT32_MAX)
			return ERROR_NOT_FOUND;

		exportCacheEntry->size = WINPR_ASSERTING_INT_CAST(UINT32, size);
		exportCacheEntry->flags = 0;
		exportCacheEntry->data = cacheEntry->data;
		return CHANNEL_RC_OK;
	}

	return ERROR_NOT_FOUND;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_EvictCacheEntry(RdpgfxClientContext* context,
                                const RDPGFX_EVICT_CACHE_ENTRY_PDU* evictCacheEntry)
{
	gdiGfxCacheEntry* cacheEntry = nullptr;
	UINT rc = ERROR_NOT_FOUND;

	WINPR_ASSERT(context);
	WINPR_ASSERT(evictCacheEntry);

	EnterCriticalSection(&context->mux);

	WINPR_ASSERT(context->GetCacheSlotData);
	cacheEntry = (gdiGfxCacheEntry*)context->GetCacheSlotData(context, evictCacheEntry->cacheSlot);

	gdi_GfxCacheEntryFree(cacheEntry);

	WINPR_ASSERT(context->SetCacheSlotData);
	rc = context->SetCacheSlotData(context, evictCacheEntry->cacheSlot, nullptr);
	LeaveCriticalSection(&context->mux);
	return rc;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_MapSurfaceToOutput(RdpgfxClientContext* context,
                                   const RDPGFX_MAP_SURFACE_TO_OUTPUT_PDU* surfaceToOutput)
{
	UINT rc = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	EnterCriticalSection(&context->mux);

	WINPR_ASSERT(context->GetSurfaceData);
	surface = (gdiGfxSurface*)context->GetSurfaceData(context, surfaceToOutput->surfaceId);

	if (!surface)
		goto fail;

	if (surface->windowMapped)
	{
		WLog_WARN(TAG, "surface already windowMapped when trying to set outputMapped");
		goto fail;
	}

	surface->outputMapped = TRUE;
	surface->outputOriginX = surfaceToOutput->outputOriginX;
	surface->outputOriginY = surfaceToOutput->outputOriginY;
	surface->outputTargetWidth = surface->mappedWidth;
	surface->outputTargetHeight = surface->mappedHeight;
	region16_clear(&surface->invalidRegion);
	rc = CHANNEL_RC_OK;
fail:
	LeaveCriticalSection(&context->mux);
	return rc;
}

WINPR_ATTR_NODISCARD
static UINT
gdi_MapSurfaceToScaledOutput(RdpgfxClientContext* context,
                             const RDPGFX_MAP_SURFACE_TO_SCALED_OUTPUT_PDU* surfaceToOutput)
{
	UINT rc = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	EnterCriticalSection(&context->mux);

	WINPR_ASSERT(context->GetSurfaceData);
	surface = (gdiGfxSurface*)context->GetSurfaceData(context, surfaceToOutput->surfaceId);

	if (!surface)
		goto fail;

	if (surface->windowMapped)
	{
		WLog_WARN(TAG, "surface already windowMapped when trying to set outputMapped");
		goto fail;
	}

	surface->outputMapped = TRUE;
	surface->outputOriginX = surfaceToOutput->outputOriginX;
	surface->outputOriginY = surfaceToOutput->outputOriginY;
	surface->outputTargetWidth = surfaceToOutput->targetWidth;
	surface->outputTargetHeight = surfaceToOutput->targetHeight;
	region16_clear(&surface->invalidRegion);
	rc = CHANNEL_RC_OK;
fail:
	LeaveCriticalSection(&context->mux);
	return rc;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT gdi_MapSurfaceToWindow(RdpgfxClientContext* context,
                                   const RDPGFX_MAP_SURFACE_TO_WINDOW_PDU* surfaceToWindow)
{
	UINT rc = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	EnterCriticalSection(&context->mux);

	WINPR_ASSERT(context->GetSurfaceData);
	surface = (gdiGfxSurface*)context->GetSurfaceData(context, surfaceToWindow->surfaceId);

	if (!surface)
		goto fail;

	if (surface->outputMapped)
	{
		WLog_WARN(TAG, "surface already outputMapped when trying to set windowMapped");
		goto fail;
	}

	if (surface->windowMapped)
	{
		if (surface->windowId != surfaceToWindow->windowId)
		{
			WLog_WARN(TAG, "surface windowId mismatch, has %" PRIu64 ", expected %" PRIu64,
			          surface->windowId, surfaceToWindow->windowId);
			goto fail;
		}
	}
	surface->windowMapped = TRUE;

	surface->windowId = surfaceToWindow->windowId;
	surface->mappedWidth = surfaceToWindow->mappedWidth;
	if (surface->mappedWidth > surface->width)
	{
		WLog_WARN(TAG, "surface mappedWidth[%" PRIu32 "] > width[%" PRIu32 "]",
		          surface->mappedWidth, surface->width);
		goto fail;
	}
	surface->mappedHeight = surfaceToWindow->mappedHeight;
	if (surface->mappedHeight > surface->height)
	{
		WLog_WARN(TAG, "surface mappedHeight[%" PRIu32 "] > height[%" PRIu32 "]",
		          surface->mappedHeight, surface->height);
		goto fail;
	}
	surface->outputTargetWidth = surfaceToWindow->mappedWidth;
	surface->outputTargetHeight = surfaceToWindow->mappedHeight;
	rc = IFCALLRESULT(CHANNEL_RC_OK, context->MapWindowForSurface, context,
	                  surfaceToWindow->surfaceId, surfaceToWindow->windowId);
fail:
	LeaveCriticalSection(&context->mux);
	return rc;
}

WINPR_ATTR_NODISCARD
static UINT
gdi_MapSurfaceToScaledWindow(RdpgfxClientContext* context,
                             const RDPGFX_MAP_SURFACE_TO_SCALED_WINDOW_PDU* surfaceToWindow)
{
	UINT rc = ERROR_INTERNAL_ERROR;
	gdiGfxSurface* surface = nullptr;
	EnterCriticalSection(&context->mux);

	WINPR_ASSERT(context->GetSurfaceData);
	surface = (gdiGfxSurface*)context->GetSurfaceData(context, surfaceToWindow->surfaceId);

	if (!surface)
		goto fail;

	if (surface->outputMapped)
	{
		WLog_WARN(TAG, "surface already outputMapped when trying to set windowMapped");
		goto fail;
	}

	if (surface->windowMapped)
	{
		if (surface->windowId != surfaceToWindow->windowId)
		{
			WLog_WARN(TAG, "surface windowId mismatch, has %" PRIu64 ", expected %" PRIu64,
			          surface->windowId, surfaceToWindow->windowId);
			goto fail;
		}
	}
	surface->windowMapped = TRUE;

	surface->windowId = surfaceToWindow->windowId;
	surface->mappedWidth = surfaceToWindow->mappedWidth;
	if (surface->mappedWidth > surface->width)
	{
		WLog_WARN(TAG, "surface mappedWidth[%" PRIu32 "] > width[%" PRIu32 "]",
		          surface->mappedWidth, surface->width);
		goto fail;
	}

	surface->mappedHeight = surfaceToWindow->mappedHeight;
	if (surface->mappedHeight > surface->height)
	{
		WLog_WARN(TAG, "surface mappedHeight[%" PRIu32 "] > height[%" PRIu32 "]",
		          surface->mappedHeight, surface->height);
		goto fail;
	}
	surface->outputTargetWidth = surfaceToWindow->targetWidth;
	surface->outputTargetHeight = surfaceToWindow->targetHeight;
	rc = IFCALLRESULT(CHANNEL_RC_OK, context->MapWindowForSurface, context,
	                  surfaceToWindow->surfaceId, surfaceToWindow->windowId);
fail:
	LeaveCriticalSection(&context->mux);
	return rc;
}

BOOL gdi_graphics_pipeline_init(rdpGdi* gdi, RdpgfxClientContext* gfx)
{
	return gdi_graphics_pipeline_init_ex(gdi, gfx, nullptr, nullptr, nullptr);
}

BOOL gdi_graphics_pipeline_init_ex(rdpGdi* gdi, RdpgfxClientContext* gfx,
                                   pcRdpgfxMapWindowForSurface map,
                                   pcRdpgfxUnmapWindowForSurface unmap,
                                   pcRdpgfxUpdateSurfaceArea update)
{
	if (!gdi || !gfx || !gdi->context || !gdi->context->settings)
		return FALSE;

	rdpContext* context = gdi->context;
	rdpSettings* settings = context->settings;

	gfx->custom = (void*)gdi;
	gfx->ResetGraphics = gdi_ResetGraphics;
	gfx->StartFrame = gdi_StartFrame;
	gfx->EndFrame = gdi_EndFrame;
	/* /gfx-codec-strict: what was asked for, kept for the session */
	free(gdi->gfxStrict);
	gdi->gfxStrict = nullptr;
	{
		GFX_STRICT* strict = calloc(1, sizeof(GFX_STRICT));
		if (strict)
		{
			(void)gfx_strict_init(strict, gdi->context->settings);
			gdi->gfxStrict = strict;
			if (PubSub_SubscribeErrorInfo(gdi->context->pubSub, gdi_strict_on_error_info) < 0)
				WLog_WARN(TAG, "a server's refusal will not say which form it refused");
		}
	}
	free(gdi->gfxKey);
	{
		GDI_GFX_KEY_STATE* key = calloc(1, sizeof(GDI_GFX_KEY_STATE));
		// NOLINTNEXTLINE(concurrency-mt-unsafe)
		const char* at = getenv("FREERDP_GFX_TEST_FALLBACK_AT");
		if (key && at && at[0])
		{
			key->testFallbackAt = strtoull(at, nullptr, 10);
			WLog_WARN(TAG,
			          "FREERDP_GFX_TEST_FALLBACK_AT=%s: decode %" PRIu64
			          " will read as a mid-stream fall back",
			          at, key->testFallbackAt);
		}
		gdi->gfxKey = key;
	}
	gfx->CapsConfirm = gdi_CapsConfirm;
	gfx->SurfaceCommand = gdi_SurfaceCommand;
	gfx->DeleteEncodingContext = gdi_DeleteEncodingContext;
	gfx->CreateSurface = gdi_CreateSurface;
	gfx->DeleteSurface = gdi_DeleteSurface;
	gfx->SolidFill = gdi_SolidFill;
	gfx->SurfaceToSurface = gdi_SurfaceToSurface;
	gfx->SurfaceToCache = gdi_SurfaceToCache;
	gfx->CacheToSurface = gdi_CacheToSurface;
	gfx->CacheImportReply = gdi_CacheImportReply;
	gfx->ImportCacheEntry = gdi_ImportCacheEntry;
	gfx->ExportCacheEntry = gdi_ExportCacheEntry;
	gfx->EvictCacheEntry = gdi_EvictCacheEntry;
	gfx->MapSurfaceToOutput = gdi_MapSurfaceToOutput;
	gfx->MapSurfaceToWindow = gdi_MapSurfaceToWindow;
	gfx->MapSurfaceToScaledOutput = gdi_MapSurfaceToScaledOutput;
	gfx->MapSurfaceToScaledWindow = gdi_MapSurfaceToScaledWindow;
	gfx->UpdateSurfaces = gdi_UpdateSurfaces;
	gfx->MapWindowForSurface = map;
	gfx->UnmapWindowForSurface = unmap;
	gfx->UpdateSurfaceArea = update;

	if (!freerdp_settings_get_bool(settings, FreeRDP_DeactivateClientDecoding))
	{
		const UINT32 w = freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);
		const UINT32 h = freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);
		const UINT32 flags = freerdp_settings_get_uint32(settings, FreeRDP_ThreadingFlags);

		gfx->codecs = freerdp_client_codecs_new(flags);
		if (!gfx->codecs)
			return FALSE;
		/* No H.264: each surface opens its own decoder (gdi_SurfaceCommand_AVC420, _AVC444).
		 * One opened here is never used, but holds a device on the GPU, opened again at every
		 * Reset Graphics. */
		const UINT32 codecs =
		    FREERDP_CODEC_ALL & (UINT32) ~(FREERDP_CODEC_AVC420 | FREERDP_CODEC_AVC444);
		if (!freerdp_client_codecs_prepare(gfx->codecs, codecs, w, h))
			return FALSE;
	}
	InitializeCriticalSection(&gfx->mux);
	PROFILER_CREATE(gfx->SurfaceProfiler, "GFX-PROFILER")

	/**
	 * gdi->graphicsReset will be removed in FreeRDP v3 from public headers,
	 * since the EGFX Reset Graphics PDU seems to be optional.
	 * There are still some clients that expect and check it and therefore
	 * we simply initialize it with TRUE here for now.
	 */
	gdi->graphicsReset = TRUE;
	if (freerdp_settings_get_bool(settings, FreeRDP_DeactivateClientDecoding))
	{
		gfx->UpdateSurfaceArea = nullptr;
		gfx->UpdateSurfaces = nullptr;
		gfx->SurfaceCommand = nullptr;
	}

	/* Last: the channel's thread runs this, and another thread may find gfx through gdi from
	 * this moment on, so everything it uses, the lock first, must be ready. */
	gdi->gfx = gfx;
	return TRUE;
}

BOOL gdi_graphics_pipeline_set_gpu_video(rdpGdi* gdi, const gdiGfxGpuVideo* video)
{
	if (!gdi)
		return FALSE;
	GDI_GPU_VIDEO* copy = nullptr;
	if (video)
	{
		if ((video->mode != H264_GPU_PICTURE_ONLY) && (video->mode != H264_GPU_PICTURE_CHECK))
			return FALSE;
		/* GPU only shows the video through the client: it must read and present it */
		if ((video->mode == H264_GPU_PICTURE_ONLY) && (!video->ReadBack || !video->PresentVideo))
			return FALSE;
		copy = calloc(1, sizeof(*copy));
		if (!copy)
			return FALSE;
		copy->hooks = *video;
	}
	free(gdi->gpuVideo);
	gdi->gpuVideo = copy;
	return TRUE;
}

void gdi_graphics_pipeline_uninit(rdpGdi* gdi, RdpgfxClientContext* gfx)
{
	if (gdi)
	{
		if (gdi->gfxStrict && gdi->context)
			(void)PubSub_UnsubscribeErrorInfo(gdi->context->pubSub, gdi_strict_on_error_info);
		free(gdi->gfxStrict);
		gdi->gfxStrict = nullptr;
		free(gdi->gfxKey);
		gdi->gfxKey = nullptr;
	}

	if (gdi)
		gdi->gfx = nullptr;

	if (!gfx)
		return;

	gfx->custom = nullptr;
	freerdp_client_codecs_free(gfx->codecs);
	gfx->codecs = nullptr;
	DeleteCriticalSection(&gfx->mux);
	PROFILER_PRINT_HEADER
	PROFILER_PRINT(gfx->SurfaceProfiler)
	PROFILER_PRINT_FOOTER
	PROFILER_FREE(gfx->SurfaceProfiler)
}
