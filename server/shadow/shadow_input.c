/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#include <winpr/assert.h>
#include <freerdp/config.h>

#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/log.h>
#include "shadow.h"
#include "shadow_autodetect.h"
#include "shadow_held.h"
#include "shadow_input.h"
#if defined(WITH_SHADOW_SESMAN_LIFE)
#include "shadow_sesman_life.h"
#endif

#define TAG SERVER_TAG("shadow.input")

/* A key in rdpShadowClient::keysDown: the scan code with its extended flags */
#define KEY_INDEX_EXTENDED 0x100
#define KEY_INDEX_EXTENDED1 0x200
#define KEY_INDEX_COUNT 0x400

/* a question to the client this often while a key that repeats is down: with SHADOW_HELD_LIMIT_MS
 * and SHADOW_HELD_LOOK_MS a key goes up 400 ms after the line hung, before GNOME repeats it */
#define INPUT_WATCH_ASK_MS 50

struct rdp_shadow_input_watch
{
	/* Held around a decision about a key and what the desktop is told of it, so that the watcher's
	 * release and the client's own can't cross. rdpShadowServer::lock and the desktop's own lock
	 * for its input are taken inside it. Never held while something is sent to the client. */
	CRITICAL_SECTION lock;
	shadowHeld held;
	BOOL canAsk; /* the client answers questions, and the link's lowest round trip */
	UINT32 rttMs;

	UINT64 askedMs; /* the client thread's */
	HANDLE thread;
	HANDLE wake; /* a key went down */
	HANDLE stop;
};
typedef struct rdp_shadow_input_watch shadowInputWatch;

static void shadow_input_lock(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	if (client->inputWatch)
		EnterCriticalSection(&client->inputWatch->lock);
}

static void shadow_input_unlock(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	if (client->inputWatch)
		LeaveCriticalSection(&client->inputWatch->lock);
}

WINPR_ATTR_NODISCARD
static size_t shadow_input_key_index(UINT16 flags, UINT8 code)
{
	size_t index = code;
	if (flags & KBD_FLAGS_EXTENDED)
		index |= KEY_INDEX_EXTENDED;
	if (flags & KBD_FLAGS_EXTENDED1)
		index |= KEY_INDEX_EXTENDED1;
	return index;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_input_key_is_down(const rdpShadowClient* client, size_t index)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(index < KEY_INDEX_COUNT);
	return (client->keysDown[index / 8] & (1u << (index % 8))) != 0;
}

/* rdpShadowServer::keysHeld counts the clients holding each key, so that no client thread needs
 * to walk server->clients: a capture thread may hold that list's lock while it waits for the
 * client thread to take a frame. Guarded by server->lock, which nothing else takes. */

/* Marks the key as pressed or released by this client. */
static void shadow_input_key_mark(rdpShadowClient* client, size_t index, BOOL down)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(index < KEY_INDEX_COUNT);
	rdpShadowServer* server = client->server;
	WINPR_ASSERT(server);

	const BYTE bit = (BYTE)(1u << (index % 8));

	EnterCriticalSection(&server->lock);
	if (down && !shadow_input_key_is_down(client, index))
	{
		client->keysDown[index / 8] |= bit;
		server->keysHeld[index]++;
	}
	else if (!down && shadow_input_key_is_down(client, index))
	{
		client->keysDown[index / 8] &= (BYTE)~bit;
		WINPR_ASSERT(server->keysHeld[index] > 0);
		server->keysHeld[index]--;
	}
	LeaveCriticalSection(&server->lock);
}

/* Marks the key as released by this client and returns whether another client sharing the
 * desktop still holds it, in one step under the lock. */
WINPR_ATTR_NODISCARD
static BOOL shadow_input_key_release(rdpShadowClient* client, size_t index)
{
	WINPR_ASSERT(client);
	rdpShadowServer* server = client->server;
	WINPR_ASSERT(server);

	EnterCriticalSection(&server->lock);
	shadow_input_key_mark(client, index, FALSE);
	const BOOL held = server->keysHeld[index] > 0;
	LeaveCriticalSection(&server->lock);
	return held;
}

