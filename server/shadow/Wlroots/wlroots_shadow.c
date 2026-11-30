/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

/* The shadow server for a wlroots compositor (sway, labwc, ...), a plain Wayland client of it,
 * through the protocols wlroots offers every client. Ported from the author's wlroots backend of
 * xrdp's wlup module (Apache-2.0); the FreeRDP side is the KWin subsystem's (kwin_shadow.c).
 *
 *   1. wl_output                                       the output shared: the first one
 *   2. ext_output_image_capture_source_manager_v1      the output as a capture source
 *   3. ext_image_copy_capture_manager_v1               its frames copied into a wl_shm buffer,
 *                                                      with their damage, the cursor painted in
 *   4. zwlr_virtual_pointer_v1, zwp_virtual_keyboard_v1  the pointer, the wheel and the keys
 *
 * wlroots has the capture protocols from 0.19 (sway 1.11). The compositor holds each frame asked
 * for until the output changes, and sends what changed: the frames follow the damage. One thread
 * reads the Wayland connection and copies the frames; the clients' threads send input on the
 * connection under a lock. One output, at its own size: the output does not follow the client.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* memfd_create */
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <linux/input-event-codes.h>

#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/input.h>
#include <winpr/interlocked.h>
#include <winpr/path.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include <freerdp/server/server-common.h>
#include <freerdp/codec/color.h>
#include <freerdp/codec/region.h>
#include <freerdp/constants.h>
#include <freerdp/log.h>

#ifdef WITH_PAM
#include <security/pam_appl.h>
#endif

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include "wlroots_shadow.h"

#define TAG SERVER_TAG("shadow.wlroots")

/* the versions bound: wl_output has its name from version 4; zwlr_virtual_pointer_manager_v1
 * makes a pointer bound to an output from version 2 */
#define WLROOTS_OUTPUT_VERSION 4u
#define WLROOTS_POINTER_VERSION 2u

/* how long the compositor may take to send the capture's buffer constraints */
#define WLROOTS_CONSTRAINTS_TIMEOUT_MS 5000u

/* the largest output shared */
#define WLROOTS_MAX_SIDE 8192u

/* one wheel notch: 15, libinput's default, as the wlup module sends it; RDP's notch is 120 */
#define WLROOTS_WHEEL_STEP 15.0
#define WLROOTS_WHEEL_NOTCH 120

/* X11 keycodes, the keymap's, are the Linux input codes plus 8 */
#define WLROOTS_XKB_OFFSET 8u

/* ------------------------------------------------------------------------ */
/* the cursor                                                                */
/* ------------------------------------------------------------------------ */

static void wlroots_cursor_msg_free(UINT32 id, SHADOW_MSG_OUT* msg)
{
	if (msg && (id == SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID))
	{
		SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* shape = (SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE*)msg;
		free(shape->xorMaskData);
		free(shape->andMaskData);
	}
	free(msg);
}

/* The cursor is painted into the frames: the clients get a pointer of one transparent pixel, so
 * they do not draw one of their own over it (as kwin_cursor_update does for a hidden pointer).
 * It needs ShowMouseCursor, else the clients get their default arrow (shadow_client.c). */
static void wlroots_cursor_hide(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* msg =
	    calloc(1, sizeof(SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE));
	if (!msg)
		return;

	const BYTE transparent[4] = WINPR_C_ARRAY_INIT;
	msg->xHot = 0;
	msg->yHot = 0;
	msg->width = 1;
	msg->height = 1;
	if (shadow_subsystem_pointer_convert_alpha_pointer_data_to_format(
	        transparent, PIXEL_FORMAT_BGRA32, FALSE, msg->width, msg->height, msg) < 0)
	{
		free(msg);
		return;
	}

	msg->common.Free = wlroots_cursor_msg_free;
	/* the message is freed with its last reference, also when no client took it */
	if (shadow_client_boardcast_msg(wlr->common.server, nullptr,
	                                SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID, &msg->common,
	                                nullptr) < 0)
		WLog_DBG(TAG, "the hidden pointer was not sent");
}

/* ------------------------------------------------------------------------ */
/* the desktop                                                               */
/* ------------------------------------------------------------------------ */

/* one monitor, the output's buffer */
static void wlroots_set_monitor_size(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	rdpShadowSubsystem* subsystem = &wlr->common;
	const INT32 width = WINPR_ASSERTING_INT_CAST(INT32, MAX(wlr->width, 1u));
	const INT32 height = WINPR_ASSERTING_INT_CAST(INT32, MAX(wlr->height, 1u));
	subsystem->monitors[0] = (MONITOR_DEF){ 0, 0, width - 1, height - 1, 1 };
	subsystem->numMonitors = 1;
	subsystem->selectedMonitor = 0;
	subsystem->virtualScreen = subsystem->monitors[0];
	subsystem->virtualScreen.flags = 1;
}

/* the desktop is the output's buffer; TRUE when its size changed */
WINPR_ATTR_NODISCARD
static BOOL wlroots_update_desktop(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	const BOOL changed = (wlr->bufferWidth != wlr->width) || (wlr->bufferHeight != wlr->height);
	/* the client threads map the pointer with it */
	EnterCriticalSection(&wlr->inputLock);
	wlr->width = wlr->bufferWidth;
	wlr->height = wlr->bufferHeight;
	LeaveCriticalSection(&wlr->inputLock);
	return changed;
}

/* subsystem thread: the output changed its size (its mode, its scale, a transform): the clients
 * get the new size. Before the server starts there is no screen yet: the monitor only. */
static void wlroots_desktop_changed(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	const BOOL changed = wlroots_update_desktop(wlr);
	wlroots_set_monitor_size(wlr);
	if (!changed)
		return;
	if (wlr->common.server && wlr->common.server->screen &&
	    !shadow_screen_resize(wlr->common.server->screen))
		WLog_ERR(TAG, "cannot resize the screen to %" PRIu32 "x%" PRIu32, wlr->width, wlr->height);
}

/* ------------------------------------------------------------------------ */
/* the shared memory                                                         */
/* ------------------------------------------------------------------------ */

static void wlroots_buffer_free(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	if (wlr->buffer)
		wl_buffer_destroy(wlr->buffer);
	wlr->buffer = nullptr;
	if (wlr->pixels)
		(void)munmap(wlr->pixels, wlr->pixelsSize);
	wlr->pixels = nullptr;
	wlr->pixelsSize = 0;
	wlr->bufferWidth = 0;
	wlr->bufferHeight = 0;
	wlr->bufferStride = 0;
}

/* A wl_shm buffer of width x height for the frames: the compositor copies the output into it */
WINPR_ATTR_NODISCARD
static BOOL wlroots_buffer_alloc(wlrootsShadowSubsystem* wlr, UINT32 width, UINT32 height,
                                 UINT32 shmFormat)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->shm);

	wlroots_buffer_free(wlr);
	if ((width == 0) || (height == 0) || (width > WLROOTS_MAX_SIDE) || (height > WLROOTS_MAX_SIDE))
	{
		WLog_ERR(TAG, "the compositor asks for a buffer of %" PRIu32 "x%" PRIu32, width, height);
		return FALSE;
	}

	char msg[128] = WINPR_C_ARRAY_INIT;
	const size_t stride = 4ull * width;
	const size_t size = stride * height;
	const int fd = memfd_create("freerdp-shadow-wlroots", MFD_CLOEXEC);
	if (fd < 0)
	{
		WLog_ERR(TAG, "memfd_create failed: %s", winpr_strerror(errno, msg, sizeof(msg)));
		return FALSE;
	}
	if (ftruncate(fd, (off_t)size) != 0)
	{
		WLog_ERR(TAG, "ftruncate failed: %s", winpr_strerror(errno, msg, sizeof(msg)));
		(void)close(fd);
		return FALSE;
	}
	void* pixels = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (pixels == MAP_FAILED)
	{
		WLog_ERR(TAG, "mmap failed: %s", winpr_strerror(errno, msg, sizeof(msg)));
		(void)close(fd);
		return FALSE;
	}
	wlr->pixels = (BYTE*)pixels;
	wlr->pixelsSize = size;

	struct wl_shm_pool* pool = wl_shm_create_pool(wlr->shm, fd, (int32_t)size);
	if (pool)
	{
		wlr->buffer = wl_shm_pool_create_buffer(pool, 0, (int32_t)width, (int32_t)height,
		                                        (int32_t)stride, shmFormat);
		wl_shm_pool_destroy(pool);
	}
	(void)close(fd);
	if (!wlr->buffer)
	{
		WLog_ERR(TAG, "cannot make a wl_shm buffer of %" PRIu32 "x%" PRIu32, width, height);
		wlroots_buffer_free(wlr);
		return FALSE;
	}

	wlr->bufferWidth = width;
	wlr->bufferHeight = height;
	wlr->bufferStride = (UINT32)stride;
	wlr->bufferShmFormat = shmFormat;
	/* both are 0xAARRGGBB little-endian: B, G, R, A in memory */
	wlr->bufferFormat =
	    (shmFormat == WL_SHM_FORMAT_ARGB8888) ? PIXEL_FORMAT_BGRA32 : PIXEL_FORMAT_BGRX32;
	/* a fresh buffer: the compositor fills all of it */
	wlr->fullPaint = TRUE;
	WLog_INFO(TAG, "capture buffer %" PRIu32 "x%" PRIu32 " %s", width, height,
	          (shmFormat == WL_SHM_FORMAT_ARGB8888) ? "ARGB8888" : "XRGB8888");
	return TRUE;
}

