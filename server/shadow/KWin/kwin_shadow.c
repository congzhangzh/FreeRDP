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

/* The shadow server for a KDE Plasma session, through KWin's own Wayland protocols, the ones
 * KRdp (Plasma's RDP server) uses too. Ported from the author's KWin backend of xrdp's wlup
 * module (Apache-2.0); the PipeWire side is the Mutter subsystem's (mutter_shadow.c).
 *
 *   1. wl_output                                  the output shared: KWin's first
 *   2. zkde_screencast_unstable_v1.stream_output  casts it to a PipeWire node, the cursor as
 *                                                 metadata (the clients draw it)
 *   3. org.kde.KWin.EIS.RemoteDesktop (D-Bus)     keys, pointer and wheel through libei
 *
 * KWin offers zkde_screencast only to clients it trusts: from KWin 6.8 every
 * client that is not sandboxed (Flatpak, Snap); before, programs listed in a desktop file, or
 * all of them with KWIN_WAYLAND_NO_PERMISSION_CHECKS=1 in KWin's environment. Casting also needs
 * KWin to composite with OpenGL: KWin 6.8 does so in software with /dev/udmabuf, older KWin
 * needs a DRM render node.
 *
 * The frames arrive as a PipeWire stream in shared memory, with the damaged regions and the
 * cursor as buffer metadata. One thread reads the Wayland connection and runs the PipeWire loop;
 * the clients' threads send input to libei under a lock.
 */

/* struct ucred (SO_PEERCRED) */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <linux/input-event-codes.h>

#include <wayland-client.h>

#include <spa/param/video/format-utils.h>
#include <spa/param/buffers.h>
#include <spa/buffer/meta.h>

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

#include "dpms-client-protocol.h"
#include "kde-output-device-v2-client-protocol.h"
#include "kde-output-management-v2-client-protocol.h"
#include "zkde-screencast-unstable-v1-client-protocol.h"

#include <systemd/sd-bus.h>

#include "kwin_shadow.h"
#include "../Wayland/wayland_clipboard.h"
#include "../shadow_client.h"
#include "../shadow_layout.h"
#include "../shadow_pam.h"

#define TAG SERVER_TAG("shadow.kwin")

/* zkde_screencast_unstable_v1 pointer mode: the cursor comes as buffer metadata, not painted in */
#define KWIN_POINTER_METADATA 4u

/* the versions bound: the output devices come from the registry, which exists from version 21;
 * custom modes come with kde_output_management_v2 18, and KWin 6.8 takes them only from clients of
 * version 22 or later: the newest version both KWin and the protocol files know is bound, from 18
 * on */
#define KWIN_SCREENCAST_VERSION 6u
#define KWIN_DEVICE_REGISTRY_VERSION 21u
#define KWIN_MANAGEMENT_VERSION 18u

/* how far a custom mode's size may be off the one asked for (KWin's CVT timings, width in steps
 * of 8) */
#define KWIN_MODE_SLACK 8u

/* the refresh rate of a custom mode, mHz */
#define KWIN_CUSTOM_REFRESH 60000

/* the subsystem thread's message: the output's size, wParam x lParam */
#define KWIN_MSG_SIZE 0x10101
/* the subsystem thread's message: the client's monitors, a KWIN_LAYOUT in context */
#define KWIN_MSG_LAYOUT 0x10102
/* nothing to do for it: it wakes the subsystem thread (kwin_input_check) */
#define KWIN_MSG_INPUT_GONE 0x10103
/* a client logged in: the screens are switched on (kwin_wake_screens) */
#define KWIN_MSG_WAKE 0x10104

/* connectToEIS: the kinds of devices asked for, and how long KWin may take to answer */
#define KWIN_EIS_KEYBOARD 1
#define KWIN_EIS_POINTER 2
#define KWIN_INPUT_CALL_TIMEOUT_US 2000000ull

/* what a client's user is told */
#define KWIN_INPUT_LOST_TEXT                                                                  \
	"The desktop does not take the mouse and keyboard right now; the server keeps trying to " \
	"connect them again."
#define KWIN_INPUT_OFF_TEXT                                                                   \
	"You can only watch: this computer's KDE Plasma doesn't accept keys and clicks from the " \
	"server."
/* the input connection lost: how soon it is made again, and when the clients are told */
#define KWIN_INPUT_RETRY_MIN_MS 100u
#define KWIN_INPUT_RETRY_MAX_MS 5000u
#define KWIN_INPUT_TELL_MS 3000u
#define KWIN_INPUT_OFF_MS 10000u

/* xkb's bits of the lock keys (Lock, Mod2) */
#define KWIN_MOD_LOCK (1u << 1)
#define KWIN_MOD_NUM (1u << 4)

/* how long a client that connects waits for the output to take its size, before its first frame */
#define KWIN_SIZE_WAIT_MS 2000u

/* even sizes: the 4:2:0 encoders need them */
#define KWIN_SIDE(side, least) (MIN(MAX((side), (least)), 8192u) & ~1u)

/* how long KWin may take to announce the stream's node, and the stream to get a format */
#define KWIN_STREAM_TIMEOUT_MS 5000u
#define KWIN_FORMAT_TIMEOUT_MS 5000u

/* cursor metadata: position, hot spot and, when the shape changes, a bitmap of up to 384x384 */
#define KWIN_CURSOR_META_SIZE(width, height) \
	(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 4ull * (width) * (height))
#define KWIN_CURSOR_META_MAX 384u

/* the largest pointer sent to the clients */
#define KWIN_CURSOR_MAX 96u

/* how long after a client's own pointer motion the server leaves the pointer position to it */
#define KWIN_CURSOR_QUIET_MS 500u

/* damage rectangles taken from one buffer */
#define KWIN_MAX_DAMAGE 16u

/* "1": a headless session of the session manager, whose outputs follow the clients; else MIRROR */
#define KWIN_HEADLESS_ENV "FREERDP_SHADOW_HEADLESS"

/* MIRROR: wl_output has its name from version 4 */
#define KWIN_OUTPUT_VERSION 4u

/* ------------------------------------------------------------------------ */
/* the cursor                                                                */
/* ------------------------------------------------------------------------ */

static void kwin_cursor_msg_free(UINT32 id, SHADOW_MSG_OUT* msg)
{
	if (msg && (id == SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID))
	{
		SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* shape = (SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE*)msg;
		free(shape->xorMaskData);
		free(shape->andMaskData);
	}
	free(msg);
}

WINPR_ATTR_NODISCARD
static UINT32 kwin_cursor_hash(const BYTE* pixels, UINT32 width, UINT32 height, UINT32 xHot,
                               UINT32 yHot)
{
	WINPR_ASSERT(pixels);

	/* FNV-1a over the size, the hot spot and the pixels */
	UINT32 hash = 2166136261u;
	const UINT32 header[] = { width, height, xHot, yHot };
	const BYTE* parts[] = { (const BYTE*)header, pixels };
	const size_t sizes[] = { sizeof(header), 4ull * width * height };
	for (size_t p = 0; p < ARRAYSIZE(parts); p++)
	{
		for (size_t x = 0; x < sizes[p]; x++)
		{
			hash ^= parts[p][x];
			hash *= 16777619u;
		}
	}
	return hash;
}

static void kwin_cursor_send_shape(kwinShadowSubsystem* kwin, const BYTE* pixels, UINT32 width,
                                   UINT32 height, UINT32 xHot, UINT32 yHot)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(pixels);

	const UINT32 hash = kwin_cursor_hash(pixels, width, height, xHot, yHot);
	if (kwin->cursorKnown && !kwin->cursorResend && (hash == kwin->cursorHash))
		return;

	SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* msg =
	    calloc(1, sizeof(SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE));
	if (!msg)
		return;

	msg->xHot = xHot;
	msg->yHot = yHot;
	msg->width = width;
	msg->height = height;
	/* the bitmaps of the cursor metadata are premultiplied RGBA */
	if (shadow_subsystem_pointer_convert_alpha_pointer_data_to_format(pixels, PIXEL_FORMAT_RGBA32,
	                                                                  TRUE, width, height, msg) < 0)
	{
		free(msg);
		return;
	}

	msg->common.Free = kwin_cursor_msg_free;
	if (shadow_client_boardcast_msg(kwin->common.server, nullptr,
	                                SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID, &msg->common,
	                                nullptr) >= 0)
	{
		kwin->cursorHash = hash;
		kwin->cursorKnown = TRUE;
		kwin->cursorResend = FALSE;
	}
}

static void kwin_cursor_send_position(kwinShadowSubsystem* kwin, INT32 x, INT32 y)
{
	WINPR_ASSERT(kwin);

	if ((x == kwin->cursorX) && (y == kwin->cursorY))
		return;
	kwin->cursorX = x;
	kwin->cursorY = y;

	/* while a client moves the pointer, it already knows where it is */
	EnterCriticalSection(&kwin->inputLock);
	const UINT64 input = kwin->pointerInput;
	LeaveCriticalSection(&kwin->inputLock);
	if (GetTickCount64() - input < KWIN_CURSOR_QUIET_MS)
		return;

	if ((x < 0) || (y < 0) || ((UINT32)x >= kwin->width) || ((UINT32)y >= kwin->height))
		return;

	kwin->common.pointerX = (UINT32)x;
	kwin->common.pointerY = (UINT32)y;

	SHADOW_MSG_OUT_POINTER_POSITION_UPDATE* msg =
	    calloc(1, sizeof(SHADOW_MSG_OUT_POINTER_POSITION_UPDATE));
	if (!msg)
		return;
	msg->xPos = (UINT32)x;
	msg->yPos = (UINT32)y;
	msg->common.Free = kwin_cursor_msg_free;
	/* the message is freed with its last reference, also when no client took it */
	if (shadow_client_boardcast_msg(kwin->common.server, nullptr,
	                                SHADOW_MSG_OUT_POINTER_POSITION_UPDATE_ID, &msg->common,
	                                nullptr) < 0)
		WLog_DBG(TAG, "the pointer position was not sent");
}

/* the shape goes again to a client that connects later */
static void kwin_cursor_remember(kwinShadowSubsystem* kwin, const BYTE* pixels, UINT32 width,
                                 UINT32 height, UINT32 xHot, UINT32 yHot)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(pixels);

	const size_t size = 4ull * width * height;
	BYTE* copy = malloc(size);
	if (!copy)
		return;
	memcpy(copy, pixels, size);

	free(kwin->cursorPixels);
	kwin->cursorPixels = copy;
	kwin->cursorWidth = width;
	kwin->cursorHeight = height;
	kwin->cursorXHot = xHot;
	kwin->cursorYHot = yHot;
}

/* Until KWin has sent a shape: an arrow, so a client is never left with no pointer */
static void kwin_cursor_send_default(kwinShadowSubsystem* kwin)
{
	static const char* const arrow[] = { "X          ", "XX         ", "X.X        ", "X..X       ",
		                                 "X...X      ", "X....X     ", "X.....X    ", "X......X   ",
		                                 "X.......X  ", "X........X ", "X.....XXXXX", "X..X..X    ",
		                                 "X.X X..X   ", "XX  X..X   ", "X    X..X  ", "     X..X  ",
		                                 "      XX   " };
	enum
	{
		ARROW_WIDTH = 11,
		ARROW_HEIGHT = ARRAYSIZE(arrow)
	};
	BYTE pixels[4ull * ARROW_WIDTH * ARROW_HEIGHT] = WINPR_C_ARRAY_INIT;
	for (size_t y = 0; y < ARROW_HEIGHT; y++)
	{
		for (size_t x = 0; x < ARROW_WIDTH; x++)
		{
			BYTE* pixel = &pixels[4ull * (y * ARROW_WIDTH + x)];
			if (arrow[y][x] == ' ')
				continue;
			const BYTE value = (arrow[y][x] == '.') ? 0xff : 0x00;
			pixel[0] = pixel[1] = pixel[2] = value;
			pixel[3] = 0xff;
		}
	}
	kwin_cursor_send_shape(kwin, pixels, ARROW_WIDTH, ARROW_HEIGHT, 0, 0);
}

/* The cursor in a buffer's metadata: its position, and its shape when it changed. With several
 * outputs only the one the pointer is on speaks for it: another one may call it hidden. */
static void kwin_cursor_update(kwinShadowSubsystem* kwin, const kwinOutput* output,
                               struct spa_buffer* buf)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(output);
	WINPR_ASSERT(buf);

	struct spa_meta* meta = spa_buffer_find_meta(buf, SPA_META_Cursor);
	if (!meta || (meta->size < sizeof(struct spa_meta_cursor)))
		return;

	const struct spa_meta_cursor* mc = (const struct spa_meta_cursor*)meta->data;
	if (mc->id == 0)
		return; /* no cursor in this buffer */
	if ((kwin->outputCount > 1) &&
	    ((mc->position.x < 0) || (mc->position.y < 0) ||
	     ((UINT32)mc->position.x >= output->width) || ((UINT32)mc->position.y >= output->height)))
		return;

	if (mc->bitmap_offset != 0)
	{
		if ((size_t)mc->bitmap_offset + sizeof(struct spa_meta_bitmap) > meta->size)
			return;

		const struct spa_meta_bitmap* mb =
		    SPA_PTROFF(mc, mc->bitmap_offset, const struct spa_meta_bitmap);
		if ((mb->format == 0) || (mb->offset == 0) || (mb->size.width == 0) ||
		    (mb->size.height == 0))
		{
			/* an empty bitmap: the pointer is hidden */
			const BYTE transparent[4] = WINPR_C_ARRAY_INIT;
			kwin_cursor_remember(kwin, transparent, 1, 1, 0, 0);
			kwin_cursor_send_shape(kwin, transparent, 1, 1, 0, 0);
		}
		else
		{
			const UINT32 width = mb->size.width;
			const UINT32 height = mb->size.height;
			const UINT32 stride = (mb->stride > 0) ? (UINT32)mb->stride : width * 4;
			if ((mb->format != SPA_VIDEO_FORMAT_RGBA) || (width > KWIN_CURSOR_META_MAX) ||
			    (height > KWIN_CURSOR_META_MAX) || (stride < width * 4) ||
			    ((size_t)mc->bitmap_offset + mb->offset + (size_t)stride * height > meta->size))
			{
				WLog_DBG(TAG,
				         "unusable pointer bitmap (format %" PRIu32 ", %" PRIu32 "x%" PRIu32 ")",
				         mb->format, width, height);
			}
			else
			{
				const BYTE* src = SPA_PTROFF(mb, mb->offset, const BYTE);

				/* a pointer larger than the clients take is shrunk, nearest pixel */
				const UINT32 side = MAX(width, height);
				const UINT32 scaled = MIN(side, KWIN_CURSOR_MAX);
				const UINT32 outW = MAX(1, width * scaled / side);
				const UINT32 outH = MAX(1, height * scaled / side);
				BYTE* pixels = calloc(4ull * outW, outH);
				if (pixels)
				{
					for (UINT32 y = 0; y < outH; y++)
					{
						const BYTE* row = src + (size_t)(y * side / scaled) * stride;
						for (UINT32 x = 0; x < outW; x++)
							memcpy(&pixels[4ull * (y * outW + x)], &row[4ull * (x * side / scaled)],
							       4);
					}
					const UINT32 xHot =
					    MIN((UINT32)MAX(mc->hotspot.x, 0) * scaled / side, outW - 1);
					const UINT32 yHot =
					    MIN((UINT32)MAX(mc->hotspot.y, 0) * scaled / side, outH - 1);
					kwin_cursor_remember(kwin, pixels, outW, outH, xHot, yHot);
					kwin_cursor_send_shape(kwin, pixels, outW, outH, xHot, yHot);
					free(pixels);
				}
			}
		}
	}

	/* the position is the output's: the clients have the desktop */
	kwin_cursor_send_position(kwin, output->x + mc->position.x, output->y + mc->position.y);
}

/* ------------------------------------------------------------------------ */
/* PipeWire                                                                  */
/* ------------------------------------------------------------------------ */

/* the server's monitors: each output with a picture when there are several (the client's own
 * layout comes back in its Reset Graphics), else one, the desktop (shadow_layout.c) */
static void kwin_set_monitor_size(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	rdpShadowSubsystem* subsystem = &kwin->common;
	const rdpShadowServer* server = subsystem->server;
	const BOOL one = server && (server->monitorsChoice == SHADOW_MONITORS_CHOICE_ONE);
	SHADOW_LAYOUT_OUTPUT outputs[KWIN_SHADOW_MAX_OUTPUTS] = WINPR_C_ARRAY_INIT;
	const UINT32 count = MIN(kwin->outputCount, KWIN_SHADOW_MAX_OUTPUTS);
	for (UINT32 i = 0; i < count; i++)
	{
		const kwinOutput* output = &kwin->outputs[i];
		outputs[i] = (SHADOW_LAYOUT_OUTPUT){ .x = output->x,
			                                 .y = output->y,
			                                 .width = output->width,
			                                 .height = output->height,
			                                 .primary = output->primary,
			                                 .ready = output->used && output->haveFormat };
	}
	subsystem->numMonitors =
	    shadow_layout_output_monitors(outputs, count, one, kwin->width, kwin->height,
	                                  subsystem->monitors, ARRAYSIZE(subsystem->monitors));
	subsystem->selectedMonitor = 0;

	MONITOR_DEF* virtualScreen = &subsystem->virtualScreen;
	*virtualScreen = subsystem->monitors[0];
	for (UINT32 x = 1; x < subsystem->numMonitors; x++)
	{
		const MONITOR_DEF* m = &subsystem->monitors[x];
		virtualScreen->left = MIN(virtualScreen->left, m->left);
		virtualScreen->top = MIN(virtualScreen->top, m->top);
		virtualScreen->right = MAX(virtualScreen->right, m->right);
		virtualScreen->bottom = MAX(virtualScreen->bottom, m->bottom);
	}
	virtualScreen->flags = 1;
}

/* MIRROR: an output's wl_output and scale (below) */
static void kwin_mirror_follow(kwinShadowSubsystem* kwin);
WINPR_ATTR_NODISCARD
static const kwinWlOutput* kwin_output_entry(const kwinShadowSubsystem* kwin,
                                             const kwinOutput* output);
WINPR_ATTR_NODISCARD
static double kwin_wl_output_scale(const kwinShadowSubsystem* kwin, const kwinWlOutput* entry);

/* MIRROR: each monitor's pixels and its place in KWin's logical space, the client threads map the
 * pointer with it */
static void kwin_update_places(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	kwinPlace places[KWIN_SHADOW_MAX_OUTPUTS] = WINPR_C_ARRAY_INIT;
	UINT32 placeCount = 0;
	for (UINT32 i = 0; !kwin->headless && (i < kwin->outputCount); i++)
	{
		const kwinOutput* output = &kwin->outputs[i];
		const kwinWlOutput* entry = kwin_output_entry(kwin, output);
		if (!entry || !output->haveFormat)
			continue;
		places[placeCount++] = (kwinPlace){ .x = output->x,
			                                .y = output->y,
			                                .width = output->width,
			                                .height = output->height,
			                                .logicalX = entry->x,
			                                .logicalY = entry->y,
			                                .scale = kwin_wl_output_scale(kwin, entry) };
	}
	EnterCriticalSection(&kwin->inputLock);
	memcpy(kwin->places, places, sizeof(places));
	kwin->placeCount = placeCount;
	LeaveCriticalSection(&kwin->inputLock);
}

/* the desktop is the box around the outputs with a picture; TRUE when its size changed */
static BOOL kwin_update_desktop(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	UINT32 width = 0;
	UINT32 height = 0;
	for (UINT32 i = 0; i < kwin->outputCount; i++)
	{
		const kwinOutput* output = &kwin->outputs[i];
		if (!output->used || !output->haveFormat)
			continue;
		width = MAX(width, (UINT32)output->x + output->width);
		height = MAX(height, (UINT32)output->y + output->height);
	}
	const BOOL changed = (width != kwin->width) || (height != kwin->height);
	/* the client threads map the pointer with it */
	EnterCriticalSection(&kwin->inputLock);
	kwin->width = width;
	kwin->height = height;
	LeaveCriticalSection(&kwin->inputLock);
	kwin_update_places(kwin);
	return changed;
}

/* subsystem thread: the desktop changed (an output's size or place, an output more or less):
 * the clients get its new size and monitors */
static void kwin_desktop_changed(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	const UINT32 monitors = kwin->common.numMonitors;
	const BOOL changed = kwin_update_desktop(kwin);
	kwin_set_monitor_size(kwin);
	if (!changed && (monitors == kwin->common.numMonitors) && (kwin->outputCount <= 1))
		return;
	if (kwin->common.server && kwin->common.server->screen &&
	    !shadow_screen_resize(kwin->common.server->screen))
		WLog_ERR(TAG, "cannot resize the screen to %" PRIu32 "x%" PRIu32, kwin->width,
		         kwin->height);
}