/* the key goes up on the desktop */
WINPR_ATTR_NODISCARD
static BOOL shadow_input_release_key(rdpShadowClient* client, size_t index)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	rdpShadowSubsystem* subsystem = client->server->subsystem;
	WINPR_ASSERT(subsystem);

	if (!shadow_input_key_is_down(client, index))
		return TRUE;
	/* another client sharing the desktop still holds it: it stays down for that one */
	if (shadow_input_key_release(client, index))
		return TRUE;

	UINT16 flags = KBD_FLAGS_RELEASE;
	if (index & KEY_INDEX_EXTENDED)
		flags |= KBD_FLAGS_EXTENDED;
	if (index & KEY_INDEX_EXTENDED1)
		flags |= KBD_FLAGS_EXTENDED1;
	const UINT8 code = (UINT8)(index & 0xFF);

	WLog_DBG(TAG, "releasing key 0x%02" PRIx8 " flags=0x%04" PRIx16 " the client left down", code,
	         flags);
	if (IFCALLRESULT(TRUE, subsystem->KeyboardEvent, subsystem, client, flags, code))
		return TRUE;
	WLog_WARN(TAG, "releasing key 0x%02" PRIx8 " flags=0x%04" PRIx16 " failed", code, flags);
	return FALSE;
}

BOOL shadow_input_release_keys(rdpShadowClient* client)
{
	BOOL rc = TRUE;
	shadow_input_lock(client);
	for (size_t index = 0; index < KEY_INDEX_COUNT; index++)
	{
		/* keep releasing the other keys, but report the failure */
		if (!shadow_input_release_key(client, index))
			rc = FALSE;
	}
	if (client->inputWatch)
		shadow_held_forget(&client->inputWatch->held);
	shadow_input_unlock(client);
	return rc;
}

/* the line hangs: the keys that repeat go up */
static void shadow_input_let_go(rdpShadowClient* client, shadowHeld* held, UINT32 limitMs)
{
	size_t count = 0;
	for (size_t key = shadow_held_next(held, 0); key < SHADOW_HELD_KEYS;
	     key = shadow_held_next(held, key + 1))
	{
		/* a failure is logged there */
		if (shadow_input_release_key(client, key))
			count++;
		shadow_held_let_go(held, key);
	}
	/* how many, never which ones */
	if (count > 0)
		WLog_INFO(TAG,
		          "the client's line is silent for %" PRIu32 " ms: %" PRIuz
		          " held key(s) released until it is back",
		          limitMs, count);
}

static void shadow_input_watch_look(rdpShadowClient* client, shadowInputWatch* watch)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(watch);

	shadowHeldSigns signs = WINPR_C_ARRAY_INIT;
	BOOL life = freerdp_get_life(&client->context, &signs.received, &signs.acked, &signs.waiting);
#if defined(WITH_SHADOW_SESMAN_LIFE)
	/* behind the session manager the connection is a Unix socket and says nothing */
	if (!life)
		life = shadow_sesman_life_get(client, &signs.received, &signs.acked, &signs.waiting);
#endif
	const UINT64 now = GetTickCount64();

	EnterCriticalSection(&watch->lock);
	signs.known = life && watch->canAsk;
	signs.rttMs = watch->rttMs;
	/* no input any more (the sharing was stopped, or the control is another one's): as before */
	if ((watch->held.downCount > 0) && client->mayInteract &&
	    shadow_held_look(&watch->held, now, &signs))
		shadow_input_let_go(client, &watch->held, shadow_held_limit(signs.rttMs));
	LeaveCriticalSection(&watch->lock);
}