/* ------------------------------------------------------------------------ */
/* the frames                                                                */
/* ------------------------------------------------------------------------ */

/* the part of the buffer at x, y to the same place in the staging buffer, and into backPending */
static void wlroots_copy_rect(wlrootsShadowSubsystem* wlr, const rdpShadowSurface* surface, INT32 x,
                              INT32 y, INT32 width, INT32 height)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(surface);
	WINPR_ASSERT(wlr->pixels);
	WINPR_ASSERT(wlr->back);

	const INT32 maxW = (INT32)MIN(wlr->bufferWidth, surface->width);
	const INT32 maxH = (INT32)MIN(wlr->bufferHeight, surface->height);
	const INT32 left = MAX(x, 0);
	const INT32 top = MAX(y, 0);
	const INT32 right = MIN(x + width, maxW);
	const INT32 bottom = MIN(y + height, maxH);
	if ((right <= left) || (bottom <= top))
		return;

	if (!freerdp_image_copy_no_overlap(wlr->back, surface->format, surface->scanline, (UINT32)left,
	                                   (UINT32)top, (UINT32)(right - left), (UINT32)(bottom - top),
	                                   wlr->pixels, wlr->bufferFormat, wlr->bufferStride,
	                                   (UINT32)left, (UINT32)top, nullptr, FREERDP_FLIP_NONE))
	{
		WLog_ERR(TAG, "cannot copy the frame to the surface");
		return;
	}
	const RECTANGLE_16 rect = { (UINT16)left, (UINT16)top, (UINT16)right, (UINT16)bottom };
	if (!region16_union_rect(&wlr->backPending, &wlr->backPending, &rect))
		WLog_ERR(TAG, "cannot mark the changed region");
}

/* the staging buffer has the surface's size */
WINPR_ATTR_NODISCARD
static BOOL wlroots_back_ready(wlrootsShadowSubsystem* wlr, const rdpShadowSurface* surface)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(surface);

	if (wlr->back && (wlr->backWidth == surface->width) && (wlr->backHeight == surface->height) &&
	    (wlr->backScanline == surface->scanline))
		return TRUE;

	free(wlr->back);
	wlr->back = calloc(1ull * surface->height + 1, surface->scanline);
	if (!wlr->back)
	{
		wlr->backWidth = 0;
		return FALSE;
	}
	wlr->backWidth = surface->width;
	wlr->backHeight = surface->height;
	wlr->backScanline = surface->scanline;
	region16_clear(&wlr->backPending);
	return TRUE;
}

static const struct ext_image_copy_capture_frame_v1_listener wlroots_frame_listener;

/* subsystem thread: asks for the next frame, which the compositor holds until the output
 * changes; the first one of a fresh buffer fills all of it */
static void wlroots_capture_start(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	wlr->captureDueMs = 0;
	if (!wlr->capturing || wlr->frame || !wlr->buffer || !wlr->session)
		return;

	region16_clear(&wlr->frameDamage);
	wlr->frame = ext_image_copy_capture_session_v1_create_frame(wlr->session);
	if (!wlr->frame || (ext_image_copy_capture_frame_v1_add_listener(
	                        wlr->frame, &wlroots_frame_listener, wlr) != 0))
	{
		WLog_ERR(TAG, "cannot ask the compositor for a frame");
		if (wlr->frame)
			ext_image_copy_capture_frame_v1_destroy(wlr->frame);
		wlr->frame = nullptr;
		return;
	}
	ext_image_copy_capture_frame_v1_attach_buffer(wlr->frame, wlr->buffer);
	wlr->frameFull = wlr->fullPaint;
	wlr->fullPaint = FALSE;
	if (wlr->frameFull)
		ext_image_copy_capture_frame_v1_damage_buffer(wlr->frame, 0, 0, (int32_t)wlr->bufferWidth,
		                                              (int32_t)wlr->bufferHeight);
	ext_image_copy_capture_frame_v1_capture(wlr->frame);
	wlr->lastCaptureMs = GetTickCount64();
}

/* subsystem thread: the next frame, at most at the server's frame rate (else at once the loop
 * waits until captureDueMs) */
static void wlroots_capture_next(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	if (!wlr->capturing || wlr->frame || !wlr->buffer || !wlr->session)
		return;

	const rdpShadowServer* server = wlr->common.server;
	const UINT32 fps = (server && (server->maxFrameRate > 0)) ? server->maxFrameRate : 60;
	const UINT64 interval = 1000ull / fps;
	const UINT64 now = GetTickCount64();
	if (now - wlr->lastCaptureMs < interval)
	{
		wlr->captureDueMs = wlr->lastCaptureMs + interval;
		return;
	}
	wlroots_capture_start(wlr);
}

/* subsystem thread: a frame is in the buffer. Its damage goes to the staging buffer, the next
 * frame is asked for, and the staged rectangles go to the surface once the clients took the
 * previous one (as kwin_on_process) */
static void wlroots_on_frame(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	const UINT64 captureStart = winpr_GetTickCount64NS();
	rdpShadowServer* server = wlr->common.server;
	rdpShadowSurface* surface = server ? server->surface : nullptr;
	BOOL staged = FALSE;
	if (!surface)
		WLog_DBG(TAG, "a frame and no surface yet");
	else if (!wlroots_back_ready(wlr, surface))
		WLog_ERR(TAG, "no memory for the next frame");
	else
	{
		if (wlr->frameFull)
			wlroots_copy_rect(wlr, surface, 0, 0, (INT32)wlr->bufferWidth,
			                  (INT32)wlr->bufferHeight);
		else
		{
			UINT32 count = 0;
			const RECTANGLE_16* rects = region16_rects(&wlr->frameDamage, &count);
			for (UINT32 i = 0; i < count; i++)
			{
				const RECTANGLE_16* r = &rects[i];
				wlroots_copy_rect(wlr, surface, r->left, r->top, r->right - r->left,
				                  r->bottom - r->top);
			}
		}
		staged = TRUE;
	}
	/* a frame not staged is taken whole the next time */
	if (!staged)
		wlr->fullPaint = TRUE;
	wlr->frameFull = FALSE;
	region16_clear(&wlr->frameDamage);

	/* the buffer is copied: the compositor may fill it again while the clients encode */
	wlroots_capture_next(wlr);

	if (!staged || region16_is_empty(&wlr->backPending))
		return;

	/* the clients are done with the surface's frame: the staged rectangles go into it, and only
	 * they */
	const UINT64 waitStart = winpr_GetTickCount64NS();
	shadow_subsystem_frame_wait(&wlr->common);
	const UINT64 waited = winpr_GetTickCount64NS() - waitStart;
	EnterCriticalSection(&surface->lock);
	UINT32 count = 0;
	const RECTANGLE_16* rects = region16_rects(&wlr->backPending, &count);
	for (UINT32 i = 0; i < count; i++)
	{
		const RECTANGLE_16* r = &rects[i];
		const UINT32 right = MIN(r->right, surface->width);
		const UINT32 bottom = MIN(r->bottom, surface->height);
		for (UINT32 y = r->top; (y < bottom) && (r->left < right); y++)
		{
			const size_t at = 1ull * y * surface->scanline + 4ull * r->left;
			memcpy(&surface->data[at], &wlr->back[at], 4ull * (right - r->left));
		}
	}
	if (!region16_copy(&surface->invalidRegion, &wlr->backPending))
		WLog_ERR(TAG, "cannot mark the changed region");
	LeaveCriticalSection(&surface->lock);
	region16_clear(&wlr->backPending);

	if (ArrayList_Count(server->clients) > 0)
	{
		wlr->common.captureStartNs = captureStart;
		wlr->common.captureNs = winpr_GetTickCount64NS() - captureStart - waited;
		/* the next frame is copied while they encode this one */
		shadow_subsystem_frame_publish(&wlr->common);
	}
}