static void kwin_on_param_changed(void* data, uint32_t id, const struct spa_pod* param)
{
	kwinOutput* output = (kwinOutput*)data;
	WINPR_ASSERT(output);
	kwinShadowSubsystem* kwin = output->kwin;
	WINPR_ASSERT(kwin);

	struct spa_video_info_raw info = WINPR_C_ARRAY_INIT;
	uint8_t podBuffer[1024] = WINPR_C_ARRAY_INIT;
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuffer, sizeof(podBuffer));
	const struct spa_pod* params[4] = WINPR_C_ARRAY_INIT;

	if (!param || (id != SPA_PARAM_Format))
		return;
	if (spa_format_video_raw_parse(param, &info) < 0)
	{
		WLog_ERR(TAG, "cannot parse the stream format");
		return;
	}

	/* the first format of the first output sizes the surface the server starts with */
	const BOOL sized = (kwin->width > 0) && (kwin->height > 0);
	output->width = info.size.width;
	output->height = info.size.height;
	output->haveFormat = TRUE;
	output->format =
	    (info.format == SPA_VIDEO_FORMAT_BGRA) ? PIXEL_FORMAT_BGRA32 : PIXEL_FORMAT_BGRX32;
	output->fullPaint = TRUE;
	if (kwin->outputCount > 1)
		WLog_INFO(TAG,
		          "stream of output %" PRIu32 " at %" PRId32 ",%" PRId32 ": %" PRIu32 "x%" PRIu32
		          " %s",
		          output->index, output->x, output->y, output->width, output->height,
		          (info.format == SPA_VIDEO_FORMAT_BGRA) ? "BGRA" : "BGRx");
	else
		WLog_INFO(TAG, "stream: %" PRIu32 "x%" PRIu32 " %s", output->width, output->height,
		          (info.format == SPA_VIDEO_FORMAT_BGRA) ? "BGRA" : "BGRx");

	if (sized)
		kwin_desktop_changed(kwin);
	else
	{
		(void)kwin_update_desktop(kwin);
		kwin_set_monitor_size(kwin);
	}

	WINPR_PRAGMA_DIAG_PUSH
	WINPR_PRAGMA_DIAG("-Wgnu-statement-expression-from-macro-expansion")
	/* shared memory only (no dma-buf), with the damage and the cursor */
	const int32_t stride = (int32_t)output->width * 4;
	params[0] = spa_pod_builder_add_object(
	    &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers,
	    SPA_POD_CHOICE_RANGE_Int(4, 2, 16), SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
	    SPA_PARAM_BUFFERS_size, SPA_POD_Int(stride * (int32_t)output->height),
	    SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride), SPA_PARAM_BUFFERS_dataType,
	    SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)));
	params[1] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
	                                       SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
	                                       SPA_PARAM_META_size,
	                                       SPA_POD_Int(sizeof(struct spa_meta_header)));
	params[2] = spa_pod_builder_add_object(
	    &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
	    SPA_POD_Id(SPA_META_VideoDamage), SPA_PARAM_META_size,
	    SPA_POD_CHOICE_RANGE_Int(sizeof(struct spa_meta_region) * KWIN_MAX_DAMAGE,
	                             sizeof(struct spa_meta_region),
	                             sizeof(struct spa_meta_region) * KWIN_MAX_DAMAGE));
	params[3] = spa_pod_builder_add_object(
	    &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
	    SPA_POD_Id(SPA_META_Cursor), SPA_PARAM_META_size,
	    SPA_POD_CHOICE_RANGE_Int(
	        KWIN_CURSOR_META_SIZE(64, 64), KWIN_CURSOR_META_SIZE(1, 1),
	        KWIN_CURSOR_META_SIZE(KWIN_CURSOR_META_MAX, KWIN_CURSOR_META_MAX)));
	WINPR_PRAGMA_DIAG_POP

	if (pw_stream_update_params(output->pwStream, params, ARRAYSIZE(params)) < 0)
		WLog_WARN(TAG, "cannot set the stream's buffers and metadata");
}

/* the part of an output's frame at x, y (the output's coordinates) to its place in dst, a buffer
 * of the surface's size and layout, and into region */
static void kwin_copy_rect(const kwinOutput* output, const rdpShadowSurface* surface, BYTE* dst,
                           REGION16* region, const BYTE* src, UINT32 stride, INT32 x, INT32 y,
                           INT32 width, INT32 height)
{
	WINPR_ASSERT(output);
	WINPR_ASSERT(surface);
	WINPR_ASSERT(dst);
	WINPR_ASSERT(region);
	WINPR_ASSERT(src);

	const INT32 ox = output->x;
	const INT32 oy = output->y;
	const INT32 maxW = MIN((INT32)output->width, (INT32)surface->width - ox);
	const INT32 maxH = MIN((INT32)output->height, (INT32)surface->height - oy);
	const INT32 left = MAX(x, 0);
	const INT32 top = MAX(y, 0);
	const INT32 right = MIN(x + width, maxW);
	const INT32 bottom = MIN(y + height, maxH);
	if ((right <= left) || (bottom <= top))
		return;

	if (!freerdp_image_copy_no_overlap(dst, surface->format, surface->scanline, (UINT32)(left + ox),
	                                   (UINT32)(top + oy), (UINT32)(right - left),
	                                   (UINT32)(bottom - top), src, output->format, stride,
	                                   (UINT32)left, (UINT32)top, nullptr, FREERDP_FLIP_NONE))
	{
		WLog_ERR(TAG, "cannot copy the frame to the surface");
		return;
	}
	const RECTANGLE_16 rect = { (UINT16)(left + ox), (UINT16)(top + oy), (UINT16)(right + ox),
		                        (UINT16)(bottom + oy) };
	if (!region16_union_rect(region, region, &rect))
		WLog_ERR(TAG, "cannot mark the changed region");
}

/* the staging buffer has the surface's size */
WINPR_ATTR_NODISCARD
static BOOL kwin_back_ready(kwinShadowSubsystem* kwin, const rdpShadowSurface* surface)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(surface);

	if (kwin->back && (kwin->backWidth == surface->width) &&
	    (kwin->backHeight == surface->height) && (kwin->backScanline == surface->scanline))
		return TRUE;

	free(kwin->back);
	kwin->back = calloc(1ull * surface->height + 1, surface->scanline);
	if (!kwin->back)
	{
		kwin->backWidth = 0;
		return FALSE;
	}
	kwin->backWidth = surface->width;
	kwin->backHeight = surface->height;
	kwin->backScanline = surface->scanline;
	region16_clear(&kwin->backPending);
	return TRUE;
}

static void kwin_on_process(void* data)
{
	const UINT64 captureStart = winpr_GetTickCount64NS();
	kwinOutput* output = (kwinOutput*)data;
	WINPR_ASSERT(output);
	kwinShadowSubsystem* kwin = output->kwin;
	WINPR_ASSERT(kwin);

	rdpShadowServer* server = kwin->common.server;
	if (!server || !server->surface)
		return;
	rdpShadowSurface* surface = server->surface;
	BOOL painted = FALSE;
	BOOL ready = FALSE;
	struct pw_buffer* pb = nullptr;

	/* every queued buffer: no damage is lost when frames come faster */
	while ((pb = pw_stream_dequeue_buffer(output->pwStream)) != nullptr)
	{
		struct spa_buffer* buf = pb->buffer;
		struct spa_data* d = &buf->datas[0]; // codespell:ignore datas

		kwin_cursor_update(kwin, output, buf);

		const struct spa_meta_header* h =
		    spa_buffer_find_meta_data(buf, SPA_META_Header, sizeof(struct spa_meta_header));
		if ((h && (h->flags & SPA_META_HEADER_FLAG_CORRUPTED)) || !d->data || !d->chunk ||
		    (d->chunk->size == 0) || (d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED))
		{
			/* no picture in this buffer (only the cursor moved): KWin says so in the chunk's
			 * flags, with a full size and whatever the buffer held before */
			(void)pw_stream_queue_buffer(output->pwStream, pb);
			continue;
		}

		const BYTE* src = (const BYTE*)d->data + d->chunk->offset;
		const UINT32 stride = (d->chunk->stride > 0) ? (UINT32)d->chunk->stride : output->width * 4;

		/* a buffer of the old size, still queued when the stream grew, is skipped */
		const size_t need = (output->height == 0)
		                        ? 0
		                        : (size_t)stride * (output->height - 1) + 4ull * output->width;
		if ((stride < 4ull * output->width) || (d->chunk->offset > d->maxsize) ||
		    (d->chunk->size < need) || (d->maxsize - d->chunk->offset < need))
		{
			output->fullPaint = TRUE;
			(void)pw_stream_queue_buffer(output->pwStream, pb);
			continue;
		}

		/* staged, no lock: the clients encode the surface meanwhile, which is only read here */
		if (!ready && !(ready = kwin_back_ready(kwin, surface)))
		{
			WLog_ERR(TAG, "no memory for the next frame");
			(void)pw_stream_queue_buffer(output->pwStream, pb);
			continue;
		}
		BYTE* dst = kwin->back;
		REGION16* changed = &kwin->backPending;
		struct spa_meta* dm = spa_buffer_find_meta(buf, SPA_META_VideoDamage);
		if (!dm || output->fullPaint)
		{
			kwin_copy_rect(output, surface, dst, changed, src, stride, 0, 0, (INT32)output->width,
			               (INT32)output->height);
			output->fullPaint = FALSE;
		}
		else
		{
			struct spa_meta_region* r = nullptr;
			spa_meta_for_each(r, dm)
			{
				if (!spa_meta_region_is_valid(r))
					break;
				kwin_copy_rect(output, surface, dst, changed, src, stride, r->region.position.x,
				               r->region.position.y, (INT32)r->region.size.width,
				               (INT32)r->region.size.height);
			}
		}
		painted = TRUE;
		(void)pw_stream_queue_buffer(output->pwStream, pb);
	}

	if (!painted)
		return;

	/* the clients are done with the surface's frame: the staged rectangles go into it, and only
	 * they (not under the clients list lock: see mutter_on_process) */
	const UINT64 waitStart = winpr_GetTickCount64NS();
	shadow_subsystem_frame_wait(&kwin->common);
	const UINT64 waited = winpr_GetTickCount64NS() - waitStart;
	EnterCriticalSection(&surface->lock);
	UINT32 count = 0;
	const RECTANGLE_16* rects = region16_rects(&kwin->backPending, &count);
	for (UINT32 i = 0; i < count; i++)
	{
		const RECTANGLE_16* r = &rects[i];
		const UINT32 right = MIN(r->right, surface->width);
		const UINT32 bottom = MIN(r->bottom, surface->height);
		for (UINT32 y = r->top; (y < bottom) && (r->left < right); y++)
		{
			const size_t at = 1ull * y * surface->scanline + 4ull * r->left;
			memcpy(&surface->data[at], &kwin->back[at], 4ull * (right - r->left));
		}
	}
	if (!region16_copy(&surface->invalidRegion, &kwin->backPending))
		WLog_ERR(TAG, "cannot mark the changed region");
	LeaveCriticalSection(&surface->lock);
	region16_clear(&kwin->backPending);

	if (ArrayList_Count(server->clients) > 0)
	{
		kwin->common.captureStartNs = captureStart;
		kwin->common.captureNs = winpr_GetTickCount64NS() - captureStart - waited;
		/* the next frame is copied while they encode this one */
		shadow_subsystem_frame_publish(&kwin->common);
	}
}

static void kwin_on_state_changed(WINPR_ATTR_UNUSED void* data,
                                  WINPR_ATTR_UNUSED enum pw_stream_state old,
                                  enum pw_stream_state state, const char* error)
{
	WLog_DBG(TAG, "stream %s%s%s", pw_stream_state_as_string(state), error ? ": " : "",
	         error ? error : "");
}

static const struct pw_stream_events kwin_stream_events = {
	PW_VERSION_STREAM_EVENTS,
	.state_changed = kwin_on_state_changed,
	.param_changed = kwin_on_param_changed,
	.process = kwin_on_process,
};

static void kwin_on_core_error(WINPR_ATTR_UNUSED void* data, uint32_t id, WINPR_ATTR_UNUSED int seq,
                               WINPR_ATTR_UNUSED int res, const char* message)
{
	WLog_ERR(TAG, "PipeWire error on %" PRIu32 ": %s", id, message);
}

static const struct pw_core_events kwin_core_events = {
	PW_VERSION_CORE_EVENTS,
	.error = kwin_on_core_error,
};

/* The format the stream asks for: KWin's cast renders at the size the consumer prefers (it scales
 * the output into it), so the preferred size is the output's own, else the picture is scaled */
WINPR_ATTR_NODISCARD
static const struct spa_pod* kwin_stream_format(const kwinShadowSubsystem* kwin,
                                                struct spa_pod_builder* b, UINT32 width,
                                                UINT32 height)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(b);
	const rdpShadowServer* server = kwin->common.server;
	const UINT32 fps = (server && (server->maxFrameRate > 0)) ? server->maxFrameRate : 60;
	const struct spa_rectangle size = SPA_RECTANGLE(width, height);
	const struct spa_rectangle minSize = SPA_RECTANGLE(1, 1);
	const struct spa_rectangle maxSize = SPA_RECTANGLE(8192, 8192);
	const struct spa_fraction rate = SPA_FRACTION(0, 1);
	const struct spa_fraction maxRate = SPA_FRACTION(fps, 1);
	const struct spa_fraction minRate = SPA_FRACTION(1, 1);

	WINPR_PRAGMA_DIAG_PUSH
	WINPR_PRAGMA_DIAG("-Wgnu-statement-expression-from-macro-expansion")
	/* no modifiers offered: KWin sends frames in shared memory */
	return spa_pod_builder_add_object(
	    b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType,
	    SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
	    SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
	    SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
	                           SPA_VIDEO_FORMAT_BGRA),
	    SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&size, &minSize, &maxSize),
	    SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&rate), SPA_FORMAT_VIDEO_maxFramerate,
	    SPA_POD_CHOICE_RANGE_Fraction(&maxRate, &minRate, &maxRate));
	WINPR_PRAGMA_DIAG_POP
}

/* subsystem thread: an output's stream again at width x height (as mutter_output_resize): a new
 * format comes, and kwin_on_param_changed resizes the clients' screen */
static void kwin_stream_size(kwinOutput* output, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(output);
	if (!output->pwStream || ((width == output->width) && (height == output->height)))
		return;
	uint8_t podBuffer[1024] = WINPR_C_ARRAY_INIT;
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuffer, sizeof(podBuffer));
	const struct spa_pod* params[1] = { kwin_stream_format(output->kwin, &b, width, height) };
	WLog_INFO(TAG, "the stream of output %" PRIu32 " to %" PRIu32 "x%" PRIu32, output->index, width,
	          height);
	if (pw_stream_update_params(output->pwStream, params, ARRAYSIZE(params)) < 0)
		WLog_WARN(TAG, "cannot ask the stream for %" PRIu32 "x%" PRIu32, width, height);
}

/* PipeWire's loop and the session's daemon, once */
WINPR_ATTR_NODISCARD
static BOOL kwin_pipewire_connect(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	pw_init(nullptr, nullptr);
	kwin->loop = pw_loop_new(nullptr);
	if (!kwin->loop)
		return FALSE;
	kwin->context = pw_context_new(kwin->loop, nullptr, 0);
	if (!kwin->context)
		return FALSE;
	/* the session's PipeWire daemon, through XDG_RUNTIME_DIR */
	kwin->core = pw_context_connect(kwin->context, nullptr, 0);
	if (!kwin->core)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_ERR(TAG, "cannot connect to PipeWire: %s",
		         winpr_strerror(errno, buffer, sizeof(buffer)));
		return FALSE;
	}
	pw_core_add_listener(kwin->core, &kwin->coreListener, &kwin_core_events, kwin);
	return TRUE;
}

/* A stream of the output's node, asking for width x height (its own size) */
WINPR_ATTR_NODISCARD
static BOOL kwin_output_connect(kwinShadowSubsystem* kwin, kwinOutput* output, UINT32 width,
                                UINT32 height)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(output);
	WINPR_ASSERT(kwin->core);

	if (output->pwStream)
		pw_stream_destroy(output->pwStream);
	output->pwStream =
	    pw_stream_new(kwin->core, "FreeRDP shadow server",
	                  pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY,
	                                    "Capture", PW_KEY_MEDIA_ROLE, "Screen", nullptr));
	if (!output->pwStream)
		return FALSE;
	pw_stream_add_listener(output->pwStream, &output->streamListener, &kwin_stream_events, output);

	uint8_t podBuffer[1024] = WINPR_C_ARRAY_INIT;
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuffer, sizeof(podBuffer));
	const struct spa_pod* params[1] = { kwin_stream_format(kwin, &b, width, height) };
	if (pw_stream_connect(
	        output->pwStream, PW_DIRECTION_INPUT, output->nodeId,
	        (enum pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params,
	        ARRAYSIZE(params)) < 0)
	{
		WLog_ERR(TAG, "pw_stream_connect failed");
		return FALSE;
	}
	return TRUE;
}

/* an output's streams go, KWin's cast too (an output KWin made goes with it) */
static void kwin_output_close(kwinOutput* output)
{
	WINPR_ASSERT(output);
	if (output->pwStream)
		pw_stream_destroy(output->pwStream);
	output->pwStream = nullptr;
	if (output->stream)
		zkde_screencast_stream_unstable_v1_close(output->stream);
	output->stream = nullptr;
	kwinShadowSubsystem* kwin = output->kwin;
	const UINT32 index = output->index;
	*output = (kwinOutput){ .kwin = kwin, .index = index };
}

/* ------------------------------------------------------------------------ */
/* the output's size                                                        */
/* ------------------------------------------------------------------------ */

/* KWin's virtual outputs have only the mode they started with: a size they lack becomes a
 * custom mode (kde_output_management_v2 18), applied once KWin announces it (kwin_device_done).
 * From the wlup module's KWin backend. */

WINPR_ATTR_NODISCARD
static kwinMode* kwin_find_mode(kwinShadowSubsystem* kwin, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(kwin);
	for (UINT32 i = 0; i < kwin->modeCount; i++)
	{
		if ((kwin->modes[i].width == width) && (kwin->modes[i].height == height))
			return &kwin->modes[i];
	}
	return nullptr;
}

/* The mode KWin made for a custom size: KWin computes its timings (CVT), whose sizes may come
 * a few pixels off the one asked for (a width in steps of 8): the nearest one within
 * KWIN_MODE_SLACK pixels each way, other than the current mode */
WINPR_ATTR_NODISCARD
static kwinMode* kwin_find_custom_mode(kwinShadowSubsystem* kwin, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(kwin);
	kwinMode* best = nullptr;
	UINT32 bestDistance = UINT32_MAX;
	for (UINT32 i = 0; i < kwin->modeCount; i++)
	{
		kwinMode* mode = &kwin->modes[i];
		if ((mode->mode == kwin->currentMode) || (mode->width == 0) || (mode->height == 0))
			continue;
		const UINT32 dx = (mode->width > width) ? mode->width - width : width - mode->width;
		const UINT32 dy = (mode->height > height) ? mode->height - height : height - mode->height;
		if ((dx > KWIN_MODE_SLACK) || (dy > KWIN_MODE_SLACK) || (dx + dy >= bestDistance))
			continue;
		best = mode;
		bestDistance = dx + dy;
	}
	return best;
}

/* the output's modes, for the log */
static void kwin_mode_text(const kwinShadowSubsystem* kwin, char* text, size_t size)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(text);
	if (size > 0)
		text[0] = '\0';
	for (UINT32 i = 0; i < kwin->modeCount; i++)
	{
		char one[32] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(one, sizeof(one), "%s%" PRIu32 "x%" PRIu32 "%s", (i > 0) ? " " : "",
		                kwin->modes[i].width, kwin->modes[i].height,
		                (kwin->modes[i].mode == kwin->currentMode) ? "*" : "");
		(void)winpr_str_append(one, text, size, nullptr);
	}
}

static void kwin_mode_size(void* data, struct kde_output_device_mode_v2* mode, int32_t width,
                           int32_t height)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	for (UINT32 i = 0; i < kwin->modeCount; i++)
	{
		if (kwin->modes[i].mode == mode)
		{
			kwin->modes[i].width = (UINT32)MAX(width, 0);
			kwin->modes[i].height = (UINT32)MAX(height, 0);
		}
	}
}

static void kwin_mode_refresh(WINPR_ATTR_UNUSED void* data,
                              WINPR_ATTR_UNUSED struct kde_output_device_mode_v2* mode,
                              WINPR_ATTR_UNUSED int32_t refresh)
{
}

static void kwin_mode_preferred(WINPR_ATTR_UNUSED void* data,
                                WINPR_ATTR_UNUSED struct kde_output_device_mode_v2* mode)
{
}

