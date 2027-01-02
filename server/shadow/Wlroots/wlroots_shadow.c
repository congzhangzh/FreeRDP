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
 *   1. wl_output                                       the outputs: the first one, and those the
 *                                                      server makes for a client's other monitors
 *                                                      (sway's IPC: create_output)
 *   2. ext_output_image_capture_source_manager_v1      each output as a capture source
 *   3. ext_image_copy_capture_manager_v1               its frames copied into a wl_shm buffer,
 *                                                      with their damage, the cursor painted in
 *   4. zwlr_output_manager_v1                          the outputs' sizes (custom modes) and
 *                                                      places: the client's monitors
 *   5. zwlr_virtual_pointer_v1, zwp_virtual_keyboard_v1  the pointer, the wheel and the keys, in
 *                                                      the keymap of the client's layout
 *
 * wlroots has the capture protocols from 0.19 (sway 1.11). The compositor holds each frame asked
 * for until the output changes, and sends what changed: the frames follow the damage. One thread
 * reads the Wayland connection, copies the frames and arranges the outputs; the clients' threads
 * send input on the connection under a lock.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* memfd_create */
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <linux/input-event-codes.h>

#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
/* an older libxkbcommon (AlmaLinux 9's 1.0.3, the kit's Linux host) has no XKB_MOD_NAME_MOD1..MOD5:
 * Num Lock's real modifier is "Mod2", its XKB_MOD_NAME_NUM */
#ifndef XKB_MOD_NAME_MOD2
#define XKB_MOD_NAME_MOD2 "Mod2"
#endif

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
#include "wlr-output-management-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include "wlroots_shadow.h"
#include "wlroots_keymap.h"
#include "../Wayland/wayland_clipboard.h"
#include "../shadow_layout.h"
#include "../shadow_pam.h"

#define TAG SERVER_TAG("shadow.wlroots")

/* the versions bound: wl_output has its name from version 4; zwlr_virtual_pointer_manager_v1
 * makes a pointer bound to an output from version 2; wlr-output-management's first version has
 * all this server asks of it */
#define WLROOTS_OUTPUT_VERSION 4u
#define WLROOTS_POINTER_VERSION 2u
#define WLROOTS_OUTPUT_MANAGER_VERSION 1u

/* how long the compositor may take to send the capture's buffer constraints */
#define WLROOTS_CONSTRAINTS_TIMEOUT_MS 5000u

/* how long an output sway made may take to appear */
#define WLROOTS_OUTPUT_TIMEOUT_MS 2000u

/* how long sway's IPC may take to answer */
#define WLROOTS_IPC_TIMEOUT_MS 2000

/* the largest output shared */
#define WLROOTS_MAX_SIDE 8192u

/* even sizes: the 4:2:0 encoders need them (as KWIN_SIDE) */
#define WLROOTS_SIDE(side, least) (MIN(MAX((side), (least)), WLROOTS_MAX_SIDE) & ~1u)

/* how long a client that connects waits for the outputs to take its size, before its first
 * frame */
#define WLROOTS_SIZE_WAIT_MS 2000u

/* the subsystem thread's messages: one monitor of wParam x lParam; the client's monitors, a
 * WLROOTS_LAYOUT in context; the last client left */
#define WLROOTS_MSG_SIZE 0x10201
#define WLROOTS_MSG_LAYOUT 0x10202
#define WLROOTS_MSG_NO_CLIENTS 0x10203

/* "1": a headless session of the session manager, whose outputs follow the clients; else MIRROR */
#define WLROOTS_HEADLESS_ENV "FREERDP_SHADOW_HEADLESS"

/* the largest pointer sent to the clients, and how long after a client's own pointer motion the
 * server leaves the pointer's position to it (as KWin's) */
#define WLROOTS_CURSOR_MAX 96u
#define WLROOTS_CURSOR_QUIET_MS 500u

/* the largest cursor image taken (a cursor plane is 64 or 256 pixels a side) */
#define WLROOTS_CURSOR_MAX_BUFFER 512u

/* how long the compositor may take to answer the probe of its cursor sessions */
#define WLROOTS_CURSOR_PROBE_MS 1000u

/* one wheel notch: 15, libinput's default, as the wlup module sends it; RDP's notch is 120 */
#define WLROOTS_WHEEL_STEP 15.0
#define WLROOTS_WHEEL_NOTCH 120

/* X11 keycodes, the keymap's, are the Linux input codes plus 8 */
#define WLROOTS_XKB_OFFSET 8u

/* sway's IPC: "i3-ipc", the payload's length, its type; RUN_COMMAND, SUBSCRIBE and the event of a
 * desktop that ends because its user left it */
#define WLROOTS_IPC_MAGIC "i3-ipc"
#define WLROOTS_IPC_HEADER (sizeof(WLROOTS_IPC_MAGIC) - 1 + 8)
#define WLROOTS_IPC_RUN_COMMAND 0u
#define WLROOTS_IPC_SUBSCRIBE 2u
#define WLROOTS_IPC_EVENT_SHUTDOWN 0x80000006u
#define WLROOTS_IPC_MAX_REPLY (64u * 1024u)

/* A layout of the client's monitors, from a client thread to the subsystem thread */
typedef struct
{
	UINT32 count;
	rdpMonitor monitors[WLROOTS_SHADOW_MAX_OUTPUTS];
} WLROOTS_LAYOUT;

static void wlroots_desktop_changed(wlrootsShadowSubsystem* wlr);
static void wlroots_mirror_drop(wlrootsShadowSubsystem* wlr, wlrootsOutput* output);
WINPR_ATTR_NODISCARD
static wlrootsHead* wlroots_head_of(wlrootsShadowSubsystem* wlr, const wlrootsOutput* output);
static void wlroots_layout_text(const wlrootsShadowSubsystem* wlr, char* text, size_t size);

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

WINPR_ATTR_NODISCARD
static UINT32 wlroots_cursor_hash(const BYTE* pixels, UINT32 width, UINT32 height, UINT32 xHot,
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

/* subsystem thread: a shape for the clients, B, G, R, A premultiplied (ARGB8888 little-endian);
 * the same one again only to a client that came since (cursorResend), as kwin_cursor_send_shape */
static void wlroots_cursor_send_shape(wlrootsShadowSubsystem* wlr, const BYTE* pixels, UINT32 width,
                                      UINT32 height, UINT32 xHot, UINT32 yHot)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(pixels);

	const UINT32 hash = wlroots_cursor_hash(pixels, width, height, xHot, yHot);
	if (wlr->cursorKnown && !wlr->cursorResend && (hash == wlr->cursorHash))
		return;

	SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* msg =
	    calloc(1, sizeof(SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE));
	if (!msg)
		return;

	msg->xHot = xHot;
	msg->yHot = yHot;
	msg->width = width;
	msg->height = height;
	if (shadow_subsystem_pointer_convert_alpha_pointer_data_to_format(pixels, PIXEL_FORMAT_BGRA32,
	                                                                  TRUE, width, height, msg) < 0)
	{
		free(msg);
		return;
	}

	msg->common.Free = wlroots_cursor_msg_free;
	if (shadow_client_boardcast_msg(wlr->common.server, nullptr,
	                                SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID, &msg->common,
	                                nullptr) >= 0)
	{
		wlr->cursorHash = hash;
		wlr->cursorKnown = TRUE;
		wlr->cursorResend = FALSE;
	}
}

/* subsystem thread: the pointer's position in the desktop, as kwin_cursor_send_position */
static void wlroots_cursor_send_position(wlrootsShadowSubsystem* wlr, INT32 x, INT32 y)
{
	WINPR_ASSERT(wlr);

	if ((x == wlr->cursorX) && (y == wlr->cursorY))
		return;
	wlr->cursorX = x;
	wlr->cursorY = y;

	/* while a client moves the pointer, it already knows where it is */
	EnterCriticalSection(&wlr->inputLock);
	const UINT64 input = wlr->pointerInput;
	const UINT32 width = wlr->width;
	const UINT32 height = wlr->height;
	LeaveCriticalSection(&wlr->inputLock);
	if (GetTickCount64() - input < WLROOTS_CURSOR_QUIET_MS)
		return;

	if ((x < 0) || (y < 0) || ((UINT32)x >= width) || ((UINT32)y >= height))
		return;

	wlr->common.pointerX = (UINT32)x;
	wlr->common.pointerY = (UINT32)y;

	SHADOW_MSG_OUT_POINTER_POSITION_UPDATE* msg =
	    calloc(1, sizeof(SHADOW_MSG_OUT_POINTER_POSITION_UPDATE));
	if (!msg)
		return;
	msg->xPos = (UINT32)x;
	msg->yPos = (UINT32)y;
	msg->common.Free = wlroots_cursor_msg_free;
	/* the message is freed with its last reference, also when no client took it */
	if (shadow_client_boardcast_msg(wlr->common.server, nullptr,
	                                SHADOW_MSG_OUT_POINTER_POSITION_UPDATE_ID, &msg->common,
	                                nullptr) < 0)
		WLog_DBG(TAG, "the pointer position was not sent");
}

/* the shape goes again to a client that connects later */
static void wlroots_cursor_remember(wlrootsShadowSubsystem* wlr, const BYTE* pixels, UINT32 width,
                                    UINT32 height, UINT32 xHot, UINT32 yHot)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(pixels);

	const size_t size = 4ull * width * height;
	BYTE* copy = malloc(size);
	if (!copy)
		return;
	memcpy(copy, pixels, size);

	free(wlr->cursorPixels);
	wlr->cursorPixels = copy;
	wlr->cursorWidth = width;
	wlr->cursorHeight = height;
	wlr->cursorXHot = xHot;
	wlr->cursorYHot = yHot;
}

/* Until the compositor has sent a shape: an arrow, so a client is never left with no pointer
 * (as kwin_cursor_send_default) */
static void wlroots_cursor_send_default(wlrootsShadowSubsystem* wlr)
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
	wlroots_cursor_send_shape(wlr, pixels, ARROW_WIDTH, ARROW_HEIGHT, 0, 0);
}

/* the pointer is over no output: a hidden one */
static void wlroots_cursor_send_hidden(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	const BYTE transparent[4] = WINPR_C_ARRAY_INIT;
	wlroots_cursor_send_shape(wlr, transparent, 1, 1, 0, 0);
	wlr->cursorHidden = TRUE;
}

/* the pointer is over an output again: the shape it had, an arrow until there is one */
static void wlroots_cursor_send_known(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	wlr->cursorHidden = FALSE;
	if (wlr->cursorPixels)
		wlroots_cursor_send_shape(wlr, wlr->cursorPixels, wlr->cursorWidth, wlr->cursorHeight,
		                          wlr->cursorXHot, wlr->cursorYHot);
	else
		wlroots_cursor_send_default(wlr);
}

/* ------------------------------------------------------------------------ */
/* sway's IPC                                                                */
/* ------------------------------------------------------------------------ */

/* a connection to the socket at path, -1 when it does not answer */
WINPR_ATTR_NODISCARD
static int wlroots_ipc_open(const char* path)
{
	WINPR_ASSERT(path);

	struct sockaddr_un addr = WINPR_C_ARRAY_INIT;
	addr.sun_family = AF_UNIX;
	const int len = _snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
	if ((len <= 0) || ((size_t)len >= sizeof(addr.sun_path)))
		return -1;
	const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	if (connect(fd, (const struct sockaddr*)&addr, sizeof(addr)) != 0)
	{
		(void)close(fd);
		return -1;
	}
	return fd;
}

/* the process that listens on the other side of a Unix socket, 0: not known */
WINPR_ATTR_NODISCARD
static pid_t wlroots_peer_pid(int fd)
{
	struct ucred peer = WINPR_C_ARRAY_INIT;
	socklen_t length = sizeof(peer);
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0)
		return 0;
	return peer.pid;
}

/* Is the IPC socket at path the one of the compositor that is shared? A user can have two sways,
 * and the outputs of the other one are not ours to change */
WINPR_ATTR_NODISCARD
static BOOL wlroots_ipc_is_ours(wlrootsShadowSubsystem* wlr, const char* path)
{
	const int fd = wlroots_ipc_open(path);
	if (fd < 0)
		return FALSE;
	const pid_t pid = wlroots_peer_pid(fd);
	(void)close(fd);
	const pid_t compositor = wlroots_peer_pid(wl_display_get_fd(wlr->display));
	if ((pid <= 0) || (compositor <= 0) || (pid == compositor))
		return TRUE;
	WLog_INFO(TAG, "%s is another compositor's (process %d, the shared one is %d): not used", path,
	          (int)pid, (int)compositor);
	return FALSE;
}

/* sway's IPC socket: $SWAYSOCK, else the sway-ipc.<uid>.*.sock in XDG_RUNTIME_DIR that is the
 * shared compositor's; FALSE without one (another wlroots compositor) */
WINPR_ATTR_NODISCARD
static BOOL wlroots_ipc_find(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	wlr->ipcPath[0] = '\0';
	const char* swaysock = getenv("SWAYSOCK");
	if (swaysock && (swaysock[0] != '\0'))
	{
		if (wlroots_ipc_is_ours(wlr, swaysock))
		{
			(void)_snprintf(wlr->ipcPath, sizeof(wlr->ipcPath), "%s", swaysock);
			return TRUE;
		}
	}

	const char* runtime = getenv("XDG_RUNTIME_DIR");
	if (!runtime || (runtime[0] == '\0'))
		return FALSE;
	char prefix[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(prefix, sizeof(prefix), "sway-ipc.%u.", (unsigned)getuid());
	DIR* dir = opendir(runtime);
	if (!dir)
		return FALSE;
	BOOL found = FALSE;
	const struct dirent* entry = nullptr;
	while (!found && ((entry = readdir(dir)) != nullptr))
	{
		const char* name = entry->d_name;
		const size_t length = strlen(name);
		if ((strncmp(name, prefix, strlen(prefix)) != 0) || (length < 5) ||
		    (strcmp(&name[length - 5], ".sock") != 0))
			continue;
		char path[sizeof(wlr->ipcPath)] = WINPR_C_ARRAY_INIT;
		const int n = _snprintf(path, sizeof(path), "%s/%s", runtime, name);
		if ((n <= 0) || ((size_t)n >= sizeof(path)))
			continue;
		if (!wlroots_ipc_is_ours(wlr, path))
			continue;
		(void)_snprintf(wlr->ipcPath, sizeof(wlr->ipcPath), "%s", path);
		found = TRUE;
	}
	(void)closedir(dir);
	return found;
}

/* all of size bytes, within the IPC's time */
WINPR_ATTR_NODISCARD
static BOOL wlroots_ipc_io(int fd, BYTE* data, size_t size, BOOL write)
{
	size_t done = 0;
	while (done < size)
	{
		struct pollfd pfd = { .fd = fd, .events = write ? POLLOUT : POLLIN, .revents = 0 };
		const int ready = poll(&pfd, 1, WLROOTS_IPC_TIMEOUT_MS);
		if ((ready < 0) && (errno == EINTR))
			continue;
		if (ready <= 0)
			return FALSE;
		const ssize_t n = write ? send(fd, &data[done], size - done, MSG_NOSIGNAL)
		                        : recv(fd, &data[done], size - done, 0);
		if ((n < 0) && (errno == EINTR))
			continue;
		if (n <= 0)
			return FALSE;
		done += (size_t)n;
	}
	return TRUE;
}

/* whether a RUN_COMMAND's answer, [ { "success": true } ], says it worked */
WINPR_ATTR_NODISCARD
static BOOL wlroots_ipc_success(const char* reply)
{
	WINPR_ASSERT(reply);

	const char* key = strstr(reply, "\"success\"");
	if (!key)
		return FALSE;
	const char* value = key + strlen("\"success\"");
	while ((*value == ' ') || (*value == '\t') || (*value == '\n') || (*value == '\r') ||
	       (*value == ':'))
		value++;
	return strncmp(value, "true", 4) == 0;
}

/* one message: the header, little-endian as the machines sway runs on, then the payload */
WINPR_ATTR_NODISCARD
static BOOL wlroots_ipc_send(int fd, UINT32 type, const char* payload)
{
	WINPR_ASSERT(payload);

	const size_t length = strlen(payload);
	BYTE header[WLROOTS_IPC_HEADER] = WINPR_C_ARRAY_INIT;
	memcpy(header, WLROOTS_IPC_MAGIC, sizeof(WLROOTS_IPC_MAGIC) - 1);
	for (size_t i = 0; i < 4; i++)
	{
		header[sizeof(WLROOTS_IPC_MAGIC) - 1 + i] = (BYTE)((length >> (8 * i)) & 0xFF);
		header[sizeof(WLROOTS_IPC_MAGIC) - 1 + 4 + i] = (BYTE)((type >> (8 * i)) & 0xFF);
	}
	return wlroots_ipc_io(fd, header, sizeof(header), TRUE) &&
	       wlroots_ipc_io(fd, (BYTE*)payload, length, TRUE);
}

/* the next message's payload, for the caller to free; nullptr: none came whole in the IPC's time */
WINPR_ATTR_NODISCARD
static char* wlroots_ipc_receive(int fd, UINT32* type)
{
	WINPR_ASSERT(type);

	BYTE header[WLROOTS_IPC_HEADER] = WINPR_C_ARRAY_INIT;
	if (!wlroots_ipc_io(fd, header, sizeof(header), FALSE) ||
	    (memcmp(header, WLROOTS_IPC_MAGIC, sizeof(WLROOTS_IPC_MAGIC) - 1) != 0))
		return nullptr;
	UINT32 size = 0;
	*type = 0;
	for (size_t i = 0; i < 4; i++)
	{
		size |= (UINT32)header[sizeof(WLROOTS_IPC_MAGIC) - 1 + i] << (8 * i);
		*type |= (UINT32)header[sizeof(WLROOTS_IPC_MAGIC) - 1 + 4 + i] << (8 * i);
	}
	if (size > WLROOTS_IPC_MAX_REPLY)
		return nullptr;
	char* payload = calloc(1ull + size, sizeof(char));
	if (payload && !wlroots_ipc_io(fd, (BYTE*)payload, size, FALSE))
	{
		free(payload);
		return nullptr;
	}
	return payload;
}

/* subsystem thread: runs a sway command (create_output, output <name> unplug) */
WINPR_ATTR_NODISCARD
static BOOL wlroots_ipc_command(wlrootsShadowSubsystem* wlr, const char* command)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(command);

	if (wlr->ipcPath[0] == '\0')
		return FALSE;
	const int fd = wlroots_ipc_open(wlr->ipcPath);
	if (fd < 0)
	{
		WLog_WARN(TAG, "sway's IPC at %s does not answer", wlr->ipcPath);
		return FALSE;
	}

	UINT32 type = 0;
	char* reply = nullptr;
	if (wlroots_ipc_send(fd, WLROOTS_IPC_RUN_COMMAND, command))
		reply = wlroots_ipc_receive(fd, &type);
	const BOOL rc = reply && wlroots_ipc_success(reply);
	(void)close(fd);
	if (!rc)
		WLog_WARN(TAG, "sway did not run '%s'%s%s", command, reply ? ": " : "", reply ? reply : "");
	free(reply);
	return rc;
}

