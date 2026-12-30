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

/* the outputs shared (the client's monitors), the wl_outputs and heads known */
#define WLROOTS_SHADOW_MAX_OUTPUTS 16
#define WLROOTS_SHADOW_MAX_WL_OUTPUTS 32
#define WLROOTS_SHADOW_MAX_HEADS 32

/* what the compositor tells of a wl_output: for the log, the probe and to find its head */
typedef struct
{
	char name[64];
	INT32 width; /* its current mode, 0 while not known */
	INT32 height;
	UINT32 transform;
} wlrootsOutputInfo;

/* a wl_output the compositor announced; a free entry has no output. Entries stay where they are:
 * the listener's data points into them */
typedef struct
{
	struct wl_output* output;
	uint32_t global;
	wlrootsOutputInfo info;
	BOOL left; /* MIRROR: its capture stopped while it stayed: not shared again */
} wlrootsWlOutput;

/* a head of wlr-output-management: what configures the output of the same name */
typedef struct
{
	struct zwlr_output_head_v1* head;
	char name[64];
	BOOL enabled;
	INT32 x; /* its place in the compositor's (logical) layout */
	INT32 y;
	double scale; /* 0: not known */
} wlrootsHead;

/* MIRROR: a monitor of the desktop in the compositor's layout, for the pointer: its pixels in the
 * desktop and where they are in the logical layout */
typedef struct
{
	INT32 x;
	INT32 y;
	UINT32 width;
	UINT32 height;
	double logicalX;
	double logicalY;
	double scale;
} wlrootsPlace;

/* the pointer's cursor over an output (ext_image_copy_capture_cursor_session_v1): where it is,
 * its hotspot, and its image in a wl_shm buffer of our own */
typedef struct
{
	struct ext_image_copy_capture_cursor_session_v1* session;
	struct ext_image_copy_capture_session_v1* capture;
	struct ext_image_copy_capture_frame_v1* frame;
	struct wl_buffer* buffer;
	BYTE* pixels;
	size_t pixelsSize;
	UINT32 width; /* the buffer's */
	UINT32 height;
	UINT32 shmFormat;
	UINT32 constraintWidth; /* the capture's constraints, until done */
	UINT32 constraintHeight;
	UINT32 constraintShmFormat;
	BOOL constraintUsable;
	BOOL inside; /* entered: the cursor is over this output */
	INT32 x;     /* its hotspot's position in the output's buffer */
	INT32 y;
	INT32 hotX; /* the hotspot sent last, which the next frame's image has */
	INT32 hotY;
	BOOL failed; /* a frame failed (no cursor image): asked again with the cursor's next news */
} wlrootsCursor;

/* An output shared: the compositor's first (outputs[0], the client's primary monitor), or one
 * the server made through sway's IPC for another monitor of the client; each captured in a
 * session of its own and copied to its place in the desktop */
