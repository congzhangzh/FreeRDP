/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2026 Cong Zhang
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

#ifndef FREERDP_SERVER_SHADOW_MUTTER_SHADOW_H
#define FREERDP_SERVER_SHADOW_MUTTER_SHADOW_H

#include <freerdp/server/shadow.h>

#include "shadow_pipewire_audio.h"
#include "../shadow_lock.h"
#include "../SessionEnd/session_end.h"
#include "../SessionEnd/sharing_end.h"
#include <freerdp/codec/audio.h>

#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/stream.h>

#include <systemd/sd-bus.h>
#include <pipewire/pipewire.h>
#include <libei.h>

#define MUTTER_SHADOW_MAX_MONITORS 16
#define MUTTER_SHADOW_CONNECTOR_SIZE 64

typedef struct mutter_shadow_subsystem mutterShadowSubsystem;

typedef struct
{
	UINT64 at;
	uint64_t ping;
	BOOL ask; /* GNOME is still to be asked */
} mutterRelease;
typedef struct mutter_output mutterOutput;

/* A monitor the server records: the shared monitor, or one virtual monitor per client
 * monitor. Its stream is copied to its place (x, y) in the desktop, the shadow surface.
 * Only the subsystem thread uses it, but for mappingId (under eiLock). */
struct mutter_output
{
	mutterShadowSubsystem* mutter;
	UINT32 index;
	BOOL used;

	/* the screen cast stream on the session bus */
	char* streamPath;
	sd_bus_slot* streamAddedSlot;
	char* mappingId; /* ties the stream to its libei region */
	UINT32 nodeId;
	BOOL haveNode;
	BOOL streamGone; /* Mutter ended the stream (the monitor's layout changed) */
	UINT64 streamGoneAt;
	BOOL awaitNode; /* a stream recorded again waits for its PipeWire node */
	BOOL reconnect; /* that node is there: connect the PipeWire stream to it */

	/* PipeWire: width and height are the stream's */
	struct pw_stream* stream;
	struct spa_hook streamListener;
	UINT32 width;
	UINT32 height;
	UINT32 format; /* FreeRDP pixel format of the stream */
	BOOL haveFormat;
	BOOL fullPaint;
	/* connected again after its memory was given back: its first picture is still to come */
	BOOL returning;
	UINT64 streamingAt; /* the stream streams since then, 0: it doesn't */
	/* Mutter numbers each buffer it records a frame into (SPA_META_Header seq): a gap means
	 * frames recorded and lost before mutter_on_process, their damage with them */
	UINT64 lastSeq;
	BOOL haveSeq;
	BOOL gapPending; /* lost frames not repaired by a whole picture yet */
	UINT64 gapAt;    /* GetTickCount64 */
	UINT64 gapFrom;  /* the sequence numbers around the gap, for the log */
	UINT64 gapTo;
	UINT64 wholeFrameAt;       /* the last time a whole frame was asked for */
	UINT64 wholeFrameResumeAt; /* paused to ask for one: streams again then */
	BOOL wholeFrameWaits;      /* a whole frame waits for the mouse buttons to be up */

	/* its place in the desktop, and the size asked for a virtual monitor */
	INT32 x;
	INT32 y;
	BOOL primary;
	UINT32 wantWidth;
	UINT32 wantHeight;
	/* the client's desktop scale factor for its monitor, in percent (0: none sent) */
	UINT32 scaleFactor;
	/* its monitor in GNOME (Meta-<n>), and when it was made, to tell which one that is */
	char connector[MUTTER_SHADOW_CONNECTOR_SIZE];
	/* GNOME's own monitors (not virtual): the one it records, the subsystem's monitors[] and
	 * the subsystem's connectors[] index */
	UINT32 monitor;
	UINT64 createdSeq;

	/* the check for changes Mutter left out of its damage (mutter_repair_missed_damage) */
	BOOL damageMissSeen;
	UINT64 damageFrames;
	UINT64 damageTiles;
	UINT64 damageLogged;
};

struct mutter_shadow_subsystem
{
	rdpShadowSubsystem common;

	/* the session bus, and the remote desktop and screen cast sessions on it;
	 * used by the init and then only by the subsystem thread */
	sd_bus* bus;
	sd_bus_slot* streamAddedSlot;
	sd_bus_slot* closedSlot;
	sd_bus_slot* ownerSlot; /* GNOME Shell leaving the bus */
	char* rdSessionPath;
	char* scSessionPath;
	BOOL closed;
	BOOL shellGone;
	BOOL monitorGone; /* the shared monitor left the layout */
	BOOL closedLogged;
	char closedBy[64]; /* GNOME's own name on the bus, from its Closed */
	UINT64 closedAt;
	BOOL sharingClosed;        /* GNOME closed it and is still there, nor did the monitor go */
	sessionEndBus* sessionEnd; /* did its user log off? nullptr: can't be told */