static void wlroots_ipc_leave_close(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	if (wlr->leaveFd >= 0)
		(void)close(wlr->leaveFd);
	wlr->leaveFd = -1;
}

/* Asks the desktop to say when its user leaves it: a compositor that just goes looks the same after
 * a logout and after a crash, and only after a crash may the client connect again by itself. One
 * that does not know the question (an older Soul, labwc) ends as before, without a reason */
static void wlroots_ipc_leave_ask(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	wlroots_ipc_leave_close(wlr);
	(void)InterlockedExchange(&wlr->loggedOff, 0);
	if (wlr->ipcPath[0] == '\0')
		return;
	wlr->leaveFd = wlroots_ipc_open(wlr->ipcPath);
	if (wlr->leaveFd < 0)
		return;

	UINT32 type = 0;
	char* reply = nullptr;
	if (wlroots_ipc_send(wlr->leaveFd, WLROOTS_IPC_SUBSCRIBE, "[\"shutdown\"]"))
		reply = wlroots_ipc_receive(wlr->leaveFd, &type);
	const BOOL told = reply && (type == WLROOTS_IPC_SUBSCRIBE) && wlroots_ipc_success(reply);
	free(reply);
	if (!told)
		wlroots_ipc_leave_close(wlr);
	WLog_INFO(TAG, "a logout: %s",
	          told ? "the desktop says so before it goes"
	               : "the desktop can't say so, the client will connect again");
}

/* The compositor went: did it say before that its user left? What it said is in the socket already,
 * so nothing is waited for */
static void wlroots_ipc_leave_heard(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	while (wlr->leaveFd >= 0)
	{
		struct pollfd pfd = { .fd = wlr->leaveFd, .events = POLLIN, .revents = 0 };
		UINT32 type = 0;
		char* event = nullptr;
		if ((poll(&pfd, 1, 0) > 0) && (pfd.revents & POLLIN))
			event = wlroots_ipc_receive(wlr->leaveFd, &type);
		if (!event)
			break;
		if ((type == WLROOTS_IPC_EVENT_SHUTDOWN) && strstr(event, "\"exit\""))
			(void)InterlockedExchange(&wlr->loggedOff, 1);
		free(event);
	}
	wlroots_ipc_leave_close(wlr);
}

/* ------------------------------------------------------------------------ */
/* the desktop                                                               */
/* ------------------------------------------------------------------------ */

/* the server's monitors: each output with a picture when there are several (the client's own
 * layout comes back in its Reset Graphics), else one, the desktop (shadow_layout.c) */
static void wlroots_set_monitor_size(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	rdpShadowSubsystem* subsystem = &wlr->common;
	const rdpShadowServer* server = subsystem->server;
	const BOOL one = server && (server->monitorsChoice == SHADOW_MONITORS_CHOICE_ONE);
	SHADOW_LAYOUT_OUTPUT outputs[WLROOTS_SHADOW_MAX_OUTPUTS] = WINPR_C_ARRAY_INIT;
	const UINT32 count = MIN(wlr->outputCount, WLROOTS_SHADOW_MAX_OUTPUTS);
	for (UINT32 i = 0; i < count; i++)
	{
		const wlrootsOutput* output = &wlr->outputs[i];
		outputs[i] = (SHADOW_LAYOUT_OUTPUT){ .x = output->x,
			                                 .y = output->y,
			                                 .width = output->bufferWidth,
			                                 .height = output->bufferHeight,
			                                 .primary = output->primary,
			                                 .ready = output->used && output->buffer };
	}
	subsystem->numMonitors = shadow_layout_output_monitors(
	    outputs, count, one, MAX(wlr->width, 1u), MAX(wlr->height, 1u), subsystem->monitors,
	    ARRAYSIZE(subsystem->monitors));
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

/* the desktop is the box around the outputs with a picture; TRUE when its size changed */
WINPR_ATTR_NODISCARD
static BOOL wlroots_update_desktop(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	UINT32 width = 0;
	UINT32 height = 0;
	UINT32 live = 0;
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		const wlrootsOutput* output = &wlr->outputs[i];
		if (!output->used || !output->buffer)
			continue;
		width = MAX(width, (UINT32)MAX(output->x, 0) + output->bufferWidth);
		height = MAX(height, (UINT32)MAX(output->y, 0) + output->bufferHeight);
		live++;
	}
	const BOOL changed = (width != wlr->width) || (height != wlr->height);

	/* MIRROR: each monitor's pixels and its place in the compositor's logical layout, and the
	 * layout's box, which the virtual pointer's extent covers */
	wlrootsPlace places[WLROOTS_SHADOW_MAX_OUTPUTS] = WINPR_C_ARRAY_INIT;
	UINT32 placeCount = 0;
	double boxLeft = 0.0;
	double boxTop = 0.0;
	double boxRight = 0.0;
	double boxBottom = 0.0;
	for (UINT32 i = 0; !wlr->headless && (i < wlr->outputCount); i++)
	{
		const wlrootsOutput* output = &wlr->outputs[i];
		if (!output->used || !output->buffer)
			continue;
		const wlrootsHead* head = wlroots_head_of(wlr, output);
		wlrootsPlace* place = &places[placeCount];
		*place = (wlrootsPlace){ .x = output->x,
			                     .y = output->y,
			                     .width = output->bufferWidth,
			                     .height = output->bufferHeight,
			                     .logicalX = head ? head->x : output->x,
			                     .logicalY = head ? head->y : output->y,
			                     .scale = (head && (head->scale > 0.0)) ? head->scale : 1.0 };
		const double right = place->logicalX + place->width / place->scale;
		const double bottom = place->logicalY + place->height / place->scale;
		boxLeft = (placeCount == 0) ? place->logicalX : MIN(boxLeft, place->logicalX);
		boxTop = (placeCount == 0) ? place->logicalY : MIN(boxTop, place->logicalY);
		boxRight = (placeCount == 0) ? right : MAX(boxRight, right);
		boxBottom = (placeCount == 0) ? bottom : MAX(boxBottom, bottom);
		placeCount++;
	}

	/* the client threads map the pointer with it */
	EnterCriticalSection(&wlr->inputLock);
	memcpy(wlr->places, places, sizeof(places));
	wlr->placeCount = placeCount;
	wlr->boxX = (INT32)boxLeft;
	wlr->boxY = (INT32)boxTop;
	wlr->boxWidth = (UINT32)MAX(boxRight - boxLeft + 0.5, 1.0);
	wlr->boxHeight = (UINT32)MAX(boxBottom - boxTop + 0.5, 1.0);
	wlr->width = width;
	wlr->height = height;
	wlr->primaryWidth = wlr->outputs[0].bufferWidth;
	wlr->primaryHeight = wlr->outputs[0].bufferHeight;
	wlr->liveOutputs = live;
	LeaveCriticalSection(&wlr->inputLock);
	return changed;
}

/* ------------------------------------------------------------------------ */
/* the shared memory                                                         */
/* ------------------------------------------------------------------------ */

static void wlroots_buffer_free(wlrootsOutput* output)
{
	WINPR_ASSERT(output);

	if (output->buffer)
		wl_buffer_destroy(output->buffer);
	output->buffer = nullptr;
	if (output->pixels)
		(void)munmap(output->pixels, output->pixelsSize);
	output->pixels = nullptr;
	output->pixelsSize = 0;
	output->bufferWidth = 0;
	output->bufferHeight = 0;
	output->bufferStride = 0;
	output->filled = FALSE;
}

/* A wl_shm buffer of width x height, 4 bytes a pixel, that the compositor copies into; FALSE:
 * none (nothing to free) */
WINPR_ATTR_NODISCARD
static BOOL wlroots_shm_buffer(wlrootsShadowSubsystem* wlr, UINT32 width, UINT32 height,
                               UINT32 shmFormat, struct wl_buffer** buffer, BYTE** pixels,
                               size_t* pixelsSize)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->shm);
	WINPR_ASSERT(buffer);
	WINPR_ASSERT(pixels);
	WINPR_ASSERT(pixelsSize);

	*buffer = nullptr;
	*pixels = nullptr;
	*pixelsSize = 0;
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
	void* mapped = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (mapped == MAP_FAILED)
	{
		WLog_ERR(TAG, "mmap failed: %s", winpr_strerror(errno, msg, sizeof(msg)));
		(void)close(fd);
		return FALSE;
	}

	struct wl_shm_pool* pool = wl_shm_create_pool(wlr->shm, fd, (int32_t)size);
	if (pool)
	{
		*buffer = wl_shm_pool_create_buffer(pool, 0, (int32_t)width, (int32_t)height,
		                                    (int32_t)stride, shmFormat);
		wl_shm_pool_destroy(pool);
	}
	(void)close(fd);
	if (!*buffer)
	{
		WLog_ERR(TAG, "cannot make a wl_shm buffer of %" PRIu32 "x%" PRIu32, width, height);
		(void)munmap(mapped, size);
		return FALSE;
	}
	*pixels = (BYTE*)mapped;
	*pixelsSize = size;
	return TRUE;
}

/* A wl_shm buffer of width x height for an output's frames: the compositor copies into it */
WINPR_ATTR_NODISCARD
static BOOL wlroots_buffer_alloc(wlrootsOutput* output, UINT32 width, UINT32 height,
                                 UINT32 shmFormat)
{
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->shm);

	wlroots_buffer_free(output);
	if ((width == 0) || (height == 0) || (width > WLROOTS_MAX_SIDE) || (height > WLROOTS_MAX_SIDE))
	{
		WLog_ERR(TAG, "the compositor asks for a buffer of %" PRIu32 "x%" PRIu32, width, height);
		return FALSE;
	}

	if (!wlroots_shm_buffer(wlr, width, height, shmFormat, &output->buffer, &output->pixels,
	                        &output->pixelsSize))
		return FALSE;

	output->bufferWidth = width;
	output->bufferHeight = height;
	output->bufferStride = 4u * width;
	output->bufferShmFormat = shmFormat;
	/* both are 0xAARRGGBB little-endian: B, G, R, A in memory */
	output->bufferFormat =
	    (shmFormat == WL_SHM_FORMAT_ARGB8888) ? PIXEL_FORMAT_BGRA32 : PIXEL_FORMAT_BGRX32;
	/* a fresh buffer: the compositor fills all of it */
	output->fullPaint = TRUE;
	output->filled = FALSE;
	return TRUE;
}

/* ------------------------------------------------------------------------ */
/* the frames                                                                */
/* ------------------------------------------------------------------------ */

/* the part of an output's buffer at x, y (the output's coordinates) to its place in the staging
 * buffer, and into backPending */
static void wlroots_copy_rect(wlrootsShadowSubsystem* wlr, const wlrootsOutput* output,
                              const rdpShadowSurface* surface, INT32 x, INT32 y, INT32 width,
                              INT32 height)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(output);
	WINPR_ASSERT(surface);
	WINPR_ASSERT(output->pixels);
	WINPR_ASSERT(wlr->back);

	const INT32 ox = output->x;
	const INT32 oy = output->y;
	const INT32 maxW = MIN((INT32)output->bufferWidth, (INT32)surface->width - ox);
	const INT32 maxH = MIN((INT32)output->bufferHeight, (INT32)surface->height - oy);
	const INT32 left = MAX(x, 0);
	const INT32 top = MAX(y, 0);
	const INT32 right = MIN(x + width, maxW);
	const INT32 bottom = MIN(y + height, maxH);
	if ((right <= left) || (bottom <= top))
		return;

	if (!freerdp_image_copy_no_overlap(
	        wlr->back, surface->format, surface->scanline, (UINT32)(left + ox), (UINT32)(top + oy),
	        (UINT32)(right - left), (UINT32)(bottom - top), output->pixels, output->bufferFormat,
	        output->bufferStride, (UINT32)left, (UINT32)top, nullptr, FREERDP_FLIP_NONE))
	{
		WLog_ERR(TAG, "cannot copy the frame to the surface");
		return;
	}
	const RECTANGLE_16 rect = { (UINT16)(left + ox), (UINT16)(top + oy), (UINT16)(right + ox),
		                        (UINT16)(bottom + oy) };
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

/* subsystem thread: the staged rectangles go to the surface once the clients took the previous
 * frame, and out to them (as kwin_on_process) */
static void wlroots_publish(wlrootsShadowSubsystem* wlr, UINT64 captureStart)
{
	WINPR_ASSERT(wlr);

	rdpShadowServer* server = wlr->common.server;
	rdpShadowSurface* surface = server ? server->surface : nullptr;
	if (!surface || !wlr->back || region16_is_empty(&wlr->backPending))
		return;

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
		wlr->common.captureNs =
		    (captureStart > 0) ? winpr_GetTickCount64NS() - captureStart - waited : 0;
		/* the next frame is copied while they encode this one */
		shadow_subsystem_frame_publish(&wlr->common);
	}
}