typedef struct
{
	wlrootsShadowSubsystem* wlr;
	UINT32 index;
	BOOL used;
	BOOL made;                /* made through sway's IPC (create_output): unplugged again */
	char name[64];            /* the compositor's name for it */
	struct wl_output* output; /* the wlOutputs entry's, not owned */
	INT32 x;                  /* its place in the desktop and in the compositor's layout */
	INT32 y;
	UINT32 wantWidth; /* the client's monitor's size, 0: none asked for */
	UINT32 wantHeight;
	BOOL primary;

	/* the capture: ext_image_copy_capture_v1 into a wl_shm buffer of our own */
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
	BOOL filled;          /* the buffer holds the whole output (a frame came since it was made) */
	REGION16 frameDamage; /* the frame in flight's damage, as the compositor sends it */
	UINT64 lastCaptureMs; /* when the last frame was asked for */
	UINT64 captureDueMs;  /* when the next one may be asked for (the frame rate), 0: not waiting */

	wlrootsCursor cursor; /* with cursorDrawn */
} wlrootsOutput;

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
	struct wl_seat* seat;         /* the first one the compositor announces */
	BOOL seatPointer;             /* the seat has a pointer (ours, the virtual pointer, at least) */
	struct wl_pointer* wlPointer; /* the seat's, for the cursor sessions */
	wlrootsWlOutput wlOutputs[WLROOTS_SHADOW_MAX_WL_OUTPUTS];
	struct ext_output_image_capture_source_manager_v1* sourceManager;
	struct ext_image_copy_capture_manager_v1* copyManager;
	struct zwlr_virtual_pointer_manager_v1* pointerManager;
	UINT32 pointerManagerVersion;
	struct zwp_virtual_keyboard_manager_v1* keyboardManager;
	UINT32 copyManagerOffered; /* versions the compositor offers, 0 for none: for the log */
	UINT32 pointerManagerOffered;
	UINT32 keyboardManagerOffered;
	UINT32 outputManagerOffered;

	/* the outputs' sizes and places: wlr-output-management (subsystem thread) */
	struct zwlr_output_manager_v1* outputManager;
	UINT32 outputManagerSerial;
	BOOL outputManagerDone; /* a serial came */
	wlrootsHead heads[WLROOTS_SHADOW_MAX_HEADS];
	UINT32 headCount;
	struct zwlr_output_configuration_v1* config; /* applied, no answer yet */
	BOOL layoutDirty;                            /* the outputs' sizes or places to send */
	BOOL arranging; /* the outputs change (wlroots_apply_layout): no configuration yet */
	BOOL resizeWarned;

	/* sway's IPC (create_output, output <name> unplug): the socket, "" without one */
	char ipcPath[108];
	BOOL ipcWarned;
	int leaveFd;             /* where the desktop says that its user leaves it; -1: it can't */
	volatile LONG loggedOff; /* it said so, then it went */

	/* the outputs shared: outputs[0] .. [outputCount - 1] (subsystem thread) */
	wlrootsOutput outputs[WLROOTS_SHADOW_MAX_OUTPUTS];
	UINT32 outputCount;
	BOOL capturing; /* the subsystem thread runs: frames are asked for */
	BOOL closed;    /* the compositor stopped the first output's capture, or the connection broke */
	BOOL closedLogged;
	BOOL transformWarned;

	/* the pointer: drawn by the clients from the compositor's cursor sessions (cursorDrawn), else
	 * painted into the frames and the clients' own hidden. Subsystem thread, as KWin's. */
	BOOL cursorDrawn;
	BOOL cursorKnown; /* a shape went out */
	BOOL cursorResend;
	BOOL cursorHidden; /* the hidden shape went out last: the pointer is over no output */
	UINT32 cursorHash;
	INT32 cursorX; /* the position sent last, in the desktop */
	INT32 cursorY;
	BYTE* cursorPixels; /* the shape sent last but a hidden one, for a client that comes later */
	UINT32 cursorWidth;
	UINT32 cursorHeight;
	UINT32 cursorXHot;
	UINT32 cursorYHot;

	/* the desktop: the box around the outputs with a picture, under inputLock (the pointer) */
	UINT32 width;
	UINT32 height;
	UINT32 primaryWidth; /* outputs[0]'s buffer */
	UINT32 primaryHeight;
	UINT32 liveOutputs; /* the outputs with a picture */

	/* FREERDP_SHADOW_HEADLESS=1: a headless session of the session manager, whose outputs follow
	 * the clients; else the user's own session, every output shared as it is (MIRROR) */
	BOOL headless;
	BOOL mirrorLogged; /* a client's size or layout was left alone, once said */
	/* MIRROR: the monitors' places, the compositor's layout box (logical), under inputLock */
	wlrootsPlace places[WLROOTS_SHADOW_MAX_OUTPUTS];
	UINT32 placeCount;
	INT32 boxX;
	INT32 boxY;
	UINT32 boxWidth;
	UINT32 boxHeight;

	/* the newest client decides the size, the monitors and the keymap; only ever compared */
	void* volatile sizeClient;
	volatile LONG layoutsTaken; /* the client layouts the subsystem thread took */

	/* input: zwlr_virtual_pointer_v1 and zwp_virtual_keyboard_v1, under inputLock */
	CRITICAL_SECTION inputLock;
	struct zwlr_virtual_pointer_v1* pointer;    /* over outputs[0] (version 2), else the layout */
	struct zwlr_virtual_pointer_v1* pointerAll; /* over the whole layout: several outputs */
	struct zwp_virtual_keyboard_v1* keyboard;   /* only once its keymap went */
	UINT64 pointerInput;                        /* when a client last moved the pointer */
	struct xkb_keymap* keymap;
	struct xkb_state* xkbState; /* the modifiers the compositor gets from us */
	char keymapLayout[32];      /* the keymap sent: its xkb layout and variant */
	char keymapVariant[64];
	BYTE keysDown[WLROOTS_SHADOW_MAX_KEYS / 8]; /* the keys pressed, by their Linux input code */

	/* the next frame, staged while the clients encode the surface (as KWin's) */
	BYTE* back;
	UINT32 backWidth;
	UINT32 backHeight;
	UINT32 backScanline;
	REGION16 backPending;

	struct wayland_clipboard* clipboard; /* ../Wayland/wayland_clipboard.c: nullptr without one */
	ShadowPipewireAudio* audio;
	volatile LONG clients;
};

#endif /* FREERDP_SERVER_SHADOW_WLROOTS_SHADOW_H */