static void kwin_mode_removed(void* data, struct kde_output_device_mode_v2* mode)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	for (UINT32 i = 0; i < kwin->modeCount; i++)
	{
		if (kwin->modes[i].mode == mode)
		{
			kwin->modes[i] = kwin->modes[--kwin->modeCount];
			break;
		}
	}
	if (kwin->currentMode == mode)
		kwin->currentMode = nullptr;
	kde_output_device_mode_v2_destroy(mode);
}

static void kwin_mode_flags(WINPR_ATTR_UNUSED void* data,
                            WINPR_ATTR_UNUSED struct kde_output_device_mode_v2* mode,
                            WINPR_ATTR_UNUSED uint32_t flags)
{
}

/* the events up to the version bound (KWIN_DEVICE_REGISTRY_VERSION): the newer ones are never sent
 */
static const struct kde_output_device_mode_v2_listener kwin_mode_listener = {
	.size = kwin_mode_size,
	.refresh = kwin_mode_refresh,
	.preferred = kwin_mode_preferred,
	.removed = kwin_mode_removed,
	.flags = kwin_mode_flags,
};

static void kwin_config_applied(void* data, struct kde_output_configuration_v2* config)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	char sizes[512] = WINPR_C_ARRAY_INIT;
	kwin_mode_text(kwin, sizes, sizeof(sizes));
	WLog_INFO(TAG, "KWin applied the output configuration (its modes: %s)", sizes);
	kde_output_configuration_v2_destroy(config);
}

static void kwin_config_failed(void* data, struct kde_output_configuration_v2* config)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	WLog_WARN(TAG, "KWin did not apply the output's new size: it keeps %" PRIu32 "x%" PRIu32,
	          kwin->width, kwin->height);
	kde_output_configuration_v2_destroy(config);
	kwin->wantWidth = 0;
	kwin->wantHeight = 0;
}

static void kwin_config_failure_reason(WINPR_ATTR_UNUSED void* data,
                                       WINPR_ATTR_UNUSED struct kde_output_configuration_v2* config,
                                       const char* reason)
{
	WLog_WARN(TAG, "KWin's output configuration failed: %s", reason ? reason : "");
}

static const struct kde_output_configuration_v2_listener kwin_config_listener = {
	.applied = kwin_config_applied,
	.failed = kwin_config_failed,
	.failure_reason = kwin_config_failure_reason,
};

/* switches the shared output to one of its modes */
static void kwin_apply_mode(kwinShadowSubsystem* kwin, const kwinMode* mode)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(mode);
	WLog_INFO(TAG, "KWin's output to %" PRIu32 "x%" PRIu32, mode->width, mode->height);
	struct kde_output_configuration_v2* config =
	    kde_output_management_v2_create_configuration(kwin->management);
	if (!config)
		return;
	(void)kde_output_configuration_v2_add_listener(config, &kwin_config_listener, kwin);
	kde_output_configuration_v2_mode(config, kwin->device, mode->mode);
	kde_output_configuration_v2_apply(config);
}

/* subsystem thread: asks for an output of width x height, one of its modes or a custom one */
static void kwin_request_output_size(kwinShadowSubsystem* kwin, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(kwin);

	if (!kwin->device || !kwin->management)
	{
		WLog_WARN(TAG,
		          "KWin's output cannot take the client's size %" PRIu32 "x%" PRIu32
		          " (no kde_output_device_registry_v2 v%" PRIu32
		          " and kde_output_management_v2 v%" PRIu32 ")",
		          width, height, KWIN_DEVICE_REGISTRY_VERSION, KWIN_MANAGEMENT_VERSION);
		return;
	}
	if ((width == kwin->outputs[0].width) && (height == kwin->outputs[0].height))
		return;

	const kwinMode* mode = kwin_find_mode(kwin, width, height);
	if (mode)
	{
		kwin_apply_mode(kwin, mode);
		return;
	}

	/* the custom modes are replaced as a whole: the current one stays among them */
	if (kwin->modeList)
		kde_mode_list_v2_destroy(kwin->modeList);
	kwin->modeList = kde_output_management_v2_create_mode_list(kwin->management);
	if (!kwin->modeList)
		return;
	for (UINT32 i = 0; i < kwin->modeCount; i++)
	{
		if (kwin->modes[i].mode != kwin->currentMode)
			continue;
		kde_mode_list_v2_set_resolution(kwin->modeList, kwin->modes[i].width,
		                                kwin->modes[i].height);
		kde_mode_list_v2_set_refresh_rate(kwin->modeList, KWIN_CUSTOM_REFRESH);
		kde_mode_list_v2_add_mode(kwin->modeList);
	}
	kde_mode_list_v2_set_resolution(kwin->modeList, width, height);
	kde_mode_list_v2_set_refresh_rate(kwin->modeList, KWIN_CUSTOM_REFRESH);
	kde_mode_list_v2_add_mode(kwin->modeList);

	char sizes[512] = WINPR_C_ARRAY_INIT;
	kwin_mode_text(kwin, sizes, sizeof(sizes));
	WLog_INFO(TAG, "a %" PRIu32 "x%" PRIu32 " mode for KWin's output (it has: %s)", width, height,
	          sizes);
	struct kde_output_configuration_v2* config =
	    kde_output_management_v2_create_configuration(kwin->management);
	if (!config)
		return;
	(void)kde_output_configuration_v2_add_listener(config, &kwin_config_listener, kwin);
	kde_output_configuration_v2_set_custom_modes(config, kwin->device, kwin->modeList);
	kde_output_configuration_v2_apply(config);
	kwin->wantWidth = width;
	kwin->wantHeight = height;
}

/* the events of a device that do not matter here (generated from the protocol's header) */
static void
kwin_device_geometry(WINPR_ATTR_UNUSED void* data,
                     WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                     WINPR_ATTR_UNUSED int32_t x, WINPR_ATTR_UNUSED int32_t y,
                     WINPR_ATTR_UNUSED int32_t physical_width,
                     WINPR_ATTR_UNUSED int32_t physical_height, WINPR_ATTR_UNUSED int32_t subpixel,
                     WINPR_ATTR_UNUSED const char* make, WINPR_ATTR_UNUSED const char* model,
                     WINPR_ATTR_UNUSED int32_t transform)
{
}

/* MIRROR: a device's scale (fractional), for the pointer over its output */
static void kwin_device_scale(void* data, struct kde_output_device_v2* kde_output_device_v2,
                              wl_fixed_t factor)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	for (UINT32 i = 0; i < kwin->deviceCount; i++)
	{
		if (kwin->devices[i] == kde_output_device_v2)
			kwin->deviceScales[i] = wl_fixed_to_double(factor);
	}
}

static void kwin_device_edid(WINPR_ATTR_UNUSED void* data,
                             WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                             WINPR_ATTR_UNUSED const char* raw)
{
}

static void kwin_device_uuid(WINPR_ATTR_UNUSED void* data,
                             WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                             WINPR_ATTR_UNUSED const char* uuid)
{
}

static void
kwin_device_serial_number(WINPR_ATTR_UNUSED void* data,
                          WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                          WINPR_ATTR_UNUSED const char* serialNumber)
{
}

static void kwin_device_eisa_id(WINPR_ATTR_UNUSED void* data,
                                WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                                WINPR_ATTR_UNUSED const char* eisaId)
{
}

static void
kwin_device_capabilities(WINPR_ATTR_UNUSED void* data,
                         WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                         WINPR_ATTR_UNUSED uint32_t flags)
{
}

static void
kwin_device_overscan(WINPR_ATTR_UNUSED void* data,
                     WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                     WINPR_ATTR_UNUSED uint32_t overscan)
{
}

static void
kwin_device_vrr_policy(WINPR_ATTR_UNUSED void* data,
                       WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                       WINPR_ATTR_UNUSED uint32_t vrr_policy)
{
}

static void
kwin_device_rgb_range(WINPR_ATTR_UNUSED void* data,
                      WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                      WINPR_ATTR_UNUSED uint32_t rgb_range)
{
}

static void
kwin_device_high_dynamic_range(WINPR_ATTR_UNUSED void* data,
                               WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                               WINPR_ATTR_UNUSED uint32_t hdr_enabled)
{
}

static void
kwin_device_sdr_brightness(WINPR_ATTR_UNUSED void* data,
                           WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                           WINPR_ATTR_UNUSED uint32_t sdr_brightness)
{
}

static void
kwin_device_wide_color_gamut(WINPR_ATTR_UNUSED void* data,
                             WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                             WINPR_ATTR_UNUSED uint32_t wcg_enabled)
{
}

static void
kwin_device_auto_rotate_policy(WINPR_ATTR_UNUSED void* data,
                               WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                               WINPR_ATTR_UNUSED uint32_t policy)
{
}

static void
kwin_device_icc_profile_path(WINPR_ATTR_UNUSED void* data,
                             WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                             WINPR_ATTR_UNUSED const char* profile_path)
{
}

static void
kwin_device_brightness_metadata(WINPR_ATTR_UNUSED void* data,
                                WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                                WINPR_ATTR_UNUSED uint32_t max_peak_brightness,
                                WINPR_ATTR_UNUSED uint32_t max_frame_average_brightness,
                                WINPR_ATTR_UNUSED uint32_t min_brightness)
{
}

static void kwin_device_brightness_overrides(
    WINPR_ATTR_UNUSED void* data,
    WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
    WINPR_ATTR_UNUSED int32_t max_peak_brightness, WINPR_ATTR_UNUSED int32_t max_average_brightness,
    WINPR_ATTR_UNUSED int32_t min_brightness)
{
}

static void
kwin_device_sdr_gamut_wideness(WINPR_ATTR_UNUSED void* data,
                               WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                               WINPR_ATTR_UNUSED uint32_t gamut_wideness)
{
}

static void kwin_device_color_profile_source(
    WINPR_ATTR_UNUSED void* data,
    WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
    WINPR_ATTR_UNUSED uint32_t source)
{
}

static void
kwin_device_brightness(WINPR_ATTR_UNUSED void* data,
                       WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                       WINPR_ATTR_UNUSED uint32_t brightness)
{
}

static void kwin_device_color_power_tradeoff(
    WINPR_ATTR_UNUSED void* data,
    WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
    WINPR_ATTR_UNUSED uint32_t preference)
{
}

static void kwin_device_dimming(WINPR_ATTR_UNUSED void* data,
                                WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                                WINPR_ATTR_UNUSED uint32_t multiplier)
{
}

static void
kwin_device_replication_source(WINPR_ATTR_UNUSED void* data,
                               WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                               WINPR_ATTR_UNUSED const char* source)
{
}

static void
kwin_device_ddc_ci_allowed(WINPR_ATTR_UNUSED void* data,
                           WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                           WINPR_ATTR_UNUSED uint32_t allowed)
{
}

static void
kwin_device_max_bits_per_color(WINPR_ATTR_UNUSED void* data,
                               WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                               WINPR_ATTR_UNUSED uint32_t max_bpc)
{
}

static void kwin_device_max_bits_per_color_range(
    WINPR_ATTR_UNUSED void* data,
    WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
    WINPR_ATTR_UNUSED uint32_t min_value, WINPR_ATTR_UNUSED uint32_t max_value)
{
}

static void kwin_device_automatic_max_bits_per_color_limit(
    WINPR_ATTR_UNUSED void* data,
    WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
    WINPR_ATTR_UNUSED uint32_t max_bpc_limit)
{
}

static void
kwin_device_edr_policy(WINPR_ATTR_UNUSED void* data,
                       WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                       WINPR_ATTR_UNUSED uint32_t policy)
{
}

static void
kwin_device_sharpness(WINPR_ATTR_UNUSED void* data,
                      WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                      WINPR_ATTR_UNUSED uint32_t sharpness)
{
}

static void kwin_device_priority(void* data, struct kde_output_device_v2* kde_output_device_v2,
                                 uint32_t priority)
{
	/* MIRROR: the primary (1) is the first monitor */
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	for (UINT32 i = 0; i < kwin->deviceCount; i++)
	{
		if (kwin->devices[i] == kde_output_device_v2)
			kwin->devicePriorities[i] = priority;
	}
}

static void
kwin_device_auto_brightness(WINPR_ATTR_UNUSED void* data,
                            WINPR_ATTR_UNUSED struct kde_output_device_v2* kde_output_device_v2,
                            WINPR_ATTR_UNUSED uint32_t enabled)
{
}

static void kwin_device_current_mode(void* data, struct kde_output_device_v2* device,
                                     struct kde_output_device_mode_v2* mode)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	if (!kwin->device || (device == kwin->device))
		kwin->currentMode = mode;
}

static void kwin_device_mode(void* data, struct kde_output_device_v2* device,
                             struct kde_output_device_mode_v2* mode)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	(void)kde_output_device_mode_v2_add_listener(mode, &kwin_mode_listener, kwin);
	/* the modes of the device being described, until one is the output shared */
	if ((kwin->modeCount < ARRAYSIZE(kwin->modes)) && (!kwin->device || (device == kwin->device)))
		kwin->modes[kwin->modeCount++] = (kwinMode){ .mode = mode, .width = 0, .height = 0 };
}

static void kwin_device_enabled(void* data, WINPR_ATTR_UNUSED struct kde_output_device_v2* device,
                                int32_t enabled)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	kwin->deviceEnabled = (enabled != 0);
}

static void kwin_device_name(void* data, struct kde_output_device_v2* device, const char* name)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	/* an output KWin made is found by its name (kwin_output_device) */
	for (UINT32 i = 0; i < kwin->deviceCount; i++)
	{
		if (kwin->devices[i] == device)
			(void)_snprintf(kwin->deviceNames[i], sizeof(kwin->deviceNames[i]), "%s",
			                name ? name : "");
	}
	WLog_DBG(TAG, "KWin's output device %s", name ? name : "");
}

/* the size of the shared output's current mode, 0 x 0 when it has none yet */
static void kwin_current_size(const kwinShadowSubsystem* kwin, UINT32* width, UINT32* height)
{
	WINPR_ASSERT(kwin);
	*width = 0;
	*height = 0;
	for (UINT32 i = 0; i < kwin->modeCount; i++)
	{
		if (kwin->modes[i].mode == kwin->currentMode)
		{
			*width = kwin->modes[i].width;
			*height = kwin->modes[i].height;
		}
	}
}

static void kwin_device_done(void* data, struct kde_output_device_v2* device)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);

	if (!kwin->device)
	{
		if (!kwin->deviceEnabled)
		{
			/* its modes are not the shared output's */
			for (UINT32 i = 0; i < kwin->modeCount; i++)
				kde_output_device_mode_v2_destroy(kwin->modes[i].mode);
			kwin->modeCount = 0;
			kwin->currentMode = nullptr;
			return;
		}
		kwin->device = device;
	}
	/* MIRROR: its scale may come before or after its wl_output's place */
	kwin->mirrorStale = TRUE;
	if (device != kwin->device)
		return;

	/* the output's size: the stream follows it (KWin's cast keeps the size it was given) */
	UINT32 width = 0;
	UINT32 height = 0;
	kwin_current_size(kwin, &width, &height);
	if ((width > 0) && (height > 0) &&
	    ((width != kwin->outputWidth) || (height != kwin->outputHeight)))
	{
		WLog_INFO(TAG, "KWin's output is %" PRIu32 "x%" PRIu32 " (%" PRIu32 " mode(s))", width,
		          height, kwin->modeCount);
		kwin->outputWidth = width;
		kwin->outputHeight = height;
		/* MIRROR: each stream follows its wl_output (kwin_mirror_follow) */
		if (kwin->headless)
			kwin_stream_size(&kwin->outputs[0], width, height);
	}

	if (kwin->wantWidth == 0)
		return;
	/* a custom mode asked for has come: the output takes it */
	const kwinMode* mode = kwin_find_mode(kwin, kwin->wantWidth, kwin->wantHeight);
	if (!mode)
		mode = kwin_find_custom_mode(kwin, kwin->wantWidth, kwin->wantHeight);
	if (!mode)
	{
		char sizes[512] = WINPR_C_ARRAY_INIT;
		kwin_mode_text(kwin, sizes, sizeof(sizes));
		WLog_INFO(TAG, "waiting for a %" PRIu32 "x%" PRIu32 " mode (KWin's output has: %s)",
		          kwin->wantWidth, kwin->wantHeight, sizes);
		return;
	}
	kwin->wantWidth = 0;
	kwin->wantHeight = 0;
	if (kwin->modeList)
		kde_mode_list_v2_destroy(kwin->modeList);
	kwin->modeList = nullptr;
	kwin_apply_mode(kwin, mode);
}

static void kwin_device_removed(void* data, struct kde_output_device_v2* device)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	for (UINT32 i = 0; i < kwin->deviceCount; i++)
	{
		if (kwin->devices[i] == device)
		{
			kwin->deviceCount--;
			kwin->devices[i] = kwin->devices[kwin->deviceCount];
			kwin->devicePriorities[i] = kwin->devicePriorities[kwin->deviceCount];
			kwin->deviceScales[i] = kwin->deviceScales[kwin->deviceCount];
			(void)_snprintf(kwin->deviceNames[i], sizeof(kwin->deviceNames[i]), "%s",
			                kwin->deviceNames[kwin->deviceCount]);
			break;
		}
	}
	if (device == kwin->device)
	{
		WLog_WARN(TAG, "KWin's output device went away: the output keeps its size");
		kwin->device = nullptr;
		kwin->modeCount = 0;
		kwin->currentMode = nullptr;
	}
	kde_output_device_v2_destroy(device);
}

/* the events up to the version bound (KWIN_DEVICE_REGISTRY_VERSION): the newer ones are never sent
 */
static const struct kde_output_device_v2_listener kwin_device_listener = {
	.geometry = kwin_device_geometry,
	.current_mode = kwin_device_current_mode,
	.mode = kwin_device_mode,
	.done = kwin_device_done,
	.scale = kwin_device_scale,
	.edid = kwin_device_edid,
	.enabled = kwin_device_enabled,
	.uuid = kwin_device_uuid,
	.serial_number = kwin_device_serial_number,
	.eisa_id = kwin_device_eisa_id,
	.capabilities = kwin_device_capabilities,
	.overscan = kwin_device_overscan,
	.vrr_policy = kwin_device_vrr_policy,
	.rgb_range = kwin_device_rgb_range,
	.name = kwin_device_name,
	.high_dynamic_range = kwin_device_high_dynamic_range,
	.sdr_brightness = kwin_device_sdr_brightness,
	.wide_color_gamut = kwin_device_wide_color_gamut,
	.auto_rotate_policy = kwin_device_auto_rotate_policy,
	.icc_profile_path = kwin_device_icc_profile_path,
	.brightness_metadata = kwin_device_brightness_metadata,
	.brightness_overrides = kwin_device_brightness_overrides,
	.sdr_gamut_wideness = kwin_device_sdr_gamut_wideness,
	.color_profile_source = kwin_device_color_profile_source,
	.brightness = kwin_device_brightness,
	.color_power_tradeoff = kwin_device_color_power_tradeoff,
	.dimming = kwin_device_dimming,
	.replication_source = kwin_device_replication_source,
	.ddc_ci_allowed = kwin_device_ddc_ci_allowed,
	.max_bits_per_color = kwin_device_max_bits_per_color,
	.max_bits_per_color_range = kwin_device_max_bits_per_color_range,
	.automatic_max_bits_per_color_limit = kwin_device_automatic_max_bits_per_color_limit,
	.edr_policy = kwin_device_edr_policy,
	.sharpness = kwin_device_sharpness,
	.priority = kwin_device_priority,
	.auto_brightness = kwin_device_auto_brightness,
	.removed = kwin_device_removed,
};

/* each device sends its state, then done(); the first one enabled is the output shared */
static void kwin_registry_device(void* data,
                                 WINPR_ATTR_UNUSED struct kde_output_device_registry_v2* registry,
                                 struct kde_output_device_v2* device)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	kwin->deviceEnabled = FALSE;
	if (kwin->deviceCount < ARRAYSIZE(kwin->devices))
	{
		kwin->deviceNames[kwin->deviceCount][0] = '\0';
		kwin->devicePriorities[kwin->deviceCount] = 0;
		kwin->deviceScales[kwin->deviceCount] = 0.0;
		kwin->devices[kwin->deviceCount++] = device;
	}
	(void)kde_output_device_v2_add_listener(device, &kwin_device_listener, kwin);
}

static void kwin_registry_finished(void* data, struct kde_output_device_registry_v2* registry)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	kde_output_device_registry_v2_destroy(registry);
	kwin->deviceRegistry = nullptr;
}

static const struct kde_output_device_registry_v2_listener kwin_device_registry_listener = {
	.finished = kwin_registry_finished,
	.output = kwin_registry_device,
};

/* ------------------------------------------------------------------------ */
/* KWin                                                                      */
/* ------------------------------------------------------------------------ */