/* subsystem thread: every output's whole picture again (a new surface, outputs moved). The buffer
 * of an output whose frame is out may be written meanwhile: what the compositor writes there comes
 * as that frame's damage, copied again. */
static void wlroots_stage_all(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	rdpShadowServer* server = wlr->common.server;
	rdpShadowSurface* surface = server ? server->surface : nullptr;
	if (!surface || !wlroots_back_ready(wlr, surface))
		return;
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		const wlrootsOutput* output = &wlr->outputs[i];
		if (output->used && output->buffer && output->filled)
			wlroots_copy_rect(wlr, output, surface, 0, 0, (INT32)output->bufferWidth,
			                  (INT32)output->bufferHeight);
	}
	wlroots_publish(wlr, 0);
}

static const struct ext_image_copy_capture_frame_v1_listener wlroots_frame_listener;

/* subsystem thread: asks for an output's next frame, which the compositor holds until the output
 * changes; the first one of a fresh buffer fills all of it */
static void wlroots_capture_start(wlrootsOutput* output)
{
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);

	output->captureDueMs = 0;
	if (!wlr->capturing || !output->used || output->frame || !output->buffer || !output->session)
		return;

	region16_clear(&output->frameDamage);
	output->frame = ext_image_copy_capture_session_v1_create_frame(output->session);
	if (!output->frame || (ext_image_copy_capture_frame_v1_add_listener(
	                           output->frame, &wlroots_frame_listener, output) != 0))
	{
		WLog_ERR(TAG, "cannot ask the compositor for a frame");
		if (output->frame)
			ext_image_copy_capture_frame_v1_destroy(output->frame);
		output->frame = nullptr;
		return;
	}
	ext_image_copy_capture_frame_v1_attach_buffer(output->frame, output->buffer);
	output->frameFull = output->fullPaint;
	output->fullPaint = FALSE;
	if (output->frameFull)
		ext_image_copy_capture_frame_v1_damage_buffer(
		    output->frame, 0, 0, (int32_t)output->bufferWidth, (int32_t)output->bufferHeight);
	ext_image_copy_capture_frame_v1_capture(output->frame);
	output->lastCaptureMs = GetTickCount64();
}

/* subsystem thread: an output's next frame, at most at the server's frame rate (else the loop
 * waits until captureDueMs) */
static void wlroots_capture_next(wlrootsOutput* output)
{
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);

	if (!wlr->capturing || !output->used || output->frame || !output->buffer || !output->session)
		return;

	const rdpShadowServer* server = wlr->common.server;
	const UINT32 fps = (server && (server->maxFrameRate > 0)) ? server->maxFrameRate : 60;
	const UINT64 interval = 1000ull / fps;
	const UINT64 now = GetTickCount64();
	if (now - output->lastCaptureMs < interval)
	{
		output->captureDueMs = output->lastCaptureMs + interval;
		return;
	}
	wlroots_capture_start(output);
}

/* subsystem thread: a frame is in an output's buffer. Its damage goes to the staging buffer, the
 * next frame is asked for, and the staged rectangles go out */
static void wlroots_on_frame(wlrootsOutput* output)
{
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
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
		if (output->frameFull)
			wlroots_copy_rect(wlr, output, surface, 0, 0, (INT32)output->bufferWidth,
			                  (INT32)output->bufferHeight);
		else
		{
			UINT32 count = 0;
			const RECTANGLE_16* rects = region16_rects(&output->frameDamage, &count);
			for (UINT32 i = 0; i < count; i++)
			{
				const RECTANGLE_16* r = &rects[i];
				wlroots_copy_rect(wlr, output, surface, r->left, r->top, r->right - r->left,
				                  r->bottom - r->top);
			}
		}
		staged = TRUE;
	}
	/* the buffer holds the whole output once a frame that filled it came */
	if (output->frameFull)
		output->filled = TRUE;
	/* a frame not staged is taken whole the next time */
	if (!staged)
		output->fullPaint = TRUE;
	output->frameFull = FALSE;
	region16_clear(&output->frameDamage);

	/* the buffer is copied: the compositor may fill it again while the clients encode */
	wlroots_capture_next(output);

	if (staged)
		wlroots_publish(wlr, captureStart);
}

static void wlroots_frame_transform(void* data,
                                    WINPR_ATTR_UNUSED struct ext_image_copy_capture_frame_v1* frame,
                                    uint32_t transform)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);

	if ((transform != WL_OUTPUT_TRANSFORM_NORMAL) && !wlr->transformWarned)
	{
		WLog_WARN(TAG, "the transform %" PRIu32 " of %s is not undone: the picture is turned",
		          transform, output->name);
		wlr->transformWarned = TRUE;
	}
}

static void wlroots_frame_damage(void* data,
                                 WINPR_ATTR_UNUSED struct ext_image_copy_capture_frame_v1* frame,
                                 int32_t x, int32_t y, int32_t width, int32_t height)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);

	/* the buffer's coordinates, kept within it */
	const INT64 left = MAX(x, 0);
	const INT64 top = MAX(y, 0);
	const INT64 right = MIN((INT64)x + width, (INT64)output->bufferWidth);
	const INT64 bottom = MIN((INT64)y + height, (INT64)output->bufferHeight);
	if ((right <= left) || (bottom <= top))
		return;
	const RECTANGLE_16 rect = { (UINT16)left, (UINT16)top, (UINT16)right, (UINT16)bottom };
	if (!region16_union_rect(&output->frameDamage, &output->frameDamage, &rect))
	{
		/* the whole buffer is current: all of it then */
		WLog_ERR(TAG, "cannot keep the frame's damage");
		output->frameFull = TRUE;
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
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);

	ext_image_copy_capture_frame_v1_destroy(frame);
	output->frame = nullptr;
	wlroots_on_frame(output);
}

static void wlroots_frame_failed(void* data, struct ext_image_copy_capture_frame_v1* frame,
                                 uint32_t reason)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);

	ext_image_copy_capture_frame_v1_destroy(frame);
	output->frame = nullptr;
	/* what the buffer holds is undefined now */
	output->fullPaint = TRUE;
	output->frameFull = FALSE;
	output->filled = FALSE;
	region16_clear(&output->frameDamage);

	switch (reason)
	{
		case EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS:
			/* new constraints follow, then done(), which makes a new buffer and asks again */
			WLog_DBG(TAG, "the buffer constraints of %s changed", output->name);
			break;
		case EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED:
			/* the session's stopped() follows */
			WLog_DBG(TAG, "the capture of %s stopped", output->name);
			break;
		default:
			WLog_WARN(TAG, "a frame of %s failed (%" PRIu32 "), asking again", output->name,
			          reason);
			wlroots_capture_next(output);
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
/* the pointer's cursor: ext_image_copy_capture_cursor_session_v1           */
/* ------------------------------------------------------------------------ */

/* With cursorDrawn each output has a cursor session: where the pointer is over it, its hotspot
 * and its image (a capture session of its own, frames in shared memory). The output's frames are
 * captured without the cursor, and the clients draw it, as with KWin. wlroots reports a cursor
 * only while the output shows it as a hardware cursor (a cursor plane; the headless backend's
 * outputs have one): a software cursor, painted into the output's picture, has none. */

/* the capture sessions' events of no use here (shared memory only), below */
static void wlroots_session_dmabuf_device(void* data,
                                          struct ext_image_copy_capture_session_v1* session,
                                          struct wl_array* device);
static void wlroots_session_dmabuf_format(void* data,
                                          struct ext_image_copy_capture_session_v1* session,
                                          uint32_t format, struct wl_array* modifiers);

static void wlroots_cursor_buffer_free(wlrootsCursor* cursor)
{
	WINPR_ASSERT(cursor);

	if (cursor->buffer)
		wl_buffer_destroy(cursor->buffer);
	cursor->buffer = nullptr;
	if (cursor->pixels)
		(void)munmap(cursor->pixels, cursor->pixelsSize);
	cursor->pixels = nullptr;
	cursor->pixelsSize = 0;
	cursor->width = 0;
	cursor->height = 0;
}

/* whether the pointer is over one of the outputs shared */
WINPR_ATTR_NODISCARD
static BOOL wlroots_cursor_inside_any(const wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		if (wlr->outputs[i].used && wlr->outputs[i].cursor.inside)
			return TRUE;
	}
	return FALSE;
}

static const struct ext_image_copy_capture_frame_v1_listener wlroots_cursor_frame_listener;

/* subsystem thread: the cursor's next image, which the compositor sends once it changes (the
 * first one at once) */
static void wlroots_cursor_capture_next(wlrootsOutput* output)
{
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);
	wlrootsCursor* cursor = &output->cursor;

	if (!wlr->capturing || !cursor->capture || cursor->frame || !cursor->buffer)
		return;
	cursor->failed = FALSE;
	cursor->frame = ext_image_copy_capture_session_v1_create_frame(cursor->capture);
	if (!cursor->frame || (ext_image_copy_capture_frame_v1_add_listener(
	                           cursor->frame, &wlroots_cursor_frame_listener, output) != 0))
	{
		if (cursor->frame)
			ext_image_copy_capture_frame_v1_destroy(cursor->frame);
		cursor->frame = nullptr;
		cursor->failed = TRUE;
		return;
	}
	ext_image_copy_capture_frame_v1_attach_buffer(cursor->frame, cursor->buffer);
	ext_image_copy_capture_frame_v1_damage_buffer(cursor->frame, 0, 0, (int32_t)cursor->width,
	                                              (int32_t)cursor->height);
	ext_image_copy_capture_frame_v1_capture(cursor->frame);
}

/* subsystem thread: the cursor's image is in the buffer: the shape, cut to what is drawn (a
 * cursor plane is larger than its image) with the hotspot in it, at most WLROOTS_CURSOR_MAX */
static void wlroots_cursor_on_frame(wlrootsOutput* output)
{
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);
	const wlrootsCursor* cursor = &output->cursor;
	const UINT32 width = cursor->width;
	const UINT32 height = cursor->height;
	const BYTE* src = cursor->pixels;
	if (!src || (width == 0) || (height == 0))
		return;

	const UINT32 hotX = (UINT32)MIN(MAX(cursor->hotX, 0), (INT32)width - 1);
	const UINT32 hotY = (UINT32)MIN(MAX(cursor->hotY, 0), (INT32)height - 1);
	UINT32 left = hotX;
	UINT32 top = hotY;
	UINT32 right = hotX + 1;
	UINT32 bottom = hotY + 1;
	BOOL drawn = FALSE;
	for (UINT32 y = 0; y < height; y++)
	{
		for (UINT32 x = 0; x < width; x++)
		{
			if (src[4ull * (1ull * y * width + x) + 3] == 0)
				continue;
			drawn = TRUE;
			left = MIN(left, x);
			top = MIN(top, y);
			right = MAX(right, x + 1);
			bottom = MAX(bottom, y + 1);
		}
	}

	if (!drawn)
	{
		/* an empty image: the pointer is hidden (a program hid it) */
		const BYTE transparent[4] = WINPR_C_ARRAY_INIT;
		wlroots_cursor_remember(wlr, transparent, 1, 1, 0, 0);
		if (cursor->inside)
		{
			wlr->cursorHidden = FALSE;
			wlroots_cursor_send_shape(wlr, transparent, 1, 1, 0, 0);
		}
		return;
	}

	/* a pointer larger than the clients take is shrunk, nearest pixel */
	const UINT32 boxW = right - left;
	const UINT32 boxH = bottom - top;
	const UINT32 side = MAX(boxW, boxH);
	const UINT32 scaled = MIN(side, WLROOTS_CURSOR_MAX);
	const UINT32 outW = MAX(1, boxW * scaled / side);
	const UINT32 outH = MAX(1, boxH * scaled / side);
	BYTE* pixels = calloc(4ull * outW, outH);
	if (!pixels)
		return;
	for (UINT32 y = 0; y < outH; y++)
	{
		const BYTE* row = &src[4ull * (1ull * (top + y * side / scaled) * width + left)];
		for (UINT32 x = 0; x < outW; x++)
			memcpy(&pixels[4ull * (1ull * y * outW + x)], &row[4ull * (x * side / scaled)], 4);
	}
	const UINT32 xHot = MIN((hotX - left) * scaled / side, outW - 1);
	const UINT32 yHot = MIN((hotY - top) * scaled / side, outH - 1);
	wlroots_cursor_remember(wlr, pixels, outW, outH, xHot, yHot);
	if (cursor->inside)
	{
		wlr->cursorHidden = FALSE;
		wlroots_cursor_send_shape(wlr, pixels, outW, outH, xHot, yHot);
	}
	free(pixels);
}

static void
wlroots_cursor_frame_transform(WINPR_ATTR_UNUSED void* data,
                               WINPR_ATTR_UNUSED struct ext_image_copy_capture_frame_v1* frame,
                               WINPR_ATTR_UNUSED uint32_t transform)
{
}

static void
wlroots_cursor_frame_damage(WINPR_ATTR_UNUSED void* data,
                            WINPR_ATTR_UNUSED struct ext_image_copy_capture_frame_v1* frame,
                            WINPR_ATTR_UNUSED int32_t x, WINPR_ATTR_UNUSED int32_t y,
                            WINPR_ATTR_UNUSED int32_t width, WINPR_ATTR_UNUSED int32_t height)
{
	/* the image is small: taken whole */
}

static void wlroots_cursor_frame_ready(void* data, struct ext_image_copy_capture_frame_v1* frame)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);

	ext_image_copy_capture_frame_v1_destroy(frame);
	output->cursor.frame = nullptr;
	wlroots_cursor_on_frame(output);
	wlroots_cursor_capture_next(output);
}

static void wlroots_cursor_frame_failed(void* data, struct ext_image_copy_capture_frame_v1* frame,
                                        uint32_t reason)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);

	ext_image_copy_capture_frame_v1_destroy(frame);
	output->cursor.frame = nullptr;
	/* "stopped": the output shows no cursor image now (wlroots); asked again with the cursor's
	 * next news, not at once: the compositor would fail it at its next frame again */
	output->cursor.failed = TRUE;
	WLog_DBG(TAG, "a cursor frame of %s failed (%" PRIu32 ")", output->name, reason);
}

static const struct ext_image_copy_capture_frame_v1_listener wlroots_cursor_frame_listener = {
	.transform = wlroots_cursor_frame_transform,
	.damage = wlroots_cursor_frame_damage,
	.presentation_time = wlroots_frame_presentation_time,
	.ready = wlroots_cursor_frame_ready,
	.failed = wlroots_cursor_frame_failed,
};

static void
wlroots_cursor_buffer_size(void* data,
                           WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                           uint32_t width, uint32_t height)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	output->cursor.constraintWidth = width;
	output->cursor.constraintHeight = height;
}

static void
wlroots_cursor_shm_format(void* data,
                          WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                          uint32_t format)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	/* the shape needs its alpha */
	if (format == WL_SHM_FORMAT_ARGB8888)
	{
		output->cursor.constraintShmFormat = format;
		output->cursor.constraintUsable = TRUE;
	}
}