static void wlroots_frame_transform(void* data,
                                    WINPR_ATTR_UNUSED struct ext_image_copy_capture_frame_v1* frame,
                                    uint32_t transform)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);

	if ((transform != WL_OUTPUT_TRANSFORM_NORMAL) && !wlr->transformWarned)
	{
		WLog_WARN(TAG, "the output's transform %" PRIu32 " is not undone: the picture is turned",
		          transform);
		wlr->transformWarned = TRUE;
	}
}

static void wlroots_frame_damage(void* data,
                                 WINPR_ATTR_UNUSED struct ext_image_copy_capture_frame_v1* frame,
                                 int32_t x, int32_t y, int32_t width, int32_t height)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);

	/* the buffer's coordinates, kept within it */
	const INT64 left = MAX(x, 0);
	const INT64 top = MAX(y, 0);
	const INT64 right = MIN((INT64)x + width, (INT64)wlr->bufferWidth);
	const INT64 bottom = MIN((INT64)y + height, (INT64)wlr->bufferHeight);
	if ((right <= left) || (bottom <= top))
		return;
	const RECTANGLE_16 rect = { (UINT16)left, (UINT16)top, (UINT16)right, (UINT16)bottom };
	if (!region16_union_rect(&wlr->frameDamage, &wlr->frameDamage, &rect))
	{
		/* the whole frame then */
		WLog_ERR(TAG, "cannot keep the frame's damage");
		wlr->frameFull = TRUE;
	}
}

static void wlroots_frame_presentation_time(
    WINPR_ATTR_UNUSED void* data, WINPR_ATTR_UNUSED struct ext_image_copy_capture_frame_v1* frame,
    WINPR_ATTR_UNUSED uint32_t tvSecHi, WINPR_ATTR_UNUSED uint32_t tvSecLo,
    WINPR_ATTR_UNUSED uint32_t tvNsec)
{
}

static void wlroots_frame_ready(void* data, struct ext_image_copy_capture_frame_v1* frame)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);

	ext_image_copy_capture_frame_v1_destroy(frame);
	wlr->frame = nullptr;
	wlroots_on_frame(wlr);
}

static void wlroots_frame_failed(void* data, struct ext_image_copy_capture_frame_v1* frame,
                                 uint32_t reason)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);

	ext_image_copy_capture_frame_v1_destroy(frame);
	wlr->frame = nullptr;
	/* what the buffer holds is undefined now */
	wlr->fullPaint = TRUE;
	wlr->frameFull = FALSE;
	region16_clear(&wlr->frameDamage);

	switch (reason)
	{
		case EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS:
			/* new constraints follow, then done(), which makes a new buffer and asks again */
			WLog_INFO(TAG, "the capture's buffer constraints changed");
			break;
		case EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED:
			/* the session's stopped() follows */
			WLog_WARN(TAG, "the capture session stopped");
			break;
		default:
			WLog_WARN(TAG, "a frame failed (%" PRIu32 "), asking again", reason);
			wlroots_capture_next(wlr);
			break;
	}
}

static const struct ext_image_copy_capture_frame_v1_listener wlroots_frame_listener = {
	.transform = wlroots_frame_transform,
	.damage = wlroots_frame_damage,
	.presentation_time = wlroots_frame_presentation_time,
	.ready = wlroots_frame_ready,
	.failed = wlroots_frame_failed,
};

/* ------------------------------------------------------------------------ */
/* the capture session: the buffer's constraints                            */
/* ------------------------------------------------------------------------ */

static void
wlroots_session_buffer_size(void* data,
                            WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                            uint32_t width, uint32_t height)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	wlr->constraintWidth = width;
	wlr->constraintHeight = height;
}

static void
wlroots_session_shm_format(void* data,
                           WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                           uint32_t format)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);

	/* both have the B, G, R, x layout of the surface; XRGB first, its alpha means nothing */
	if (format == WL_SHM_FORMAT_XRGB8888)
	{
		wlr->constraintShmFormat = format;
		wlr->constraintUsable = TRUE;
	}
	else if ((format == WL_SHM_FORMAT_ARGB8888) &&
	         (!wlr->constraintUsable || (wlr->constraintShmFormat != WL_SHM_FORMAT_XRGB8888)))
	{
		wlr->constraintShmFormat = format;
		wlr->constraintUsable = TRUE;
	}
}

static void
wlroots_session_dmabuf_device(WINPR_ATTR_UNUSED void* data,
                              WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                              WINPR_ATTR_UNUSED struct wl_array* device)
{
	/* shared memory only */
}

static void
wlroots_session_dmabuf_format(WINPR_ATTR_UNUSED void* data,
                              WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                              WINPR_ATTR_UNUSED uint32_t format,
                              WINPR_ATTR_UNUSED struct wl_array* modifiers)
{
}

static void
wlroots_session_done(void* data,
                     WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);

	if (!wlr->constraintUsable)
	{
		if (!wlr->noFormat)
			WLog_ERR(TAG, "the compositor offers no XRGB8888 or ARGB8888 shared memory buffer "
			              "for the capture");
		wlr->noFormat = TRUE;
		return;
	}
	wlr->noFormat = FALSE;

	if (!wlr->buffer || (wlr->bufferWidth != wlr->constraintWidth) ||
	    (wlr->bufferHeight != wlr->constraintHeight) ||
	    (wlr->bufferShmFormat != wlr->constraintShmFormat))
	{
		/* a frame still out has the old buffer: the compositor fails it anyway */
		if (wlr->frame)
			ext_image_copy_capture_frame_v1_destroy(wlr->frame);
		wlr->frame = nullptr;
		if (!wlroots_buffer_alloc(wlr, wlr->constraintWidth, wlr->constraintHeight,
		                          wlr->constraintShmFormat))
		{
			wlr->noFormat = TRUE;
			return;
		}
	}
	wlr->constraintsDone = TRUE;
	/* the constraints come again from scratch, ending with done() */
	wlr->constraintUsable = FALSE;

	wlroots_desktop_changed(wlr);
	wlroots_capture_next(wlr);
}

static void wlroots_session_stopped(void* data, struct ext_image_copy_capture_session_v1* session)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);

	WLog_ERR(TAG, "the compositor stopped the capture (the output went away?)");
	if (wlr->frame)
		ext_image_copy_capture_frame_v1_destroy(wlr->frame);
	wlr->frame = nullptr;
	ext_image_copy_capture_session_v1_destroy(session);
	wlr->session = nullptr;
	wlr->closed = TRUE;
}

static const struct ext_image_copy_capture_session_v1_listener wlroots_session_listener = {
	.buffer_size = wlroots_session_buffer_size,
	.shm_format = wlroots_session_shm_format,
	.dmabuf_device = wlroots_session_dmabuf_device,
	.dmabuf_format = wlroots_session_dmabuf_format,
	.done = wlroots_session_done,
	.stopped = wlroots_session_stopped,
};

/* ------------------------------------------------------------------------ */
/* the output                                                                */
/* ------------------------------------------------------------------------ */

static void wlroots_output_geometry(void* data, WINPR_ATTR_UNUSED struct wl_output* output,
                                    WINPR_ATTR_UNUSED int32_t x, WINPR_ATTR_UNUSED int32_t y,
                                    WINPR_ATTR_UNUSED int32_t physicalWidth,
                                    WINPR_ATTR_UNUSED int32_t physicalHeight,
                                    WINPR_ATTR_UNUSED int32_t subpixel,
                                    WINPR_ATTR_UNUSED const char* make,
                                    WINPR_ATTR_UNUSED const char* model, int32_t transform)
{
	wlrootsOutputInfo* info = (wlrootsOutputInfo*)data;
	WINPR_ASSERT(info);
	info->transform = (UINT32)MAX(transform, 0);
}

static void wlroots_output_mode(void* data, WINPR_ATTR_UNUSED struct wl_output* output,
                                uint32_t flags, int32_t width, int32_t height,
                                WINPR_ATTR_UNUSED int32_t refresh)
{
	wlrootsOutputInfo* info = (wlrootsOutputInfo*)data;
	WINPR_ASSERT(info);
	if ((flags & WL_OUTPUT_MODE_CURRENT) == 0)
		return;
	info->width = width;
	info->height = height;
}

static void wlroots_output_done(WINPR_ATTR_UNUSED void* data,
                                WINPR_ATTR_UNUSED struct wl_output* output)
{
}

static void wlroots_output_scale(WINPR_ATTR_UNUSED void* data,
                                 WINPR_ATTR_UNUSED struct wl_output* output,
                                 WINPR_ATTR_UNUSED int32_t factor)
{
}

