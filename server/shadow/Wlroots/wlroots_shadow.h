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

#ifndef FREERDP_SERVER_SHADOW_WLROOTS_SHADOW_H
#define FREERDP_SERVER_SHADOW_WLROOTS_SHADOW_H

#include <freerdp/server/shadow.h>

#include <winpr/synch.h>

#include <freerdp/codec/region.h>

#include "../PipeWire/shadow_pipewire_audio.h"

typedef struct wlroots_shadow_subsystem wlrootsShadowSubsystem;

/* the Linux input codes a virtual keyboard sends: KEY_MAX + 1 */
#define WLROOTS_SHADOW_MAX_KEYS 0x300

/* what the compositor tells of the output shared (wl_output): for the log and the probe */
typedef struct
{
	char name[64];
	INT32 width; /* its current mode, 0 while not known */
	INT32 height;
	UINT32 transform;
} wlrootsOutputInfo;

struct wlroots_shadow_subsystem
{
	rdpShadowSubsystem common;

	HANDLE thread;
	HANDLE stopEvent;

	/* the compositor: one Wayland connection, read only by the subsystem thread; the clients'
	 * threads send input on it under inputLock */
	struct wl_display* display;
	struct wl_registry* registry;
	struct wl_shm* shm;
	struct wl_seat* seat;     /* the first one the compositor announces */
	struct wl_output* output; /* the output shared: the first one the compositor announces */
	wlrootsOutputInfo outputInfo;
	struct ext_output_image_capture_source_manager_v1* sourceManager;
	struct ext_image_copy_capture_manager_v1* copyManager;
	struct zwlr_virtual_pointer_manager_v1* pointerManager;
	UINT32 pointerManagerVersion;
	struct zwp_virtual_keyboard_manager_v1* keyboardManager;
	UINT32 copyManagerOffered; /* versions the compositor offers, 0 for none: for the log */
	UINT32 pointerManagerOffered;
	UINT32 keyboardManagerOffered;

	/* the capture: ext_image_copy_capture_v1 into a wl_shm buffer of our own (subsystem thread) */
	struct ext_image_capture_source_v1* source;
	struct ext_image_copy_capture_session_v1* session;
	struct ext_image_copy_capture_frame_v1* frame; /* the compositor owns the buffer meanwhile */
	struct wl_buffer* buffer;
	BYTE* pixels;
	size_t pixelsSize;
	UINT32 bufferWidth;
	UINT32 bufferHeight;
	UINT32 bufferStride;
	UINT32 bufferShmFormat; /* WL_SHM_FORMAT_XRGB8888 or ARGB8888 */
	UINT32 bufferFormat;    /* the same as a FreeRDP pixel format */
	UINT32 constraintWidth; /* the session's buffer constraints, until done */
	UINT32 constraintHeight;
	UINT32 constraintShmFormat;
	BOOL constraintUsable;
	BOOL constraintsDone; /* the session sent its constraints at least once */
	BOOL noFormat;        /* the compositor offers no shm format this server takes */
	BOOL fullPaint;       /* the next capture fills the whole buffer */
	BOOL frameFull;       /* the frame in flight fills the whole buffer */
	BOOL transformWarned;
	REGION16 frameDamage; /* the frame in flight's damage, as the compositor sends it */
	BOOL capturing;       /* the subsystem thread runs: frames are asked for */
	UINT64 lastCaptureMs; /* when the last frame was asked for */
	UINT64 captureDueMs;  /* when the next one may be asked for (the frame rate), 0: not waiting */
	BOOL closed;          /* the compositor stopped the capture, or the connection broke */
	BOOL closedLogged;
	UINT32 width; /* the desktop's size: the output's buffer, under inputLock */
	UINT32 height;

	/* input: zwlr_virtual_pointer_v1 and zwp_virtual_keyboard_v1, under inputLock */
	CRITICAL_SECTION inputLock;
	struct zwlr_virtual_pointer_v1* pointer;
	struct zwp_virtual_keyboard_v1* keyboard; /* only once its keymap went */
	struct xkb_keymap* keymap;
	struct xkb_state* xkbState;                 /* the modifiers the compositor gets from us */
	BYTE keysDown[WLROOTS_SHADOW_MAX_KEYS / 8]; /* the keys pressed, by their Linux input code */

	/* the next frame, staged while the clients encode the surface (as KWin's) */
	BYTE* back;
	UINT32 backWidth;
	UINT32 backHeight;
	UINT32 backScanline;
	REGION16 backPending;

	ShadowPipewireAudio* audio;
	volatile LONG clients;
};

#endif /* FREERDP_SERVER_SHADOW_WLROOTS_SHADOW_H */