/* the cursor's constraints: none (0 x 0) until the output has shown a hardware cursor */
static void wlroots_cursor_done(void* data,
                                WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);
	wlrootsCursor* cursor = &output->cursor;

	const BOOL usable = cursor->constraintUsable && (cursor->constraintWidth > 0) &&
	                    (cursor->constraintHeight > 0) &&
	                    (cursor->constraintWidth <= WLROOTS_CURSOR_MAX_BUFFER) &&
	                    (cursor->constraintHeight <= WLROOTS_CURSOR_MAX_BUFFER);
	/* the constraints come again from scratch, ending with done() */
	cursor->constraintUsable = FALSE;
	if (cursor->buffer && usable && (cursor->width == cursor->constraintWidth) &&
	    (cursor->height == cursor->constraintHeight) &&
	    (cursor->shmFormat == cursor->constraintShmFormat))
	{
		wlroots_cursor_capture_next(output);
		return;
	}

	/* a frame still out has the old buffer: the compositor fails it anyway */
	if (cursor->frame)
		ext_image_copy_capture_frame_v1_destroy(cursor->frame);
	cursor->frame = nullptr;
	wlroots_cursor_buffer_free(cursor);
	if (!usable)
	{
		if ((cursor->constraintWidth > 0) && (cursor->constraintHeight > 0))
			WLog_WARN(TAG,
			          "the cursor of %s comes as %" PRIu32 "x%" PRIu32 " without ARGB8888: "
			          "the clients show an arrow",
			          output->name, cursor->constraintWidth, cursor->constraintHeight);
		return;
	}
	if (!wlroots_shm_buffer(wlr, cursor->constraintWidth, cursor->constraintHeight,
	                        cursor->constraintShmFormat, &cursor->buffer, &cursor->pixels,
	                        &cursor->pixelsSize))
		return;
	cursor->width = cursor->constraintWidth;
	cursor->height = cursor->constraintHeight;
	cursor->shmFormat = cursor->constraintShmFormat;
	WLog_DBG(TAG, "the cursor of %s: %" PRIu32 "x%" PRIu32, output->name, cursor->width,
	         cursor->height);
	wlroots_cursor_capture_next(output);
}

static void wlroots_cursor_close(wlrootsOutput* output);

static void
wlroots_cursor_stopped(void* data,
                       WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	WLog_WARN(TAG, "the compositor stopped the cursor of %s", output->name);
	wlroots_cursor_close(output);
}

static const struct ext_image_copy_capture_session_v1_listener wlroots_cursor_capture_listener = {
	.buffer_size = wlroots_cursor_buffer_size,
	.shm_format = wlroots_cursor_shm_format,
	.dmabuf_device = wlroots_session_dmabuf_device,
	.dmabuf_format = wlroots_session_dmabuf_format,
	.done = wlroots_cursor_done,
	.stopped = wlroots_cursor_stopped,
};

/* the pointer came over this output: the shape it had */
static void
wlroots_cursor_enter(void* data,
                     WINPR_ATTR_UNUSED struct ext_image_copy_capture_cursor_session_v1* session)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);

	output->cursor.inside = TRUE;
	if (wlr->cursorHidden)
		wlroots_cursor_send_known(wlr);
	if (output->cursor.failed)
		wlroots_cursor_capture_next(output);
}

/* the pointer left this output: hidden, unless it is over another one */
static void
wlroots_cursor_leave(void* data,
                     WINPR_ATTR_UNUSED struct ext_image_copy_capture_cursor_session_v1* session)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);

	output->cursor.inside = FALSE;
	if (!wlroots_cursor_inside_any(wlr))
		wlroots_cursor_send_hidden(wlr);
}

/* the hotspot's position in the output's buffer: in the desktop, the output's place added */
static void
wlroots_cursor_position(void* data,
                        WINPR_ATTR_UNUSED struct ext_image_copy_capture_cursor_session_v1* session,
                        int32_t x, int32_t y)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);

	output->cursor.x = x;
	output->cursor.y = y;
	if (output->cursor.inside)
		wlroots_cursor_send_position(wlr, output->x + x, output->y + y);
	if (output->cursor.failed)
		wlroots_cursor_capture_next(output);
}

/* the hotspot of the next image */
static void
wlroots_cursor_hotspot(void* data,
                       WINPR_ATTR_UNUSED struct ext_image_copy_capture_cursor_session_v1* session,
                       int32_t x, int32_t y)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);

	output->cursor.hotX = x;
	output->cursor.hotY = y;
	if (output->cursor.failed)
		wlroots_cursor_capture_next(output);
}

static const struct ext_image_copy_capture_cursor_session_v1_listener wlroots_cursor_listener = {
	.enter = wlroots_cursor_enter,
	.leave = wlroots_cursor_leave,
	.position = wlroots_cursor_position,
	.hotspot = wlroots_cursor_hotspot,
};

/* an output's cursor session goes; the pointer is hidden when it was over that output only */
static void wlroots_cursor_close(wlrootsOutput* output)
{
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);
	wlrootsCursor* cursor = &output->cursor;

	if (cursor->frame)
		ext_image_copy_capture_frame_v1_destroy(cursor->frame);
	if (cursor->capture)
		ext_image_copy_capture_session_v1_destroy(cursor->capture);
	if (cursor->session)
		ext_image_copy_capture_cursor_session_v1_destroy(cursor->session);
	wlroots_cursor_buffer_free(cursor);
	const BOOL inside = cursor->inside;
	*cursor = (wlrootsCursor){ .session = nullptr };
	if (inside && wlr->capturing && !wlroots_cursor_inside_any(wlr))
		wlroots_cursor_send_hidden(wlr);
}

/* an output's cursor session (its source made): FALSE without the seat's wl_pointer */
WINPR_ATTR_NODISCARD
static BOOL wlroots_cursor_open(wlrootsOutput* output)
{
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);
	wlrootsCursor* cursor = &output->cursor;

	if (!wlr->wlPointer || !wlr->copyManager || !output->source)
		return FALSE;
	cursor->session = ext_image_copy_capture_manager_v1_create_pointer_cursor_session(
	    wlr->copyManager, output->source, wlr->wlPointer);
	if (!cursor->session || (ext_image_copy_capture_cursor_session_v1_add_listener(
	                             cursor->session, &wlroots_cursor_listener, output) != 0))
	{
		wlroots_cursor_close(output);
		return FALSE;
	}
	cursor->capture = ext_image_copy_capture_cursor_session_v1_get_capture_session(cursor->session);
	if (!cursor->capture || (ext_image_copy_capture_session_v1_add_listener(
	                             cursor->capture, &wlroots_cursor_capture_listener, output) != 0))
	{
		wlroots_cursor_close(output);
		return FALSE;
	}
	return TRUE;
}

/* what the probe of the compositor's cursor sessions saw */
typedef struct
{
	BOOL done;
	BOOL stopped;
} WLROOTS_CURSOR_PROBE;

static void
wlroots_probe_buffer_size(WINPR_ATTR_UNUSED void* data,
                          WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                          WINPR_ATTR_UNUSED uint32_t width, WINPR_ATTR_UNUSED uint32_t height)
{
}

static void
wlroots_probe_shm_format(WINPR_ATTR_UNUSED void* data,
                         WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                         WINPR_ATTR_UNUSED uint32_t format)
{
}

static void wlroots_probe_done(void* data,
                               WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session)
{
	WLROOTS_CURSOR_PROBE* probe = (WLROOTS_CURSOR_PROBE*)data;
	WINPR_ASSERT(probe);
	probe->done = TRUE;
}

static void
wlroots_probe_stopped(void* data,
                      WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session)
{
	WLROOTS_CURSOR_PROBE* probe = (WLROOTS_CURSOR_PROBE*)data;
	WINPR_ASSERT(probe);
	probe->stopped = TRUE;
}

static const struct ext_image_copy_capture_session_v1_listener wlroots_probe_capture_listener = {
	.buffer_size = wlroots_probe_buffer_size,
	.shm_format = wlroots_probe_shm_format,
	.dmabuf_device = wlroots_session_dmabuf_device,
	.dmabuf_format = wlroots_session_dmabuf_format,
	.done = wlroots_probe_done,
	.stopped = wlroots_probe_stopped,
};

/* Init: whether the compositor has cursor sessions for the seat's pointer. One that has none (no
 * pointer on the seat, an image capture source without cursors) answers a cursor's capture
 * session with stopped(), or not at all; one that has them with its constraints and done(), at
 * once, even before it shows a cursor (0 x 0 then). The seat has a pointer once ours, the virtual
 * pointer, is on it. */
WINPR_ATTR_NODISCARD
static BOOL wlroots_cursor_probe(wlrootsShadowSubsystem* wlr, const wlrootsOutput* output)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(output);

	if (!wlr->seat || !wlr->pointer || !wlr->copyManager || !wlr->sourceManager || !output->output)
		return FALSE;
	/* the seat's capabilities since the virtual pointer came */
	if (wl_display_roundtrip(wlr->display) < 0)
		return FALSE;
	if (!wlr->seatPointer)
	{
		WLog_DBG(TAG, "the seat has no pointer: no cursor session");
		return FALSE;
	}
	if (!wlr->wlPointer)
		wlr->wlPointer = wl_seat_get_pointer(wlr->seat);
	if (!wlr->wlPointer)
		return FALSE;

	WLROOTS_CURSOR_PROBE probe = WINPR_C_ARRAY_INIT;
	struct ext_image_capture_source_v1* source =
	    ext_output_image_capture_source_manager_v1_create_source(wlr->sourceManager,
	                                                             output->output);
	struct ext_image_copy_capture_cursor_session_v1* session =
	    source ? ext_image_copy_capture_manager_v1_create_pointer_cursor_session(
	                 wlr->copyManager, source, wlr->wlPointer)
	           : nullptr;
	struct ext_image_copy_capture_session_v1* capture =
	    session ? ext_image_copy_capture_cursor_session_v1_get_capture_session(session) : nullptr;
	if (capture && (ext_image_copy_capture_session_v1_add_listener(
	                    capture, &wlroots_probe_capture_listener, &probe) == 0))
	{
		const UINT64 start = GetTickCount64();
		while (!probe.done && !probe.stopped &&
		       (GetTickCount64() - start < WLROOTS_CURSOR_PROBE_MS))
		{
			if (wl_display_roundtrip(wlr->display) < 0)
				break;
			if (!probe.done && !probe.stopped)
				Sleep(10);
		}
	}
	if (capture)
		ext_image_copy_capture_session_v1_destroy(capture);
	if (session)
		ext_image_copy_capture_cursor_session_v1_destroy(session);
	if (source)
		ext_image_capture_source_v1_destroy(source);
	(void)wl_display_flush(wlr->display);
	return probe.done && !probe.stopped;
}

/* ------------------------------------------------------------------------ */
/* the capture sessions: the buffers' constraints                           */
/* ------------------------------------------------------------------------ */

/* an output's capture goes, and its buffer */
static void wlroots_capture_close(wlrootsOutput* output)
{
	WINPR_ASSERT(output);

	wlroots_cursor_close(output);
	if (output->frame)
		ext_image_copy_capture_frame_v1_destroy(output->frame);
	output->frame = nullptr;
	if (output->session)
		ext_image_copy_capture_session_v1_destroy(output->session);
	output->session = nullptr;
	if (output->source)
		ext_image_capture_source_v1_destroy(output->source);
	output->source = nullptr;
	wlroots_buffer_free(output);
	region16_clear(&output->frameDamage);
	output->constraintsDone = FALSE;
	output->constraintUsable = FALSE;
	output->noFormat = FALSE;
	output->captureDueMs = 0;
}

static void
wlroots_session_buffer_size(void* data,
                            WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                            uint32_t width, uint32_t height)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	output->constraintWidth = width;
	output->constraintHeight = height;
}

static void
wlroots_session_shm_format(void* data,
                           WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session,
                           uint32_t format)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);

	/* both have the B, G, R, x layout of the surface; XRGB first, its alpha means nothing */
	if (format == WL_SHM_FORMAT_XRGB8888)
	{
		output->constraintShmFormat = format;
		output->constraintUsable = TRUE;
	}
	else if ((format == WL_SHM_FORMAT_ARGB8888) &&
	         (!output->constraintUsable || (output->constraintShmFormat != WL_SHM_FORMAT_XRGB8888)))
	{
		output->constraintShmFormat = format;
		output->constraintUsable = TRUE;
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

/* the constraints are complete: a buffer of the output's size (a new size is the output's new
 * mode: the desktop follows) */
static void
wlroots_session_done(void* data,
                     WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);

	if (!output->constraintUsable)
	{
		if (!output->noFormat)
			WLog_ERR(TAG,
			         "the compositor offers no XRGB8888 or ARGB8888 shared memory buffer for the "
			         "capture of %s",
			         output->name);
		output->noFormat = TRUE;
		return;
	}
	output->noFormat = FALSE;

	if (!output->buffer || (output->bufferWidth != output->constraintWidth) ||
	    (output->bufferHeight != output->constraintHeight) ||
	    (output->bufferShmFormat != output->constraintShmFormat))
	{
		/* a frame still out has the old buffer: the compositor fails it anyway */
		if (output->frame)
			ext_image_copy_capture_frame_v1_destroy(output->frame);
		output->frame = nullptr;
		if (!wlroots_buffer_alloc(output, output->constraintWidth, output->constraintHeight,
		                          output->constraintShmFormat))
		{
			output->noFormat = TRUE;
			return;
		}
		WLog_INFO(TAG, "the output is now %" PRIu32 "x%" PRIu32 " (%s, monitor %" PRIu32 ", %s)",
		          output->bufferWidth, output->bufferHeight, output->name, output->index,
		          (output->bufferShmFormat == WL_SHM_FORMAT_ARGB8888) ? "ARGB8888" : "XRGB8888");
		output->constraintsDone = TRUE;
		output->constraintUsable = FALSE;
		wlroots_desktop_changed(wlr);
	}
	else
	{
		output->constraintsDone = TRUE;
		/* the constraints come again from scratch, ending with done() */
		output->constraintUsable = FALSE;
	}
	wlroots_capture_next(output);
}

static void
wlroots_session_stopped(void* data,
                        WINPR_ATTR_UNUSED struct ext_image_copy_capture_session_v1* session)
{
	wlrootsOutput* output = (wlrootsOutput*)data;
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);

	wlroots_capture_close(output);
	if (!wlr->headless)
	{
		/* MIRROR: the user's output went away */
		wlroots_mirror_drop(wlr, output);
		return;
	}
	if (output->index == 0)
	{
		WLog_ERR(TAG, "the compositor stopped the capture of %s (the output went away?)",
		         output->name);
		wlr->closed = TRUE;
		return;
	}
	/* an output of another monitor: the desktop goes on without it */
	WLog_WARN(TAG, "the compositor stopped the capture of %s: monitor %" PRIu32 " goes",
	          output->name, output->index);
	output->used = FALSE;
	wlroots_desktop_changed(wlr);
}

static const struct ext_image_copy_capture_session_v1_listener wlroots_session_listener = {
	.buffer_size = wlroots_session_buffer_size,
	.shm_format = wlroots_session_shm_format,
	.dmabuf_device = wlroots_session_dmabuf_device,
	.dmabuf_format = wlroots_session_dmabuf_format,
	.done = wlroots_session_done,
	.stopped = wlroots_session_stopped,
};

/* an output's capture, the cursor painted in unless the clients draw it (cursorDrawn: a cursor
 * session of its own); its constraints and buffer come with done() */
WINPR_ATTR_NODISCARD
static BOOL wlroots_capture_open(wlrootsOutput* output)
{
	WINPR_ASSERT(output);
	wlrootsShadowSubsystem* wlr = output->wlr;
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(output->output);

	wlroots_capture_close(output);
	output->source = ext_output_image_capture_source_manager_v1_create_source(wlr->sourceManager,
	                                                                          output->output);
	if (output->source && wlr->cursorDrawn && !wlroots_cursor_open(output))
		WLog_WARN(TAG, "no cursor session for %s: the pointer is not shown over it", output->name);
	if (output->source)
		output->session = ext_image_copy_capture_manager_v1_create_session(
		    wlr->copyManager, output->source,
		    wlr->cursorDrawn ? 0 : EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS);
	if (!output->session || (ext_image_copy_capture_session_v1_add_listener(
	                             output->session, &wlroots_session_listener, output) != 0))
	{
		WLog_ERR(TAG, "cannot ask the compositor to capture %s", output->name);
		wlroots_capture_close(output);
		return FALSE;
	}
	return TRUE;
}

/* ------------------------------------------------------------------------ */
/* the wl_outputs                                                            */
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

static void wlroots_wl_output_release(struct wl_output* output)
{
	if (!output)
		return;
	if (wl_output_get_version(output) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
		wl_output_release(output);
	else
		wl_output_destroy(output);
}

/* the output a slot shares, by its wl_output */
WINPR_ATTR_NODISCARD
static wlrootsOutput* wlroots_output_of(wlrootsShadowSubsystem* wlr, const struct wl_output* wl)
{
	WINPR_ASSERT(wlr);
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		if (wlr->outputs[i].used && (wlr->outputs[i].output == wl))
			return &wlr->outputs[i];
	}
	return nullptr;
}