static void kwin_stream_closed(void* data,
                               WINPR_ATTR_UNUSED struct zkde_screencast_stream_unstable_v1* stream)
{
	kwinOutput* output = (kwinOutput*)data;
	WINPR_ASSERT(output);
	WINPR_ASSERT(output->kwin);
	/* the shared output's cast ends the server; an output KWin made is the layout's to close */
	if (output->index == 0)
		output->kwin->closed = TRUE;
	else
		WLog_INFO(TAG, "KWin closed the stream of %s", output->name);
}

static void kwin_stream_created(void* data,
                                WINPR_ATTR_UNUSED struct zkde_screencast_stream_unstable_v1* stream,
                                uint32_t node)
{
	kwinOutput* output = (kwinOutput*)data;
	WINPR_ASSERT(output);
	output->nodeId = node;
	output->haveNode = TRUE;
	WLog_DBG(TAG, "output %" PRIu32 ": PipeWire node %" PRIu32, output->index, node);
}

static void kwin_stream_failed(void* data,
                               WINPR_ATTR_UNUSED struct zkde_screencast_stream_unstable_v1* stream,
                               const char* error)
{
	kwinOutput* output = (kwinOutput*)data;
	WINPR_ASSERT(output);

	WLog_ERR(TAG, "KWin cannot cast output %" PRIu32 "%s%s: %s%s", output->index,
	         output->name[0] ? " " : "", output->name, error ? error : "",
	         (error && strstr(error, "compositing"))
	             ? " (KWin casts only while it composites with OpenGL: with a DRM render node, "
	               "or from KWin 6.8 in software through /dev/udmabuf; the session's user needs "
	               "the device's group, as a session without a seat gets no access from logind)"
	             : "");
	output->streamFailed = TRUE;
}

static void kwin_stream_serial(WINPR_ATTR_UNUSED void* data,
                               WINPR_ATTR_UNUSED struct zkde_screencast_stream_unstable_v1* stream,
                               WINPR_ATTR_UNUSED uint32_t serialHi,
                               WINPR_ATTR_UNUSED uint32_t serialLow)
{
	/* the node of the created event is what PipeWire connects to */
}

static const struct zkde_screencast_stream_unstable_v1_listener kwin_stream_listener = {
	.closed = kwin_stream_closed,
	.created = kwin_stream_created,
	.failed = kwin_stream_failed,
	.serial = kwin_stream_serial,
};

/* ------------------------------------------------------------------------ */
/* MIRROR: the user's own outputs, shared as they are                        */
/* ------------------------------------------------------------------------ */

/* FREERDP_SHADOW_HEADLESS=1: a headless session the session manager made, whose outputs are the
 * server's to size and to add (as FREERDP_SHADOW_MUTTER_VIRTUAL for Mutter); else a session the
 * user started (a local login): its outputs are shared as they are */
WINPR_ATTR_NODISCARD
static BOOL kwin_headless_session(void)
{
	const char* env = shadow_subsystem_env(KWIN_HEADLESS_ENV);
	return env && (strcmp(env, "1") == 0);
}

/* the device of the same name as a wl_output (both are the connector's: DP-1, Virtual-1) */
WINPR_ATTR_NODISCARD
static INT64 kwin_wl_output_device(const kwinShadowSubsystem* kwin, const kwinWlOutput* entry)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(entry);
	if (entry->name[0] == '\0')
		return -1;
	for (UINT32 i = 0; i < kwin->deviceCount; i++)
	{
		if (strcmp(kwin->deviceNames[i], entry->name) == 0)
			return i;
	}
	return -1;
}

/* an output's scale: its device's (fractional) when KWin named it, else wl_output's */
WINPR_ATTR_NODISCARD
static double kwin_wl_output_scale(const kwinShadowSubsystem* kwin, const kwinWlOutput* entry)
{
	const INT64 device = kwin_wl_output_device(kwin, entry);
	if ((device >= 0) && (kwin->deviceScales[device] > 0.0))
		return kwin->deviceScales[device];
	return (entry->scale > 1) ? (double)entry->scale : 1.0;
}

/* an output's priority: 1 the primary, then the others; UINT32_MAX: not known */
WINPR_ATTR_NODISCARD
static UINT32 kwin_wl_output_priority(const kwinShadowSubsystem* kwin, const kwinWlOutput* entry)
{
	const INT64 device = kwin_wl_output_device(kwin, entry);
	if ((device >= 0) && (kwin->devicePriorities[device] > 0))
		return kwin->devicePriorities[device];
	return UINT32_MAX;
}

/* an output's size in pixels as its stream has it: its mode, turned (a quarter turn swaps the
 * sides: the odd transforms) */
static void kwin_wl_output_size(const kwinWlOutput* entry, UINT32* width, UINT32* height)
{
	WINPR_ASSERT(entry);
	WINPR_ASSERT(width);
	WINPR_ASSERT(height);
	const UINT32 w = (UINT32)MAX(entry->modeWidth, 0);
	const UINT32 h = (UINT32)MAX(entry->modeHeight, 0);
	const BOOL turned = (entry->transform & 1) != 0;
	*width = turned ? h : w;
	*height = turned ? w : h;
}

/* the wl_output of an output shared, nullptr: gone */
WINPR_ATTR_NODISCARD
static const kwinWlOutput* kwin_output_entry(const kwinShadowSubsystem* kwin,
                                             const kwinOutput* output)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(output);
	if (!output->used || (output->wlIndex >= ARRAYSIZE(kwin->wlOutputs)) ||
	    !kwin->wlOutputs[output->wlIndex].output)
		return nullptr;
	return &kwin->wlOutputs[output->wlIndex];
}

/* subsystem thread: each output's place in the desktop: KWin's layout times the largest scale
 * (no two overlap; an output of a smaller scale leaves a gap), moved to 0,0. TRUE when one moved */
static BOOL kwin_mirror_place(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	double factor = 1.0;
	INT32 minX = INT32_MAX;
	INT32 minY = INT32_MAX;
	for (UINT32 i = 0; i < kwin->outputCount; i++)
	{
		const kwinWlOutput* entry = kwin_output_entry(kwin, &kwin->outputs[i]);
		if (!entry)
			continue;
		factor = MAX(factor, kwin_wl_output_scale(kwin, entry));
		minX = MIN(minX, entry->x);
		minY = MIN(minY, entry->y);
	}
	BOOL moved = FALSE;
	for (UINT32 i = 0; i < kwin->outputCount; i++)
	{
		kwinOutput* output = &kwin->outputs[i];
		const kwinWlOutput* entry = kwin_output_entry(kwin, output);
		if (!entry)
			continue;
		const INT32 x = (INT32)(((double)entry->x - minX) * factor + 0.5);
		const INT32 y = (INT32)(((double)entry->y - minY) * factor + 0.5);
		moved |= (x != output->x) || (y != output->y);
		output->x = x;
		output->y = y;
	}
	return moved;
}

/* subsystem thread, MIRROR: the user changed an output (its mode, its place, its scale): each
 * stream at its output's size, the desktop at the outputs' places */
static void kwin_mirror_follow(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	if (!kwin->mirrorStarted)
		return;
	for (UINT32 i = 0; i < kwin->outputCount; i++)
	{
		kwinOutput* output = &kwin->outputs[i];
		const kwinWlOutput* entry = kwin_output_entry(kwin, output);
		if (!entry)
			continue;
		UINT32 width = 0;
		UINT32 height = 0;
		kwin_wl_output_size(entry, &width, &height);
		/* a new size comes as the stream's new format: kwin_on_param_changed */
		if ((width > 0) && (height > 0))
			kwin_stream_size(output, width, height);
	}
	if (kwin_mirror_place(kwin))
	{
		kwin_desktop_changed(kwin);
		WLog_INFO(TAG, "the user's outputs moved: the desktop is %" PRIu32 "x%" PRIu32, kwin->width,
		          kwin->height);
	}
	else
		/* a scale may change with no output moving: the pointer's map still follows */
		kwin_update_places(kwin);
}

static void kwin_wl_output_geometry(void* data, WINPR_ATTR_UNUSED struct wl_output* output,
                                    int32_t x, int32_t y, WINPR_ATTR_UNUSED int32_t physicalWidth,
                                    WINPR_ATTR_UNUSED int32_t physicalHeight,
                                    WINPR_ATTR_UNUSED int32_t subpixel,
                                    WINPR_ATTR_UNUSED const char* make,
                                    WINPR_ATTR_UNUSED const char* model, int32_t transform)
{
	kwinWlOutput* entry = (kwinWlOutput*)data;
	WINPR_ASSERT(entry);
	entry->x = x;
	entry->y = y;
	entry->transform = transform;
}

static void kwin_wl_output_mode(void* data, WINPR_ATTR_UNUSED struct wl_output* output,
                                uint32_t flags, int32_t width, int32_t height,
                                WINPR_ATTR_UNUSED int32_t refresh)
{
	kwinWlOutput* entry = (kwinWlOutput*)data;
	WINPR_ASSERT(entry);
	if ((flags & WL_OUTPUT_MODE_CURRENT) == 0)
		return;
	entry->modeWidth = width;
	entry->modeHeight = height;
}

static void kwin_wl_output_done(void* data, WINPR_ATTR_UNUSED struct wl_output* output)
{
	kwinWlOutput* entry = (kwinWlOutput*)data;
	WINPR_ASSERT(entry);
	WINPR_ASSERT(entry->kwin);
	entry->kwin->mirrorStale = TRUE;
}

static void kwin_wl_output_scale_event(void* data, WINPR_ATTR_UNUSED struct wl_output* output,
                                       int32_t factor)
{
	kwinWlOutput* entry = (kwinWlOutput*)data;
	WINPR_ASSERT(entry);
	entry->scale = factor;
}

static void kwin_wl_output_name(void* data, WINPR_ATTR_UNUSED struct wl_output* output,
                                const char* name)
{
	kwinWlOutput* entry = (kwinWlOutput*)data;
	WINPR_ASSERT(entry);
	(void)_snprintf(entry->name, sizeof(entry->name), "%s", name ? name : "");
}

static void kwin_wl_output_description(WINPR_ATTR_UNUSED void* data,
                                       WINPR_ATTR_UNUSED struct wl_output* output,
                                       WINPR_ATTR_UNUSED const char* description)
{
}

static const struct wl_output_listener kwin_wl_output_listener = {
	.geometry = kwin_wl_output_geometry,
	.mode = kwin_wl_output_mode,
	.done = kwin_wl_output_done,
	.scale = kwin_wl_output_scale_event,
	.name = kwin_wl_output_name,
	.description = kwin_wl_output_description,
};

/* MIRROR: every wl_output, version 4 for its name (its device's) */
static void kwin_mirror_bind_output(kwinShadowSubsystem* kwin, struct wl_registry* registry,
                                    uint32_t name, uint32_t version)
{
	WINPR_ASSERT(kwin);
	for (size_t i = 0; i < ARRAYSIZE(kwin->wlOutputs); i++)
	{
		kwinWlOutput* entry = &kwin->wlOutputs[i];
		if (entry->output)
			continue;
		*entry = (kwinWlOutput){ .kwin = kwin, .global = name, .scale = 1 };
		entry->output = wl_registry_bind(registry, name, &wl_output_interface,
		                                 MIN(version, KWIN_OUTPUT_VERSION));
		if (!entry->output)
			return;
		(void)wl_output_add_listener(entry->output, &kwin_wl_output_listener, entry);
		/* the first one stands for KWin's output in the checks of the init */
		if (!kwin->output)
			kwin->output = entry->output;
		return;
	}
}

static void kwin_registry_global(void* data, struct wl_registry* registry, uint32_t name,
                                 const char* interface, uint32_t version)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(interface);

	/* the clipboard's: ext_data_control_manager_v1 and the seat */
	if (wayland_clipboard_global(kwin->clipboard, registry, name, interface, version))
		return;

	/* KWin's protocols change between releases: what is bound depends on what is offered */
	if (strcmp(interface, wl_output_interface.name) == 0)
	{
		/* MIRROR: every output is shared */
		if (!kwin->headless)
			kwin_mirror_bind_output(kwin, registry, name, version);
		else if (!kwin->output)
			kwin->output = wl_registry_bind(registry, name, &wl_output_interface, 1);
	}
	else if (strcmp(interface, zkde_screencast_unstable_v1_interface.name) == 0)
	{
		kwin->screencastOffered = version;
		if (!kwin->screencast)
			kwin->screencast =
			    wl_registry_bind(registry, name, &zkde_screencast_unstable_v1_interface,
			                     MIN(version, KWIN_SCREENCAST_VERSION));
	}
	else if (strcmp(interface, kde_output_device_registry_v2_interface.name) == 0)
	{
		kwin->deviceRegistryOffered = version;
		if (!kwin->deviceRegistry && (version >= KWIN_DEVICE_REGISTRY_VERSION))
		{
			kwin->deviceRegistry =
			    wl_registry_bind(registry, name, &kde_output_device_registry_v2_interface,
			                     KWIN_DEVICE_REGISTRY_VERSION);
			if (kwin->deviceRegistry)
				(void)kde_output_device_registry_v2_add_listener(
				    kwin->deviceRegistry, &kwin_device_registry_listener, kwin);
		}
	}
	else if (strcmp(interface, kde_output_management_v2_interface.name) == 0)
	{
		kwin->managementOffered = version;
		if (!kwin->management && (version >= KWIN_MANAGEMENT_VERSION))
			kwin->management = wl_registry_bind(
			    registry, name, &kde_output_management_v2_interface,
			    MIN(version, (uint32_t)kde_output_management_v2_interface.version));
	}
	else if (strcmp(interface, org_kde_kwin_dpms_manager_interface.name) == 0)
	{
		if (!kwin->dpms)
			kwin->dpms = wl_registry_bind(registry, name, &org_kde_kwin_dpms_manager_interface, 1);
	}
}

/* MIRROR: an output the user took away; its stream closes (kwin_stream_closed) */
static void kwin_registry_global_remove(void* data, WINPR_ATTR_UNUSED struct wl_registry* registry,
                                        uint32_t name)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	for (UINT32 i = 0; i < ARRAYSIZE(kwin->wlOutputs); i++)
	{
		kwinWlOutput* entry = &kwin->wlOutputs[i];
		if (!entry->output || (entry->global != name))
			continue;
		for (UINT32 k = 0; k < kwin->outputCount; k++)
		{
			if (kwin->outputs[k].used && (kwin->outputs[k].wlIndex == i))
				kwin->outputs[k].wlIndex = UINT32_MAX;
		}
		WLog_INFO(TAG, "the user's output %s went away", entry->name[0] ? entry->name : "?");
		/* the first stands for KWin's output until the subsystem goes (uninit) */
		if (entry->output != kwin->output)
			wl_output_destroy(entry->output);
		*entry = (kwinWlOutput){ .kwin = kwin };
	}
}

static const struct wl_registry_listener kwin_registry_listener = {
	.global = kwin_registry_global,
	.global_remove = kwin_registry_global_remove,
};

/* Reads and dispatches what KWin sent, without blocking: the subsystem thread only */
WINPR_ATTR_NODISCARD
static BOOL kwin_dispatch(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(kwin->display);

	while (wl_display_prepare_read(kwin->display) != 0)
	{
		if (wl_display_dispatch_pending(kwin->display) < 0)
			return FALSE;
	}
	(void)wl_display_flush(kwin->display);
	struct pollfd pfd = { .fd = wl_display_get_fd(kwin->display), .events = POLLIN, .revents = 0 };
	if ((poll(&pfd, 1, 0) > 0) && (pfd.revents & POLLIN))
		(void)wl_display_read_events(kwin->display);
	else
		wl_display_cancel_read(kwin->display);
	(void)wl_display_dispatch_pending(kwin->display);
	/* one change of the user's comes as events of several objects: followed once, after them all,
	 * so that no client sees a desktop of new scales at old places */
	if (kwin->mirrorStale)
	{
		kwin->mirrorStale = FALSE;
		kwin_mirror_follow(kwin);
	}
	(void)wl_display_flush(kwin->display);
	return wl_display_get_error(kwin->display) == 0;
}

/* Waits for the shared output's PipeWire node */
WINPR_ATTR_NODISCARD
static BOOL kwin_wait_for_node(kwinShadowSubsystem* kwin, const kwinOutput* output)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(output);

	const UINT64 start = GetTickCount64();
	while (!output->haveNode && !output->streamFailed && !kwin->closed)
	{
		if (GetTickCount64() - start > KWIN_STREAM_TIMEOUT_MS)
		{
			WLog_ERR(TAG, "KWin did not announce the PipeWire node of its output");
			return FALSE;
		}
		(void)wl_display_flush(kwin->display);
		struct pollfd pfd = { .fd = wl_display_get_fd(kwin->display),
			                  .events = POLLIN,
			                  .revents = 0 };
		if ((poll(&pfd, 1, 100) > 0) && (wl_display_dispatch(kwin->display) < 0))
			return FALSE;
	}
	return output->haveNode && !output->streamFailed && !kwin->closed;
}

/* Init: a stream of every output KWin has, the primary first (its devices' priority), then left
 * to right; each at its own size, in its place in KWin's layout. No output is sized or made. */
WINPR_ATTR_NODISCARD
static BOOL kwin_mirror_start(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	UINT32 order[KWIN_SHADOW_MAX_OUTPUTS] = WINPR_C_ARRAY_INIT;
	UINT32 count = 0;
	for (UINT32 i = 0; i < ARRAYSIZE(kwin->wlOutputs); i++)
	{
		const kwinWlOutput* entry = &kwin->wlOutputs[i];
		if (!entry->output || (count >= ARRAYSIZE(order)))
			continue;
		const UINT32 priority = kwin_wl_output_priority(kwin, entry);
		UINT32 j = count++;
		for (; j > 0; j--)
		{
			const kwinWlOutput* before = &kwin->wlOutputs[order[j - 1]];
			const UINT32 p = kwin_wl_output_priority(kwin, before);
			const BOOL after =
			    (p < priority) ||
			    ((p == priority) &&
			     ((before->x < entry->x) || ((before->x == entry->x) && (before->y <= entry->y))));
			if (after)
				break;
			order[j] = order[j - 1];
		}
		order[j] = i;
	}
	if (count == 0)
		return FALSE;

	for (UINT32 i = 0; i < count; i++)
	{
		kwinOutput* output = &kwin->outputs[i];
		const kwinWlOutput* entry = &kwin->wlOutputs[order[i]];
		output->used = TRUE;
		output->primary = (i == 0);
		output->wlIndex = order[i];
		(void)_snprintf(output->name, sizeof(output->name), "%.31s", entry->name);
		output->stream = zkde_screencast_unstable_v1_stream_output(kwin->screencast, entry->output,
		                                                           KWIN_POINTER_METADATA);
		if (!output->stream || (zkde_screencast_stream_unstable_v1_add_listener(
		                            output->stream, &kwin_stream_listener, output) != 0))
		{
			WLog_ERR(TAG, "cannot ask KWin to cast its output %s", entry->name);
			return FALSE;
		}
	}
	kwin->outputCount = count;
	kwin_mirror_place(kwin);

	for (UINT32 i = 0; i < count; i++)
	{
		kwinOutput* output = &kwin->outputs[i];
		if (kwin_wait_for_node(kwin, output))
			continue;
		if (i == 0)
			return FALSE;
		/* another output: the desktop goes on without it */
		WLog_WARN(TAG, "KWin does not cast its output %s: left out", output->name);
		kwin_output_close(output);
	}
	if (!kwin_pipewire_connect(kwin))
		return FALSE;
	for (UINT32 i = 0; i < count; i++)
	{
		kwinOutput* output = &kwin->outputs[i];
		const kwinWlOutput* entry = kwin_output_entry(kwin, output);
		if (!entry)
			continue;
		UINT32 width = 0;
		UINT32 height = 0;
		kwin_wl_output_size(entry, &width, &height);
		output->wantWidth =
		    (width > 0) ? width : ((kwin->outputWidth > 0) ? kwin->outputWidth : 1920);
		output->wantHeight =
		    (height > 0) ? height : ((kwin->outputHeight > 0) ? kwin->outputHeight : 1080);
		WLog_INFO(TAG, "the user's output %s: %" PRIu32 "x%" PRIu32 " at %" PRId32 ",%" PRId32 "%s",
		          entry->name[0] ? entry->name : "?", output->wantWidth, output->wantHeight,
		          output->x, output->y, output->primary ? ", the primary" : "");
		if (!kwin_output_connect(kwin, output, output->wantWidth, output->wantHeight))
		{
			if (i == 0)
				return FALSE;
			kwin_output_close(output);
		}
	}
	return TRUE;
}

/* ------------------------------------------------------------------------ */
/* input                                                                     */
/* ------------------------------------------------------------------------ */