static DWORD WINAPI shadow_input_watch_thread(LPVOID arg)
{
	rdpShadowClient* client = (rdpShadowClient*)arg;
	WINPR_ASSERT(client);
	shadowInputWatch* watch = client->inputWatch;
	WINPR_ASSERT(watch);
	HANDLE events[] = { watch->stop, watch->wake };

	while (TRUE)
	{
		EnterCriticalSection(&watch->lock);
		const BOOL down = watch->held.downCount > 0;
		/* under the lock that a press sets it under: none is missed */
		if (!down)
			(void)ResetEvent(watch->wake);
		LeaveCriticalSection(&watch->lock);

		const DWORD status =
		    down ? WaitForSingleObject(watch->stop, SHADOW_HELD_LOOK_MS)
		         : WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, INFINITE);
		if ((status == WAIT_OBJECT_0) || (status == WAIT_FAILED))
			break;
		if (down)
			shadow_input_watch_look(client, watch);
	}

	ExitThread(0);
	return 0;
}

static void shadow_input_watch_free(shadowInputWatch* watch)
{
	if (!watch)
		return;
	if (watch->wake)
		(void)CloseHandle(watch->wake);
	if (watch->stop)
		(void)CloseHandle(watch->stop);
	DeleteCriticalSection(&watch->lock);
	free(watch);
}

void shadow_input_watch_start(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(!client->inputWatch);

	shadowInputWatch* watch = calloc(1, sizeof(shadowInputWatch));
	if (!watch)
		return;
	if (!InitializeCriticalSectionAndSpinCount(&watch->lock, 4000))
	{
		free(watch);
		return;
	}
	watch->wake = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	watch->stop = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	/* the thread reads it; nobody else does yet: the client can't send input */
	client->inputWatch = watch;
	if (watch->wake && watch->stop)
		watch->thread = CreateThread(nullptr, 0, shadow_input_watch_thread, client, 0, nullptr);
	if (!watch->thread)
	{
		WLog_WARN(TAG, "the client's line is not watched: keys held while it hangs repeat");
		client->inputWatch = nullptr;
		shadow_input_watch_free(watch);
	}
}

void shadow_input_watch_stop(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	shadowInputWatch* watch = client->inputWatch;
	if (!watch)
		return;
	(void)SetEvent(watch->stop);
	(void)WaitForSingleObject(watch->thread, INFINITE);
	(void)CloseHandle(watch->thread);
	client->inputWatch = nullptr;
	shadow_input_watch_free(watch);
}

DWORD shadow_input_watch_timeout(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	shadowInputWatch* watch = client->inputWatch;
	if (!watch)
		return INFINITE;

	EnterCriticalSection(&watch->lock);
	const BOOL down = watch->held.downCount > 0;
	LeaveCriticalSection(&watch->lock);
	if (!down || !shadow_client_autodetect_can_ask(client))
		return INFINITE;
	const UINT64 now = GetTickCount64();
	const UINT64 due = watch->askedMs + INPUT_WATCH_ASK_MS;
	return (now >= due) ? 0 : (DWORD)(due - now);
}

BOOL shadow_input_watch_poll(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	shadowInputWatch* watch = client->inputWatch;
	if (!watch)
		return TRUE;

	const BOOL canAsk = shadow_client_autodetect_can_ask(client);
	const UINT32 rttMs = shadow_client_autodetect_base_rtt_ms(client);
	const UINT64 now = GetTickCount64();

	EnterCriticalSection(&watch->lock);
	watch->canAsk = canAsk;
	watch->rttMs = rttMs;
	const BOOL due =
	    canAsk && (watch->held.downCount > 0) && (now - watch->askedMs >= INPUT_WATCH_ASK_MS);
	const UINT32 number = due ? shadow_held_ask(&watch->held) : 0;
	LeaveCriticalSection(&watch->lock);
	if (!due)
		return TRUE;

	watch->askedMs = now;
	BOOL sent = FALSE;
	const BOOL rc = shadow_client_autodetect_ask(client, number, &sent);
	if ((number != 0) && !sent)
		shadow_input_no_answer(client, number);
	return rc;
}