/* ------------------------------------------------------------------------ */
/* the outputs' sizes and places: wlr-output-management                    */
/* ------------------------------------------------------------------------ */

WINPR_ATTR_NODISCARD
static wlrootsHead* wlroots_find_head(wlrootsShadowSubsystem* wlr,
                                      const struct zwlr_output_head_v1* head)
{
	WINPR_ASSERT(wlr);
	for (UINT32 i = 0; i < wlr->headCount; i++)
	{
		if (wlr->heads[i].head == head)
			return &wlr->heads[i];
	}
	return nullptr;
}

/* the head of an output, by its name; the only one when the compositor names no outputs */
WINPR_ATTR_NODISCARD
static wlrootsHead* wlroots_head_of(wlrootsShadowSubsystem* wlr, const wlrootsOutput* output)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(output);
	for (UINT32 i = 0; i < wlr->headCount; i++)
	{
		if ((output->name[0] != '\0') && (strcmp(wlr->heads[i].name, output->name) == 0))
			return &wlr->heads[i];
	}
	if ((output->index == 0) && (wlr->headCount == 1))
		return &wlr->heads[0];
	return nullptr;
}

static void wlroots_mode_size(WINPR_ATTR_UNUSED void* data,
                              WINPR_ATTR_UNUSED struct zwlr_output_mode_v1* mode,
                              WINPR_ATTR_UNUSED int32_t width, WINPR_ATTR_UNUSED int32_t height)
{
}

static void wlroots_mode_refresh(WINPR_ATTR_UNUSED void* data,
                                 WINPR_ATTR_UNUSED struct zwlr_output_mode_v1* mode,
                                 WINPR_ATTR_UNUSED int32_t refresh)
{
}

static void wlroots_mode_preferred(WINPR_ATTR_UNUSED void* data,
                                   WINPR_ATTR_UNUSED struct zwlr_output_mode_v1* mode)
{
}

static void wlroots_mode_finished(WINPR_ATTR_UNUSED void* data, struct zwlr_output_mode_v1* mode)
{
	zwlr_output_mode_v1_destroy(mode);
}

/* the modes are not used: a size is always a custom mode */
static const struct zwlr_output_mode_v1_listener wlroots_mode_listener = {
	.size = wlroots_mode_size,
	.refresh = wlroots_mode_refresh,
	.preferred = wlroots_mode_preferred,
	.finished = wlroots_mode_finished,
};

static void wlroots_head_name(void* data, struct zwlr_output_head_v1* head, const char* name)
{
	wlrootsHead* h = wlroots_find_head((wlrootsShadowSubsystem*)data, head);
	if (h)
		(void)_snprintf(h->name, sizeof(h->name), "%s", name ? name : "");
}

static void wlroots_head_description(WINPR_ATTR_UNUSED void* data,
                                     WINPR_ATTR_UNUSED struct zwlr_output_head_v1* head,
                                     WINPR_ATTR_UNUSED const char* description)
{
}

static void wlroots_head_physical_size(WINPR_ATTR_UNUSED void* data,
                                       WINPR_ATTR_UNUSED struct zwlr_output_head_v1* head,
                                       WINPR_ATTR_UNUSED int32_t width,
                                       WINPR_ATTR_UNUSED int32_t height)
{
}

static void wlroots_head_mode(void* data, WINPR_ATTR_UNUSED struct zwlr_output_head_v1* head,
                              struct zwlr_output_mode_v1* mode)
{
	(void)zwlr_output_mode_v1_add_listener(mode, &wlroots_mode_listener, data);
}

static void wlroots_head_enabled(void* data, struct zwlr_output_head_v1* head, int32_t enabled)
{
	wlrootsHead* h = wlroots_find_head((wlrootsShadowSubsystem*)data, head);
	if (h)
		h->enabled = (enabled != 0);
}

static void wlroots_head_current_mode(WINPR_ATTR_UNUSED void* data,
                                      WINPR_ATTR_UNUSED struct zwlr_output_head_v1* head,
                                      WINPR_ATTR_UNUSED struct zwlr_output_mode_v1* mode)
{
}

/* MIRROR: an output's place in the layout */
static void wlroots_head_position(void* data, struct zwlr_output_head_v1* head, int32_t x,
                                  int32_t y)
{
	wlrootsHead* h = wlroots_find_head((wlrootsShadowSubsystem*)data, head);
	if (!h)
		return;
	h->x = x;
	h->y = y;
}

static void wlroots_head_transform(WINPR_ATTR_UNUSED void* data,
                                   WINPR_ATTR_UNUSED struct zwlr_output_head_v1* head,
                                   WINPR_ATTR_UNUSED int32_t transform)
{
}

/* MIRROR: an output's scale, for the pointer over it */
static void wlroots_head_scale(void* data, struct zwlr_output_head_v1* head, wl_fixed_t scale)
{
	wlrootsHead* h = wlroots_find_head((wlrootsShadowSubsystem*)data, head);
	if (h)
		h->scale = wl_fixed_to_double(scale);
}

static void wlroots_head_finished(void* data, struct zwlr_output_head_v1* head)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	wlrootsHead* h = wlroots_find_head(wlr, head);
	zwlr_output_head_v1_destroy(head);
	if (h)
		*h = wlr->heads[--wlr->headCount];
}

/* the events of version 1, the one bound */
static const struct zwlr_output_head_v1_listener wlroots_head_listener = {
	.name = wlroots_head_name,
	.description = wlroots_head_description,
	.physical_size = wlroots_head_physical_size,
	.mode = wlroots_head_mode,
	.enabled = wlroots_head_enabled,
	.current_mode = wlroots_head_current_mode,
	.position = wlroots_head_position,
	.transform = wlroots_head_transform,
	.scale = wlroots_head_scale,
	.finished = wlroots_head_finished,
};

static void wlroots_manager_head(void* data,
                                 WINPR_ATTR_UNUSED struct zwlr_output_manager_v1* manager,
                                 struct zwlr_output_head_v1* head)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);

	if (wlr->headCount >= ARRAYSIZE(wlr->heads))
	{
		WLog_WARN(TAG, "too many outputs, one is left out");
		zwlr_output_head_v1_destroy(head);
		return;
	}
	wlr->heads[wlr->headCount++] = (wlrootsHead){
		.head = head, .name = { 0 }, .enabled = FALSE, .x = 0, .y = 0, .scale = 0.0
	};
	(void)zwlr_output_head_v1_add_listener(head, &wlroots_head_listener, wlr);
}

static void wlroots_send_config(wlrootsShadowSubsystem* wlr);

static void wlroots_manager_done(void* data,
                                 WINPR_ATTR_UNUSED struct zwlr_output_manager_v1* manager,
                                 uint32_t serial)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	wlr->outputManagerSerial = serial;
	wlr->outputManagerDone = TRUE;
	/* a layout that waited for the heads or a new serial */
	wlroots_send_config(wlr);
}

static void wlroots_manager_finished(void* data, struct zwlr_output_manager_v1* manager)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	zwlr_output_manager_v1_destroy(manager);
	wlr->outputManager = nullptr;
}

static const struct zwlr_output_manager_v1_listener wlroots_manager_listener = {
	.head = wlroots_manager_head,
	.done = wlroots_manager_done,
	.finished = wlroots_manager_finished,
};

static void wlroots_config_succeeded(void* data, struct zwlr_output_configuration_v1* config)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	zwlr_output_configuration_v1_destroy(config);
	wlr->config = nullptr;
	/* the sizes come with each capture's new constraints (wlroots_session_done) */
	WLog_DBG(TAG, "the compositor took the outputs' sizes and places");
	wlroots_send_config(wlr);
}

static void wlroots_config_failed(void* data, struct zwlr_output_configuration_v1* config)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	zwlr_output_configuration_v1_destroy(config);
	wlr->config = nullptr;
	char sizes[256] = WINPR_C_ARRAY_INIT;
	wlroots_layout_text(wlr, sizes, sizeof(sizes));
	WLog_WARN(TAG, "the compositor did not take the outputs' sizes %s: they stay as they are",
	          sizes);
	wlroots_desktop_changed(wlr);
	wlroots_send_config(wlr);
}

static void wlroots_config_cancelled(void* data, struct zwlr_output_configuration_v1* config)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	zwlr_output_configuration_v1_destroy(config);
	wlr->config = nullptr;
	/* the outputs changed meanwhile: again with the next serial (wlroots_manager_done) */
	WLog_DBG(TAG, "the outputs changed while their configuration was out: again");
	wlr->layoutDirty = TRUE;
}

static const struct zwlr_output_configuration_v1_listener wlroots_config_listener = {
	.succeeded = wlroots_config_succeeded,
	.failed = wlroots_config_failed,
	.cancelled = wlroots_config_cancelled,
};

/* Subsystem thread: the outputs' sizes (custom modes) and places, once every output has its head.
 * Every head is in a configuration: the others as they are. */
static void wlroots_send_config(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	/* MIRROR: the user's outputs are never configured */
	if (!wlr->headless || !wlr->layoutDirty || wlr->arranging || wlr->config ||
	    !wlr->outputManagerDone)
		return;
	if (!wlr->outputManager)
	{
		if (!wlr->resizeWarned)
			WLog_WARN(TAG, "the compositor cannot size or place its outputs (no "
			               "zwlr_output_manager_v1): they keep their size");
		wlr->resizeWarned = TRUE;
		wlr->layoutDirty = FALSE;
		return;
	}
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		if (wlr->outputs[i].used && !wlroots_head_of(wlr, &wlr->outputs[i]))
			return; /* its head comes with a later done() */
	}

	struct zwlr_output_configuration_v1* config =
	    zwlr_output_manager_v1_create_configuration(wlr->outputManager, wlr->outputManagerSerial);
	if (!config)
		return;
	(void)zwlr_output_configuration_v1_add_listener(config, &wlroots_config_listener, wlr);
	for (UINT32 h = 0; h < wlr->headCount; h++)
	{
		const wlrootsHead* head = &wlr->heads[h];
		const wlrootsOutput* output = nullptr;
		for (UINT32 i = 0; i < wlr->outputCount; i++)
		{
			if (wlr->outputs[i].used && (wlroots_head_of(wlr, &wlr->outputs[i]) == head))
				output = &wlr->outputs[i];
		}
		if (!output && !head->enabled)
		{
			zwlr_output_configuration_v1_disable_head(config, head->head);
			continue;
		}
		struct zwlr_output_configuration_head_v1* ch =
		    zwlr_output_configuration_v1_enable_head(config, head->head);
		if (!ch || !output)
		{
			/* an output this server does not share: as it is */
			if (ch)
				zwlr_output_configuration_head_v1_destroy(ch);
			continue;
		}
		if ((output->wantWidth > 0) && ((output->wantWidth != output->bufferWidth) ||
		                                (output->wantHeight != output->bufferHeight)))
			zwlr_output_configuration_head_v1_set_custom_mode(ch, (int32_t)output->wantWidth,
			                                                  (int32_t)output->wantHeight, 0);
		zwlr_output_configuration_head_v1_set_position(ch, output->x, output->y);
		/* sent with enable_head and its requests: the proxy only goes */
		zwlr_output_configuration_head_v1_destroy(ch);
	}
	zwlr_output_configuration_v1_apply(config);
	wlr->config = config;
	wlr->layoutDirty = FALSE;
}

/* ------------------------------------------------------------------------ */
/* the compositor                                                            */
/* ------------------------------------------------------------------------ */

/* ------------------------------------------------------------------------ */
/* MIRROR: the user's own outputs, shared as they are                        */
/* ------------------------------------------------------------------------ */

/* FREERDP_SHADOW_HEADLESS=1: a headless session the session manager made, whose outputs are the
 * server's to size and to add (as FREERDP_SHADOW_MUTTER_VIRTUAL for Mutter); else a session the
 * user started (a local login): its outputs are shared as they are */
WINPR_ATTR_NODISCARD
static BOOL wlroots_headless_session(void)
{
	const char* env = shadow_subsystem_env(WLROOTS_HEADLESS_ENV);
	return env && (strcmp(env, "1") == 0);
}

/* subsystem thread: each output's place in the desktop: the compositor's layout (its heads'
 * places) times the largest scale (no two overlap; an output of a smaller scale leaves a gap),
 * moved to 0,0; without wlr-output-management, side by side. TRUE when one moved */
static BOOL wlroots_mirror_place(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	BOOL heads = TRUE;
	double factor = 1.0;
	INT32 minX = INT32_MAX;
	INT32 minY = INT32_MAX;
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		const wlrootsOutput* output = &wlr->outputs[i];
		if (!output->used)
			continue;
		const wlrootsHead* head = wlroots_head_of(wlr, output);
		if (!head)
		{
			heads = FALSE;
			continue;
		}
		factor = MAX(factor, (head->scale > 0.0) ? head->scale : 1.0);
		minX = MIN(minX, head->x);
		minY = MIN(minY, head->y);
	}

	BOOL moved = FALSE;
	INT32 row = 0;
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		wlrootsOutput* output = &wlr->outputs[i];
		if (!output->used)
			continue;
		INT32 x = row;
		INT32 y = 0;
		const wlrootsHead* head = wlroots_head_of(wlr, output);
		if (heads && head)
		{
			x = (INT32)(((double)head->x - minX) * factor + 0.5);
			y = (INT32)(((double)head->y - minY) * factor + 0.5);
		}
		row += (INT32)output->bufferWidth;
		moved |= (x != output->x) || (y != output->y);
		output->x = x;
		output->y = y;
	}
	return moved;
}

/* subsystem thread, MIRROR: the outputs as the user has them now: one the user added is shared
 * too (its capture's constraints bring its picture: wlroots_session_done), the first one is the
 * primary, and the desktop follows the places */
static void wlroots_mirror_sync(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	if (wlr->headless)
		return;

	for (size_t i = 0; i < ARRAYSIZE(wlr->wlOutputs); i++)
	{
		const wlrootsWlOutput* entry = &wlr->wlOutputs[i];
		/* named once its events came */
		if (!entry->output || entry->left || (entry->info.name[0] == '\0') ||
		    wlroots_output_of(wlr, entry->output))
			continue;
		wlrootsOutput* output = nullptr;
		for (UINT32 k = 1; !output && (k < WLROOTS_SHADOW_MAX_OUTPUTS); k++)
		{
			if (!wlr->outputs[k].used && !wlr->outputs[k].session)
				output = &wlr->outputs[k];
		}
		if (!output && !wlr->outputs[0].used && !wlr->outputs[0].session)
			output = &wlr->outputs[0];
		if (!output)
		{
			WLog_WARN(TAG, "too many outputs: %s is left out", entry->info.name);
			break;
		}
		output->used = TRUE;
		output->made = FALSE;
		output->primary = FALSE;
		output->output = entry->output;
		output->wantWidth = 0;
		output->wantHeight = 0;
		(void)_snprintf(output->name, sizeof(output->name), "%s", entry->info.name);
		wlr->outputCount = MAX(wlr->outputCount, output->index + 1);
		WLog_INFO(TAG, "the user's output %s: monitor %" PRIu32, output->name, output->index);
		if (!wlroots_capture_open(output))
		{
			output->used = FALSE;
			output->output = nullptr;
		}
	}

	/* one primary: the first output */
	BOOL primary = FALSE;
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		wlrootsOutput* output = &wlr->outputs[i];
		output->primary = output->used && !primary;
		primary |= output->primary;
	}
	if (wlroots_mirror_place(wlr))
		wlroots_desktop_changed(wlr);
}

/* MIRROR: an output went (the user's, or its capture stopped): the desktop goes on without it,
 * the server ends with the last one */