static void wlroots_output_name(void* data, WINPR_ATTR_UNUSED struct wl_output* output,
                                const char* name)
{
	wlrootsOutputInfo* info = (wlrootsOutputInfo*)data;
	WINPR_ASSERT(info);
	(void)_snprintf(info->name, sizeof(info->name), "%s", name ? name : "");
}

static void wlroots_output_description(WINPR_ATTR_UNUSED void* data,
                                       WINPR_ATTR_UNUSED struct wl_output* output,
                                       WINPR_ATTR_UNUSED const char* description)
{
}

static const struct wl_output_listener wlroots_output_listener = {
	.geometry = wlroots_output_geometry,
	.mode = wlroots_output_mode,
	.done = wlroots_output_done,
	.scale = wlroots_output_scale,
	.name = wlroots_output_name,
	.description = wlroots_output_description,
};

/* ------------------------------------------------------------------------ */
/* the compositor                                                            */
/* ------------------------------------------------------------------------ */

static void wlroots_registry_global(void* data, struct wl_registry* registry, uint32_t name,
                                    const char* interface, uint32_t version)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(interface);

	if (strcmp(interface, wl_shm_interface.name) == 0)
	{
		if (!wlr->shm)
			wlr->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	}
	else if (strcmp(interface, wl_seat_interface.name) == 0)
	{
		if (!wlr->seat)
			wlr->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
	}
	else if (strcmp(interface, wl_output_interface.name) == 0)
	{
		/* the first output is the desktop; version 4 has its name, for the log */
		if (!wlr->output)
		{
			wlr->output = wl_registry_bind(registry, name, &wl_output_interface,
			                               MIN(version, WLROOTS_OUTPUT_VERSION));
			if (wlr->output)
				(void)wl_output_add_listener(wlr->output, &wlroots_output_listener,
				                             &wlr->outputInfo);
		}
	}
	else if (strcmp(interface, ext_output_image_capture_source_manager_v1_interface.name) == 0)
	{
		if (!wlr->sourceManager)
			wlr->sourceManager = wl_registry_bind(
			    registry, name, &ext_output_image_capture_source_manager_v1_interface, 1);
	}
	else if (strcmp(interface, ext_image_copy_capture_manager_v1_interface.name) == 0)
	{
		wlr->copyManagerOffered = version;
		if (!wlr->copyManager)
			wlr->copyManager =
			    wl_registry_bind(registry, name, &ext_image_copy_capture_manager_v1_interface, 1);
	}
	else if (strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name) == 0)
	{
		wlr->pointerManagerOffered = version;
		if (!wlr->pointerManager)
		{
			wlr->pointerManagerVersion = MIN(version, WLROOTS_POINTER_VERSION);
			wlr->pointerManager =
			    wl_registry_bind(registry, name, &zwlr_virtual_pointer_manager_v1_interface,
			                     wlr->pointerManagerVersion);
		}
	}
	else if (strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name) == 0)
	{
		wlr->keyboardManagerOffered = version;
		if (!wlr->keyboardManager)
			wlr->keyboardManager =
			    wl_registry_bind(registry, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
	}
}

static void wlroots_registry_global_remove(WINPR_ATTR_UNUSED void* data,
                                           WINPR_ATTR_UNUSED struct wl_registry* registry,
                                           WINPR_ATTR_UNUSED uint32_t name)
{
}

static const struct wl_registry_listener wlroots_registry_listener = {
	.global = wlroots_registry_global,
	.global_remove = wlroots_registry_global_remove,
};

/* Reads and dispatches what the compositor sent, without blocking: the subsystem thread only */
WINPR_ATTR_NODISCARD
static BOOL wlroots_dispatch(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->display);

	while (wl_display_prepare_read(wlr->display) != 0)
	{
		if (wl_display_dispatch_pending(wlr->display) < 0)
			break;
	}
	(void)wl_display_flush(wlr->display);
	struct pollfd pfd = { .fd = wl_display_get_fd(wlr->display), .events = POLLIN, .revents = 0 };
	if ((poll(&pfd, 1, 0) > 0) && (pfd.revents & POLLIN))
		(void)wl_display_read_events(wlr->display);
	else
		wl_display_cancel_read(wlr->display);
	(void)wl_display_dispatch_pending(wlr->display);
	(void)wl_display_flush(wlr->display);
	return wl_display_get_error(wlr->display) == 0;
}

/* ------------------------------------------------------------------------ */
/* input                                                                     */
/* ------------------------------------------------------------------------ */

/* the time of an input event, in ms: the compositor only orders them by it */
WINPR_ATTR_NODISCARD
static uint32_t wlroots_time_ms(void)
{
	return (uint32_t)(winpr_GetTickCount64NS() / 1000000ull);
}

/* The keymap of the virtual keyboard: the system's default layout (XKB_DEFAULT_LAYOUT and the
 * like in the environment, else us), compiled once and sent as a file */
WINPR_ATTR_NODISCARD
static BOOL wlroots_send_keymap(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->keyboard);

	struct xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	if (!ctx)
	{
		WLog_ERR(TAG, "xkb_context_new failed");
		return FALSE;
	}
	const struct xkb_rule_names names = WINPR_C_ARRAY_INIT;
	wlr->keymap = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
	xkb_context_unref(ctx);
	if (!wlr->keymap)
	{
		WLog_ERR(TAG, "cannot compile the default XKB keymap");
		return FALSE;
	}
	wlr->xkbState = xkb_state_new(wlr->keymap);
	if (!wlr->xkbState)
		return FALSE;

	char* text = xkb_keymap_get_as_string(wlr->keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
	if (!text)
		return FALSE;
	const size_t size = strlen(text) + 1;

	char msg[128] = WINPR_C_ARRAY_INIT;
	BOOL rc = FALSE;
	const int fd = memfd_create("freerdp-shadow-wlroots-keymap", MFD_CLOEXEC);
	if (fd < 0)
		WLog_ERR(TAG, "memfd_create failed: %s", winpr_strerror(errno, msg, sizeof(msg)));
	else
	{
		size_t written = 0;
		while (written < size)
		{
			const ssize_t n = write(fd, &text[written], size - written);
			if (n <= 0)
			{
				if ((n < 0) && (errno == EINTR))
					continue;
				break;
			}
			written += (size_t)n;
		}
		if (written == size)
		{
			zwp_virtual_keyboard_v1_keymap(wlr->keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd,
			                               (uint32_t)size);
			rc = TRUE;
		}
		else
			WLog_ERR(TAG, "cannot write the keymap: %s", winpr_strerror(errno, msg, sizeof(msg)));
		(void)close(fd);
	}
	free(text);
	return rc;
}

/* under inputLock: the modifiers as the keymap has them now. The compositor does not derive them
 * from a virtual keyboard's keys: the client sends them, as a real wl_keyboard would. */
static void wlroots_send_modifiers(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->keyboard);
	WINPR_ASSERT(wlr->xkbState);

	zwp_virtual_keyboard_v1_modifiers(
	    wlr->keyboard, xkb_state_serialize_mods(wlr->xkbState, XKB_STATE_MODS_DEPRESSED),
	    xkb_state_serialize_mods(wlr->xkbState, XKB_STATE_MODS_LATCHED),
	    xkb_state_serialize_mods(wlr->xkbState, XKB_STATE_MODS_LOCKED),
	    xkb_state_serialize_layout(wlr->xkbState, XKB_STATE_LAYOUT_EFFECTIVE));
}

/* under inputLock: a key down or up. A key already down is not pressed again: RDP repeats a held
 * key, while the compositor's clients repeat it themselves. */
static void wlroots_key(wlrootsShadowSubsystem* wlr, UINT32 keycode, BOOL down)
{
	WINPR_ASSERT(wlr);

	if (!wlr->keyboard || !wlr->xkbState || (keycode >= WLROOTS_SHADOW_MAX_KEYS))
		return;
	const BYTE bit = (BYTE)(1u << (keycode % 8));
	BYTE* held = &wlr->keysDown[keycode / 8];
	if (((*held & bit) != 0) == down)
		return;
	if (down)
		*held |= bit;
	else
		*held &= (BYTE)~bit;

	zwp_virtual_keyboard_v1_key(wlr->keyboard, wlroots_time_ms(), keycode,
	                            down ? WL_KEYBOARD_KEY_STATE_PRESSED
	                                 : WL_KEYBOARD_KEY_STATE_RELEASED);
	if (xkb_state_update_key(wlr->xkbState, keycode + WLROOTS_XKB_OFFSET,
	                         down ? XKB_KEY_DOWN : XKB_KEY_UP) != 0)
		wlroots_send_modifiers(wlr);
}