void shadow_input_no_answer(rdpShadowClient* client, UINT32 number)
{
	WINPR_ASSERT(client);
	shadowInputWatch* watch = client->inputWatch;
	if (!watch)
		return;
	EnterCriticalSection(&watch->lock);
	shadow_held_not_asked(&watch->held, number);
	LeaveCriticalSection(&watch->lock);
}

void shadow_input_answer(rdpShadowClient* client, UINT32 number)
{
	WINPR_ASSERT(client);
	shadowInputWatch* watch = client->inputWatch;
	if (!watch)
		return;
	EnterCriticalSection(&watch->lock);
	shadow_held_answer(&watch->held, number);
	LeaveCriticalSection(&watch->lock);
}

#define BUTTON_COUNT 5
#define BUTTON_NONE BUTTON_COUNT

/* the button of a mouse event (0 left, 1 right, 2 middle), BUTTON_NONE for a move or a wheel */
WINPR_ATTR_NODISCARD
static size_t shadow_input_button_index(UINT16 flags)
{
	if (flags & (PTR_FLAGS_WHEEL | PTR_FLAGS_HWHEEL))
		return BUTTON_NONE;
	if (flags & PTR_FLAGS_BUTTON1)
		return 0;
	if (flags & PTR_FLAGS_BUTTON2)
		return 1;
	if (flags & PTR_FLAGS_BUTTON3)
		return 2;
	return BUTTON_NONE;
}

/* the button of an extended mouse event (3 and 4), BUTTON_NONE without one */
WINPR_ATTR_NODISCARD
static size_t shadow_input_xbutton_index(UINT16 flags)
{
	if (flags & PTR_XFLAGS_BUTTON1)
		return 3;
	if (flags & PTR_XFLAGS_BUTTON2)
		return 4;
	return BUTTON_NONE;
}

/* Marks the button as pressed or released by this client, as shadow_input_key_mark does keys. */
static void shadow_input_button_mark(rdpShadowClient* client, size_t index, BOOL down)
{
	WINPR_ASSERT(client);
	rdpShadowServer* server = client->server;
	WINPR_ASSERT(server);

	if (index >= BUTTON_COUNT)
		return;
	const BYTE bit = (BYTE)(1u << index);

	EnterCriticalSection(&server->lock);
	if (down && ((client->buttonsDown & bit) == 0))
	{
		client->buttonsDown |= bit;
		server->buttonsHeld[index]++;
	}
	else if (!down && ((client->buttonsDown & bit) != 0))
	{
		client->buttonsDown &= (BYTE)~bit;
		WINPR_ASSERT(server->buttonsHeld[index] > 0);
		server->buttonsHeld[index]--;
	}
	LeaveCriticalSection(&server->lock);
}