	/* FREERDP_SHADOW_MUTTER_VIRTUAL=<w>x<h>: a monitor of its own for this server
	 * (RecordVirtual), for a session started without one (a headless GNOME),
	 * instead of a mirror of an existing monitor */
	BOOL virtualMonitor;
	UINT32 virtualWidth;
	UINT32 virtualHeight;

	/* the monitors as Mutter lays them out, and their connectors */
	char connectors[MUTTER_SHADOW_MAX_MONITORS][MUTTER_SHADOW_CONNECTOR_SIZE];

	/* PipeWire, only in the subsystem thread once started: the outputs' streams.
	 * width and height are the desktop's, the box around the outputs, which the
	 * surface follows */
	struct pw_loop* loop;
	struct pw_context* context;
	struct pw_core* core;
	struct spa_hook coreListener;
	struct pw_registry* registry; /* tells when Mutter's node goes away */
	struct spa_hook registryListener;
	mutterOutput outputs[MUTTER_SHADOW_MAX_MONITORS];
	UINT32 outputCount;
	UINT64 outputSeq;
	/* GNOME gets the client's layout (DisplayConfig.ApplyMonitorsConfig) once every output
	 * has its stream; not when GNOME has monitors of its own, which a layout without them
	 * would turn off */
	BOOL layoutPending;
	UINT64 layoutAt;
	/* the client layouts the subsystem thread took (mutter_virtual_follow_client waits for its
	 * own) */
	volatile LONG layoutsTaken;
	/* the virtual monitors the session has (the subsystem thread counts them for the client
	 * threads, mutter_virtual_follow_client) */
	volatile LONG outputsInUse;
	/* a client with fewer monitors than the session leaves them all alive: GNOME gives a new
	 * virtual monitor a new serial, so the windows of one that went away never go back to it
	 * (FREERDP_SHADOW_MUTTER_KEEP_MONITORS, on unless "0") */
	BOOL keepMonitors;
	/* a client's monitors were in this GNOME session before, or are there (the file of the last
	 * layout counts): GNOME starts with one monitor of the default size, which is nobody's */
	volatile LONG hadClient;
	/* the GNOME Shell this server shares (its bus name and process): the last client's layout
	 * is taken back only in the same GNOME session (mutter_layout_load) */
	char shell[96];
	BOOL foreignKnown;
	UINT32 foreignCount;
	char foreign[MUTTER_SHADOW_MAX_MONITORS][MUTTER_SHADOW_CONNECTOR_SIZE];
	UINT32 width;
	UINT32 height;
	BOOL started; /* the remote desktop session */

	/* the check for changes Mutter left out of its damage (mutter_repair_missed_damage) */
	BOOL damageCheck;

	/* The next frame's changes are staged here while the clients encode the surface
	 * (mutter_on_process), then only those rectangles (backPending) are copied into the surface:
	 * the surface stays the one picture. The subsystem thread's alone, the surface's size. */
	BYTE* back;
	UINT32 backWidth;
	UINT32 backHeight;
	UINT32 backScanline;
	REGION16 backPending;