/* under inputLock: every key still down goes up (the client lost its focus, or left) */
static void wlroots_keys_release(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	for (UINT32 keycode = 0; keycode < WLROOTS_SHADOW_MAX_KEYS; keycode++)
	{
		if ((wlr->keysDown[keycode / 8] & (1u << (keycode % 8))) != 0)
			wlroots_key(wlr, keycode, FALSE);
	}
}

/* under inputLock: sends what was asked at once, a key should not wait for the next frame */
static void wlroots_input_flush(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	if (wlr->display)
		(void)wl_display_flush(wlr->display);
}

/* The client's focus came back: the keys it held are up, and its lock keys are the session's */
WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_input_synchronize_event(rdpShadowSubsystem* subsystem,
                                                   rdpShadowClient* client, UINT32 flags)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr || !client)
		return FALSE;

	EnterCriticalSection(&wlr->inputLock);
	if (wlr->keyboard && wlr->xkbState)
	{
		wlroots_keys_release(wlr);

		const xkb_mod_index_t caps = xkb_keymap_mod_get_index(wlr->keymap, XKB_MOD_NAME_CAPS);
		const xkb_mod_index_t num = xkb_keymap_mod_get_index(wlr->keymap, XKB_MOD_NAME_MOD2);
		xkb_mod_mask_t locked = xkb_state_serialize_mods(wlr->xkbState, XKB_STATE_MODS_LOCKED);
		if (caps != XKB_MOD_INVALID)
		{
			if (flags & KBD_SYNC_CAPS_LOCK)
				locked |= (1u << caps);
			else
				locked &= ~(1u << caps);
		}
		if (num != XKB_MOD_INVALID)
		{
			if (flags & KBD_SYNC_NUM_LOCK)
				locked |= (1u << num);
			else
				locked &= ~(1u << num);
		}
		(void)xkb_state_update_mask(
		    wlr->xkbState, xkb_state_serialize_mods(wlr->xkbState, XKB_STATE_MODS_DEPRESSED),
		    xkb_state_serialize_mods(wlr->xkbState, XKB_STATE_MODS_LATCHED), locked, 0, 0,
		    xkb_state_serialize_layout(wlr->xkbState, XKB_STATE_LAYOUT_LOCKED));
		wlroots_send_modifiers(wlr);
		wlroots_input_flush(wlr);
	}
	LeaveCriticalSection(&wlr->inputLock);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_input_keyboard_event(rdpShadowSubsystem* subsystem,
                                                rdpShadowClient* client, UINT16 flags, UINT8 code)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr || !client)
		return FALSE;

	DWORD scancode = code;
	if (flags & KBD_FLAGS_EXTENDED)
		scancode |= KBDEXT;

	DWORD vkcode = GetVirtualKeyCodeFromVirtualScanCode(scancode, WINPR_KBD_TYPE_IBM_ENHANCED);
	if (flags & KBD_FLAGS_EXTENDED)
		vkcode |= KBDEXT;
	/* WinPR's evdev table is indexed by the Linux input codes the virtual keyboard takes */
	const DWORD keycode = GetKeycodeFromVirtualKeyCode(vkcode, WINPR_KEYCODE_TYPE_EVDEV);
	if (keycode == 0)
	{
		WLog_DBG(TAG, "no key for scancode 0x%04" PRIx32, scancode);
		return TRUE;
	}

	/* a key is pressed unless the release flag is set (KBD_FLAGS_DOWN marks a repeat) */
	const BOOL down = (flags & KBD_FLAGS_RELEASE) == 0;

	EnterCriticalSection(&wlr->inputLock);
	if (wlr->keyboard)
	{
		wlroots_key(wlr, keycode, down);
		wlroots_input_flush(wlr);
	}
	LeaveCriticalSection(&wlr->inputLock);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_input_unicode_keyboard_event(rdpShadowSubsystem* subsystem,
                                                        rdpShadowClient* client, UINT16 flags,
                                                        UINT16 code)
{
	if (!subsystem || !client)
		return FALSE;

	/* the virtual keyboard sends key codes only; typing a character needs a key in the keymap */
	WLog_DBG(TAG, "unicode key U+%04" PRIX16 " (flags 0x%04" PRIx16 ") not supported", code, flags);
	return TRUE;
}

/* under inputLock: the position over the output, which the pointer is bound to */
static void wlroots_pointer_move(wlrootsShadowSubsystem* wlr, UINT16 x, UINT16 y)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->pointer);

	if ((wlr->width == 0) || (wlr->height == 0))
		return;
	const UINT32 px = MIN((UINT32)x, wlr->width - 1);
	const UINT32 py = MIN((UINT32)y, wlr->height - 1);
	zwlr_virtual_pointer_v1_motion_absolute(wlr->pointer, wlroots_time_ms(), px, py, wlr->width,
	                                        wlr->height);
	zwlr_virtual_pointer_v1_frame(wlr->pointer);
}

/* under inputLock */
static void wlroots_pointer_button(wlrootsShadowSubsystem* wlr, uint32_t button, BOOL down)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->pointer);

	zwlr_virtual_pointer_v1_button(wlr->pointer, wlroots_time_ms(), button,
	                               down ? WL_POINTER_BUTTON_STATE_PRESSED
	                                    : WL_POINTER_BUTTON_STATE_RELEASED);
	zwlr_virtual_pointer_v1_frame(wlr->pointer);
}

/* under inputLock. RDP: 120 a notch, positive turns away from the user (up) or to the right;
 * Wayland: positive scrolls down or to the right, WLROOTS_WHEEL_STEP a notch. The wheel does
 * not move the pointer: the scroll goes to the surface under it. */
static void wlroots_pointer_wheel(wlrootsShadowSubsystem* wlr, UINT16 flags, BOOL horizontal)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->pointer);

	INT32 value = flags & 0xFF;
	if (flags & PTR_FLAGS_WHEEL_NEGATIVE)
		value -= 0x100;
	if (!horizontal)
		value = -value;
	if (value == 0)
		return;

	const uint32_t axis =
	    horizontal ? WL_POINTER_AXIS_HORIZONTAL_SCROLL : WL_POINTER_AXIS_VERTICAL_SCROLL;
	const wl_fixed_t amount =
	    wl_fixed_from_double((double)value * WLROOTS_WHEEL_STEP / WLROOTS_WHEEL_NOTCH);
	const uint32_t time = wlroots_time_ms();
	zwlr_virtual_pointer_v1_axis_source(wlr->pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
	/* whole notches as such, a high resolution wheel's parts of one without */
	if ((value % WLROOTS_WHEEL_NOTCH) == 0)
		zwlr_virtual_pointer_v1_axis_discrete(wlr->pointer, time, axis, amount,
		                                      value / WLROOTS_WHEEL_NOTCH);
	else
		zwlr_virtual_pointer_v1_axis(wlr->pointer, time, axis, amount);
	zwlr_virtual_pointer_v1_frame(wlr->pointer);
}

WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_input_mouse_event(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                             UINT16 flags, UINT16 x, UINT16 y)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr || !client)
		return FALSE;

	EnterCriticalSection(&wlr->inputLock);
	if (wlr->pointer)
	{
		if (flags & PTR_FLAGS_WHEEL)
			wlroots_pointer_wheel(wlr, flags, FALSE);
		else if (flags & PTR_FLAGS_HWHEEL)
			wlroots_pointer_wheel(wlr, flags, TRUE);
		else
		{
			/* button events carry the position too */
			wlroots_pointer_move(wlr, x, y);

			const BOOL down = (flags & PTR_FLAGS_DOWN) != 0;
			if (flags & PTR_FLAGS_BUTTON1)
				wlroots_pointer_button(wlr, BTN_LEFT, down);
			else if (flags & PTR_FLAGS_BUTTON2)
				wlroots_pointer_button(wlr, BTN_RIGHT, down);
			else if (flags & PTR_FLAGS_BUTTON3)
				wlroots_pointer_button(wlr, BTN_MIDDLE, down);
		}
		wlroots_input_flush(wlr);
	}
	LeaveCriticalSection(&wlr->inputLock);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_input_extended_mouse_event(rdpShadowSubsystem* subsystem,
                                                      rdpShadowClient* client, UINT16 flags,
                                                      UINT16 x, UINT16 y)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr || !client)
		return FALSE;

	EnterCriticalSection(&wlr->inputLock);
	if (wlr->pointer)
	{
		wlroots_pointer_move(wlr, x, y);

		const BOOL down = (flags & PTR_XFLAGS_DOWN) != 0;
		if ((flags & PTR_XFLAGS_BUTTON1) != 0)
			wlroots_pointer_button(wlr, BTN_SIDE, down);
		else if ((flags & PTR_XFLAGS_BUTTON2) != 0)
			wlroots_pointer_button(wlr, BTN_EXTRA, down);
		wlroots_input_flush(wlr);
	}
	LeaveCriticalSection(&wlr->inputLock);
	return TRUE;
}