BOOL shadow_input_release_buttons(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpShadowServer* server = client->server;
	WINPR_ASSERT(server);
	rdpShadowSubsystem* subsystem = server->subsystem;
	WINPR_ASSERT(subsystem);

	static const UINT16 buttonFlags[BUTTON_COUNT] = { PTR_FLAGS_BUTTON1, PTR_FLAGS_BUTTON2,
		                                              PTR_FLAGS_BUTTON3, PTR_XFLAGS_BUTTON1,
		                                              PTR_XFLAGS_BUTTON2 };
	BOOL rc = TRUE;
	for (size_t index = 0; index < BUTTON_COUNT; index++)
	{
		const BYTE bit = (BYTE)(1u << index);

		EnterCriticalSection(&server->lock);
		const BOOL mine = (client->buttonsDown & bit) != 0;
		shadow_input_button_mark(client, index, FALSE);
		/* another client sharing the desktop still holds it: it stays down for that one */
		const BOOL held = server->buttonsHeld[index] > 0;
		LeaveCriticalSection(&server->lock);
		if (!mine || held)
			continue;

		/* a button-up at the client's last place: the flags without PTR_FLAGS_DOWN */
		const UINT16 flags = buttonFlags[index];
		WLog_DBG(TAG, "releasing mouse button %" PRIuz " the client left down", index);
		const BOOL released = (index < 3)
		                          ? IFCALLRESULT(TRUE, subsystem->MouseEvent, subsystem, client,
		                                         flags, client->pointerX, client->pointerY)
		                          : IFCALLRESULT(TRUE, subsystem->ExtendedMouseEvent, subsystem,
		                                         client, flags, client->pointerX, client->pointerY);
		if (!released)
		{
			WLog_WARN(TAG, "releasing mouse button %" PRIuz " failed", index);
			rc = FALSE;
		}
	}
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_input_synchronize_event(rdpInput* input, UINT32 flags)
{
	WINPR_ASSERT(input);
	rdpShadowClient* client = (rdpShadowClient*)input->context;
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	rdpShadowSubsystem* subsystem = client->server->subsystem;
	WINPR_ASSERT(subsystem);

	WLog_DBG(TAG, "[%s] flags=0x%04" PRIx16, client->mayInteract ? "use" : "discard", flags);
	if (!client->mayInteract)
		return TRUE;

	/* the client starts its keyboard state over (it sends this when it gets the focus back):
	 * what it held before is up now */
	const BOOL released = shadow_input_release_keys(client);
	const BOOL synced = IFCALLRESULT(TRUE, subsystem->SynchronizeEvent, subsystem, client, flags);
	return released && synced;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_input_keyboard_event(rdpInput* input, UINT16 flags, UINT8 code)
{
	WINPR_ASSERT(input);
	rdpShadowClient* client = (rdpShadowClient*)input->context;
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	rdpShadowSubsystem* subsystem = client->server->subsystem;
	WINPR_ASSERT(subsystem);

	WLog_DBG(TAG, "[%s] flags=0x%04" PRIx16, client->mayInteract ? "use" : "discard", flags);
	if (!client->mayInteract)
		return TRUE;

	const size_t index = shadow_input_key_index(flags, code);
	const BOOL down = (flags & KBD_FLAGS_RELEASE) == 0;
	shadowInputWatch* watch = client->inputWatch;

	shadow_input_lock(client);
	BOOL due = TRUE;
	if (watch)
	{
		due = down ? shadow_held_press(&watch->held, index)
		           : shadow_held_release(&watch->held, index);
		if (watch->held.downCount > 0)
			(void)SetEvent(watch->wake);
	}
	/* else the key is up on the desktop already, and stays so */
	BOOL rc = TRUE;
	if (due)
	{
		rc = IFCALLRESULT(TRUE, subsystem->KeyboardEvent, subsystem, client, flags, code);
		if (rc)
			shadow_input_key_mark(client, index, down);
	}
	shadow_input_unlock(client);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_input_unicode_keyboard_event(rdpInput* input, UINT16 flags, UINT16 code)
{
	WINPR_ASSERT(input);
	rdpShadowClient* client = (rdpShadowClient*)input->context;
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	rdpShadowSubsystem* subsystem = client->server->subsystem;
	WINPR_ASSERT(subsystem);

	WLog_DBG(TAG, "[%s] flags=0x%04" PRIx16, client->mayInteract ? "use" : "discard", flags);
	if (!client->mayInteract)
		return TRUE;

	return IFCALLRESULT(TRUE, subsystem->UnicodeKeyboardEvent, subsystem, client, flags, code);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_input_mouse_event(rdpInput* input, UINT16 flags, UINT16 x, UINT16 y)
{
	WINPR_ASSERT(input);
	rdpShadowClient* client = (rdpShadowClient*)input->context;
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	rdpShadowSubsystem* subsystem = client->server->subsystem;
	WINPR_ASSERT(subsystem);

	if (client->server->shareSubRect)
	{
		x += client->server->subRect.left;
		y += client->server->subRect.top;
	}

	if ((flags & (PTR_FLAGS_WHEEL | PTR_FLAGS_HWHEEL | PTR_FLAGS_WHEEL_NEGATIVE)) == 0)
	{
		client->pointerX = x;
		client->pointerY = y;

		if ((client->pointerX == subsystem->pointerX) && (client->pointerY == subsystem->pointerY))
		{
			flags &= ~PTR_FLAGS_MOVE;

			if (!(flags & (PTR_FLAGS_BUTTON1 | PTR_FLAGS_BUTTON2 | PTR_FLAGS_BUTTON3)))
				return TRUE;
		}
	}

	WLog_DBG(TAG, "[%s] flags=0x%04" PRIx16 ", x=%" PRIu16 ", y=%" PRIu16,
	         client->mayInteract ? "use" : "discard", flags, x, y);
	if (!client->mayInteract)
		return TRUE;

	const BOOL rc = IFCALLRESULT(TRUE, subsystem->MouseEvent, subsystem, client, flags, x, y);
	if (rc)
		shadow_input_button_mark(client, shadow_input_button_index(flags),
		                         (flags & PTR_FLAGS_DOWN) != 0);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_input_rel_mouse_event(rdpInput* input, UINT16 flags, INT16 xDelta, INT16 yDelta)
{
	WINPR_ASSERT(input);

	rdpShadowClient* client = (rdpShadowClient*)input->context;
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);

	rdpShadowSubsystem* subsystem = client->server->subsystem;
	WINPR_ASSERT(subsystem);

	WLog_DBG(TAG, "[%s] flags=0x%04" PRIx16 ", x=%" PRId16 ", y=%" PRId16,
	         client->mayInteract ? "use" : "discard", flags, xDelta, yDelta);
	const uint16_t mask = PTR_FLAGS_MOVE | PTR_FLAGS_DOWN | PTR_FLAGS_BUTTON1 | PTR_FLAGS_BUTTON2 |
	                      PTR_FLAGS_BUTTON3 | PTR_XFLAGS_BUTTON1 | PTR_XFLAGS_BUTTON2;
	if ((flags & mask) != 0)
	{
		WLog_WARN(TAG, "Unknown flags 0x%04x", WINPR_CXX_COMPAT_CAST(unsigned, flags & ~mask));
	}
	if (!client->mayInteract)
		return TRUE;

	return IFCALLRESULT(TRUE, subsystem->RelMouseEvent, subsystem, client, flags, xDelta, yDelta);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_input_extended_mouse_event(rdpInput* input, UINT16 flags, UINT16 x, UINT16 y)
{
	WINPR_ASSERT(input);
	rdpShadowClient* client = (rdpShadowClient*)input->context;
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	rdpShadowSubsystem* subsystem = client->server->subsystem;
	WINPR_ASSERT(subsystem);

	if (client->server->shareSubRect)
	{
		x += client->server->subRect.left;
		y += client->server->subRect.top;
	}

	client->pointerX = x;
	client->pointerY = y;

	WLog_DBG(TAG, "[%s] flags=0x%04" PRIx16 ", x=%" PRIu16 ", y=%" PRIu16,
	         client->mayInteract ? "use" : "discard", flags, x, y);
	if (!client->mayInteract)
		return TRUE;

	const BOOL rc =
	    IFCALLRESULT(TRUE, subsystem->ExtendedMouseEvent, subsystem, client, flags, x, y);
	if (rc)
		shadow_input_button_mark(client, shadow_input_xbutton_index(flags),
		                         (flags & PTR_XFLAGS_DOWN) != 0);
	return rc;
}

void shadow_input_register_callbacks(rdpInput* input)
{
	WINPR_ASSERT(input);
	input->SynchronizeEvent = shadow_input_synchronize_event;
	input->KeyboardEvent = shadow_input_keyboard_event;
	input->UnicodeKeyboardEvent = shadow_input_unicode_keyboard_event;
	input->MouseEvent = shadow_input_mouse_event;
	input->ExtendedMouseEvent = shadow_input_extended_mouse_event;
	input->RelMouseEvent = shadow_input_rel_mouse_event;
}