static void wlroots_mirror_drop(wlrootsShadowSubsystem* wlr, wlrootsOutput* output)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(output);

	WLog_INFO(TAG, "the user's output %s went away: monitor %" PRIu32 " goes", output->name,
	          output->index);
	/* a capture that stopped while its output stays is not tried again */
	for (size_t i = 0; i < ARRAYSIZE(wlr->wlOutputs); i++)
	{
		if (output->output && (wlr->wlOutputs[i].output == output->output))
			wlr->wlOutputs[i].left = TRUE;
	}
	wlroots_capture_close(output);
	output->used = FALSE;
	output->output = nullptr;
	BOOL any = FALSE;
	for (UINT32 i = 0; i < wlr->outputCount; i++)
		any |= wlr->outputs[i].used;
	if (!any)
	{
		wlr->closed = TRUE;
		return;
	}
	wlroots_mirror_sync(wlr);
	wlroots_desktop_changed(wlr);
}

/* MIRROR: a client's size or monitors are not taken, said once */
static void wlroots_mirror_ignore(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	if (wlr->mirrorLogged)
		return;
	wlr->mirrorLogged = TRUE;
	WLog_INFO(TAG, "the session is the user's own (" WLROOTS_HEADLESS_ENV " is not 1): its "
	               "outputs stay as they are, a client's size and monitors are not taken");
}

/* the seat's capabilities: a cursor session needs its pointer */
static void wlroots_seat_capabilities(void* data, WINPR_ATTR_UNUSED struct wl_seat* seat,
                                      uint32_t capabilities)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	wlr->seatPointer = (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0;
}

static void wlroots_seat_name(WINPR_ATTR_UNUSED void* data, WINPR_ATTR_UNUSED struct wl_seat* seat,
                              WINPR_ATTR_UNUSED const char* name)
{
}

static const struct wl_seat_listener wlroots_seat_listener = {
	.capabilities = wlroots_seat_capabilities,
	.name = wlroots_seat_name,
};

static void wlroots_registry_global(void* data, struct wl_registry* registry, uint32_t name,
                                    const char* interface, uint32_t version)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(interface);

	/* the clipboard's: ext_data_control_manager_v1 and the seat, which the virtual keyboard and
	 * pointer need too: a wl_seat goes on to be bound here as well */
	if (wayland_clipboard_global(wlr->clipboard, registry, name, interface, version) &&
	    (strcmp(interface, wl_seat_interface.name) != 0))
		return;

	if (strcmp(interface, wl_shm_interface.name) == 0)
	{
		if (!wlr->shm)
			wlr->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	}
	else if (strcmp(interface, wl_seat_interface.name) == 0)
	{
		if (!wlr->seat)
		{
			wlr->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
			if (wlr->seat)
				(void)wl_seat_add_listener(wlr->seat, &wlroots_seat_listener, wlr);
		}
	}
	else if (strcmp(interface, wl_output_interface.name) == 0)
	{
		/* every output, in a free entry: the first is the desktop's, the others may be ones
		 * the server makes; version 4 has their names */
		for (size_t i = 0; i < ARRAYSIZE(wlr->wlOutputs); i++)
		{
			wlrootsWlOutput* entry = &wlr->wlOutputs[i];
			if (entry->output)
				continue;
			*entry = (wlrootsWlOutput){ .output = nullptr, .global = name };
			entry->output = wl_registry_bind(registry, name, &wl_output_interface,
			                                 MIN(version, WLROOTS_OUTPUT_VERSION));
			if (entry->output)
				(void)wl_output_add_listener(entry->output, &wlroots_output_listener, &entry->info);
			break;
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
	else if (strcmp(interface, zwlr_output_manager_v1_interface.name) == 0)
	{
		wlr->outputManagerOffered = version;
		if (!wlr->outputManager)
		{
			wlr->outputManager = wl_registry_bind(registry, name, &zwlr_output_manager_v1_interface,
			                                      WLROOTS_OUTPUT_MANAGER_VERSION);
			if (wlr->outputManager)
				(void)zwlr_output_manager_v1_add_listener(wlr->outputManager,
				                                          &wlroots_manager_listener, wlr);
		}
	}
}

/* an output went: its capture too (the first one's ends the server, wlroots_session_stopped) */
static void wlroots_registry_global_remove(void* data,
                                           WINPR_ATTR_UNUSED struct wl_registry* registry,
                                           uint32_t name)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)data;
	WINPR_ASSERT(wlr);

	for (size_t i = 0; i < ARRAYSIZE(wlr->wlOutputs); i++)
	{
		wlrootsWlOutput* entry = &wlr->wlOutputs[i];
		if (!entry->output || (entry->global != name))
			continue;
		wlrootsOutput* output = wlroots_output_of(wlr, entry->output);
		if (output && !wlr->headless)
			wlroots_mirror_drop(wlr, output);
		else if (output && (output->index == 0))
		{
			WLog_ERR(TAG, "the output %s went away", output->name);
			wlroots_capture_close(output);
			wlr->closed = TRUE;
		}
		else if (output)
		{
			WLog_WARN(TAG, "the output %s of monitor %" PRIu32 " went away", output->name,
			          output->index);
			wlroots_capture_close(output);
			output->used = FALSE;
			output->output = nullptr;
			wlroots_desktop_changed(wlr);
		}
		wlroots_wl_output_release(entry->output);
		*entry = (wlrootsWlOutput){ .output = nullptr };
	}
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
/* the client's monitors                                                     */
/* ------------------------------------------------------------------------ */

static void wlroots_layout_message_free(wMessage* message)
{
	if (message)
		free(message->context);
}

/* whether monitor a goes after b: the client's primary first, then left to right, top to bottom */
WINPR_ATTR_NODISCARD
static BOOL wlroots_monitor_after(const rdpMonitor* a, const rdpMonitor* b)
{
	if ((a->is_primary != 0) != (b->is_primary != 0))
		return b->is_primary != 0;
	return (a->x > b->x) || ((a->x == b->x) && (a->y > b->y));
}

/* Subsystem thread: an output the server made goes: its capture, then the output itself. Never
 * one the server did not make. */
static void wlroots_output_unplug(wlrootsShadowSubsystem* wlr, wlrootsOutput* output)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(output);

	wlroots_capture_close(output);
	if (output->used && output->made && (output->name[0] != '\0'))
	{
		char command[96] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(command, sizeof(command), "output %s unplug", output->name);
		if (wlroots_ipc_command(wlr, command))
			WLog_INFO(TAG, "an output the server made is gone: %s", output->name);
	}
	wlrootsShadowSubsystem* owner = output->wlr;
	const UINT32 index = output->index;
	*output = (wlrootsOutput){ .wlr = owner, .index = index };
	region16_init(&output->frameDamage);
}

/* Subsystem thread: a new output from sway (create_output), HEADLESS-<n>: the first wl_output that
 * was not there before, once it has its name */
WINPR_ATTR_NODISCARD
static BOOL wlroots_output_make(wlrootsShadowSubsystem* wlr, wlrootsOutput* output)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(output);

	uint32_t before[WLROOTS_SHADOW_MAX_WL_OUTPUTS] = WINPR_C_ARRAY_INIT;
	size_t known = 0;
	for (size_t i = 0; i < ARRAYSIZE(wlr->wlOutputs); i++)
	{
		if (wlr->wlOutputs[i].output)
			before[known++] = wlr->wlOutputs[i].global;
	}
	if (!wlroots_ipc_command(wlr, "create_output"))
		return FALSE;

	const UINT64 start = GetTickCount64();
	while (GetTickCount64() - start < WLROOTS_OUTPUT_TIMEOUT_MS)
	{
		if (wl_display_roundtrip(wlr->display) < 0)
			return FALSE;
		for (size_t i = 0; i < ARRAYSIZE(wlr->wlOutputs); i++)
		{
			const wlrootsWlOutput* entry = &wlr->wlOutputs[i];
			if (!entry->output || (entry->info.name[0] == '\0') ||
			    wlroots_output_of(wlr, entry->output))
				continue;
			BOOL old = FALSE;
			for (size_t k = 0; k < known; k++)
				old |= (before[k] == entry->global);
			if (old)
				continue;
			output->used = TRUE;
			output->made = TRUE;
			output->output = entry->output;
			(void)_snprintf(output->name, sizeof(output->name), "%s", entry->info.name);
			return TRUE;
		}
	}
	WLog_WARN(TAG, "the output sway made did not appear");
	return FALSE;
}

/* the sizes of the outputs, for the log */
static void wlroots_layout_text(const wlrootsShadowSubsystem* wlr, char* text, size_t size)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(text);
	if (size > 0)
		text[0] = '\0';
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		char one[32] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(one, sizeof(one), "%s%" PRIu32 "x%" PRIu32, (i > 0) ? " " : "",
		                wlr->outputs[i].wantWidth, wlr->outputs[i].wantHeight);
		(void)winpr_str_append(one, text, size, nullptr);
	}
}

/* Subsystem thread: an output per monitor of the client, placed as the client places them, the
 * desktop at 0,0 (as kwin_apply_layout): the compositor's first output for the primary, one
 * sway makes for each other one; the outputs made for monitors no longer there go */
static void wlroots_apply_layout(wlrootsShadowSubsystem* wlr, const WLROOTS_LAYOUT* layout)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(layout);

	rdpMonitor monitors[WLROOTS_SHADOW_MAX_OUTPUTS] = WINPR_C_ARRAY_INIT;
	UINT32 count = MIN(layout->count, WLROOTS_SHADOW_MAX_OUTPUTS);
	for (UINT32 i = 0; i < count; i++)
	{
		const rdpMonitor m = layout->monitors[i];
		UINT32 j = i;
		for (; (j > 0) && wlroots_monitor_after(&monitors[j - 1], &m); j--)
			monitors[j] = monitors[j - 1];
		monitors[j] = m;
	}
	if (count == 0)
		return;

	/* what the client asks for, for the log */
	char sizes[256] = WINPR_C_ARRAY_INIT;
	for (UINT32 i = 0; i < count; i++)
	{
		char one[32] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(one, sizeof(one), "%s%" PRIu32 "x%" PRIu32, (i > 0) ? " " : "",
		                WLROOTS_SIDE((UINT32)MAX(monitors[i].width, 0), 64u),
		                WLROOTS_SIDE((UINT32)MAX(monitors[i].height, 0), 64u));
		(void)winpr_str_append(one, sizes, sizeof(sizes), nullptr);
	}
	WLog_INFO(TAG, "the client asks for %" PRIu32 " monitor(s): %s", count, sizes);

	if ((count > 1) && (wlr->ipcPath[0] == '\0'))
	{
		if (!wlr->ipcWarned)
			WLog_WARN(TAG,
			          "%" PRIu32 " monitors need sway's IPC (create_output), and this "
			          "compositor has none: one monitor",
			          count);
		wlr->ipcWarned = TRUE;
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

	/* no configuration goes out while the outputs change (the roundtrips of
	 * wlroots_output_make dispatch the heads' done()) */
	wlr->arranging = TRUE;

	/* fewer monitors: the outputs made for the others go */
	for (UINT32 i = count; i < wlr->outputCount; i++)
		wlroots_output_unplug(wlr, &wlr->outputs[i]);

	BOOL resized = FALSE;
	UINT32 taken = 0;
	for (; taken < count; taken++)
	{
		wlrootsOutput* output = &wlr->outputs[taken];
		const UINT32 width = WLROOTS_SIDE((UINT32)MAX(monitors[taken].width, 0), 64u);
		const UINT32 height = WLROOTS_SIDE((UINT32)MAX(monitors[taken].height, 0), 64u);
		output->x = (count > 1) ? monitors[taken].x - minX : 0;
		output->y = (count > 1) ? monitors[taken].y - minY : 0;
		output->primary = (taken == 0);
		output->wantWidth = width;
		output->wantHeight = height;
		resized |= (width != output->bufferWidth) || (height != output->bufferHeight);
		if (output->used)
			continue;

		/* another monitor: an output from sway */
		if (!wlroots_output_make(wlr, output))
		{
			WLog_WARN(TAG, "no output for monitor %" PRIu32 ": %" PRIu32 " monitor(s)", taken,
			          taken);
			break;
		}
		WLog_INFO(TAG,
		          "an output for monitor %" PRIu32 ": %s, %" PRIu32 "x%" PRIu32 " at %" PRId32
		          ",%" PRId32,
		          taken, output->name, width, height, output->x, output->y);
		if (!wlroots_capture_open(output))
		{
			wlroots_output_unplug(wlr, output);
			break;
		}
	}
	wlr->outputCount = taken;
	wlr->arranging = FALSE;

	wlr->layoutDirty = TRUE;
	wlroots_send_config(wlr);
	/* the outputs moved: the desktop now; a new size comes with the captures' constraints */
	if (!resized)
		wlroots_desktop_changed(wlr);
}

/* Subsystem thread: the last client left: the outputs the server made go, the first output keeps
 * the size the client gave it */
static void wlroots_no_clients(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	/* MIRROR: the outputs are the user's, none was made */
	if (!wlr->headless || (wlr->outputCount <= 1))
		return;
	for (UINT32 i = 1; i < wlr->outputCount; i++)
		wlroots_output_unplug(wlr, &wlr->outputs[i]);
	wlr->outputCount = 1;
	wlr->outputs[0].x = 0;
	wlr->outputs[0].y = 0;
	wlr->layoutDirty = TRUE;
	wlroots_send_config(wlr);
	wlroots_desktop_changed(wlr);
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

/* under inputLock: a keymap compiled from the xkb layout and variant ("" for none) and sent as a
 * file; the keys held go up first */
WINPR_ATTR_NODISCARD
static BOOL wlroots_send_keymap(wlrootsShadowSubsystem* wlr, const char* layout,
                                const char* variant)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->keyboard);
	WINPR_ASSERT(layout);
	WINPR_ASSERT(variant);

	struct xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	if (!ctx)
	{
		WLog_ERR(TAG, "xkb_context_new failed");
		return FALSE;
	}
	const struct xkb_rule_names names = { .rules = nullptr,
		                                  .model = nullptr,
		                                  .layout = layout,
		                                  .variant = (variant[0] != '\0') ? variant : nullptr,
		                                  .options = nullptr };
	struct xkb_keymap* keymap = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
	xkb_context_unref(ctx);
	if (!keymap)
	{
		WLog_ERR(TAG, "cannot compile the XKB keymap %s%s%s%s", layout,
		         (variant[0] != '\0') ? "(" : "", variant, (variant[0] != '\0') ? ")" : "");
		return FALSE;
	}
	struct xkb_state* state = xkb_state_new(keymap);
	char* text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
	if (!state || !text)
	{
		free(text);
		xkb_state_unref(state);
		xkb_keymap_unref(keymap);
		return FALSE;
	}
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
			rc = TRUE;
		else
			WLog_ERR(TAG, "cannot write the keymap: %s", winpr_strerror(errno, msg, sizeof(msg)));
	}
	free(text);
	if (!rc)
	{
		if (fd >= 0)
			(void)close(fd);
		xkb_state_unref(state);
		xkb_keymap_unref(keymap);
		return FALSE;
	}

	/* the keys of the old keymap go up in it */
	if (wlr->xkbState)
		wlroots_keys_release(wlr);
	zwp_virtual_keyboard_v1_keymap(wlr->keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd,
	                               (uint32_t)size);
	(void)close(fd);
	if (wlr->xkbState)
		xkb_state_unref(wlr->xkbState);
	if (wlr->keymap)
		xkb_keymap_unref(wlr->keymap);
	wlr->keymap = keymap;
	wlr->xkbState = state;
	(void)_snprintf(wlr->keymapLayout, sizeof(wlr->keymapLayout), "%s", layout);
	(void)_snprintf(wlr->keymapVariant, sizeof(wlr->keymapVariant), "%s", variant);
	/* a fresh state: no modifier */
	wlroots_send_modifiers(wlr);
	return TRUE;
}