/* ------------------------------------------------------------------------ */
/* login                                                                     */
/* ------------------------------------------------------------------------ */

#ifdef WITH_PAM
typedef struct
{
	const char* user;
	const char* password;
} WLROOTS_SHADOW_PAM_DATA;

WINPR_ATTR_NODISCARD
static int wlroots_shadow_pam_conv(int num_msg, const struct pam_message** msg,
                                   struct pam_response** resp, void* appdata_ptr)
{
	const WLROOTS_SHADOW_PAM_DATA* data = (const WLROOTS_SHADOW_PAM_DATA*)appdata_ptr;

	if ((num_msg <= 0) || !msg || !resp || !data)
		return PAM_CONV_ERR;

	struct pam_response* response = calloc((size_t)num_msg, sizeof(struct pam_response));
	if (!response)
		return PAM_BUF_ERR;

	for (int index = 0; index < num_msg; index++)
	{
		const char* answer = nullptr;
		switch (msg[index]->msg_style)
		{
			case PAM_PROMPT_ECHO_ON:
				answer = data->user;
				break;
			case PAM_PROMPT_ECHO_OFF:
				answer = data->password;
				break;
			default:
				continue;
		}

		response[index].resp = _strdup(answer);
		if (!response[index].resp)
		{
			for (int x = 0; x < index; x++)
				free(response[x].resp);
			free(response);
			return PAM_BUF_ERR;
		}
	}

	*resp = response;
	return PAM_SUCCESS;
}

/* The session shared belongs to the user running the server: only that user may log in, with
 * the password of their account (as kwin_shadow_pam_authenticate) */
WINPR_ATTR_NODISCARD
static int wlroots_shadow_pam_authenticate(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                                           WINPR_ATTR_UNUSED rdpShadowClient* client,
                                           const char* user, WINPR_ATTR_UNUSED const char* domain,
                                           const char* password)
{
	if (!user || !password)
		return -1;

	struct passwd pbuffer = WINPR_C_ARRAY_INIT;
	struct passwd* owner = nullptr;

	/* -1 means no fixed limit: the usual size */
	long buflen = sysconf(_SC_GETPW_R_SIZE_MAX);
	if (buflen <= 0)
		buflen = 16384;
	char* buf = calloc((size_t)buflen, sizeof(char));
	if (!buf)
	{
		WLog_ERR(TAG, "login as '%s' refused: no memory for the session's account", user);
		return -1;
	}
	const int rc = getpwuid_r(getuid(), &pbuffer, buf, (size_t)buflen, &owner);
	if (rc != 0)
	{
		char msg[128] = WINPR_C_ARRAY_INIT;
		WLog_ERR(TAG, "login as '%s' refused: the session's account: %s", user,
		         winpr_strerror(rc, msg, sizeof(msg)));
		free(buf);
		return -1;
	}
	if (!owner || !owner->pw_name || (strcmp(owner->pw_name, user) != 0))
	{
		WLog_ERR(TAG, "login as '%s' refused: this session belongs to '%s'", user,
		         (owner && owner->pw_name) ? owner->pw_name : "?");
		free(buf);
		return -1;
	}

	WLROOTS_SHADOW_PAM_DATA data = { .user = user, .password = password };
	const struct pam_conv conv = { .conv = wlroots_shadow_pam_conv, .appdata_ptr = &data };
	pam_handle_t* handle = nullptr;

	/* a service of our own if the system has one, else the console login's */
	const char* service =
	    winpr_PathFileExists("/etc/pam.d/freerdp-shadow") ? "freerdp-shadow" : "login";
	int status = pam_start(service, user, &conv, &handle);
	if (status != PAM_SUCCESS)
	{
		WLog_ERR(TAG, "pam_start(%s) failure: %s", service, pam_strerror(handle, status));
		free(buf);
		return -1;
	}

	status = pam_authenticate(handle, 0);
	if (status == PAM_SUCCESS)
		status = pam_acct_mgmt(handle, 0);
	if (status != PAM_SUCCESS)
		WLog_ERR(TAG, "login as '%s' failed: %s", user, pam_strerror(handle, status));

	pam_end(handle, status);
	free(buf);
	return (status == PAM_SUCCESS) ? 1 : -1;
}
#endif

/* ------------------------------------------------------------------------ */
/* the subsystem                                                             */
/* ------------------------------------------------------------------------ */

/* the surface goes out whole, and the clients hide their pointer again: a client that activates
 * asks for this (shadow_client_activate), after its connect */
static void wlroots_shadow_refresh(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	wlroots_cursor_hide(wlr);

	rdpShadowServer* server = wlr->common.server;
	rdpShadowSurface* surface = server ? server->surface : nullptr;
	if (!surface)
		return;

	/* the compositor sends a frame only once something changes: send the surface again, once
	 * the clients took the frame out */
	shadow_subsystem_frame_wait(&wlr->common);
	EnterCriticalSection(&surface->lock);
	const RECTANGLE_16 all = { 0, 0, (UINT16)surface->width, (UINT16)surface->height };
	if (!region16_union_rect(&surface->invalidRegion, &surface->invalidRegion, &all))
		WLog_ERR(TAG, "cannot mark the screen changed");
	LeaveCriticalSection(&surface->lock);

	if (ArrayList_Count(server->clients) > 0)
	{
		/* the same picture again, no capture */
		wlr->common.captureStartNs = 0;
		wlr->common.captureNs = 0;
		shadow_subsystem_frame_update(&wlr->common);
	}

	EnterCriticalSection(&surface->lock);
	region16_clear(&surface->invalidRegion);
	LeaveCriticalSection(&surface->lock);
}

static DWORD WINAPI wlroots_shadow_subsystem_thread(LPVOID arg)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)arg;
	WINPR_ASSERT(wlr);

	wMessagePipe* MsgPipe = wlr->common.MsgPipe;
	HANDLE events[3] = WINPR_C_ARRAY_INIT;
	DWORD count = 0;

	HANDLE wlEvent = CreateFileDescriptorEventA(nullptr, FALSE, FALSE,
	                                            wl_display_get_fd(wlr->display), WINPR_FD_READ);
	if (!wlEvent)
	{
		WLog_ERR(TAG, "cannot wait on the compositor's connection");
		goto out;
	}

	events[count++] = wlr->stopEvent;
	events[count++] = MessageQueue_Event(MsgPipe->In);
	events[count++] = wlEvent;

	/* the first frame: the compositor sends it at once, the whole output */
	wlroots_capture_start(wlr);
	(void)wl_display_flush(wlr->display);

	while (1)
	{
		DWORD timeout = 1000;
		if (wlr->captureDueMs > 0)
		{
			const UINT64 now = GetTickCount64();
			timeout = (wlr->captureDueMs > now) ? (DWORD)(wlr->captureDueMs - now) : 0;
		}
		const DWORD status = WaitForMultipleObjects(count, events, FALSE, timeout);
		if ((status == WAIT_FAILED) || (WaitForSingleObject(wlr->stopEvent, 0) == WAIT_OBJECT_0))
			break;

		if (!wlroots_dispatch(wlr))
		{
			if (!wlr->closed)
				WLog_ERR(TAG, "the Wayland connection to the compositor broke (error %d)",
				         wl_display_get_error(wlr->display));
			wlr->closed = TRUE;
		}
		if (wlr->closed && !wlr->closedLogged)
		{
			/* the compositor ended the capture (it is ending, or the output went away): the
			 * server ends, as KWin's does when its cast closes */
			WLog_WARN(TAG, "the compositor ended the capture: the server ends");
			wlr->closedLogged = TRUE;
			if (wlr->common.server)
				(void)SetEvent(wlr->common.server->StopEvent);
		}

		/* the frame rate's wait is over */
		if ((wlr->captureDueMs > 0) && (GetTickCount64() >= wlr->captureDueMs))
			wlroots_capture_start(wlr);

		wMessage message = WINPR_C_ARRAY_INIT;
		while (MessageQueue_Peek(MsgPipe->In, &message, TRUE))
		{
			if (message.id == WMQ_QUIT)
				goto out;
			if (message.id == SHADOW_MSG_IN_REFRESH_REQUEST_ID)
				wlroots_shadow_refresh(wlr);
			else
				WLog_ERR(TAG, "Unknown message id: %" PRIu32 "", message.id);
			if (message.Free)
				message.Free(&message);
		}
		(void)wl_display_flush(wlr->display);
	}

