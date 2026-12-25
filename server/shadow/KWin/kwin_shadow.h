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

#ifndef FREERDP_SERVER_SHADOW_KWIN_SHADOW_H
#define FREERDP_SERVER_SHADOW_KWIN_SHADOW_H

#include <freerdp/server/shadow.h>

#include <winpr/synch.h>

#include <freerdp/codec/region.h>

#include <pipewire/pipewire.h>

#include <libei.h>
#include <systemd/sd-bus.h>

#include "../PipeWire/shadow_pipewire_audio.h"
#include "../shadow_lock.h"
#include "../SessionEnd/session_end.h"

typedef struct kwin_shadow_subsystem kwinShadowSubsystem;

#define KWIN_SHADOW_MAX_OUTPUTS 16

/* An output shared: KWin's own (outputs[0], the client's primary monitor), or one KWin made for
 * another monitor of the client (zkde_screencast_unstable_v1.stream_virtual_output); each cast to
 * a PipeWire stream of its own, copied to its place in the desktop. In a session of the user's own
 * (MIRROR) every output KWin has, the primary first, each at its place in KWin's layout. */
typedef struct
{
	kwinShadowSubsystem* kwin;
	UINT32 index;
	BOOL used;
	char name[32]; /* an output KWin made: the name it was made with (KWin's: Virtual-<name>) */
	struct zkde_screencast_stream_unstable_v1* stream;
	UINT32 nodeId;
	BOOL haveNode;
	BOOL streamFailed;
	struct pw_stream* pwStream;
	struct spa_hook streamListener;
	INT32 x; /* its place in the desktop (and in KWin's space, once KWin has the layout) */
	INT32 y;
	UINT32 width; /* the stream's size */
	UINT32 height;
	UINT32 wantWidth; /* the client's monitor's size */
	UINT32 wantHeight;
	BOOL primary;
	UINT32 format;
	BOOL haveFormat;
	BOOL fullPaint;
	UINT32 wlIndex; /* MIRROR: its wl_output, kwin->wlOutputs[wlIndex]; UINT32_MAX: gone */
} kwinOutput;

/* the login session KWin runs in (kwin_session_open) */
typedef struct
{
	sd_bus* bus;
	char path[256]; /* the session's object */
	BOOL ofItsUser; /* KWin is in no session: its user's display session, as KDE takes it */
} kwinSession;

/* MIRROR: a wl_output KWin announced; a free entry has no output, entries stay where they are
 * (the listener's data points into them) */
typedef struct
{
	kwinShadowSubsystem* kwin;
	struct wl_output* output;
	uint32_t global;
	char name[64];
	INT32 x; /* its place in KWin's layout (wl_output.geometry) */
	INT32 y;
	INT32 modeWidth; /* its current mode, pixels before the transform; 0: not known */
	INT32 modeHeight;
	INT32 transform;
	INT32 scale; /* wl_output's, a whole number */
} kwinWlOutput;

/* MIRROR: a monitor of the desktop in KWin's layout, for the pointer: its pixels in the desktop
 * and where they are in KWin's logical space */
typedef struct
{
	INT32 x;
	INT32 y;
	UINT32 width;
	UINT32 height;
	double logicalX;
	double logicalY;
	double scale;
} kwinPlace;

#define KWIN_SHADOW_MAX_MODES 64
#define KWIN_SHADOW_MAX_DEVICES 16

/* a mode of the output shared, as KWin announces it */
typedef struct
{
	struct kde_output_device_mode_v2* mode;
	UINT32 width;
	UINT32 height;
} kwinMode;

struct kwin_shadow_subsystem
{
	rdpShadowSubsystem common;

	HANDLE thread;
	HANDLE stopEvent;

	/* KWin: one Wayland connection, read only by the subsystem thread */
	struct wl_display* display;
	struct wl_registry* registry;
	struct wl_output* output; /* the output cast: the first one KWin announces */
	struct zkde_screencast_unstable_v1* screencast;
	UINT32 screencastOffered;               /* versions KWin offers, 0 for none: for the log */
	struct org_kde_kwin_dpms_manager* dpms; /* switches the screens on (kwin_wake_screens) */

	/* input through libei: under inputLock, the clients' threads send it */
	CRITICAL_SECTION inputLock;
	struct ei* ei;
	struct ei_device* keyboard;
	struct ei_device* pointer;
	BOOL keyboardReady;
	BOOL pointerReady;
	uint32_t sequence;
	UINT32 lockedMods; /* xkb modifier bits KWin holds locked */
	BOOL lockedModsKnown;
	UINT64 pointerInput; /* when a client last moved the pointer */
	BOOL inputGone;      /* libei said it is disconnected */
	/* the subsystem thread's: the connection made again (kwin_input_check) */
	sd_bus* bus;            /* KWin ends the input when this connection goes */
	volatile LONG inputOff; /* this KWin has no input through libei */
	volatile LONG inputTold;
	UINT64 inputLostAt;    /* 0: the input works */
	UINT64 inputUnknownAt; /* KWin does not offer it, since when */
	UINT64 inputConnectAt;
	UINT64 inputRetryAt;
	UINT32 inputRetryDelay;