/* under inputLock */
static void kwin_process_ei_events(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	struct ei_event* e = nullptr;

	ei_dispatch(kwin->ei);
	while ((e = ei_get_event(kwin->ei)) != nullptr)
	{
		struct ei_device* dev = ei_event_get_device(e);

		switch (ei_event_get_type(e))
		{
			case EI_EVENT_SEAT_ADDED:
				ei_seat_bind_capabilities(ei_event_get_seat(e), EI_DEVICE_CAP_POINTER_ABSOLUTE,
				                          EI_DEVICE_CAP_KEYBOARD, EI_DEVICE_CAP_BUTTON,
				                          EI_DEVICE_CAP_SCROLL, nullptr);
				break;
			case EI_EVENT_DEVICE_ADDED:
				/* KWin gives a new keyboard when the layout changes and a new pointer when the
				 * outputs change: the newest one counts */
				if (ei_device_has_capability(dev, EI_DEVICE_CAP_KEYBOARD))
				{
					ei_device_unref(kwin->keyboard);
					kwin->keyboard = ei_device_ref(dev);
					kwin->keyboardReady = FALSE;
				}
				if (ei_device_has_capability(dev, EI_DEVICE_CAP_POINTER_ABSOLUTE))
				{
					ei_device_unref(kwin->pointer);
					kwin->pointer = ei_device_ref(dev);
					kwin->pointerReady = FALSE;
				}
				WLog_DBG(TAG, "libei device '%s'", ei_device_get_name(dev));
				break;
			case EI_EVENT_DEVICE_RESUMED:
				ei_device_start_emulating(dev, ++kwin->sequence);
				if (dev == kwin->keyboard)
					kwin->keyboardReady = TRUE;
				if (dev == kwin->pointer)
					kwin->pointerReady = TRUE;
				break;
			case EI_EVENT_DEVICE_PAUSED:
				if (dev == kwin->keyboard)
					kwin->keyboardReady = FALSE;
				if (dev == kwin->pointer)
					kwin->pointerReady = FALSE;
				break;
			case EI_EVENT_DEVICE_REMOVED:
				if (dev == kwin->keyboard)
				{
					kwin->keyboard = ei_device_unref(kwin->keyboard);
					kwin->keyboardReady = FALSE;
				}
				if (dev == kwin->pointer)
				{
					kwin->pointer = ei_device_unref(kwin->pointer);
					kwin->pointerReady = FALSE;
				}
				break;
			case EI_EVENT_KEYBOARD_MODIFIERS:
				kwin->lockedMods = ei_event_keyboard_get_xkb_mods_locked(e);
				kwin->lockedModsKnown = TRUE;
				WLog_DBG(TAG, "keyboard: locked modifiers 0x%08" PRIx32, kwin->lockedMods);
				break;
			case EI_EVENT_DISCONNECT:
				kwin->inputGone = TRUE;
				break;
			default:
				break;
		}
		ei_event_unref(e);
	}
}

/* Asks KWin for a libei connection, at the start and again when one was lost: each call gives one
 * of its own, with new devices. KWin ends it when this D-Bus connection goes, so that stays open.
 */
WINPR_ATTR_NODISCARD
static BOOL kwin_input_connect(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* call = nullptr;
	sd_bus_message* reply = nullptr;
	struct ei* ei = nullptr;
	int fd = -1;
	int cookie = 0;
	int rc = 0;

	kwin->inputConnectAt = GetTickCount64();
	/* a new D-Bus connection each time: KWin drops what the old one held */
	kwin->bus = sd_bus_flush_close_unref(kwin->bus);
	rc = sd_bus_open_user(&kwin->bus);
	if (rc >= 0)
		rc = sd_bus_message_new_method_call(kwin->bus, &call, "org.kde.KWin",
		                                    "/org/kde/KWin/EIS/RemoteDesktop",
		                                    "org.kde.KWin.EIS.RemoteDesktop", "connectToEIS");
	if (rc >= 0)
		rc = sd_bus_message_append(call, "i", KWIN_EIS_KEYBOARD | KWIN_EIS_POINTER);
	if (rc >= 0)
		rc = sd_bus_call(kwin->bus, call, KWIN_INPUT_CALL_TIMEOUT_US, &err, &reply);
	if (rc >= 0)
		rc = sd_bus_message_read(reply, "hi", &fd, &cookie);
	if (rc < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		/* a KWin without it (older than 6.1, or built without libeis); one that just starts may
		 * offer it a moment later */
		const BOOL unknown = sd_bus_error_has_name(&err, SD_BUS_ERROR_UNKNOWN_OBJECT) ||
		                     sd_bus_error_has_name(&err, SD_BUS_ERROR_UNKNOWN_INTERFACE) ||
		                     sd_bus_error_has_name(&err, SD_BUS_ERROR_UNKNOWN_METHOD);
		if (!unknown)
			kwin->inputUnknownAt = 0;
		else if (kwin->inputUnknownAt == 0)
			kwin->inputUnknownAt = kwin->inputConnectAt;
		const BOOL off =
		    unknown && (kwin->inputConnectAt - kwin->inputUnknownAt >= KWIN_INPUT_OFF_MS);
		(void)InterlockedExchange(&kwin->inputOff, off ? 1 : 0);
		WLog_WARN(TAG, "KWin gave no libei connection: %s: the clients can only watch%s",
		          err.message ? err.message : winpr_strerror(-rc, buffer, sizeof(buffer)),
		          off ? " (this KWin does not offer input through libei)" : " until it works");
		goto out;
	}

	kwin->inputUnknownAt = 0;
	/* the reply owns the fd */
	fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
	ei = (fd >= 0) ? ei_new_sender(kwin) : nullptr;
	if (!ei)
	{
		if (fd >= 0)
			close(fd);
		WLog_WARN(TAG, "no libei context: the clients can only watch until it works");
		goto out;
	}
	ei_configure_name(ei, "FreeRDP shadow server");
	if (ei_setup_backend_fd(ei, fd) != 0)
	{
		WLog_WARN(TAG, "libei setup failed: the clients can only watch until it works");
		ei = ei_unref(ei);
	}

out:
	sd_bus_error_free(&err);
	sd_bus_message_unref(reply);
	sd_bus_message_unref(call);
	if (!ei)
		return FALSE;
	EnterCriticalSection(&kwin->inputLock);
	kwin->ei = ei;
	kwin->inputGone = FALSE;
	LeaveCriticalSection(&kwin->inputLock);
	return TRUE;
}

/* under inputLock */
static void kwin_input_drop(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	kwin->keyboard = ei_device_unref(kwin->keyboard);
	kwin->pointer = ei_device_unref(kwin->pointer);
	kwin->keyboardReady = FALSE;
	kwin->pointerReady = FALSE;
	kwin->lockedModsKnown = FALSE;
	kwin->ei = ei_unref(kwin->ei);
	kwin->inputGone = FALSE;
}

/* Subsystem thread, as the Mutter subsystem's mutter_input_check: a libei connection that was
 * closed with the session going on is made again, at once the first time, then with longer waits.
 * KWin releases what the old one's devices held. The clients are told when it takes longer, and
 * when it is over. */
static void kwin_input_check(kwinShadowSubsystem* kwin, HANDLE* eiEvent)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(eiEvent);

	if (kwin->closed || kwin->inputOff)
		return;

	const UINT64 now = GetTickCount64();
	EnterCriticalSection(&kwin->inputLock);
	const BOOL devices = kwin->pointerReady && kwin->keyboardReady;
	/* also a new connection KWin gives no devices */
	const BOOL gone =
	    kwin->ei && (kwin->inputGone || (kwin->inputLostAt && !devices &&
	                                     (now - kwin->inputConnectAt > KWIN_INPUT_RETRY_MAX_MS)));
	const BOOL ready = kwin->ei && !gone && devices;
	LeaveCriticalSection(&kwin->inputLock);

	if (ready)
	{
		if (kwin->inputLostAt)
		{
			WLog_INFO(TAG, "input works again after %" PRIu64 " ms", now - kwin->inputLostAt);
			if (kwin->inputTold)
				shadow_subsystem_notice(&kwin->common, nullptr,
				                        "The desktop takes the mouse and keyboard again.");
			kwin->inputRetryDelay = MIN(kwin->inputRetryDelay, KWIN_INPUT_RETRY_MIN_MS);
		}
		(void)InterlockedExchange(&kwin->inputTold, 0);
		kwin->inputLostAt = 0;
		return;
	}

	if (gone)
	{
		/* one that worked for a while: at once; one that went at once: later and later */
		if (now - kwin->inputConnectAt > KWIN_INPUT_RETRY_MAX_MS)
			kwin->inputRetryDelay = 0;
		kwin->inputRetryAt = now + kwin->inputRetryDelay;
		WLog_WARN(TAG,
		          "the libei connection to KWin is closed: connecting the input again in %" PRIu32
		          " ms",
		          kwin->inputRetryDelay);
		if (*eiEvent)
			(void)CloseHandle(*eiEvent);
		*eiEvent = nullptr;
		EnterCriticalSection(&kwin->inputLock);
		kwin_input_drop(kwin);
		LeaveCriticalSection(&kwin->inputLock);
	}
	if (!kwin->ei && !kwin->inputLostAt)
		kwin->inputLostAt = now;

	/* a call that waits for KWin, up to KWIN_INPUT_CALL_TIMEOUT_US: not while it ends */
	if (!kwin->ei && !session_end_bus_ends(kwin->sessionEnd) && (now >= kwin->inputRetryAt))
	{
		kwin->inputRetryDelay =
		    MIN(MAX(2 * kwin->inputRetryDelay, KWIN_INPUT_RETRY_MIN_MS), KWIN_INPUT_RETRY_MAX_MS);
		if (kwin_input_connect(kwin))
			*eiEvent = CreateFileDescriptorEventA(nullptr, FALSE, FALSE, ei_get_fd(kwin->ei),
			                                      WINPR_FD_READ);
		else if (InterlockedCompareExchange(&kwin->inputOff, 0, 0) != 0)
		{
			/* it will not come: nothing to wait for */
			shadow_subsystem_notice(&kwin->common, nullptr, KWIN_INPUT_OFF_TEXT);
			return;
		}
		else
			kwin->inputRetryAt = GetTickCount64() + kwin->inputRetryDelay;
	}

	/* not offered (yet): that has its own notice */
	if (kwin->inputLostAt && !kwin->inputUnknownAt && !kwin->inputTold &&
	    (now - kwin->inputLostAt >= KWIN_INPUT_TELL_MS))
	{
		(void)InterlockedExchange(&kwin->inputTold, 1);
		WLog_WARN(TAG, "no input for %" PRIu64 " ms: the clients are told",
		          now - kwin->inputLostAt);
		shadow_subsystem_notice(&kwin->common, nullptr, KWIN_INPUT_LOST_TEXT);
	}
}

/* A client's thread, after it sent input. An event outside ei_dispatch: libei just closed the
 * connection (it does when something is sent to a device KWin is taking away). Nothing on its fd
 * tells the subsystem thread, which may sleep for a second. */
static void kwin_input_unlock(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	BOOL gone = FALSE;
	if (kwin->ei && !kwin->inputGone)
	{
		struct ei_event* e = ei_peek_event(kwin->ei);
		gone = e && (ei_event_get_type(e) == EI_EVENT_DISCONNECT);
		ei_event_unref(e);
		if (gone)
			kwin->inputGone = TRUE;
	}
	LeaveCriticalSection(&kwin->inputLock);
	if (gone && !MessageQueue_Post(kwin->common.MsgPipe->In, nullptr, KWIN_MSG_INPUT_GONE, nullptr,
	                               nullptr))
		WLog_WARN(TAG, "cannot wake the subsystem's thread");
}

/* under inputLock */
static void kwin_key(kwinShadowSubsystem* kwin, uint32_t code, BOOL down)
{
	WINPR_ASSERT(kwin);

	if (!kwin->keyboard || !kwin->keyboardReady)
		return;
	/* KWin keeps the modifier state itself, as for a real keyboard */
	ei_device_keyboard_key(kwin->keyboard, code, down);
	ei_device_frame(kwin->keyboard, ei_now(kwin->ei));

	/* KWin reports the new locks later: until then follow the lock keys pressed here, or a
	 * Synchronize that comes first would tap them again and undo them */
	if (down && (code == KEY_CAPSLOCK))
		kwin->lockedMods ^= KWIN_MOD_LOCK;
	if (down && (code == KEY_NUMLOCK))
		kwin->lockedMods ^= KWIN_MOD_NUM;
}

WINPR_ATTR_NODISCARD
static BOOL kwin_shadow_input_synchronize_event(rdpShadowSubsystem* subsystem,
                                                rdpShadowClient* client, UINT32 flags)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	if (!kwin || !client)
		return FALSE;

	EnterCriticalSection(&kwin->inputLock);
	/* KWin tells the locks with the first change of a modifier: before that they are unknown and
	 * stay as they are */
	if (kwin->lockedModsKnown)
	{
		/* the client's lock keys win: tap each one that differs */
		const BOOL caps = (flags & KBD_SYNC_CAPS_LOCK) != 0;
		const BOOL num = (flags & KBD_SYNC_NUM_LOCK) != 0;
		if (caps != ((kwin->lockedMods & KWIN_MOD_LOCK) != 0))
		{
			kwin_key(kwin, KEY_CAPSLOCK, TRUE);
			kwin_key(kwin, KEY_CAPSLOCK, FALSE);
		}
		if (num != ((kwin->lockedMods & KWIN_MOD_NUM) != 0))
		{
			kwin_key(kwin, KEY_NUMLOCK, TRUE);
			kwin_key(kwin, KEY_NUMLOCK, FALSE);
		}
	}
	kwin_input_unlock(kwin);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL kwin_shadow_input_keyboard_event(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                             UINT16 flags, UINT8 code)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	if (!kwin || !client)
		return FALSE;

	DWORD scancode = code;
	if (flags & KBD_FLAGS_EXTENDED)
		scancode |= KBDEXT;

	DWORD vkcode = GetVirtualKeyCodeFromVirtualScanCode(scancode, WINPR_KBD_TYPE_IBM_ENHANCED);
	if (flags & KBD_FLAGS_EXTENDED)
		vkcode |= KBDEXT;
	/* WinPR's evdev table is indexed by the Linux input codes libei takes */
	const DWORD keycode = GetKeycodeFromVirtualKeyCode(vkcode, WINPR_KEYCODE_TYPE_EVDEV);
	if (keycode == 0)
	{
		WLog_DBG(TAG, "no key for scancode 0x%04" PRIx32, scancode);
		return TRUE;
	}

	/* a key is pressed unless the release flag is set (KBD_FLAGS_DOWN marks a repeat) */
	const BOOL down = (flags & KBD_FLAGS_RELEASE) == 0;

	EnterCriticalSection(&kwin->inputLock);
	kwin_key(kwin, keycode, down);
	kwin_input_unlock(kwin);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL kwin_shadow_input_unicode_keyboard_event(rdpShadowSubsystem* subsystem,
                                                     rdpShadowClient* client, UINT16 flags,
                                                     UINT16 code)
{
	if (!subsystem || !client)
		return FALSE;

	/* only key codes are sent; typing a character needs a key in the keymap */
	WLog_DBG(TAG, "unicode key U+%04" PRIX16 " (flags 0x%04" PRIx16 ") not supported", code, flags);
	return TRUE;
}

/* under inputLock: a position in KWin's logical space, where the pointer's regions are KWin's
 * outputs. libei drops one outside of them all (monitors of different heights): the nearest point
 * inside is sent then. */
static void kwin_pointer_send(kwinShadowSubsystem* kwin, double x, double y)
{
	WINPR_ASSERT(kwin);

	double best = -1.0;
	double px = x;
	double py = y;
	struct ei_region* region = nullptr;
	for (size_t index = 0; (region = ei_device_get_region(kwin->pointer, index)) != nullptr;
	     index++)
	{
		const double left = ei_region_get_x(region);
		const double top = ei_region_get_y(region);
		/* the right and bottom edges are the next output's: half a pixel inside */
		const double cx = MIN(MAX(x, left), left + ei_region_get_width(region) - 0.5);
		const double cy = MIN(MAX(y, top), top + ei_region_get_height(region) - 0.5);
		const double off = (cx - x) * (cx - x) + (cy - y) * (cy - y);
		if ((best < 0.0) || (off < best))
		{
			best = off;
			px = cx;
			py = cy;
		}
	}
	kwin->pointerInput = GetTickCount64();
	ei_device_pointer_motion_absolute(kwin->pointer, px, py);
	ei_device_frame(kwin->pointer, ei_now(kwin->ei));
}

/* under inputLock: KWin's space at scale 1 is the output's, which starts at 0,0 */
static void kwin_pointer_move(kwinShadowSubsystem* kwin, UINT16 x, UINT16 y)
{
	WINPR_ASSERT(kwin);

	/* MIRROR: the monitor under the pointer, its pixels to its place in KWin's logical space */
	if (!kwin->headless && (kwin->placeCount > 0))
	{
		const kwinPlace* place = &kwin->places[0];
		INT64 best = INT64_MAX;
		for (UINT32 i = 0; i < kwin->placeCount; i++)
		{
			const kwinPlace* p = &kwin->places[i];
			const INT64 dx =
			    (x < p->x)
			        ? (INT64)p->x - x
			        : (((INT64)x >= (INT64)p->x + p->width) ? (INT64)x - p->x - p->width + 1 : 0);
			const INT64 dy =
			    (y < p->y)
			        ? (INT64)p->y - y
			        : (((INT64)y >= (INT64)p->y + p->height) ? (INT64)y - p->y - p->height + 1 : 0);
			if (dx + dy < best)
			{
				best = dx + dy;
				place = p;
			}
		}
		const INT64 lx = MIN(MAX((INT64)x - place->x, 0), (INT64)place->width - 1);
		const INT64 ly = MIN(MAX((INT64)y - place->y, 0), (INT64)place->height - 1);
		kwin_pointer_send(kwin, place->logicalX + (double)lx / place->scale,
		                  place->logicalY + (double)ly / place->scale);
		return;
	}

	const UINT32 px = MIN((UINT32)x, (kwin->width > 0) ? kwin->width - 1 : 0);
	const UINT32 py = MIN((UINT32)y, (kwin->height > 0) ? kwin->height - 1 : 0);
	kwin_pointer_send(kwin, px, py);
}

/* under inputLock */
static void kwin_pointer_button(kwinShadowSubsystem* kwin, uint32_t button, BOOL down)
{
	WINPR_ASSERT(kwin);

	ei_device_button_button(kwin->pointer, button, down);
	ei_device_frame(kwin->pointer, ei_now(kwin->ei));
}

/* under inputLock; 120 is one notch, as in RDP. RDP: positive turns away from the user (up) or to
 * the right; libei: positive scrolls down or to the right */
static void kwin_pointer_wheel(kwinShadowSubsystem* kwin, UINT16 flags, BOOL horizontal)
{
	WINPR_ASSERT(kwin);

	INT32 value = flags & 0xFF;
	if (flags & PTR_FLAGS_WHEEL_NEGATIVE)
		value -= 0x100;
	if (horizontal)
		ei_device_scroll_discrete(kwin->pointer, value, 0);
	else
		ei_device_scroll_discrete(kwin->pointer, 0, -value);
	ei_device_frame(kwin->pointer, ei_now(kwin->ei));
}

WINPR_ATTR_NODISCARD
static BOOL kwin_shadow_input_mouse_event(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                          UINT16 flags, UINT16 x, UINT16 y)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	if (!kwin || !client)
		return FALSE;

	EnterCriticalSection(&kwin->inputLock);
	if (kwin->pointer && kwin->pointerReady)
	{
		if (flags & PTR_FLAGS_WHEEL)
			kwin_pointer_wheel(kwin, flags, FALSE);
		else if (flags & PTR_FLAGS_HWHEEL)
			kwin_pointer_wheel(kwin, flags, TRUE);
		else
		{
			/* button events carry the position too */
			kwin_pointer_move(kwin, x, y);

			const BOOL down = (flags & PTR_FLAGS_DOWN) != 0;
			if (flags & PTR_FLAGS_BUTTON1)
				kwin_pointer_button(kwin, BTN_LEFT, down);
			else if (flags & PTR_FLAGS_BUTTON2)
				kwin_pointer_button(kwin, BTN_RIGHT, down);
			else if (flags & PTR_FLAGS_BUTTON3)
				kwin_pointer_button(kwin, BTN_MIDDLE, down);
		}
	}
	kwin_input_unlock(kwin);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL kwin_shadow_input_extended_mouse_event(rdpShadowSubsystem* subsystem,
                                                   rdpShadowClient* client, UINT16 flags, UINT16 x,
                                                   UINT16 y)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	if (!kwin || !client)
		return FALSE;

	EnterCriticalSection(&kwin->inputLock);
	if (kwin->pointer && kwin->pointerReady)
	{
		kwin_pointer_move(kwin, x, y);

		const BOOL down = (flags & PTR_XFLAGS_DOWN) != 0;
		if ((flags & PTR_XFLAGS_BUTTON1) != 0)
			kwin_pointer_button(kwin, BTN_SIDE, down);
		else if ((flags & PTR_XFLAGS_BUTTON2) != 0)
			kwin_pointer_button(kwin, BTN_EXTRA, down);
	}
	kwin_input_unlock(kwin);
	return TRUE;
}