out:
	if (wlEvent)
		(void)CloseHandle(wlEvent);
	ExitThread(0);
	return 0;
}

WINPR_ATTR_NODISCARD
static int wlroots_shadow_subsystem_init(rdpShadowSubsystem* subsystem)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);

	/* what the clients see of this host (General Capability Set) */
	WINPR_ASSERT(subsystem->server);
	if (!freerdp_settings_set_uint32(subsystem->server->settings, FreeRDP_OsMajorType,
	                                 OSMAJORTYPE_UNIX) ||
	    !freerdp_settings_set_uint32(subsystem->server->settings, FreeRDP_OsMinorType,
	                                 OSMINORTYPE_NATIVE_WAYLAND))
		return -1;

	/* WAYLAND_DISPLAY in XDG_RUNTIME_DIR: the session's compositor */
	wlr->display = wl_display_connect(nullptr);
	if (!wlr->display)
	{
		WLog_INFO(TAG, "no Wayland display to connect to: not a wlroots session");
		return -1;
	}
	wlr->registry = wl_display_get_registry(wlr->display);
	if (!wlr->registry ||
	    (wl_registry_add_listener(wlr->registry, &wlroots_registry_listener, wlr) != 0) ||
	    (wl_display_roundtrip(wlr->display) < 0))
	{
		WLog_ERR(TAG, "cannot read the compositor's globals");
		return -1;
	}
	/* the events of the output just bound: its name and mode */
	if (wl_display_roundtrip(wlr->display) < 0)
	{
		WLog_ERR(TAG, "cannot read the compositor's output");
		return -1;
	}
	WLog_INFO(TAG,
	          "the compositor offers ext_image_copy_capture_manager_v1 v%" PRIu32
	          ", zwlr_virtual_pointer_manager_v1 v%" PRIu32
	          ", zwp_virtual_keyboard_manager_v1 v%" PRIu32 " (0: none)",
	          wlr->copyManagerOffered, wlr->pointerManagerOffered, wlr->keyboardManagerOffered);
	if (!wlr->shm || !wlr->output || !wlr->sourceManager || !wlr->copyManager)
	{
		/* another compositor (KWin, Mutter), or a wlroots before 0.19 (sway 1.11) */
		WLog_INFO(TAG, "not a wlroots session that lets this server capture its output: no%s%s%s%s",
		          wlr->shm ? "" : " wl_shm", wlr->output ? "" : " wl_output",
		          wlr->sourceManager ? "" : " ext_output_image_capture_source_manager_v1",
		          wlr->copyManager ? "" : " ext_image_copy_capture_manager_v1");
		return -1;
	}

	/* input is optional: without it the desktop is only shown */
	if (wlr->pointerManager)
	{
		if (wlr->pointerManagerVersion >= 2)
			wlr->pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
			    wlr->pointerManager, wlr->seat, wlr->output);
		else
			wlr->pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
			    wlr->pointerManager, wlr->seat);
	}
	if (!wlr->pointer)
		WLog_WARN(TAG, "no zwlr_virtual_pointer_manager_v1: no pointer");
	if (wlr->keyboardManager && wlr->seat)
	{
		wlr->keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
		    wlr->keyboardManager, wlr->seat);
		/* a key before the keymap is a protocol error: no keymap, no keyboard */
		if (wlr->keyboard && !wlroots_send_keymap(wlr))
		{
			zwp_virtual_keyboard_v1_destroy(wlr->keyboard);
			wlr->keyboard = nullptr;
		}
	}
	if (!wlr->keyboard)
		WLog_WARN(TAG, "no zwp_virtual_keyboard_manager_v1 and wl_seat, or no keymap: no keys");

	/* the output's frames, the cursor painted in */
	wlr->source =
	    ext_output_image_capture_source_manager_v1_create_source(wlr->sourceManager, wlr->output);
	if (wlr->source)
		wlr->session = ext_image_copy_capture_manager_v1_create_session(
		    wlr->copyManager, wlr->source, EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS);
	if (!wlr->session || (ext_image_copy_capture_session_v1_add_listener(
	                          wlr->session, &wlroots_session_listener, wlr) != 0))
	{
		WLog_ERR(TAG, "cannot ask the compositor to capture its output");
		return -1;
	}
	/* the buffer's constraints: the size of the surface the server starts with */
	const UINT64 start = GetTickCount64();
	while (!wlr->constraintsDone && !wlr->noFormat && wlr->session)
	{
		if ((GetTickCount64() - start > WLROOTS_CONSTRAINTS_TIMEOUT_MS) ||
		    (wl_display_roundtrip(wlr->display) < 0))
		{
			WLog_ERR(TAG, "the compositor sent no buffer constraints for the capture");
			return -1;
		}
	}
	if (!wlr->constraintsDone || !wlr->session)
		return -1;
	wlroots_set_monitor_size(wlr);

	wlr->audio = shadow_pipewire_audio_new(subsystem);

	/* the cursor is in the frames: the clients get a hidden pointer, which needs
	 * ShowMouseCursor (wlroots_cursor_hide) */
	subsystem->server->ShowMouseCursor = TRUE;

	WLog_INFO(TAG,
	          "sharing the output %s: %" PRIu32 "x%" PRIu32 " (mode %" PRId32 "x%" PRId32
	          "), pointer %s, keys %s, the size fixed",
	          wlr->outputInfo.name[0] ? wlr->outputInfo.name : "?", wlr->width, wlr->height,
	          wlr->outputInfo.width, wlr->outputInfo.height,
	          wlr->pointer ? "through zwlr_virtual_pointer_v1" : "off",
	          wlr->keyboard ? "through zwp_virtual_keyboard_v1" : "off");
	return 1;
}

WINPR_ATTR_NODISCARD
static int wlroots_shadow_subsystem_uninit(rdpShadowSubsystem* subsystem)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr)
		return -1;

	shadow_pipewire_audio_free(wlr->audio);
	wlr->audio = nullptr;

	/* the clients' threads send input on the connection: not while it goes */
	EnterCriticalSection(&wlr->inputLock);
	wlr->capturing = FALSE;
	if (wlr->frame)
		ext_image_copy_capture_frame_v1_destroy(wlr->frame);
	wlr->frame = nullptr;
	if (wlr->session)
		ext_image_copy_capture_session_v1_destroy(wlr->session);
	wlr->session = nullptr;
	if (wlr->source)
		ext_image_capture_source_v1_destroy(wlr->source);
	wlr->source = nullptr;
	wlroots_buffer_free(wlr);
	if (wlr->pointer)
		zwlr_virtual_pointer_v1_destroy(wlr->pointer);
	wlr->pointer = nullptr;
	if (wlr->keyboard)
		zwp_virtual_keyboard_v1_destroy(wlr->keyboard);
	wlr->keyboard = nullptr;
	if (wlr->xkbState)
		xkb_state_unref(wlr->xkbState);
	wlr->xkbState = nullptr;
	if (wlr->keymap)
		xkb_keymap_unref(wlr->keymap);
	wlr->keymap = nullptr;
	memset(wlr->keysDown, 0, sizeof(wlr->keysDown));
	if (wlr->keyboardManager)
		zwp_virtual_keyboard_manager_v1_destroy(wlr->keyboardManager);
	wlr->keyboardManager = nullptr;
	if (wlr->pointerManager)
		zwlr_virtual_pointer_manager_v1_destroy(wlr->pointerManager);
	wlr->pointerManager = nullptr;
	if (wlr->copyManager)
		ext_image_copy_capture_manager_v1_destroy(wlr->copyManager);
	wlr->copyManager = nullptr;
	if (wlr->sourceManager)
		ext_output_image_capture_source_manager_v1_destroy(wlr->sourceManager);
	wlr->sourceManager = nullptr;
	if (wlr->output)
		wl_output_destroy(wlr->output);
	wlr->output = nullptr;
	if (wlr->seat)
		wl_seat_destroy(wlr->seat);
	wlr->seat = nullptr;
	if (wlr->shm)
		wl_shm_destroy(wlr->shm);
	wlr->shm = nullptr;
	if (wlr->registry)
		wl_registry_destroy(wlr->registry);
	wlr->registry = nullptr;
	if (wlr->display)
	{
		(void)wl_display_flush(wlr->display);
		wl_display_disconnect(wlr->display);
	}
	wlr->display = nullptr;
	LeaveCriticalSection(&wlr->inputLock);

	wlr->constraintsDone = FALSE;
	wlr->noFormat = FALSE;
	wlr->closed = FALSE;
	wlr->closedLogged = FALSE;
	return 1;
}