	/* the output's size (kde_output_device_v2, kde_output_management_v2): subsystem thread only */
	struct kde_output_device_registry_v2* deviceRegistry;
	struct kde_output_management_v2* management;
	struct kde_output_device_v2* devices[KWIN_SHADOW_MAX_DEVICES]; /* all KWin announced */
	char deviceNames[KWIN_SHADOW_MAX_DEVICES][64];                 /* their names */
	UINT32 deviceCount;
	struct kde_output_device_v2* device;   /* the output shared: the first one enabled */
	BOOL deviceEnabled;                    /* of the device being described */
	kwinMode modes[KWIN_SHADOW_MAX_MODES]; /* the shared output's */
	UINT32 modeCount;
	struct kde_output_device_mode_v2* currentMode;
	struct kde_mode_list_v2* modeList; /* the custom modes sent, kept until applied */
	UINT32 outputWidth;                /* the shared output's current mode, 0: not known yet */
	UINT32 outputHeight;
	UINT32 wantWidth; /* a custom mode asked for, not announced yet; 0: none */
	UINT32 wantHeight;
	UINT32 deviceRegistryOffered;
	UINT32 managementOffered;
	/* FREERDP_SHADOW_HEADLESS=1: a headless session of the session manager, whose outputs follow
	 * the clients; else the user's own session, shared as it is (MIRROR) */
	BOOL headless;
	BOOL mirrorStarted;  /* MIRROR: the outputs are streamed: changes of the user's follow */
	BOOL mirrorStale;    /* MIRROR: an output changed: followed once KWin said everything */
	BOOL mirrorLogged;   /* a client's size or layout was left alone, once said */
	pid_t compositorPid; /* KWin's, or its wrapper's: names the login session; 0: not known */
	/* the client whose login PAM just took as the session's own user (kwin_shadow_client_connect
	 * takes it), only ever compared */
	void* volatile pamClient;
	CRITICAL_SECTION sessionLock; /* the clients' threads read and change the session's lock */
	/* MIRROR, under sessionLock: the user's session was locked when the first client came, or a
	 * login unlocked it: it is locked again when the last one leaves (kwin_session_relock) */
	BOOL relockOnLeave;
	BOOL unlockUnseen; /* under sessionLock: an Unlock was sent, and nothing showed it yet */
	/* under sessionLock: who locked the session. While it is this server, the connection that
	 * hears the lock's changes stays open (kwin_session_relock); they wait in it until the next
	 * login asks (kwin_session_hear) */
	SHADOW_LOCK_OWNER lockOwner;
	kwinSession lockSession;
	kwinWlOutput wlOutputs[KWIN_SHADOW_MAX_OUTPUTS];
	UINT32 devicePriorities[KWIN_SHADOW_MAX_DEVICES]; /* of devices[]: 1 the primary, 0 not known */
	double deviceScales[KWIN_SHADOW_MAX_DEVICES];     /* of devices[]: 0 not known */
	kwinPlace places[KWIN_SHADOW_MAX_OUTPUTS];        /* MIRROR, under inputLock */
	UINT32 placeCount;
	/* the newest client decides the size (as Mutter's), only ever compared */
	void* volatile sizeClient;
	kwinOutput outputs[KWIN_SHADOW_MAX_OUTPUTS];
	UINT32 outputCount; /* outputs[0] .. [outputCount - 1] are used */
	UINT32 outputsMade; /* names the outputs KWin makes: freerdp-<n> */
	UINT32 layoutState; /* 0: the outputs' places not sent to KWin yet, 1: sent, 2: applied */
	volatile LONG layoutsTaken; /* the client layouts the subsystem thread took */
	BOOL closed; /* KWin closed the shared output's stream, or the connection broke */
	BOOL closedLogged;
	sessionEndBus* sessionEnd; /* did its user log off? nullptr: can't be told */

	/* PipeWire: the frames */
	struct pw_loop* loop;
	struct pw_context* context;
	struct pw_core* core;
	struct spa_hook coreListener;
	UINT32 width; /* the desktop's size: the box around the outputs with a picture */
	UINT32 height;

	/* the next frame, staged while the clients encode the surface (as Mutter's) */
	BYTE* back;
	UINT32 backWidth;
	UINT32 backHeight;
	UINT32 backScanline;
	REGION16 backPending;

	/* the cursor: KWin sends it as buffer metadata */
	BOOL cursorKnown;
	BOOL cursorResend;
	UINT32 cursorHash;
	INT32 cursorX;
	INT32 cursorY;
	BYTE* cursorPixels;
	UINT32 cursorWidth;
	UINT32 cursorHeight;
	UINT32 cursorXHot;
	UINT32 cursorYHot;

	struct wayland_clipboard* clipboard; /* ../Wayland/wayland_clipboard.c: nullptr without one */
	ShadowPipewireAudio* audio;
	volatile LONG clients;
};

#endif /* FREERDP_SERVER_SHADOW_KWIN_SHADOW_H */