/* ------------------------------------------------------------------------ */
/* login                                                                     */
/* ------------------------------------------------------------------------ */

/* the session's own user with their account's password: this client may unlock it */
static void kwin_shadow_client_logged_in(rdpShadowSubsystem* subsystem, rdpShadowClient* client)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);

	void* older = nullptr;
	do
	{
		older = kwin->pamClient;
	} while (InterlockedCompareExchangePointer(&kwin->pamClient, client, older) != older);
}

#ifdef WITH_PAM
typedef struct
{
	const char* user;
	const char* password;
} KWIN_SHADOW_PAM_DATA;

WINPR_ATTR_NODISCARD
static int kwin_shadow_pam_conv(int num_msg, const struct pam_message** msg,
                                struct pam_response** resp, void* appdata_ptr)
{
	const KWIN_SHADOW_PAM_DATA* data = (const KWIN_SHADOW_PAM_DATA*)appdata_ptr;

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
 * the password of their account (as mutter_shadow_pam_authenticate) */
WINPR_ATTR_NODISCARD
static int kwin_shadow_pam_authenticate(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                                        WINPR_ATTR_UNUSED rdpShadowClient* client, const char* user,
                                        WINPR_ATTR_UNUSED const char* domain, const char* password)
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

	KWIN_SHADOW_PAM_DATA data = { .user = user, .password = password };
	const struct pam_conv conv = { .conv = kwin_shadow_pam_conv, .appdata_ptr = &data };
	pam_handle_t* handle = nullptr;

	const char* service = shadow_pam_service("");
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
	if (status != PAM_SUCCESS)
		return -1;
	return 1;
}
#endif

/* ------------------------------------------------------------------------ */
/* the subsystem                                                             */
/* ------------------------------------------------------------------------ */

/* the next frame goes out whole, and the cursor again */
static void kwin_shadow_refresh(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	for (UINT32 i = 0; i < kwin->outputCount; i++)
		kwin->outputs[i].fullPaint = TRUE;
	kwin->cursorResend = TRUE;
	if (kwin->cursorPixels)
		kwin_cursor_send_shape(kwin, kwin->cursorPixels, kwin->cursorWidth, kwin->cursorHeight,
		                       kwin->cursorXHot, kwin->cursorYHot);
	else
		kwin_cursor_send_default(kwin);

	rdpShadowServer* server = kwin->common.server;
	rdpShadowSurface* surface = server ? server->surface : nullptr;
	if (!surface)
		return;

	/* KWin sends a frame only once something changes: send the surface again */
	EnterCriticalSection(&surface->lock);
	const RECTANGLE_16 all = { 0, 0, (UINT16)surface->width, (UINT16)surface->height };
	if (!region16_union_rect(&surface->invalidRegion, &surface->invalidRegion, &all))
		WLog_ERR(TAG, "cannot mark the screen changed");
	LeaveCriticalSection(&surface->lock);

	if (ArrayList_Count(server->clients) > 0)
	{
		/* the same picture again, no capture */
		kwin->common.captureStartNs = 0;
		kwin->common.captureNs = 0;
		shadow_subsystem_frame_update(&kwin->common);
	}

	EnterCriticalSection(&surface->lock);
	region16_clear(&surface->invalidRegion);
	LeaveCriticalSection(&surface->lock);
}

/* Subsystem thread: a desktop left alone switches its screens off, and KWin draws nothing then: a
 * client that connects would see black until its first key or mouse move. Asked for directly, not
 * by some input: nobody knows where the pointer is, and KWin drops a scroll by nothing. One output
 * is enough, KWin switches them all; with the screens on nothing happens. */
static void kwin_wake_screens(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	/* MIRROR: the first output may have gone since */
	struct wl_output* output = kwin->headless ? kwin->output : nullptr;
	for (size_t i = 0; !output && (i < ARRAYSIZE(kwin->wlOutputs)); i++)
		output = kwin->wlOutputs[i].output;
	if (!kwin->dpms || !output || kwin->closed)
		return;

	struct org_kde_kwin_dpms* dpms = org_kde_kwin_dpms_manager_get(kwin->dpms, output);
	if (!dpms)
		return;
	org_kde_kwin_dpms_set(dpms, ORG_KDE_KWIN_DPMS_MODE_ON);
	org_kde_kwin_dpms_release(dpms);
	(void)wl_display_flush(kwin->display);
}

/* ------------------------------------------------------------------------ */
/* several monitors                                                          */
/* ------------------------------------------------------------------------ */

/* A layout of the client's monitors, from a client thread to the subsystem thread */
typedef struct
{
	UINT32 count;
	rdpMonitor monitors[KWIN_SHADOW_MAX_OUTPUTS];
} KWIN_LAYOUT;

static void kwin_layout_message_free(wMessage* message)
{
	if (message)
		free(message->context);
}

/* the output device of an output: the shared one's, or the one KWin made, which KWin names
 * Virtual-<the name it was made with>; nullptr while KWin has not announced it */
WINPR_ATTR_NODISCARD
static struct kde_output_device_v2* kwin_output_device(const kwinShadowSubsystem* kwin,
                                                       const kwinOutput* output)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(output);
	if (output->index == 0)
		return kwin->device;
	for (UINT32 i = 0; i < kwin->deviceCount; i++)
	{
		const char* name = kwin->deviceNames[i];
		if ((strcmp(name, output->name) == 0) ||
		    ((strncmp(name, "Virtual-", 8) == 0) && (strcmp(name + 8, output->name) == 0)))
			return kwin->devices[i];
	}
	return nullptr;
}

static void kwin_layout_applied(void* data, struct kde_output_configuration_v2* config)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	kde_output_configuration_v2_destroy(config);
	kwin->layoutState = 2;
	WLog_INFO(TAG, "KWin has the client's layout: %" PRIu32 " outputs", kwin->outputCount);
}

static void kwin_layout_failed(void* data, struct kde_output_configuration_v2* config)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)data;
	WINPR_ASSERT(kwin);
	kde_output_configuration_v2_destroy(config);
	kwin->layoutState = 2;
	WLog_WARN(TAG, "KWin did not take the client's layout: the outputs stay where KWin put them");
}

static const struct kde_output_configuration_v2_listener kwin_layout_listener = {
	.applied = kwin_layout_applied,
	.failed = kwin_layout_failed,
	.failure_reason = kwin_config_failure_reason,
};

/* Subsystem thread: once every output's device is known, KWin gets the outputs' places (KWin's
 * space is then the desktop, which the pointer's positions are in) and their order, the
 * client's primary monitor first (Plasma's panel goes there) */
static void kwin_send_layout(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	/* MIRROR: the user's outputs stay where they are */
	if (!kwin->headless)
		return;
	if ((kwin->layoutState != 0) || !kwin->management || (kwin->outputCount < 2))
		return;
	for (UINT32 i = 0; i < kwin->outputCount; i++)
	{
		if (!kwin_output_device(kwin, &kwin->outputs[i]))
			return;
	}
	struct kde_output_configuration_v2* config =
	    kde_output_management_v2_create_configuration(kwin->management);
	if (!config)
		return;
	(void)kde_output_configuration_v2_add_listener(config, &kwin_layout_listener, kwin);
	uint32_t priority = 2;
	for (UINT32 i = 0; i < kwin->outputCount; i++)
	{
		const kwinOutput* output = &kwin->outputs[i];
		struct kde_output_device_v2* device = kwin_output_device(kwin, output);
		kde_output_configuration_v2_position(config, device, output->x, output->y);
		kde_output_configuration_v2_set_priority(config, device, output->primary ? 1 : priority++);
	}
	kde_output_configuration_v2_apply(config);
	kwin->layoutState = 1;
	WLog_INFO(TAG, "the client's layout to KWin: %" PRIu32 " outputs", kwin->outputCount);
}

/* Subsystem thread: the streams of the outputs KWin made since */
static void kwin_connect_outputs(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	for (UINT32 i = 1; i < kwin->outputCount; i++)
	{
		kwinOutput* output = &kwin->outputs[i];
		if (!output->used || !output->haveNode || output->pwStream)
			continue;
		if (!kwin_output_connect(kwin, output, output->wantWidth, output->wantHeight))
			WLog_ERR(TAG, "cannot receive the stream of output %" PRIu32, i);
	}
	kwin_send_layout(kwin);
}

/* whether monitor a goes after b: the client's primary first, then left to right, top to bottom */
WINPR_ATTR_NODISCARD
static BOOL kwin_monitor_after(const rdpMonitor* a, const rdpMonitor* b)
{
	if ((a->is_primary != 0) != (b->is_primary != 0))
		return b->is_primary != 0;
	return (a->x > b->x) || ((a->x == b->x) && (a->y > b->y));
}

/* Subsystem thread: an output per monitor of the client: KWin's own for the primary (the
 * session's windows are there and stay), one KWin makes for each other one. KWin's outputs keep
 * the size they were made with, so one whose monitor changed size is made again. */
static void kwin_apply_layout(kwinShadowSubsystem* kwin, const KWIN_LAYOUT* layout)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(layout);

	rdpMonitor monitors[KWIN_SHADOW_MAX_OUTPUTS] = WINPR_C_ARRAY_INIT;
	UINT32 count = MIN(layout->count, KWIN_SHADOW_MAX_OUTPUTS);
	for (UINT32 i = 0; i < count; i++)
	{
		const rdpMonitor m = layout->monitors[i];
		UINT32 j = i;
		for (; (j > 0) && kwin_monitor_after(&monitors[j - 1], &m); j--)
			monitors[j] = monitors[j - 1];
		monitors[j] = m;
	}
	if (count == 0)
		return;
	if ((count > 1) && (zkde_screencast_unstable_v1_get_version(kwin->screencast) <
	                    ZKDE_SCREENCAST_UNSTABLE_V1_STREAM_VIRTUAL_OUTPUT_SINCE_VERSION))
	{
		WLog_WARN(TAG, "zkde_screencast_unstable_v1 before version 2 makes no outputs: one "
		               "monitor");
		count = 1;
	}

	/* the desktop starts at 0,0: the monitors as the client places them, moved there */
	INT32 minX = INT32_MAX;
	INT32 minY = INT32_MAX;
	for (UINT32 i = 0; i < count; i++)
	{
		minX = MIN(minX, monitors[i].x);
		minY = MIN(minY, monitors[i].y);
	}

	for (UINT32 i = count; i < kwin->outputCount; i++)
		kwin_output_close(&kwin->outputs[i]);
	for (UINT32 i = 0; i < count; i++)
	{
		kwinOutput* output = &kwin->outputs[i];
		const UINT32 width = KWIN_SIDE((UINT32)MAX(monitors[i].width, 0), 64u);
		const UINT32 height = KWIN_SIDE((UINT32)MAX(monitors[i].height, 0), 64u);
		if ((i > 0) && output->used &&
		    ((width != output->wantWidth) || (height != output->wantHeight)))
			kwin_output_close(output);
		output->x = monitors[i].x - minX;
		output->y = monitors[i].y - minY;
		output->primary = (i == 0);
		output->wantWidth = width;
		output->wantHeight = height;
		if (i == 0)
		{
			kwin_request_output_size(kwin, width, height);
			continue;
		}
		if (output->used)
			continue;
		output->used = TRUE;
		(void)_snprintf(output->name, sizeof(output->name), "freerdp-%" PRIu32,
		                ++kwin->outputsMade);
		output->stream = zkde_screencast_unstable_v1_stream_virtual_output(
		    kwin->screencast, output->name, (int32_t)width, (int32_t)height, wl_fixed_from_int(1),
		    KWIN_POINTER_METADATA);
		if (output->stream)
			(void)zkde_screencast_stream_unstable_v1_add_listener(output->stream,
			                                                      &kwin_stream_listener, output);
		WLog_INFO(TAG,
		          "an output of KWin for monitor %" PRIu32 ": %s, %" PRIu32 "x%" PRIu32
		          " at %" PRId32 ",%" PRId32,
		          i, output->name, width, height, output->x, output->y);
	}
	kwin->outputCount = count;
	kwin->layoutState = 0;
	char sizes[256] = WINPR_C_ARRAY_INIT;
	for (UINT32 i = 0; i < count; i++)
	{
		char one[32] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(one, sizeof(one), "%s%" PRIu32 "x%" PRIu32, (i > 0) ? " " : "",
		                kwin->outputs[i].wantWidth, kwin->outputs[i].wantHeight);
		(void)winpr_str_append(one, sizes, sizeof(sizes), nullptr);
	}
	WLog_INFO(TAG, "the client asks for %" PRIu32 " monitor(s): %s", count, sizes);
	kwin_desktop_changed(kwin);
	kwin_connect_outputs(kwin);
}

/* the clipboard core's hooks: the Wayland module's (wayland_clipboard.c) */
WINPR_ATTR_NODISCARD
static BOOL kwin_clip_offer(rdpShadowSubsystem* subsystem, const char* const* mimeTypes,
                            size_t count)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);
	return wayland_clipboard_offer(kwin->clipboard, mimeTypes, count);
}

WINPR_ATTR_NODISCARD
static BOOL kwin_clip_read(rdpShadowSubsystem* subsystem, const char* mimeType)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);
	return wayland_clipboard_read(kwin->clipboard, mimeType);
}

WINPR_ATTR_NODISCARD
static BOOL kwin_clip_provide(rdpShadowSubsystem* subsystem, UINT32 request, const BYTE* data,
                              size_t size)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);
	return wayland_clipboard_provide(kwin->clipboard, request, data, size);
}

/* KWin closed the connection: how long until it left D-Bus as well, at most */
#define KWIN_LEAVES_BUS_MS 500

static DWORD WINAPI kwin_shadow_subsystem_thread(LPVOID arg)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)arg;
	WINPR_ASSERT(kwin);

	wMessagePipe* MsgPipe = kwin->common.MsgPipe;
	HANDLE events[5] = WINPR_C_ARRAY_INIT;
	DWORD count = 0;

	HANDLE wlEvent = CreateFileDescriptorEventA(nullptr, FALSE, FALSE,
	                                            wl_display_get_fd(kwin->display), WINPR_FD_READ);
	HANDLE pwEvent = CreateFileDescriptorEventA(nullptr, FALSE, FALSE, pw_loop_get_fd(kwin->loop),
	                                            WINPR_FD_READ);
	HANDLE eiEvent = kwin->ei ? CreateFileDescriptorEventA(nullptr, FALSE, FALSE,
	                                                       ei_get_fd(kwin->ei), WINPR_FD_READ)
	                          : nullptr;
	if (!wlEvent || !pwEvent || (kwin->ei && !eiEvent))
	{
		WLog_ERR(TAG, "cannot wait on the session's connections");
		goto out;
	}

	events[count++] = kwin->stopEvent;
	events[count++] = MessageQueue_Event(MsgPipe->In);
	events[count++] = wlEvent;
	events[count++] = pwEvent;

	while (1)
	{
		/* libei's is the last: it comes and goes with the connection (kwin_input_check) */
		events[count] = eiEvent;
		const DWORD status =
		    WaitForMultipleObjects(eiEvent ? count + 1 : count, events, FALSE,
		                           (kwin->inputLostAt && !kwin->inputOff) ? 100 : 1000);
		if ((status == WAIT_FAILED) || (WaitForSingleObject(kwin->stopEvent, 0) == WAIT_OBJECT_0))
			break;

		if (!kwin_dispatch(kwin))
		{
			if (!kwin->closed)
				WLog_ERR(TAG, "the Wayland connection to KWin broke (error %d)",
				         wl_display_get_error(kwin->display));
			kwin->closed = TRUE;
		}
		session_end_bus_process(kwin->sessionEnd);
		if (kwin->closed && !kwin->closedLogged)
		{
			/* KWin ended the cast (it is ending, or its user stopped the sharing): the server
			 * ends with success, so a service restarted on failure does not share the screen
			 * again against the user's choice */
			WLog_WARN(TAG, "KWin closed the screen cast: the server ends");
			kwin->closedLogged = TRUE;
			/* its Wayland end can come before what it said on D-Bus */
			session_end_bus_wait_gone(kwin->sessionEnd, KWIN_LEAVES_BUS_MS);
			if (kwin->common.server)
				(void)SetEvent(kwin->common.server->StopEvent);
		}
		/* the outputs KWin made since, and their places once their devices came */
		kwin_connect_outputs(kwin);

		pw_loop_enter(kwin->loop);
		(void)pw_loop_iterate(kwin->loop, 0);
		pw_loop_leave(kwin->loop);

		if (kwin->ei)
		{
			EnterCriticalSection(&kwin->inputLock);
			kwin_process_ei_events(kwin);
			LeaveCriticalSection(&kwin->inputLock);
		}
		kwin_input_check(kwin, &eiEvent);

		wMessage message = WINPR_C_ARRAY_INIT;
		while (MessageQueue_Peek(MsgPipe->In, &message, TRUE))
		{
			if (message.id == WMQ_QUIT)
				goto out;
			if (message.id == SHADOW_MSG_IN_REFRESH_REQUEST_ID)
				kwin_shadow_refresh(kwin);
			else if (message.id == KWIN_MSG_WAKE)
				kwin_wake_screens(kwin);
			else if (message.id == KWIN_MSG_SIZE)
			{
				/* one monitor: the outputs KWin made go */
				const KWIN_LAYOUT one = { .count = 1,
					                      .monitors = { { .x = 0,
					                                      .y = 0,
					                                      .width = (INT32)(size_t)message.wParam,
					                                      .height = (INT32)(size_t)message.lParam,
					                                      .is_primary = 1 } } };
				kwin_apply_layout(kwin, &one);
				(void)InterlockedIncrement(&kwin->layoutsTaken);
			}
			else if (wayland_clipboard_message(kwin->clipboard, &message))
			{
				/* the clipboard's */
			}
			else if (message.id == KWIN_MSG_LAYOUT)
			{
				kwin_apply_layout(kwin, (const KWIN_LAYOUT*)message.context);
				(void)InterlockedIncrement(&kwin->layoutsTaken);
			}
			else if (message.id != KWIN_MSG_INPUT_GONE)
				WLog_ERR(TAG, "Unknown message id: %" PRIu32 "", message.id);
			if (message.Free)
				message.Free(&message);
		}
	}

out:
	if (wlEvent)
		(void)CloseHandle(wlEvent);
	if (pwEvent)
		(void)CloseHandle(pwEvent);
	if (eiEvent)
		(void)CloseHandle(eiEvent);
	ExitThread(0);
	return 0;
}

/* The process at the other end of the Wayland socket: KWin, or the wrapper that made the socket
 * and started KWin (kwin_wayland_wrapper, in the same login session). 0: not known */
WINPR_ATTR_NODISCARD
static pid_t kwin_compositor_pid(struct wl_display* display)
{
	WINPR_ASSERT(display);

	struct ucred cred = WINPR_C_ARRAY_INIT;
	socklen_t length = sizeof(cred);
	if (getsockopt(wl_display_get_fd(display), SOL_SOCKET, SO_PEERCRED, &cred, &length) != 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "KWin's process is not known: %s",
		          winpr_strerror(errno, buffer, sizeof(buffer)));
		return 0;
	}
	return (cred.pid > 0) ? cred.pid : 0;
}