/* under inputLock: the keymap of an RDP keyboard layout (0x40C French), us when none is known */
static void wlroots_keymap_for(wlrootsShadowSubsystem* wlr, UINT32 layoutId)
{
	WINPR_ASSERT(wlr);

	if (!wlr->keyboard)
		return;
	char layout[32] = WINPR_C_ARRAY_INIT;
	char variant[64] = WINPR_C_ARRAY_INIT;
	const BOOL known =
	    wlroots_keymap_names(layoutId, layout, sizeof(layout), variant, sizeof(variant));
	if (!known)
	{
		(void)_snprintf(layout, sizeof(layout), "us");
		variant[0] = '\0';
	}
	if (wlr->keymap && (strcmp(layout, wlr->keymapLayout) == 0) &&
	    (strcmp(variant, wlr->keymapVariant) == 0))
		return;

	BOOL sent = wlroots_send_keymap(wlr, layout, variant);
	if (!sent && (strcmp(layout, "us") != 0))
	{
		(void)_snprintf(layout, sizeof(layout), "us");
		variant[0] = '\0';
		sent = wlroots_send_keymap(wlr, layout, variant);
	}
	if (!sent)
		return;
	WLog_INFO(TAG, "keymap: %s%s%s%s for the client's layout 0x%08" PRIX32 "%s", layout,
	          (variant[0] != '\0') ? "(" : "", variant, (variant[0] != '\0') ? ")" : "", layoutId,
	          known ? "" : " (no xkb layout known for it)");
	wlroots_input_flush(wlr);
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

/* under inputLock: the virtual pointer for the layout now: over the first output while it is the
 * only one, else over the whole layout */
WINPR_ATTR_NODISCARD
static struct zwlr_virtual_pointer_v1* wlroots_pointer(const wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);
	if ((wlr->liveOutputs > 1) && wlr->pointerAll)
		return wlr->pointerAll;
	/* MIRROR: the first output went away: the one bound to it with it */
	if (!wlr->headless && (wlr->primaryWidth == 0) && wlr->pointerAll)
		return wlr->pointerAll;
	return wlr->pointer;
}

/* under inputLock: a position in the desktop, which is the compositor's layout: the first output's
 * own while it is alone */
static void wlroots_pointer_move(wlrootsShadowSubsystem* wlr, UINT16 x, UINT16 y)
{
	WINPR_ASSERT(wlr);

	struct zwlr_virtual_pointer_v1* pointer = wlroots_pointer(wlr);
	const BOOL all = (pointer == wlr->pointerAll) || (wlr->pointerManagerVersion < 2);

	/* MIRROR: over the whole layout, the monitor under the pointer: its pixels to its place in
	 * the logical layout, in the extent of the layout's box */
	if (!wlr->headless && all && pointer && (wlr->placeCount > 0))
	{
		const wlrootsPlace* place = &wlr->places[0];
		INT64 best = INT64_MAX;
		for (UINT32 i = 0; i < wlr->placeCount; i++)
		{
			const wlrootsPlace* p = &wlr->places[i];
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
		const double bx = place->logicalX + (double)lx / place->scale - wlr->boxX;
		const double by = place->logicalY + (double)ly / place->scale - wlr->boxY;
		const UINT32 mx = MIN((UINT32)MAX(bx, 0.0), wlr->boxWidth - 1);
		const UINT32 my = MIN((UINT32)MAX(by, 0.0), wlr->boxHeight - 1);
		zwlr_virtual_pointer_v1_motion_absolute(pointer, wlroots_time_ms(), mx, my, wlr->boxWidth,
		                                        wlr->boxHeight);
		zwlr_virtual_pointer_v1_frame(pointer);
		return;
	}

	const UINT32 width = all ? wlr->width : wlr->primaryWidth;
	const UINT32 height = all ? wlr->height : wlr->primaryHeight;
	if (!pointer || (width == 0) || (height == 0))
		return;
	const UINT32 px = MIN((UINT32)x, width - 1);
	const UINT32 py = MIN((UINT32)y, height - 1);
	/* the cursor session's positions are this client's own for a while
	 * (wlroots_cursor_send_position) */
	wlr->pointerInput = GetTickCount64();
	zwlr_virtual_pointer_v1_motion_absolute(pointer, wlroots_time_ms(), px, py, width, height);
	zwlr_virtual_pointer_v1_frame(pointer);
}

/* under inputLock */
static void wlroots_pointer_button(wlrootsShadowSubsystem* wlr, uint32_t button, BOOL down)
{
	WINPR_ASSERT(wlr);

	struct zwlr_virtual_pointer_v1* pointer = wlroots_pointer(wlr);
	if (!pointer)
		return;
	zwlr_virtual_pointer_v1_button(pointer, wlroots_time_ms(), button,
	                               down ? WL_POINTER_BUTTON_STATE_PRESSED
	                                    : WL_POINTER_BUTTON_STATE_RELEASED);
	zwlr_virtual_pointer_v1_frame(pointer);
}

/* under inputLock. RDP: 120 a notch, positive turns away from the user (up) or to the right;
 * Wayland: positive scrolls down or to the right, WLROOTS_WHEEL_STEP a notch. The wheel does
 * not move the pointer: the scroll goes to the surface under it. */
static void wlroots_pointer_wheel(wlrootsShadowSubsystem* wlr, UINT16 flags, BOOL horizontal)
{
	WINPR_ASSERT(wlr);

	struct zwlr_virtual_pointer_v1* pointer = wlroots_pointer(wlr);
	if (!pointer)
		return;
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
	zwlr_virtual_pointer_v1_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
	/* whole notches as such, a high resolution wheel's parts of one without */
	if ((value % WLROOTS_WHEEL_NOTCH) == 0)
		zwlr_virtual_pointer_v1_axis_discrete(pointer, time, axis, amount,
		                                      value / WLROOTS_WHEEL_NOTCH);
	else
		zwlr_virtual_pointer_v1_axis(pointer, time, axis, amount);
	zwlr_virtual_pointer_v1_frame(pointer);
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
	return (status == PAM_SUCCESS) ? 1 : -1;
}
#endif

/* ------------------------------------------------------------------------ */
/* the subsystem                                                             */
/* ------------------------------------------------------------------------ */

/* subsystem thread: the desktop changed (an output's size or place, an output more or less): the
 * clients get its new size and monitors, and every output's picture again. Before the server
 * starts there is no screen yet: the monitors only. */
static void wlroots_desktop_changed(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	const UINT32 monitors = wlr->common.numMonitors;
	const BOOL changed = wlroots_update_desktop(wlr);
	wlroots_set_monitor_size(wlr);
	if (!changed && (monitors == wlr->common.numMonitors) && (wlr->outputCount <= 1))
		return;
	if (wlr->common.server && wlr->common.server->screen &&
	    !shadow_screen_resize(wlr->common.server->screen))
		WLog_ERR(TAG, "cannot resize the screen to %" PRIu32 "x%" PRIu32, wlr->width, wlr->height);
	wlroots_stage_all(wlr);
}

/* the surface goes out whole, and the pointer's shape again (hidden when it is painted into the
 * frames): a client that activates asks for this (shadow_client_activate), after its connect */
static void wlroots_shadow_refresh(wlrootsShadowSubsystem* wlr)
{
	WINPR_ASSERT(wlr);

	if (wlr->cursorDrawn)
	{
		wlr->cursorResend = TRUE;
		if (wlr->cursorHidden)
			wlroots_cursor_send_hidden(wlr);
		else
			wlroots_cursor_send_known(wlr);
	}
	else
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

/* the clipboard core's hooks: the Wayland module's (wayland_clipboard.c) */
WINPR_ATTR_NODISCARD
static BOOL wlroots_clip_offer(rdpShadowSubsystem* subsystem, const char* const* mimeTypes,
                               size_t count)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);
	return wayland_clipboard_offer(wlr->clipboard, mimeTypes, count);
}

WINPR_ATTR_NODISCARD
static BOOL wlroots_clip_read(rdpShadowSubsystem* subsystem, const char* mimeType)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);
	return wayland_clipboard_read(wlr->clipboard, mimeType);
}

WINPR_ATTR_NODISCARD
static BOOL wlroots_clip_provide(rdpShadowSubsystem* subsystem, UINT32 request, const BYTE* data,
                                 size_t size)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);
	return wayland_clipboard_provide(wlr->clipboard, request, data, size);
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

	/* the first frames: the compositor sends them at once, the whole outputs */
	for (UINT32 i = 0; i < wlr->outputCount; i++)
	{
		wlroots_capture_start(&wlr->outputs[i]);
		wlroots_cursor_capture_next(&wlr->outputs[i]);
	}
	(void)wl_display_flush(wlr->display);

	while (1)
	{
		/* the frame rate's waits */
		DWORD timeout = 1000;
		const UINT64 now = GetTickCount64();
		for (UINT32 i = 0; i < wlr->outputCount; i++)
		{
			const UINT64 due = wlr->outputs[i].captureDueMs;
			if (due > 0)
				timeout = MIN(timeout, (due > now) ? (DWORD)(due - now) : 0);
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
		/* MIRROR: outputs the user added, moved or scaled */
		wlroots_mirror_sync(wlr);
		if (wlr->closed && !wlr->closedLogged)
		{
			/* the compositor ended the first output's capture (it is ending, or the output
			 * went away): the server ends, as KWin's does when its cast closes */
			wlroots_ipc_leave_heard(wlr);
			if (InterlockedCompareExchange(&wlr->loggedOff, 0, 0) != 0)
				WLog_INFO(TAG, "the user logged out: the server ends");
			else
				WLog_WARN(TAG, "the compositor ended the capture: the server ends");
			wlr->closedLogged = TRUE;
			if (wlr->common.server)
				(void)SetEvent(wlr->common.server->StopEvent);
		}

		const UINT64 then = GetTickCount64();
		for (UINT32 i = 0; i < wlr->outputCount; i++)
		{
			wlrootsOutput* output = &wlr->outputs[i];
			if ((output->captureDueMs > 0) && (then >= output->captureDueMs))
				wlroots_capture_start(output);
		}

		wMessage message = WINPR_C_ARRAY_INIT;
		while (MessageQueue_Peek(MsgPipe->In, &message, TRUE))
		{
			if (message.id == WMQ_QUIT)
				goto out;
			if (message.id == SHADOW_MSG_IN_REFRESH_REQUEST_ID)
				wlroots_shadow_refresh(wlr);
			else if (message.id == WLROOTS_MSG_SIZE)
			{
				/* one monitor: the outputs made go */
				const WLROOTS_LAYOUT one = { .count = 1,
					                         .monitors = {
					                             { .x = 0,
					                               .y = 0,
					                               .width = (INT32)(size_t)message.wParam,
					                               .height = (INT32)(size_t)message.lParam,
					                               .is_primary = 1 } } };
				wlroots_apply_layout(wlr, &one);
				(void)InterlockedIncrement(&wlr->layoutsTaken);
			}
			else if (message.id == WLROOTS_MSG_LAYOUT)
			{
				wlroots_apply_layout(wlr, (const WLROOTS_LAYOUT*)message.context);
				(void)InterlockedIncrement(&wlr->layoutsTaken);
			}
			else if (message.id == WLROOTS_MSG_NO_CLIENTS)
			{
				/* a client may have come meanwhile */
				if (InterlockedCompareExchange(&wlr->clients, 0, 0) == 0)
					wlroots_no_clients(wlr);
			}
			else if (wayland_clipboard_message(wlr->clipboard, &message))
			{
				/* the clipboard's */
			}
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

/* the server ends: its user logged out, or no reason (the client connects again) */
WINPR_ATTR_NODISCARD
static UINT32 wlroots_shadow_end_reason(rdpShadowSubsystem* subsystem)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);
	return (InterlockedCompareExchange(&wlr->loggedOff, 0, 0) != 0) ? ERRINFO_LOGOFF_BY_USER
	                                                                : ERRINFO_SUCCESS;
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

	/* a headless session of the session manager, or the user's own (MIRROR) */
	wlr->headless = wlroots_headless_session();

	/* WAYLAND_DISPLAY in XDG_RUNTIME_DIR: the session's compositor */
	wlr->display = wl_display_connect(shadow_subsystem_env("WAYLAND_DISPLAY"));
	if (!wlr->display)
	{
		WLog_INFO(TAG, "no Wayland display to connect to: not a wlroots session");
		return -1;
	}
	/* the clipboard's globals come with the registry's (wayland_clipboard_global) */
	wlr->clipboard = wayland_clipboard_new(subsystem, wlr->display, "the compositor");
	wlr->registry = wl_display_get_registry(wlr->display);
	if (!wlr->registry ||
	    (wl_registry_add_listener(wlr->registry, &wlroots_registry_listener, wlr) != 0) ||
	    (wl_display_roundtrip(wlr->display) < 0))
	{
		WLog_ERR(TAG, "cannot read the compositor's globals");
		return -1;
	}
	/* the events of the globals just bound: the outputs' names and modes, the heads */
	if (wl_display_roundtrip(wlr->display) < 0)
	{
		WLog_ERR(TAG, "cannot read the compositor's outputs");
		return -1;
	}
	WLog_INFO(TAG,
	          "the compositor offers ext_image_copy_capture_manager_v1 v%" PRIu32
	          ", zwlr_virtual_pointer_manager_v1 v%" PRIu32
	          ", zwp_virtual_keyboard_manager_v1 v%" PRIu32 ", zwlr_output_manager_v1 v%" PRIu32
	          " (0: none)",
	          wlr->copyManagerOffered, wlr->pointerManagerOffered, wlr->keyboardManagerOffered,
	          wlr->outputManagerOffered);

	/* the desktop's output: the first one the compositor announced */
	const wlrootsWlOutput* first = nullptr;
	for (size_t i = 0; !first && (i < ARRAYSIZE(wlr->wlOutputs)); i++)
	{
		if (wlr->wlOutputs[i].output)
			first = &wlr->wlOutputs[i];
	}
	if (!wlr->shm || !first || !wlr->sourceManager || !wlr->copyManager)
	{
		/* another compositor (KWin, Mutter), or a wlroots before 0.19 (sway 1.11) */
		WLog_INFO(TAG, "not a wlroots session that lets this server capture its output: no%s%s%s%s",
		          wlr->shm ? "" : " wl_shm", first ? "" : " wl_output",
		          wlr->sourceManager ? "" : " ext_output_image_capture_source_manager_v1",
		          wlr->copyManager ? "" : " ext_image_copy_capture_manager_v1");
		return -1;
	}
	wlrootsOutput* output = &wlr->outputs[0];
	output->used = TRUE;
	output->primary = TRUE;
	output->output = first->output;
	(void)_snprintf(output->name, sizeof(output->name), "%s", first->info.name);
	wlr->outputCount = 1;

	/* input is optional: without it the desktop is only shown */
	if (wlr->pointerManager)
	{
		if (wlr->pointerManagerVersion >= 2)
		{
			wlr->pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
			    wlr->pointerManager, wlr->seat, output->output);
			wlr->pointerAll = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
			    wlr->pointerManager, wlr->seat);
		}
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
		/* a key before the keymap is a protocol error: no keymap, no keyboard; us until a
		 * client says its layout */
		if (wlr->keyboard && !wlroots_send_keymap(wlr, "us", ""))
		{
			zwp_virtual_keyboard_v1_destroy(wlr->keyboard);
			wlr->keyboard = nullptr;
		}
	}
	if (!wlr->keyboard)
		WLog_WARN(TAG, "no zwp_virtual_keyboard_manager_v1 and wl_seat, or no keymap: no keys");

	/* the pointer: drawn by the clients where the compositor has cursor sessions (KWin's way),
	 * else painted into the frames */
	wlr->cursorDrawn = wlroots_cursor_probe(wlr, output);
	WLog_INFO(TAG, "%s",
	          wlr->cursorDrawn ? "the pointer: drawn by the client (cursor session)"
	                           : "the pointer: in the picture");

	/* the first output's frames; the buffer's constraints give the surface's size */
	if (!wlroots_capture_open(output))
		return -1;
	const UINT64 start = GetTickCount64();
	while (!output->constraintsDone && !output->noFormat && output->session)
	{
		if ((GetTickCount64() - start > WLROOTS_CONSTRAINTS_TIMEOUT_MS) ||
		    (wl_display_roundtrip(wlr->display) < 0))
		{
			WLog_ERR(TAG, "the compositor sent no buffer constraints for the capture");
			return -1;
		}
	}
	if (!output->constraintsDone || !output->session)
		return -1;

	/* several monitors: outputs from sway; MIRROR: every output the user has */
	const BOOL ipc = wlr->headless && wlroots_ipc_find(wlr);
	if (ipc)
		wlroots_ipc_leave_ask(wlr);
	wlroots_mirror_sync(wlr);

	/* the outputs made for a client's monitors are all shared, each one listed */
	subsystem->allMonitors = SHADOW_ALL_MONITORS_DEFAULT;
	wlroots_desktop_changed(wlr);

	const BOOL clipboard = wayland_clipboard_start(wlr->clipboard);
	if (clipboard)
	{
		subsystem->ClipboardOffer = wlroots_clip_offer;
		subsystem->ClipboardRead = wlroots_clip_read;
		subsystem->ClipboardProvide = wlroots_clip_provide;
		/* the pipes are written on a thread of their own: they can wait for a client's files */
		subsystem->ClipboardFiles = TRUE;
	}

	wlr->audio = shadow_pipewire_audio_new(subsystem);

	/* the cursor is in the frames: the clients get a hidden pointer, which needs
	 * ShowMouseCursor (wlroots_cursor_hide) */
	subsystem->server->ShowMouseCursor = TRUE;

	WLog_INFO(TAG,
	          "sharing the output %s: %" PRIu32 "x%" PRIu32 " (mode %" PRId32 "x%" PRId32
	          "), pointer %s, keys %s, %s, several monitors %s%s, clipboard %s",
	          output->name[0] ? output->name : "?", wlr->width, wlr->height, first->info.width,
	          first->info.height, wlr->pointer ? "through zwlr_virtual_pointer_v1" : "off",
	          wlr->keyboard ? "through zwp_virtual_keyboard_v1" : "off",
	          !wlr->headless       ? "its outputs as the user's (mirrored)"
	          : wlr->outputManager ? "its size follows the client"
	                               : "its size fixed",
	          !wlr->headless ? "as the user's"
	                         : (ipc ? "through sway's IPC at " : "off (no sway IPC)"),
	          ipc ? wlr->ipcPath : "", clipboard ? "through ext_data_control_v1" : "off");
	return 1;
}