WINPR_ATTR_NODISCARD
static int wlroots_shadow_subsystem_start(rdpShadowSubsystem* subsystem)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr || !wlr->display || !wlr->session)
		return -1;

	(void)ResetEvent(wlr->stopEvent);
	/* the frames are asked for from the thread on */
	wlr->capturing = TRUE;
	wlr->thread = CreateThread(nullptr, 0, wlroots_shadow_subsystem_thread, wlr, 0, nullptr);
	if (!wlr->thread)
	{
		wlr->capturing = FALSE;
		WLog_ERR(TAG, "Failed to create thread");
		return -1;
	}
	return 1;
}

WINPR_ATTR_NODISCARD
static int wlroots_shadow_subsystem_stop(rdpShadowSubsystem* subsystem)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr)
		return -1;

	if (wlr->thread)
	{
		(void)SetEvent(wlr->stopEvent);
		(void)WaitForSingleObject(wlr->thread, INFINITE);
		(void)CloseHandle(wlr->thread);
		wlr->thread = nullptr;
	}
	wlr->capturing = FALSE;
	return 1;
}

WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_client_connect(rdpShadowSubsystem* subsystem,
                                          WINPR_ATTR_UNUSED rdpShadowClient* client)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);

	/* the hidden pointer goes once the client is active: with the refresh it asks for then */
	const LONG clients = InterlockedIncrement(&wlr->clients);
	shadow_pipewire_audio_clients(wlr->audio, WINPR_ASSERTING_INT_CAST(size_t, clients));
	return TRUE;
}

static void wlroots_shadow_client_disconnect(rdpShadowSubsystem* subsystem,
                                             WINPR_ATTR_UNUSED rdpShadowClient* client)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);

	/* no key stays down for a client that left holding it */
	EnterCriticalSection(&wlr->inputLock);
	if (wlr->keyboard)
	{
		wlroots_keys_release(wlr);
		wlroots_input_flush(wlr);
	}
	LeaveCriticalSection(&wlr->inputLock);

	const LONG clients = InterlockedDecrement(&wlr->clients);
	shadow_pipewire_audio_clients(wlr->audio, WINPR_ASSERTING_INT_CAST(size_t, clients));
}

WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_microphone(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                      const AUDIO_FORMAT* format, wStream* samples)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);

	return shadow_pipewire_audio_microphone(wlr->audio, client, format, samples);
}

static void wlroots_shadow_subsystem_free(rdpShadowSubsystem* subsystem)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr)
		return;

	if (wlroots_shadow_subsystem_stop(subsystem) < 0)
		WLog_WARN(TAG, "the subsystem thread did not stop");
	if (wlroots_shadow_subsystem_uninit(subsystem) < 0)
		WLog_WARN(TAG, "the subsystem was not uninitialized");
	DeleteCriticalSection(&wlr->inputLock);
	if (wlr->stopEvent)
		(void)CloseHandle(wlr->stopEvent);
	free(wlr->back);
	region16_uninit(&wlr->backPending);
	region16_uninit(&wlr->frameDamage);
	free(wlr);
}

WINPR_ATTR_NODISCARD
static rdpShadowSubsystem* wlroots_shadow_subsystem_new(void)
{
	wlrootsShadowSubsystem* wlr = calloc(1, sizeof(wlrootsShadowSubsystem));
	if (!wlr)
		return nullptr;
	region16_init(&wlr->backPending);
	region16_init(&wlr->frameDamage);

	if (!InitializeCriticalSectionAndSpinCount(&wlr->inputLock, 4000))
	{
		region16_uninit(&wlr->backPending);
		region16_uninit(&wlr->frameDamage);
		free(wlr);
		return nullptr;
	}

	/* manual reset: WinPR has no auto-reset events, so the thread resets it */
	wlr->stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (!wlr->stopEvent)
	{
		wlroots_shadow_subsystem_free(&wlr->common);
		return nullptr;
	}

	wlr->common.SynchronizeEvent = wlroots_shadow_input_synchronize_event;
	wlr->common.KeyboardEvent = wlroots_shadow_input_keyboard_event;
	wlr->common.UnicodeKeyboardEvent = wlroots_shadow_input_unicode_keyboard_event;
	wlr->common.MouseEvent = wlroots_shadow_input_mouse_event;
	wlr->common.ExtendedMouseEvent = wlroots_shadow_input_extended_mouse_event;
	wlr->common.ClientConnect = wlroots_shadow_client_connect;
	wlr->common.ClientDisconnect = wlroots_shadow_client_disconnect;
	wlr->common.AudinServerReceiveSamples = wlroots_shadow_microphone;
#ifdef WITH_PAM
	wlr->common.Authenticate = wlroots_shadow_pam_authenticate;
#endif
	return &wlr->common;
}

/* ------------------------------------------------------------------------ */
/* the probe                                                                 */
/* ------------------------------------------------------------------------ */

/* what the server's choice of a subsystem needs to know: whether this compositor captures an
 * output for us, and the output's size */
typedef struct
{
	BOOL sourceManager;
	BOOL copyManager;
	struct wl_output* output;
	wlrootsOutputInfo info;
} WLROOTS_PROBE;

static void wlroots_probe_global(void* data, struct wl_registry* registry, uint32_t name,
                                 const char* interface, uint32_t version)
{
	WLROOTS_PROBE* probe = (WLROOTS_PROBE*)data;
	WINPR_ASSERT(probe);
	WINPR_ASSERT(interface);

	if (strcmp(interface, ext_output_image_capture_source_manager_v1_interface.name) == 0)
		probe->sourceManager = TRUE;
	else if (strcmp(interface, ext_image_copy_capture_manager_v1_interface.name) == 0)
		probe->copyManager = TRUE;
	else if ((strcmp(interface, wl_output_interface.name) == 0) && !probe->output)
	{
		probe->output = wl_registry_bind(registry, name, &wl_output_interface,
		                                 MIN(version, WLROOTS_OUTPUT_VERSION));
		if (probe->output)
			(void)wl_output_add_listener(probe->output, &wlroots_output_listener, &probe->info);
	}
}

static const struct wl_registry_listener wlroots_probe_listener = {
	.global = wlroots_probe_global,
	.global_remove = wlroots_registry_global_remove,
};

/* The compositor's first output, when it captures outputs (ext_image_copy_capture_v1): another
 * compositor finds none at once */
WINPR_ATTR_NODISCARD
static UINT32 wlroots_shadow_enum_monitors(MONITOR_DEF* monitors, UINT32 maxMonitors)
{
	if (!monitors || (maxMonitors < 1))
		return 0;

	struct wl_display* display = wl_display_connect(nullptr);
	if (!display)
		return 0;

	UINT32 count = 0;
	WLROOTS_PROBE probe = WINPR_C_ARRAY_INIT;
	struct wl_registry* registry = wl_display_get_registry(display);
	if (registry && (wl_registry_add_listener(registry, &wlroots_probe_listener, &probe) == 0) &&
	    (wl_display_roundtrip(display) >= 0) && (wl_display_roundtrip(display) >= 0) &&
	    probe.sourceManager && probe.copyManager && probe.output)
	{
		/* the mode's size; the capture's buffer has it turned and scaled (0 x 0: not known) */
		const INT32 width = MAX(probe.info.width, 1);
		const INT32 height = MAX(probe.info.height, 1);
		monitors[0] = (MONITOR_DEF){ 0, 0, width - 1, height - 1, 1 };
		count = 1;
	}
	if (probe.output)
		wl_output_destroy(probe.output);
	if (registry)
		wl_registry_destroy(registry);
	wl_display_disconnect(display);
	return count;
}

FREERDP_ENTRY_POINT(WINPR_ATTR_NODISCARD const char* WlrootsShadowSubsystemName(void))
{
	return "wlroots";
}

FREERDP_ENTRY_POINT(
    WINPR_ATTR_NODISCARD int WlrootsShadowSubsystemEntry(RDP_SHADOW_ENTRY_POINTS* pEntryPoints))
{
	WINPR_ASSERT(pEntryPoints);

	pEntryPoints->New = wlroots_shadow_subsystem_new;
	pEntryPoints->Free = wlroots_shadow_subsystem_free;
	pEntryPoints->Init = wlroots_shadow_subsystem_init;
	pEntryPoints->Uninit = wlroots_shadow_subsystem_uninit;
	pEntryPoints->Start = wlroots_shadow_subsystem_start;
	pEntryPoints->Stop = wlroots_shadow_subsystem_stop;
	pEntryPoints->EnumMonitors = wlroots_shadow_enum_monitors;
	return 1;
}