WINPR_ATTR_NODISCARD
static int kwin_shadow_subsystem_init(rdpShadowSubsystem* subsystem)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);

	/* what the clients see of this host (General Capability Set) */
	WINPR_ASSERT(subsystem->server);
	if (!freerdp_settings_set_uint32(subsystem->server->settings, FreeRDP_OsMajorType,
	                                 OSMAJORTYPE_UNIX) ||
	    !freerdp_settings_set_uint32(subsystem->server->settings, FreeRDP_OsMinorType,
	                                 OSMINORTYPE_NATIVE_WAYLAND))
		return -1;

	/* WAYLAND_DISPLAY in XDG_RUNTIME_DIR: the session's compositor */
	kwin->display = wl_display_connect(shadow_subsystem_env("WAYLAND_DISPLAY"));
	if (!kwin->display)
	{
		WLog_INFO(TAG, "no Wayland display to connect to: not a KDE Plasma session");
		return -1;
	}
	kwin->compositorPid = kwin_compositor_pid(kwin->display);
	/* a headless session of the session manager, or the user's own (MIRROR) */
	kwin->headless = kwin_headless_session();
	/* the clipboard's globals come with the registry's (wayland_clipboard_global) */
	kwin->clipboard = wayland_clipboard_new(subsystem, kwin->display, "KWin");
	kwin->registry = wl_display_get_registry(kwin->display);
	if (!kwin->registry ||
	    (wl_registry_add_listener(kwin->registry, &kwin_registry_listener, kwin) != 0) ||
	    (wl_display_roundtrip(kwin->display) < 0))
	{
		WLog_ERR(TAG, "cannot read the compositor's globals");
		return -1;
	}
	/* the events of the output devices just bound: their modes */
	if (wl_display_roundtrip(kwin->display) < 0)
	{
		WLog_ERR(TAG, "cannot read the compositor's output devices");
		return -1;
	}
	WLog_INFO(TAG,
	          "the compositor offers zkde_screencast_unstable_v1 v%" PRIu32
	          ", kde_output_device_registry_v2 v%" PRIu32 ", kde_output_management_v2 v%" PRIu32
	          " (0: none to this server)",
	          kwin->screencastOffered, kwin->deviceRegistryOffered, kwin->managementOffered);
	if (!kwin->output || !kwin->screencast)
	{
		/* another compositor (Mutter, sway), or a KWin that does not trust this server */
		WLog_INFO(TAG,
		          "%s%s: not a KDE Plasma session that lets this server cast its screen (KWin "
		          "6.8 and newer trust a program that is not sandboxed; older KWin needs "
		          "KWIN_WAYLAND_NO_PERMISSION_CHECKS=1 in its environment)",
		          kwin->output ? "" : "no wl_output",
		          kwin->screencast ? ""
		                           : (kwin->output ? "no zkde_screencast_unstable_v1"
		                                           : ", no zkde_screencast_unstable_v1"));
		return -1;
	}
	if (!kwin->dpms)
		WLog_INFO(TAG,
		          "KWin offers no org_kde_kwin_dpms_manager: screens that are switched off stay "
		          "black after a login until a key or the mouse is used");
	kwinOutput* output = &kwin->outputs[0];
	if (!kwin->headless)
	{
		/* the user's own session: every output as it is */
		if (!kwin_mirror_start(kwin))
			return -1;
	}
	else
	{
		/* the shared output: KWin's own, the client's primary monitor */
		output->used = TRUE;
		output->primary = TRUE;
		kwin->outputCount = 1;
		output->stream = zkde_screencast_unstable_v1_stream_output(kwin->screencast, kwin->output,
		                                                           KWIN_POINTER_METADATA);
		if (!output->stream || (zkde_screencast_stream_unstable_v1_add_listener(
		                            output->stream, &kwin_stream_listener, output) != 0))
		{
			WLog_ERR(TAG, "cannot ask KWin to cast its output");
			return -1;
		}
		if (!kwin_wait_for_node(kwin, output))
			return -1;
		if (!kwin_pipewire_connect(kwin))
			return -1;
		/* the output's own size when KWin named it (kde_output_device_v2), else a usual one */
		output->wantWidth = (kwin->outputWidth > 0) ? kwin->outputWidth : 1920;
		output->wantHeight = (kwin->outputHeight > 0) ? kwin->outputHeight : 1080;
		if (!kwin_output_connect(kwin, output, output->wantWidth, output->wantHeight))
			return -1;
	}
	/* the surface needs the stream's size before the server starts */
	const UINT64 start = GetTickCount64();
	while (!output->haveFormat)
	{
		if (GetTickCount64() - start > KWIN_FORMAT_TIMEOUT_MS)
		{
			WLog_ERR(TAG, "the stream got no format");
			return -1;
		}
		pw_loop_enter(kwin->loop);
		(void)pw_loop_iterate(kwin->loop, 100);
		pw_loop_leave(kwin->loop);
	}

	/* MIRROR: the user's changes of the outputs follow from now on (kwin_mirror_follow) */
	kwin->mirrorStarted = !kwin->headless;

	const BOOL clipboard = wayland_clipboard_start(kwin->clipboard);
	if (clipboard)
	{
		subsystem->ClipboardOffer = kwin_clip_offer;
		subsystem->ClipboardRead = kwin_clip_read;
		subsystem->ClipboardProvide = kwin_clip_provide;
		/* the pipes are written on a thread of their own: they can wait for a client's files */
		subsystem->ClipboardFiles = TRUE;
	}

	/* the outputs made for a client's monitors are all shared, each one listed */
	subsystem->allMonitors = SHADOW_ALL_MONITORS_DEFAULT;
	kwin_set_monitor_size(kwin);
	const BOOL input = kwin_input_connect(kwin);
	kwin->audio = shadow_pipewire_audio_new(subsystem);

	/* the cursor comes as metadata: the clients draw it, which needs ShowMouseCursor */
	subsystem->server->ShowMouseCursor = TRUE;

	WLog_INFO(TAG,
	          "sharing KWin's output: %" PRIu32 "x%" PRIu32 ", PipeWire node %" PRIu32
	          ", input %s, %s, clipboard %s",
	          kwin->width, kwin->height, output->nodeId, input ? "through libei" : "off",
	          !kwin->headless                      ? "its outputs as the user's (mirrored)"
	          : (kwin->device && kwin->management) ? "its size follows the client"
	                                               : "its size fixed",
	          clipboard ? "through ext_data_control_v1" : "off");
	return 1;
}

WINPR_ATTR_NODISCARD
static int kwin_shadow_subsystem_uninit(rdpShadowSubsystem* subsystem)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	if (!kwin)
		return -1;

	shadow_pipewire_audio_free(kwin->audio);
	kwin->audio = nullptr;

	/* the clients' threads send input on the connection: not while it goes */
	EnterCriticalSection(&kwin->inputLock);
	kwin_input_drop(kwin);
	kwin->bus = sd_bus_flush_close_unref(kwin->bus);
	(void)InterlockedExchange(&kwin->inputOff, 0);
	(void)InterlockedExchange(&kwin->inputTold, 0);
	kwin->inputLostAt = 0;
	kwin->inputUnknownAt = 0;
	kwin->inputRetryAt = 0;
	kwin->inputRetryDelay = 0;
	wayland_clipboard_free(kwin->clipboard);
	kwin->clipboard = nullptr;
	for (UINT32 i = 0; i < KWIN_SHADOW_MAX_OUTPUTS; i++)
	{
		kwin->outputs[i].kwin = kwin;
		kwin->outputs[i].index = i;
		kwin_output_close(&kwin->outputs[i]);
	}
	kwin->outputCount = 0;
	if (kwin->core)
		pw_core_disconnect(kwin->core);
	kwin->core = nullptr;
	if (kwin->context)
		pw_context_destroy(kwin->context);
	kwin->context = nullptr;
	if (kwin->loop)
		pw_loop_destroy(kwin->loop);
	kwin->loop = nullptr;

	if (kwin->modeList)
		kde_mode_list_v2_destroy(kwin->modeList);
	kwin->modeList = nullptr;
	for (UINT32 i = 0; i < kwin->modeCount; i++)
		kde_output_device_mode_v2_destroy(kwin->modes[i].mode);
	kwin->modeCount = 0;
	kwin->currentMode = nullptr;
	for (UINT32 i = 0; i < kwin->deviceCount; i++)
		kde_output_device_v2_destroy(kwin->devices[i]);
	kwin->deviceCount = 0;
	kwin->device = nullptr;
	if (kwin->deviceRegistry)
		kde_output_device_registry_v2_destroy(kwin->deviceRegistry);
	kwin->deviceRegistry = nullptr;
	if (kwin->management)
		kde_output_management_v2_destroy(kwin->management);
	kwin->management = nullptr;
	if (kwin->dpms)
		org_kde_kwin_dpms_manager_destroy(kwin->dpms);
	kwin->dpms = nullptr;
	if (kwin->screencast)
		zkde_screencast_unstable_v1_destroy(kwin->screencast);
	kwin->screencast = nullptr;
	for (UINT32 i = 0; i < ARRAYSIZE(kwin->wlOutputs); i++)
	{
		kwinWlOutput* entry = &kwin->wlOutputs[i];
		if (entry->output && (entry->output != kwin->output))
			wl_output_destroy(entry->output);
		*entry = (kwinWlOutput){ .kwin = kwin };
	}
	kwin->placeCount = 0;
	kwin->mirrorStarted = FALSE;
	if (kwin->output)
		wl_output_destroy(kwin->output);
	kwin->output = nullptr;
	if (kwin->registry)
		wl_registry_destroy(kwin->registry);
	kwin->registry = nullptr;
	if (kwin->display)
	{
		(void)wl_display_flush(kwin->display);
		wl_display_disconnect(kwin->display);
	}
	kwin->display = nullptr;
	LeaveCriticalSection(&kwin->inputLock);

	kwin->closed = FALSE;
	kwin->closedLogged = FALSE;
	return 1;
}

/* the server ends: its user logged off, or no reason (the client connects again) */
WINPR_ATTR_NODISCARD
static UINT32 kwin_shadow_end_reason(rdpShadowSubsystem* subsystem)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);
	return session_end_bus_is_logoff(kwin->sessionEnd) ? ERRINFO_LOGOFF_BY_USER : ERRINFO_SUCCESS;
}

static void kwin_desktop_ends(void* context, BOOL ends)
{
	const kwinShadowSubsystem* kwin = (const kwinShadowSubsystem*)context;
	WINPR_ASSERT(kwin);
	shadow_server_desktop_ends(kwin->common.server, ends);
}

WINPR_ATTR_NODISCARD
static int kwin_shadow_subsystem_start(rdpShadowSubsystem* subsystem)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	if (!kwin || !kwin->display || !kwin->loop)
		return -1;

	(void)ResetEvent(kwin->stopEvent);
	if (!wayland_clipboard_thread_start(kwin->clipboard))
	{
		WLog_ERR(TAG, "Failed to create the clipboard thread");
		return -1;
	}
	kwin->sessionEnd = session_end_bus_new(SESSION_END_KDE);
	(void)session_end_bus_watch(kwin->sessionEnd, kwin_desktop_ends, kwin);
	kwin->thread = CreateThread(nullptr, 0, kwin_shadow_subsystem_thread, kwin, 0, nullptr);
	if (!kwin->thread)
	{
		session_end_bus_free(kwin->sessionEnd);
		kwin->sessionEnd = nullptr;
		WLog_ERR(TAG, "Failed to create thread");
		return -1;
	}
	return 1;
}

static void kwin_session_relock(kwinShadowSubsystem* kwin, BOOL serverEnds);

WINPR_ATTR_NODISCARD
static int kwin_shadow_subsystem_stop(rdpShadowSubsystem* subsystem)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	if (!kwin)
		return -1;

	/* the server ends: a session that was locked when a client came does not stay unlocked */
	kwin_session_relock(kwin, TRUE);
	if (kwin->thread)
	{
		(void)SetEvent(kwin->stopEvent);
		(void)WaitForSingleObject(kwin->thread, INFINITE);
		(void)CloseHandle(kwin->thread);
		kwin->thread = nullptr;
	}
	session_end_bus_free(kwin->sessionEnd);
	kwin->sessionEnd = nullptr;
	wayland_clipboard_thread_stop(kwin->clipboard);
	return 1;
}

/* one monitor of width x height, on the subsystem thread */
WINPR_ATTR_NODISCARD
static BOOL kwin_size_request(kwinShadowSubsystem* kwin, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(kwin->common.MsgPipe);
	return MessageQueue_Post(kwin->common.MsgPipe->In, nullptr, KWIN_MSG_SIZE,
	                         (void*)(size_t)KWIN_SIDE(width, 320u),
	                         (void*)(size_t)KWIN_SIDE(height, 200u));
}

/* the client's monitors, on the subsystem thread, which frees the layout */
WINPR_ATTR_NODISCARD
static BOOL kwin_layout_request(kwinShadowSubsystem* kwin, KWIN_LAYOUT* layout)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(kwin->common.MsgPipe);
	WINPR_ASSERT(layout);
	wMessage message = WINPR_C_ARRAY_INIT;
	message.id = KWIN_MSG_LAYOUT;
	message.context = layout;
	message.Free = kwin_layout_message_free;
	return MessageQueue_Dispatch(kwin->common.MsgPipe->In, &message);
}

/* The outputs are this session's own (headless): they take the size and the monitors of the
 * client that connects, before the client is activated, so the client does not get a picture of
 * the old size first. On a timeout the client is resized once KWin answers, or keeps what it has.
 */
static void kwin_follow_client(kwinShadowSubsystem* kwin, rdpShadowClient* client)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(client);

	const rdpSettings* settings = client->context.settings;
	const UINT32 count =
	    MIN(freerdp_settings_get_uint32(settings, FreeRDP_MonitorCount), KWIN_SHADOW_MAX_OUTPUTS);
	const LONG taken = InterlockedCompareExchange(&kwin->layoutsTaken, 0, 0);
	UINT32 width = KWIN_SIDE(freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth), 320u);
	UINT32 height = KWIN_SIDE(freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight), 200u);
	UINT32 monitors = 1;
	if (count > 1)
	{
		KWIN_LAYOUT* layout = calloc(1, sizeof(KWIN_LAYOUT));
		if (!layout)
			return;
		INT32 minX = INT32_MAX;
		INT32 minY = INT32_MAX;
		INT32 maxX = INT32_MIN;
		INT32 maxY = INT32_MIN;
		for (UINT32 i = 0; i < count; i++)
		{
			const rdpMonitor* m =
			    freerdp_settings_get_pointer_array(settings, FreeRDP_MonitorDefArray, i);
			if (!m)
				continue;
			layout->monitors[layout->count++] = *m;
			minX = MIN(minX, m->x);
			minY = MIN(minY, m->y);
			maxX = MAX(maxX, m->x + m->width);
			maxY = MAX(maxY, m->y + m->height);
		}
		if (layout->count < 2)
			free(layout);
		else
		{
			width = (UINT32)(maxX - minX);
			height = (UINT32)(maxY - minY);
			monitors = layout->count;
			if (!kwin_layout_request(kwin, layout))
			{
				free(layout);
				return;
			}
		}
	}
	if (monitors == 1)
	{
		if ((kwin->outputCount <= 1) && (width == kwin->width) && (height == kwin->height))
			return;
		if (!kwin_size_request(kwin, width, height))
			return;
	}

	/* the first Reset Graphics lists the server's monitors: wait for the layout, the desktop's
	 * size and each monitor with a picture (KWin's custom modes may be a few pixels narrower) */
	const UINT64 end =
	    GetTickCount64() + ((monitors > 1) ? 3 * KWIN_SIZE_WAIT_MS : KWIN_SIZE_WAIT_MS);
	while ((GetTickCount64() < end) &&
	       ((InterlockedCompareExchange(&kwin->layoutsTaken, 0, 0) == taken) ||
	        (kwin->common.numMonitors != monitors) || (kwin->width + KWIN_MODE_SLACK < width) ||
	        (kwin->width > width) || (kwin->height + KWIN_MODE_SLACK < height) ||
	        (kwin->height > height)))
		Sleep(10);
	WLog_INFO(TAG,
	          "KWin's output for a %" PRIu32 "x%" PRIu32 " client is %" PRIu32 "x%" PRIu32
	          ", %" PRIu32 " monitor(s)",
	          width, height, kwin->width, kwin->height, kwin->common.numMonitors);
}

/* The lock of the session this server shows, through logind: KDE's lock screen tells logind
 * (LockedHint) and follows its Lock and Unlock (kscreenlocker's ksldapp.cpp; its own D-Bus call
 * SetActive(false) does nothing). Never the server's own session: the server may run in another
 * one of the same user. */
#define KWIN_LOGIND_NAME "org.freedesktop.login1"
#define KWIN_LOGIND_PATH "/org/freedesktop/login1"
#define KWIN_LOGIND_MANAGER_IFACE "org.freedesktop.login1.Manager"
#define KWIN_LOGIND_USER_IFACE "org.freedesktop.login1.User"
#define KWIN_LOGIND_SESSION_IFACE "org.freedesktop.login1.Session"
#define KWIN_LOGIND_CALL_USEC (3ull * 1000ull * 1000ull)
/* how long KDE may take to do what it was told; it took 0.24 to 0.46 s to unlock */
#define KWIN_LOGIND_SETTLE_MS 3000u

static void kwin_session_close(kwinSession* session)
{
	WINPR_ASSERT(session);
	(void)sd_bus_flush_close_unref(session->bus);
	session->bus = nullptr;
}

/* The login session KWin runs in. Started as a unit of the user's service manager, KWin is in
 * none; KDE's lock screen then follows the user's display session (logind's "auto"), and so does
 * this. Not for a headless session: it always is in a session of its own, and the display session
 * can be the one at the computer. */
WINPR_ATTR_NODISCARD
static BOOL kwin_session_open(const kwinShadowSubsystem* kwin, kwinSession* session)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(session);

	*session = (kwinSession)WINPR_C_ARRAY_INIT;
	char buffer[128] = WINPR_C_ARRAY_INIT;
	const int opened = sd_bus_open_system(&session->bus);
	if (opened < 0)
	{
		WLog_WARN(TAG, "no system bus, the session's lock is not known: %s",
		          winpr_strerror(-opened, buffer, sizeof(buffer)));
		return FALSE;
	}
	(void)sd_bus_set_method_call_timeout(session->bus, KWIN_LOGIND_CALL_USEC);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* reply = nullptr;
	const char* path = nullptr;
	int rc = -ESRCH;
	BOOL none = (kwin->compositorPid == 0);
	if (!none)
	{
		rc = sd_bus_call_method(session->bus, KWIN_LOGIND_NAME, KWIN_LOGIND_PATH,
		                        KWIN_LOGIND_MANAGER_IFACE, "GetSessionByPID", &err, &reply, "u",
		                        (uint32_t)kwin->compositorPid);
		if (rc >= 0)
			rc = sd_bus_message_read(reply, "o", &path);
		none = sd_bus_error_has_name(&err, "org.freedesktop.login1.NoSessionForPID") != 0;
	}
	if (none && !kwin->headless)
	{
		sd_bus_error_free(&err);
		sd_bus_message_unref(reply);
		reply = nullptr;
		session->ofItsUser = TRUE;
		char user[256] = WINPR_C_ARRAY_INIT;
		const char* id = nullptr;
		rc = sd_bus_call_method(session->bus, KWIN_LOGIND_NAME, KWIN_LOGIND_PATH,
		                        KWIN_LOGIND_MANAGER_IFACE, "GetUser", &err, &reply, "u",
		                        (uint32_t)getuid());
		if (rc >= 0)
			rc = sd_bus_message_read(reply, "o", &path);
		if (rc >= 0)
			(void)_snprintf(user, sizeof(user), "%s", path);
		sd_bus_message_unref(reply);
		reply = nullptr;
		path = nullptr;
		if (rc >= 0)
			rc = sd_bus_get_property(session->bus, KWIN_LOGIND_NAME, user, KWIN_LOGIND_USER_IFACE,
			                         "Display", &err, &reply, "(so)");
		if (rc >= 0)
			rc = sd_bus_message_read(reply, "(so)", &id, &path);
		/* no display session: an empty name and the path "/" */
		if ((rc >= 0) && (!id || !id[0]))
			path = nullptr;
	}
	if ((rc >= 0) && path)
		(void)_snprintf(session->path, sizeof(session->path), "%s", path);
	else
		WLog_WARN(TAG, "the login session KWin runs in is not known, so its lock is not either: %s",
		          err.message ? err.message
		          : (rc < 0)  ? winpr_strerror(-rc, buffer, sizeof(buffer))
		                      : "the user has no display session");
	sd_bus_message_unref(reply);
	sd_bus_error_free(&err);
	if (session->path[0])
		return TRUE;
	kwin_session_close(session);
	return FALSE;
}

/* 1 locked, 0 not, -1 logind does not say */
WINPR_ATTR_NODISCARD
static int kwin_session_locked(const kwinSession* session)
{
	WINPR_ASSERT(session);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	int locked = 0;
	const int rc =
	    sd_bus_get_property_trivial(session->bus, KWIN_LOGIND_NAME, session->path,
	                                KWIN_LOGIND_SESSION_IFACE, "LockedHint", &err, 'b', &locked);
	if (rc < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "logind does not say whether the user's session is locked: %s",
		          err.message ? err.message : winpr_strerror(-rc, buffer, sizeof(buffer)));
	}
	sd_bus_error_free(&err);
	if (rc < 0)
		return -1;
	return locked ? 1 : 0;
}

/* waits until the session is locked (1) or not (0): FALSE when KDE did not get there in time */
WINPR_ATTR_NODISCARD
static BOOL kwin_session_settle(const kwinSession* session, int locked)
{
	const UINT64 end = GetTickCount64() + KWIN_LOGIND_SETTLE_MS;
	while (TRUE)
	{
		const int now = kwin_session_locked(session);
		if (now == locked)
			return TRUE;
		if ((now < 0) || (GetTickCount64() >= end))
			return FALSE;
		Sleep(20);
	}
}