	/* libei, under eiLock: the client threads post input, the subsystem
	 * thread reads its events */
	CRITICAL_SECTION eiLock;
	struct ei* ei;
	struct ei_device* keyboard;
	struct ei_device* pointer;
	BOOL keyboardReady;
	BOOL pointerReady;
	/* the buttons pressed on pointer and not released, bit (BTN_x - BTN_LEFT): Mutter drops a
	 * device on each monitor change, and a button the old one held stays down in GNOME */
	uint32_t pointerButtons;
	uint32_t buttonsLate; /* of these, released by the client while the pointer was paused */
	/* the same for the keys pressed on keyboard, one bit for each evdev code */
	BYTE keysDown[(KEY_MAX + 8) / 8];
	BYTE keysLate[(KEY_MAX + 8) / 8];
	/* only a new connection makes GNOME let go of what is held: the subsystem thread makes it */
	BOOL inputRenew;
	UINT64 inputRenewUntil; /* a press waits for it until then at most, 0 for no */
	/* a client's Synchronize that came while the keyboard could not take it */
	BOOL syncPending;
	UINT32 syncFlags;
	/* Mutter is replacing the pointer: the clients' mouse waits until then at most, 0 for no */
	UINT64 pointerReplaceUntil;
	/* this Mutter does replace it when the stream streams again: the wait ends with the new one */
	BOOL pointerReplaces;
	/* the streams come back after their memory was given back, and GNOME replaces the pointer for
	 * it: the clients' mouse waits until then at most, 0 for no (mutter_memory_returned) */
	UINT64 returnUntil;
	/* nobody is connected, and the picture's memory is given back (mutter_memory_free) */
	BOOL memoryFree;
	/* it soon will: only a press of a button waits */
	UINT64 pointerPressUntil;
	/* the last releases sent to keyboard and to pointer, 0 once GNOME confirmed them: until then
	 * they may still go to a device that Mutter has replaced meanwhile, and are lost there */
	mutterRelease keyRelease;
	mutterRelease buttonRelease;
	uint32_t sequence;
	uint32_t lockedMods;
	BOOL lockedModsKnown;
	UINT64 pointerInput; /* when a client last moved the pointer */

	/* GNOME may close the libei connection with the session going on (a pointer it could not
	 * add): the subsystem thread connects again (mutter_input_check). */
	BOOL inputGone;         /* under eiLock: libei said it is disconnected */
	BOOL inputOff;          /* this GNOME has no ConnectToEIS */
	UINT64 inputLostAt;     /* 0 with input working */
	UINT64 inputRetryAt;    /* the next connect */
	UINT64 inputConnectAt;  /* the last one */
	UINT32 inputRetryDelay; /* ms, longer with each failure */
	LONG inputTold;         /* the clients were told that they can only watch */

	/* the cursor the clients draw: its last shape and position */
	UINT32 cursorHash;
	BOOL cursorKnown;
	BOOL cursorResend;
	BYTE* cursorPixels; /* the last shape, RGBA: Mutter only sends a shape when it changes */
	UINT32 cursorWidth;
	UINT32 cursorHeight;
	UINT32 cursorXHot;
	UINT32 cursorYHot;
	INT32 cursorX;
	INT32 cursorY;

	ShadowPipewireAudio* audio; /* nullptr without PipeWire */

	/* clipboard: D-Bus on the subsystem thread; an application may stall the pipes
	 * of a transfer, so the data moves on a thread of its own */
	BOOL clipboardEnabled;
	sd_bus_slot* selectionOwnerSlot;
	sd_bus_slot* selectionTransferSlot;
	wMessageQueue* clipboardJobs;
	wArrayList* clipboardPipes;
	HANDLE clipboardThread;

	/* the clients connected */
	volatile LONG clients;
	/* subsystem thread: nobody is connected since then, 0: somebody is */
	UINT64 idleSince;
	/* subsystem thread: a client asked for the picture while its memory was given back or came
	 * again: the new picture answers it (mutter_shadow_refresh) */
	BOOL refreshWaits;

	/* the client whose login PAM just took as the session's own user (mutter_shadow_client_connect
	 * takes it), only ever compared */
	void* volatile pamClient;
	/* subsystem thread: a real screen (no monitor of its own) that a client's login unlocked, or
	 * that an automatic reconnect left locked; it is locked again when the last client goes
	 * (mutter_relock_screen) */
	BOOL unlockedByLogin;
	/* subsystem thread: GNOME answers, and brings its lock screen up, in its own time; nothing
	 * waits for it */
	sd_bus_slot* lockSlot;       /* mutter_on_lock_changed */
	sd_bus_slot* unlockSlot;     /* a login's question whether the session is locked */
	sd_bus_slot* relockSlot;     /* the same question of the lock behind the last client */
	sd_bus_slot* tellSlot;       /* the last Lock or SetActive(false) (mutter_on_tell_answer) */
	BOOL toldLock;               /* it was Lock */
	UINT64 lockAskedAt;          /* a Lock was sent then, and it does not show yet; 0: none */
	BOOL unlockAfterLock;        /* a client logged in meanwhile: its unlock follows the lock */
	BOOL unlockCameBack;         /* that client's, or the question's, is an automatic reconnect */
	SHADOW_LOCK_OWNER lockOwner; /* whose lock the session has */
	/* subsystem thread: said once that this GNOME cannot lock (no screen shield: no GDM) */
	BOOL noShieldSaid;

	HANDLE thread;
	HANDLE stopEvent;
};

#endif /* FREERDP_SERVER_SHADOW_MUTTER_SHADOW_H */