WINPR_ATTR_NODISCARD
static int wlroots_shadow_subsystem_uninit(rdpShadowSubsystem* subsystem)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr)
		return -1;

	wlroots_ipc_leave_close(wlr);
	shadow_pipewire_audio_free(wlr->audio);
	wlr->audio = nullptr;

	/* the outputs the server made go with it */
	for (UINT32 i = 1; i < wlr->outputCount; i++)
		wlroots_output_unplug(wlr, &wlr->outputs[i]);

	/* the clients' threads send input on the connection: not while it goes */
	EnterCriticalSection(&wlr->inputLock);
	wayland_clipboard_free(wlr->clipboard);
	wlr->clipboard = nullptr;
	wlr->capturing = FALSE;
	for (UINT32 i = 0; i < WLROOTS_SHADOW_MAX_OUTPUTS; i++)
	{
		wlroots_capture_close(&wlr->outputs[i]);
		wlr->outputs[i].used = FALSE;
		wlr->outputs[i].output = nullptr;
	}
	wlr->outputCount = 0;
	if (wlr->config)
		zwlr_output_configuration_v1_destroy(wlr->config);
	wlr->config = nullptr;
	for (UINT32 i = 0; i < wlr->headCount; i++)
		zwlr_output_head_v1_destroy(wlr->heads[i].head);
	wlr->headCount = 0;
	if (wlr->outputManager)
		zwlr_output_manager_v1_destroy(wlr->outputManager);
	wlr->outputManager = nullptr;
	wlr->outputManagerDone = FALSE;
	if (wlr->pointer)
		zwlr_virtual_pointer_v1_destroy(wlr->pointer);
	wlr->pointer = nullptr;
	if (wlr->pointerAll)
		zwlr_virtual_pointer_v1_destroy(wlr->pointerAll);
	wlr->pointerAll = nullptr;
	if (wlr->keyboard)
		zwp_virtual_keyboard_v1_destroy(wlr->keyboard);
	wlr->keyboard = nullptr;
	if (wlr->xkbState)
		xkb_state_unref(wlr->xkbState);
	wlr->xkbState = nullptr;
	if (wlr->keymap)
		xkb_keymap_unref(wlr->keymap);
	wlr->keymap = nullptr;
	wlr->keymapLayout[0] = '\0';
	wlr->keymapVariant[0] = '\0';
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
	for (size_t i = 0; i < ARRAYSIZE(wlr->wlOutputs); i++)
	{
		wlroots_wl_output_release(wlr->wlOutputs[i].output);
		wlr->wlOutputs[i] = (wlrootsWlOutput){ .output = nullptr };
	}
	if (wlr->wlPointer)
	{
		if (wl_pointer_get_version(wlr->wlPointer) >= WL_POINTER_RELEASE_SINCE_VERSION)
			wl_pointer_release(wlr->wlPointer);
		else
			wl_pointer_destroy(wlr->wlPointer);
	}
	wlr->wlPointer = nullptr;
	wlr->seatPointer = FALSE;
	wlr->cursorDrawn = FALSE;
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

	wlr->closed = FALSE;
	wlr->closedLogged = FALSE;
	return 1;
}

WINPR_ATTR_NODISCARD
static int wlroots_shadow_subsystem_start(rdpShadowSubsystem* subsystem)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	if (!wlr || !wlr->display || !wlr->outputs[0].session)
		return -1;

	(void)ResetEvent(wlr->stopEvent);
	if (!wayland_clipboard_thread_start(wlr->clipboard))
	{
		WLog_ERR(TAG, "Failed to create the clipboard thread");
		return -1;
	}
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
	wayland_clipboard_thread_stop(wlr->clipboard);
	return 1;
}

/* one monitor of width x height, on the subsystem thread */
WINPR_ATTR_NODISCARD
static BOOL wlroots_size_request(wlrootsShadowSubsystem* wlr, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->common.MsgPipe);
	return MessageQueue_Post(wlr->common.MsgPipe->In, nullptr, WLROOTS_MSG_SIZE,
	                         (void*)(size_t)WLROOTS_SIDE(width, 320u),
	                         (void*)(size_t)WLROOTS_SIDE(height, 200u));
}

/* the client's monitors, on the subsystem thread, which frees the layout */
WINPR_ATTR_NODISCARD
static BOOL wlroots_layout_request(wlrootsShadowSubsystem* wlr, WLROOTS_LAYOUT* layout)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(wlr->common.MsgPipe);
	WINPR_ASSERT(layout);
	wMessage message = WINPR_C_ARRAY_INIT;
	message.id = WLROOTS_MSG_LAYOUT;
	message.context = layout;
	message.Free = wlroots_layout_message_free;
	return MessageQueue_Dispatch(wlr->common.MsgPipe->In, &message);
}

/* The outputs take the size and the monitors of the client that connects, before the client is
 * activated, so the client does not get a picture of the old size first. On a timeout the client
 * is resized once the compositor answers, or keeps what it has (as kwin_follow_client). */
static void wlroots_follow_client(wlrootsShadowSubsystem* wlr, rdpShadowClient* client)
{
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(client);

	const rdpSettings* settings = client->context.settings;
	const UINT32 count = MIN(freerdp_settings_get_uint32(settings, FreeRDP_MonitorCount),
	                         WLROOTS_SHADOW_MAX_OUTPUTS);
	const LONG taken = InterlockedCompareExchange(&wlr->layoutsTaken, 0, 0);
	UINT32 width = WLROOTS_SIDE(freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth), 320u);
	UINT32 height =
	    WLROOTS_SIDE(freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight), 200u);
	UINT32 monitors = 1;
	if ((count > 1) && (wlr->ipcPath[0] != '\0'))
	{
		WLROOTS_LAYOUT* layout = calloc(1, sizeof(WLROOTS_LAYOUT));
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
			if (!wlroots_layout_request(wlr, layout))
			{
				free(layout);
				return;
			}
		}
	}
	if (monitors == 1)
	{
		if ((wlr->outputCount <= 1) && (width == wlr->width) && (height == wlr->height))
			return;
		if (!wlroots_size_request(wlr, width, height))
			return;
	}

	/* the first Reset Graphics lists the server's monitors: wait for the layout, the desktop's
	 * size and each monitor with a picture */
	const UINT64 end =
	    GetTickCount64() + ((monitors > 1) ? 3 * WLROOTS_SIZE_WAIT_MS : WLROOTS_SIZE_WAIT_MS);
	while ((GetTickCount64() < end) &&
	       ((InterlockedCompareExchange(&wlr->layoutsTaken, 0, 0) == taken) ||
	        (wlr->common.numMonitors != monitors) || (wlr->width != width) ||
	        (wlr->height != height)))
		Sleep(10);
	WLog_INFO(TAG,
	          "the outputs for a %" PRIu32 "x%" PRIu32 " client are %" PRIu32 "x%" PRIu32
	          ", %" PRIu32 " monitor(s)",
	          width, height, wlr->width, wlr->height, wlr->common.numMonitors);
}

WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_client_connect(rdpShadowSubsystem* subsystem, rdpShadowClient* client)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(client);

	/* the pointer's shape (or the hidden one) goes once the client is active: with the refresh it
	 * asks for then */
	wlr->cursorResend = TRUE;
	const LONG clients = InterlockedIncrement(&wlr->clients);
	shadow_pipewire_audio_clients(wlr->audio, WINPR_ASSERTING_INT_CAST(size_t, clients));
	/* the newest client decides the size, the monitors and the keymap */
	const BOOL may = shadow_subsystem_newest_makes_screens(subsystem, client, wlr->headless, TRUE);
	void* older = nullptr;
	do
	{
		older = wlr->sizeClient;
	} while (may && (InterlockedCompareExchangePointer(&wlr->sizeClient, client, older) != older));

	EnterCriticalSection(&wlr->inputLock);
	wlroots_keymap_for(
	    wlr, freerdp_settings_get_uint32(client->context.settings, FreeRDP_KeyboardLayout));
	LeaveCriticalSection(&wlr->inputLock);

	/* MIRROR: the outputs stay the user's */
	if (wlr->headless && may)
		wlroots_follow_client(wlr, client);
	return TRUE;
}

/* The newest connection decides: an older one may be a laptop that was closed, and nothing tells
 * the server for a while yet (as kwin_shadow_client_resize) */
WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_client_resize(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                         UINT32 width, UINT32 height)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);

	if (!wlr->headless)
	{
		wlroots_mirror_ignore(wlr);
		return TRUE;
	}
	const void* newest = InterlockedCompareExchangePointer(&wlr->sizeClient, nullptr, nullptr);
	if ((newest && (newest != client)) ||
	    !shadow_subsystem_newest_makes_screens(subsystem, client, TRUE, FALSE))
		return TRUE;
	WLog_INFO(TAG, "the client asks for %" PRIu32 "x%" PRIu32, width, height);
	return wlroots_size_request(wlr, width, height);
}

/* the client's monitors (Display Control): an output each (wlroots_apply_layout) */
WINPR_ATTR_NODISCARD
static BOOL wlroots_shadow_client_layout(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                         const rdpMonitor* monitors, UINT32 count)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);
	WINPR_ASSERT(monitors || (count == 0));

	if (!wlr->headless)
	{
		wlroots_mirror_ignore(wlr);
		return TRUE;
	}
	const void* newest = InterlockedCompareExchangePointer(&wlr->sizeClient, nullptr, nullptr);
	if ((newest && (newest != client)) || (count == 0) ||
	    !shadow_subsystem_newest_makes_screens(subsystem, client, TRUE, FALSE))
		return TRUE;

	WLROOTS_LAYOUT* layout = calloc(1, sizeof(WLROOTS_LAYOUT));
	if (!layout)
		return FALSE;
	layout->count = MIN(count, WLROOTS_SHADOW_MAX_OUTPUTS);
	memcpy(layout->monitors, monitors, layout->count * sizeof(rdpMonitor));
	if (wlroots_layout_request(wlr, layout))
		return TRUE;
	free(layout);
	return FALSE;
}

static void wlroots_shadow_client_disconnect(rdpShadowSubsystem* subsystem, rdpShadowClient* client)
{
	wlrootsShadowSubsystem* wlr = (wlrootsShadowSubsystem*)subsystem;
	WINPR_ASSERT(wlr);

	/* the newest client went: the next one to connect or resize decides */
	if (InterlockedCompareExchangePointer(&wlr->sizeClient, nullptr, client) == client)
		WLog_DBG(TAG, "the client that decided the size left");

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
	/* the last one: the outputs the server made go (the subsystem thread) */
	if ((clients == 0) && wlr->common.MsgPipe &&
	    !MessageQueue_Post(wlr->common.MsgPipe->In, nullptr, WLROOTS_MSG_NO_CLIENTS, nullptr,
	                       nullptr))
		WLog_WARN(TAG, "the outputs the server made stay");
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
	free(wlr->cursorPixels);
	region16_uninit(&wlr->backPending);
	for (UINT32 i = 0; i < WLROOTS_SHADOW_MAX_OUTPUTS; i++)
		region16_uninit(&wlr->outputs[i].frameDamage);
	free(wlr);
}

WINPR_ATTR_NODISCARD
static rdpShadowSubsystem* wlroots_shadow_subsystem_new(void)
{
	wlrootsShadowSubsystem* wlr = calloc(1, sizeof(wlrootsShadowSubsystem));
	if (!wlr)
		return nullptr;
	wlr->leaveFd = -1;
	region16_init(&wlr->backPending);
	for (UINT32 i = 0; i < WLROOTS_SHADOW_MAX_OUTPUTS; i++)
	{
		wlr->outputs[i].wlr = wlr;
		wlr->outputs[i].index = i;
		region16_init(&wlr->outputs[i].frameDamage);
	}

	if (!InitializeCriticalSectionAndSpinCount(&wlr->inputLock, 4000))
	{
		region16_uninit(&wlr->backPending);
		for (UINT32 i = 0; i < WLROOTS_SHADOW_MAX_OUTPUTS; i++)
			region16_uninit(&wlr->outputs[i].frameDamage);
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

	wlr->common.EndReason = wlroots_shadow_end_reason;
	wlr->common.SynchronizeEvent = wlroots_shadow_input_synchronize_event;
	wlr->common.KeyboardEvent = wlroots_shadow_input_keyboard_event;
	wlr->common.UnicodeKeyboardEvent = wlroots_shadow_input_unicode_keyboard_event;
	wlr->common.MouseEvent = wlroots_shadow_input_mouse_event;
	wlr->common.ExtendedMouseEvent = wlroots_shadow_input_extended_mouse_event;
	wlr->cursorX = -1;
	wlr->cursorY = -1;
	wlr->common.ClientConnect = wlroots_shadow_client_connect;
	wlr->common.ClientDisconnect = wlroots_shadow_client_disconnect;
	wlr->common.ClientResize = wlroots_shadow_client_resize;
	wlr->common.ClientLayout = wlroots_shadow_client_layout;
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

static void wlroots_probe_global_remove(WINPR_ATTR_UNUSED void* data,
                                        WINPR_ATTR_UNUSED struct wl_registry* registry,
                                        WINPR_ATTR_UNUSED uint32_t name)
{
}

static const struct wl_registry_listener wlroots_probe_listener = {
	.global = wlroots_probe_global,
	.global_remove = wlroots_probe_global_remove,
};

/* The compositor's first output, when it captures outputs (ext_image_copy_capture_v1): another
 * compositor finds none at once */
WINPR_ATTR_NODISCARD
static UINT32 wlroots_shadow_enum_monitors(MONITOR_DEF* monitors, UINT32 maxMonitors)
{
	if (!monitors || (maxMonitors < 1))
		return 0;

	struct wl_display* display = wl_display_connect(shadow_subsystem_env("WAYLAND_DISPLAY"));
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
	wlroots_wl_output_release(probe.output);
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