/* "Lock" or "Unlock": logind passes it on to the session's lock screen. Unlock too needs no
 * password for the session's own user */
WINPR_ATTR_NODISCARD
static BOOL kwin_session_tell(const kwinSession* session, const char* what)
{
	WINPR_ASSERT(session);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	const int rc = sd_bus_call_method(session->bus, KWIN_LOGIND_NAME, session->path,
	                                  KWIN_LOGIND_SESSION_IFACE, what, &err, nullptr, "");
	if (rc < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "logind refuses %s for the user's session: %s", what,
		          err.message ? err.message : winpr_strerror(-rc, buffer, sizeof(buffer)));
	}
	sd_bus_error_free(&err);
	return rc >= 0;
}

/* A display session taken for KWin's can be another desktop's (GNOME at one console, Plasma at
 * another): the login shows Plasma, so it does not open that one. No name (Plasma started by
 * hand at a console) says nothing against it. */
WINPR_ATTR_NODISCARD
static BOOL kwin_session_is_plasma(const kwinSession* session)
{
	WINPR_ASSERT(session);

	if (!session->ofItsUser)
		return TRUE;
	sd_bus_error err = SD_BUS_ERROR_NULL;
	char* desktop = nullptr;
	const int rc = sd_bus_get_property_string(session->bus, KWIN_LOGIND_NAME, session->path,
	                                          KWIN_LOGIND_SESSION_IFACE, "Desktop", &err, &desktop);
	sd_bus_error_free(&err);
	const BOOL plasma =
	    (rc >= 0) && desktop &&
	    (!desktop[0] || strcasestr(desktop, "kde") || strcasestr(desktop, "plasma"));
	if (!plasma)
		WLog_WARN(TAG, "the user's display session is not Plasma's (%s): it stays as it is",
		          desktop ? desktop : "its desktop is not known");
	free(desktop);
	return plasma;
}

/* under sessionLock, from kwin_session_hear: the session's lock changed (LockedHint) */
static int kwin_session_on_changed(sd_bus_message* message, void* userdata,
                                   WINPR_ATTR_UNUSED sd_bus_error* error)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)userdata;
	WINPR_ASSERT(kwin);

	/* PropertiesChanged: the interface, the new values by name, the names without a value */
	int rc = sd_bus_message_skip(message, "s");
	if (rc >= 0)
		rc = sd_bus_message_enter_container(message, SD_BUS_TYPE_ARRAY, "{sv}");
	while ((rc >= 0) &&
	       ((rc = sd_bus_message_enter_container(message, SD_BUS_TYPE_DICT_ENTRY, "sv")) > 0))
	{
		const char* name = nullptr;
		int locked = 0;
		rc = sd_bus_message_read(message, "s", &name);
		if (rc < 0)
			break;
		if (strcmp(name, "LockedHint") != 0)
			rc = sd_bus_message_skip(message, "v");
		else
		{
			rc = sd_bus_message_read(message, "v", "b", &locked);
			if (rc >= 0)
				kwin->lockOwner = shadow_lock_changed(kwin->lockOwner, locked != 0);
		}
		if (rc >= 0)
			rc = sd_bus_message_exit_container(message);
	}
	if (rc < 0)
		kwin->lockOwner = SHADOW_LOCK_OTHERS;
	return 0;
}

/* under sessionLock: the lock's changes that came until now. A connection that broke may have
 * missed one: then the lock is not this server's any more */
static void kwin_session_hear(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	int rc = -ENOTCONN;
	if (kwin->lockSession.bus)
	{
		do
		{
			rc = sd_bus_process(kwin->lockSession.bus, nullptr);
		} while (rc > 0);
	}
	if (rc < 0)
		kwin->lockOwner = SHADOW_LOCK_OTHERS;
}

static void kwin_session_forget(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	kwin->lockOwner = SHADOW_LOCK_OTHERS;
	if (kwin->lockSession.bus)
		kwin_session_close(&kwin->lockSession);
}

/* MIRROR: the first client came: was the user's session locked? */
static void kwin_session_first_client(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);

	EnterCriticalSection(&kwin->sessionLock);
	kwinSession session = WINPR_C_ARRAY_INIT;
	const BOOL known = kwin_session_open(kwin, &session);
	const int locked = known ? kwin_session_locked(&session) : -1;
	if (known)
		kwin_session_close(&session);
	if (locked == 1)
	{
		kwin->relockOnLeave = TRUE;
		WLog_INFO(TAG, "the user's session was locked when the first client came: it is locked "
		               "again when the last one leaves");
	}
	else if (kwin->relockOnLeave)
		/* the client before left just now, and its thread did not lock the session yet: it finds
		 * this client connected and leaves that to it (kwin_session_relock) */
		WLog_INFO(TAG, "the session is still open for the client before: it is locked again when "
		               "the last one leaves");
	else if (locked == 0)
		WLog_INFO(TAG, "the user's session was not locked when the first client came: it is left "
		               "as it is when the last one leaves");
	LeaveCriticalSection(&kwin->sessionLock);
}

/* A client logged in as the session's own user with the account's password: a lock screen would
 * only ask for the same password again, so the login unlocks the session (as
 * mutter_unlock_screen). On a real screen the desktop is then unlocked there too, for anyone at
 * the computer, while a client is connected; then it is locked again. A headless session, at
 * which nobody sits, stays as it is.
 * It waits until the lock is gone: KDE ends its lock screen first and takes a Lock that comes
 * before that for one it has already, so a client that left in between would leave the session
 * open. */
static void kwin_session_unlock(kwinShadowSubsystem* kwin, BOOL cameBack)
{
	WINPR_ASSERT(kwin);

	EnterCriticalSection(&kwin->sessionLock);
	kwinSession session = WINPR_C_ARRAY_INIT;
	if (kwin_session_open(kwin, &session))
	{
		const int locked = kwin_session_locked(&session);
		kwin_session_hear(kwin);
		if (strcmp(session.path, kwin->lockSession.path) != 0)
			kwin->lockOwner = SHADOW_LOCK_OTHERS;
		if ((locked == 1) && !shadow_lock_opens(kwin->lockOwner, cameBack))
			WLog_INFO(TAG, "an automatic reconnect: the session's lock stays as it is");
		else if ((locked == 1) && kwin_session_is_plasma(&session))
		{
			kwin_session_forget(kwin);
			/* first: whatever comes of it, the session is locked again */
			if (!kwin->headless)
				kwin->relockOnLeave = TRUE;
			if (kwin_session_tell(&session, "Unlock"))
			{
				kwin->unlockUnseen = !kwin_session_settle(&session, 0);
				if (kwin->unlockUnseen)
					WLog_WARN(TAG, "the login asked for the session to unlock, but it is locked "
					               "still");
				else
					WLog_INFO(TAG, "the login unlocked the session");
			}
		}
		kwin_session_close(&session);
	}
	LeaveCriticalSection(&kwin->sessionLock);
}

/* The last client left (or the server ends): a session that was locked when the first came, or
 * that a login unlocked, is locked again; once, and not when it is locked already (its user
 * locked it again) */
static void kwin_session_relock(kwinShadowSubsystem* kwin, BOOL serverEnds)
{
	WINPR_ASSERT(kwin);

	EnterCriticalSection(&kwin->sessionLock);
	/* another client came meanwhile: the session is locked when that one leaves */
	const BOOL others = !serverEnds && (InterlockedCompareExchange(&kwin->clients, 0, 0) > 0);
	if (kwin->relockOnLeave && !others)
	{
		kwin->relockOnLeave = FALSE;
		kwinSession session = WINPR_C_ARRAY_INIT;
		if (!kwin_session_open(kwin, &session))
			WLog_WARN(TAG, "the last client left, but the session could not be locked again");
		else
		{
			/* an Unlock that did not show yet: its Lock counts only after it */
			if (kwin->unlockUnseen && !kwin_session_settle(&session, 0))
				WLog_DBG(TAG, "the session did not unlock");
			if (kwin_session_locked(&session) == 1)
			{
				WLog_INFO(TAG, "the last client left: the user's session is locked already");
				kwin_session_close(&session);
			}
			else
			{
				/* its changes from here on: the first is this server's Lock */
				kwin_session_forget(kwin);
				if (sd_bus_match_signal(session.bus, nullptr, KWIN_LOGIND_NAME, session.path,
				                        "org.freedesktop.DBus.Properties", "PropertiesChanged",
				                        kwin_session_on_changed, kwin) >= 0)
					kwin->lockOwner = SHADOW_LOCK_ASKED;
				kwin->lockSession = session;
				if (kwin_session_tell(&session, "Lock") && kwin_session_settle(&session, 1))
					WLog_INFO(TAG, "the last client left: the user's session is locked again");
				else
				{
					WLog_WARN(TAG, "the last client left, but the session is not locked again");
					/* a lock that comes later is not known to be this one */
					kwin_session_forget(kwin);
				}
			}
		}
		kwin->unlockUnseen = FALSE;
	}
	if (serverEnds)
		kwin_session_forget(kwin);
	LeaveCriticalSection(&kwin->sessionLock);
}

WINPR_ATTR_NODISCARD
static BOOL kwin_shadow_client_connect(rdpShadowSubsystem* subsystem, rdpShadowClient* client)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);

	/* a new client gets the cursor shape with the next one seen */
	kwin->cursorResend = TRUE;
	const LONG clients = InterlockedIncrement(&kwin->clients);
	if (InterlockedCompareExchange(&kwin->inputOff, 0, 0) != 0)
		shadow_subsystem_notice(subsystem, client, KWIN_INPUT_OFF_TEXT);
	else if (InterlockedCompareExchange(&kwin->inputTold, 0, 0) != 0)
		shadow_subsystem_notice(subsystem, client, KWIN_INPUT_LOST_TEXT);
	shadow_pipewire_audio_clients(kwin->audio, WINPR_ASSERTING_INT_CAST(size_t, clients));
	/* the newest client decides the size */
	const BOOL may = shadow_subsystem_newest_makes_screens(subsystem, client, kwin->headless, TRUE);
	void* older = nullptr;
	do
	{
		older = kwin->sizeClient;
	} while (may && (InterlockedCompareExchangePointer(&kwin->sizeClient, client, older) != older));
	/* MIRROR: the outputs stay the user's; the first client reads the session's lock */
	if (kwin->headless && may)
		kwin_follow_client(kwin, client);
	else if (!kwin->headless && (clients == 1))
		kwin_session_first_client(kwin);

	/* before the unlock, which can take a moment: the picture comes back meanwhile */
	if (client->mayInteract &&
	    !MessageQueue_Post(kwin->common.MsgPipe->In, nullptr, KWIN_MSG_WAKE, nullptr, nullptr))
		WLog_WARN(TAG, "cannot wake the subsystem's thread");

	/* PAM took this client's login as the session's own user, with that account's password (the
	 * two halves: mutter_shadow_client_connect). A login of NLA's SAM file is not the account's
	 * own password, and a client that may only look opens nothing. */
	const rdpSettings* settings = client->context.settings;
	const BOOL viaPam = kwin->common.server->authentication &&
	                    !freerdp_settings_get_bool(settings, FreeRDP_NlaSecurity) &&
	                    !freerdp_settings_get_bool(settings, FreeRDP_ExtSecurity);
	const BOOL marked =
	    InterlockedCompareExchangePointer(&kwin->pamClient, nullptr, client) == client;
	if (viaPam && marked && client->mayInteract)
		kwin_session_unlock(kwin, shadow_client_came_back(client));
	return TRUE;
}

/* MIRROR: a client's size or monitors are not taken, said once */
static void kwin_mirror_ignore(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	if (kwin->mirrorLogged)
		return;
	kwin->mirrorLogged = TRUE;
	WLog_INFO(TAG, "the session is the user's own (" KWIN_HEADLESS_ENV " is not 1): its outputs "
	               "stay as they are, a client's size and monitors are not taken");
}

/* The newest connection decides: an older one may be a laptop that was closed, and nothing tells
 * the server for a while yet (as mutter_shadow_client_resize) */
WINPR_ATTR_NODISCARD
static BOOL kwin_shadow_client_resize(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                      UINT32 width, UINT32 height)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);

	if (!kwin->headless)
	{
		kwin_mirror_ignore(kwin);
		return TRUE;
	}
	const void* newest = InterlockedCompareExchangePointer(&kwin->sizeClient, nullptr, nullptr);
	if ((newest && (newest != client)) ||
	    !shadow_subsystem_newest_makes_screens(subsystem, client, TRUE, FALSE))
		return TRUE;
	WLog_INFO(TAG, "the client asks for %" PRIu32 "x%" PRIu32, width, height);
	return kwin_size_request(kwin, width, height);
}

/* the client's monitors (Display Control): an output each (kwin_apply_layout) */
WINPR_ATTR_NODISCARD
static BOOL kwin_shadow_client_layout(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                      const rdpMonitor* monitors, UINT32 count)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(monitors || (count == 0));

	if (!kwin->headless)
	{
		kwin_mirror_ignore(kwin);
		return TRUE;
	}
	const void* newest = InterlockedCompareExchangePointer(&kwin->sizeClient, nullptr, nullptr);
	if ((newest && (newest != client)) || (count == 0) ||
	    !shadow_subsystem_newest_makes_screens(subsystem, client, TRUE, FALSE))
		return TRUE;

	KWIN_LAYOUT* layout = calloc(1, sizeof(KWIN_LAYOUT));
	if (!layout)
		return FALSE;
	layout->count = MIN(count, KWIN_SHADOW_MAX_OUTPUTS);
	memcpy(layout->monitors, monitors, layout->count * sizeof(rdpMonitor));
	if (kwin_layout_request(kwin, layout))
		return TRUE;
	free(layout);
	return FALSE;
}

static void kwin_shadow_client_disconnect(rdpShadowSubsystem* subsystem, rdpShadowClient* client)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);

	/* the newest client went: the next one to connect or resize decides */
	if (InterlockedCompareExchangePointer(&kwin->sizeClient, nullptr, client) == client)
		WLog_DBG(TAG, "the client that decided the size left");
	const void* pamWas = InterlockedCompareExchangePointer(&kwin->pamClient, nullptr, client);
	WINPR_UNUSED(pamWas);
	const LONG clients = InterlockedDecrement(&kwin->clients);
	shadow_pipewire_audio_clients(kwin->audio, WINPR_ASSERTING_INT_CAST(size_t, clients));
	if (clients == 0)
		kwin_session_relock(kwin, FALSE);
}

WINPR_ATTR_NODISCARD
static BOOL kwin_shadow_microphone(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                   const AUDIO_FORMAT* format, wStream* samples)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);

	return shadow_pipewire_audio_microphone(kwin->audio, client, format, samples);
}

static void kwin_shadow_subsystem_free(rdpShadowSubsystem* subsystem)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	if (!kwin)
		return;

	if (kwin_shadow_subsystem_stop(subsystem) < 0)
		WLog_WARN(TAG, "the subsystem thread did not stop");
	if (kwin_shadow_subsystem_uninit(subsystem) < 0)
		WLog_WARN(TAG, "the subsystem was not uninitialized");
	DeleteCriticalSection(&kwin->inputLock);
	DeleteCriticalSection(&kwin->sessionLock);
	if (kwin->stopEvent)
		(void)CloseHandle(kwin->stopEvent);
	free(kwin->cursorPixels);
	free(kwin->back);
	region16_uninit(&kwin->backPending);
	free(kwin);
}

WINPR_ATTR_NODISCARD
static rdpShadowSubsystem* kwin_shadow_subsystem_new(void)
{
	kwinShadowSubsystem* kwin = calloc(1, sizeof(kwinShadowSubsystem));
	if (!kwin)
		return nullptr;
	region16_init(&kwin->backPending);

	if (!InitializeCriticalSectionAndSpinCount(&kwin->inputLock, 4000))
	{
		region16_uninit(&kwin->backPending);
		free(kwin);
		return nullptr;
	}
	if (!InitializeCriticalSectionAndSpinCount(&kwin->sessionLock, 4000))
	{
		DeleteCriticalSection(&kwin->inputLock);
		region16_uninit(&kwin->backPending);
		free(kwin);
		return nullptr;
	}

	/* manual reset: WinPR has no auto-reset events, so the thread resets it */
	kwin->stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (!kwin->stopEvent)
	{
		kwin_shadow_subsystem_free(&kwin->common);
		return nullptr;
	}

	kwin->cursorX = -1;
	kwin->cursorY = -1;
	kwin->common.SynchronizeEvent = kwin_shadow_input_synchronize_event;
	kwin->common.KeyboardEvent = kwin_shadow_input_keyboard_event;
	kwin->common.UnicodeKeyboardEvent = kwin_shadow_input_unicode_keyboard_event;
	kwin->common.MouseEvent = kwin_shadow_input_mouse_event;
	kwin->common.ExtendedMouseEvent = kwin_shadow_input_extended_mouse_event;
	kwin->common.EndReason = kwin_shadow_end_reason;
	kwin->common.ClientConnect = kwin_shadow_client_connect;
	kwin->common.ClientDisconnect = kwin_shadow_client_disconnect;
	kwin->common.ClientResize = kwin_shadow_client_resize;
	kwin->common.ClientLayout = kwin_shadow_client_layout;
	for (UINT32 i = 0; i < KWIN_SHADOW_MAX_OUTPUTS; i++)
	{
		kwin->outputs[i].kwin = kwin;
		kwin->outputs[i].index = i;
	}
	for (UINT32 i = 0; i < KWIN_SHADOW_MAX_OUTPUTS; i++)
		kwin->wlOutputs[i].kwin = kwin;
	kwin->common.AudinServerReceiveSamples = kwin_shadow_microphone;
#ifdef WITH_PAM
	kwin->common.Authenticate = kwin_shadow_pam_authenticate;
#endif
	kwin->common.ClientLoggedIn = kwin_shadow_client_logged_in;
	return &kwin->common;
}

static void kwin_probe_global(void* data, WINPR_ATTR_UNUSED struct wl_registry* registry,
                              WINPR_ATTR_UNUSED uint32_t name, const char* interface,
                              WINPR_ATTR_UNUSED uint32_t version)
{
	BOOL* screencast = (BOOL*)data;
	WINPR_ASSERT(screencast);
	if (interface && (strcmp(interface, zkde_screencast_unstable_v1_interface.name) == 0))
		*screencast = TRUE;
}

static void kwin_probe_global_remove(WINPR_ATTR_UNUSED void* data,
                                     WINPR_ATTR_UNUSED struct wl_registry* registry,
                                     WINPR_ATTR_UNUSED uint32_t name)
{
}

static const struct wl_registry_listener kwin_probe_listener = {
	.global = kwin_probe_global,
	.global_remove = kwin_probe_global_remove,
};

/* The server picks the first subsystem whose probe finds a monitor (shadow_subsystem_select): a
 * monitor only where the session's compositor is KWin, which offers its
 * screencast. GNOME, sway, a session with no Wayland at all: none, and the next subsystem is tried.
 * Its outputs are known once it casts: one stands for them. */
WINPR_ATTR_NODISCARD
static UINT32 kwin_shadow_enum_monitors(MONITOR_DEF* monitors, UINT32 maxMonitors)
{
	if (!monitors || (maxMonitors < 1))
		return 0;

	struct wl_display* display = wl_display_connect(shadow_subsystem_env("WAYLAND_DISPLAY"));
	if (!display)
		return 0;
	BOOL screencast = FALSE;
	struct wl_registry* registry = wl_display_get_registry(display);
	if (registry)
	{
		(void)wl_registry_add_listener(registry, &kwin_probe_listener, &screencast);
		(void)wl_display_roundtrip(display);
		wl_registry_destroy(registry);
	}
	wl_display_disconnect(display);

	if (!screencast)
	{
		WLog_DBG(TAG, "the session's compositor offers no zkde_screencast: not KWin");
		return 0;
	}
	monitors[0] = (MONITOR_DEF){ 0, 0, 0, 0, 1 };
	return 1;
}

FREERDP_ENTRY_POINT(WINPR_ATTR_NODISCARD const char* KWinShadowSubsystemName(void))
{
	return "KWin";
}

FREERDP_ENTRY_POINT(
    WINPR_ATTR_NODISCARD int KWinShadowSubsystemEntry(RDP_SHADOW_ENTRY_POINTS* pEntryPoints))
{
	WINPR_ASSERT(pEntryPoints);

	pEntryPoints->New = kwin_shadow_subsystem_new;
	pEntryPoints->Free = kwin_shadow_subsystem_free;
	pEntryPoints->Init = kwin_shadow_subsystem_init;
	pEntryPoints->Uninit = kwin_shadow_subsystem_uninit;
	pEntryPoints->Start = kwin_shadow_subsystem_start;
	pEntryPoints->Stop = kwin_shadow_subsystem_stop;
	pEntryPoints->EnumMonitors = kwin_shadow_enum_monitors;
	return 1;
}
