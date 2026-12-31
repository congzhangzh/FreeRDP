/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: waiting for a login without a desktop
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

#include <limits.h>
#include <string.h>
#include <unistd.h>

#include <winpr/assert.h>
#include <winpr/collections.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include <freerdp/constants.h>
#include <freerdp/log.h>

#include "shadow_door.h"
#include "shadow_subsystem.h"

#define TAG SERVER_TAG("shadow.door")

typedef enum
{
	DOOR_WAITS, /* for a login */
	DOOR_ASKED, /* the session manager starts the desktop */
	DOOR_OPEN,
	DOOR_ENDS
} DOOR_STATE;

struct rdp_shadow_door
{
	CRITICAL_SECTION lock; /* state, asked, ctl */
	DOOR_STATE state;
	UINT64 asked;    /* DOOR_ASKED: since when */
	int ctl;         /* the session manager's, -1: none (yet, or any more) */
	HANDLE ctlEvent; /* the server's thread only */
	HANDLE answered; /* set while nobody has to wait for an answer */
	UINT64 made;
	CRITICAL_SECTION login; /* one password check at a time */
	rdpShadowSubsystem* subsystem;
};

typedef struct
{
	rdpShadowSubsystem common;
	rdpShadowDoor* door;
} doorSubsystem;

/* ------------------------------------------------------------------------ */
/* the subsystem                                                            */
/* ------------------------------------------------------------------------ */

WINPR_ATTR_NODISCARD
static int door_subsystem_authenticate(rdpShadowSubsystem* subsystem,
                                       WINPR_ATTR_UNUSED rdpShadowClient* client, const char* user,
                                       WINPR_ATTR_UNUSED const char* domain, const char* password)
{
	rdpShadowDoor* door = ((doorSubsystem*)subsystem)->door;
	EnterCriticalSection(&door->login);
	const int rc = shadow_login_check(user, password);
	LeaveCriticalSection(&door->login);
	return rc;
}

/* what the clients see of this host, as the subsystems of a desktop say it */
WINPR_ATTR_NODISCARD
static int door_subsystem_init(rdpShadowSubsystem* subsystem)
{
	WINPR_ASSERT(subsystem->server);
	rdpSettings* settings = subsystem->server->settings;
	return (freerdp_settings_set_uint32(settings, FreeRDP_OsMajorType, OSMAJORTYPE_UNIX) &&
	        freerdp_settings_set_uint32(settings, FreeRDP_OsMinorType, OSMINORTYPE_NATIVE_WAYLAND))
	           ? 1
	           : -1;
}

WINPR_ATTR_NODISCARD
static int door_subsystem_nothing(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem)
{
	return 1;
}

static void door_subsystem_free(rdpShadowSubsystem* subsystem)
{
	free(subsystem);
}

rdpShadowSubsystem* shadow_door_subsystem(rdpShadowDoor* door)
{
	WINPR_ASSERT(door);
	return door->subsystem;
}

/* ------------------------------------------------------------------------ */
/* the door                                                                 */
/* ------------------------------------------------------------------------ */

/* the lock is held */
static void door_close_ctl(rdpShadowDoor* door)
{
	if (door->ctlEvent)
		(void)CloseHandle(door->ctlEvent);
	door->ctlEvent = nullptr;
	if (door->ctl >= 0)
		(void)close(door->ctl);
	door->ctl = -1;
}

void shadow_door_free(rdpShadowDoor* door)
{
	if (!door)
		return;
	shadow_subsystem_uninit(door->subsystem);
	shadow_subsystem_free(door->subsystem);
	door_close_ctl(door);
	if (door->answered)
		(void)CloseHandle(door->answered);
	DeleteCriticalSection(&door->login);
	DeleteCriticalSection(&door->lock);
	free(door);
}

rdpShadowDoor* shadow_door_new(void)
{
	rdpShadowDoor* door = calloc(1, sizeof(rdpShadowDoor));
	if (!door)
		return nullptr;
	door->ctl = -1;
	door->made = GetTickCount64();
	InitializeCriticalSection(&door->lock);
	InitializeCriticalSection(&door->login);
	door->answered = CreateEvent(nullptr, TRUE, FALSE, nullptr);

	doorSubsystem* subsystem = calloc(1, sizeof(doorSubsystem));
	if (subsystem)
	{
		subsystem->door = door;
		subsystem->common.ep.Init = door_subsystem_init;
		subsystem->common.ep.Uninit = door_subsystem_nothing;
		subsystem->common.ep.Start = door_subsystem_nothing;
		subsystem->common.ep.Stop = door_subsystem_nothing;
		subsystem->common.ep.Free = door_subsystem_free;
		subsystem->common.Authenticate = door_subsystem_authenticate;
		door->subsystem = &subsystem->common;
	}
	if (!door->answered || !door->subsystem)
	{
		shadow_door_free(door);
		return nullptr;
	}
	return door;
}

/* the lock is held: the ones who wait look again */
static void door_set_state(rdpShadowDoor* door, DOOR_STATE state)
{
	door->state = state;
	if (state == DOOR_ASKED)
		(void)ResetEvent(door->answered);
	else
		(void)SetEvent(door->answered);
}

void shadow_door_take(rdpShadowDoor* door, int ctl, BOOL serves)
{
	WINPR_ASSERT(door);
	EnterCriticalSection(&door->lock);
	const BOOL first = (door->ctl < 0) && (door->state == DOOR_WAITS);
	if (first && serves)
		door->ctlEvent = CreateFileDescriptorEvent(nullptr, FALSE, FALSE, ctl, WINPR_FD_READ);
	if (door->ctlEvent && first)
	{
		door->ctl = ctl;
		WLog_INFO(TAG, "waiting for a login; the desktop starts after it");
	}
	else
	{
		(void)close(ctl);
		if (first)
			door_set_state(door, DOOR_ENDS);
	}
	LeaveCriticalSection(&door->lock);
}

HANDLE shadow_door_event(rdpShadowDoor* door)
{
	WINPR_ASSERT(door);
	return door->ctlEvent;
}

SHADOW_DOOR_NEWS shadow_door_check(rdpShadowDoor* door, UINT64 now, SesmanDoorDesktop* desktop)
{
	WINPR_ASSERT(door);
	WINPR_ASSERT(desktop);
	SHADOW_DOOR_NEWS news = SHADOW_DOOR_NOTHING;

	EnterCriticalSection(&door->lock);
	if (door->state == DOOR_ENDS)
		news = SHADOW_DOOR_OVER;
	else if (door->state == DOOR_OPEN)
		news = SHADOW_DOOR_NOTHING;
	else if (door->ctl < 0)
	{
		if ((now >= door->made) && (now - door->made >= SHADOW_DOOR_SESMAN_MS))
			news = SHADOW_DOOR_OVER;
	}
	else if (WaitForSingleObject(door->ctlEvent, 0) == WAIT_OBJECT_0)
	{
		const int rc = sesman_door_receive(door->ctl, desktop);
		if (rc == 1)
		{
			/* nothing more is asked or told there */
			door_close_ctl(door);
			news = SHADOW_DOOR_GO;
		}
		else if (rc == 2)
			news = SHADOW_DOOR_LEAVE;
		else if (rc == 0)
		{
			WLog_WARN(TAG, "the session manager could not start the desktop");
			door_set_state(door, DOOR_WAITS);
		}
		else
			news = SHADOW_DOOR_OVER;
	}
	LeaveCriticalSection(&door->lock);
	return news;
}

void shadow_door_opened(rdpShadowDoor* door, BOOL opened)
{
	WINPR_ASSERT(door);
	EnterCriticalSection(&door->lock);
	door_close_ctl(door);
	door_set_state(door, opened ? DOOR_OPEN : DOOR_ENDS);
	LeaveCriticalSection(&door->lock);
}

BOOL shadow_door_is_replaced(const char* exe)
{
	static const char gone[] = " (deleted)"; /* the kernel's word, proc(5) */
	char path[PATH_MAX + sizeof(gone)] = WINPR_C_ARRAY_INIT;
	const ssize_t n = readlink(exe, path, sizeof(path) - 1);
	return (n >= (ssize_t)sizeof(gone)) &&
	       (strcmp(&path[n - (ssize_t)sizeof(gone) + 1], gone) == 0);
}

BOOL shadow_door_is_open(rdpShadowDoor* door)
{
	WINPR_ASSERT(door);
	EnterCriticalSection(&door->lock);
	const BOOL open = door->state == DOOR_OPEN;
	LeaveCriticalSection(&door->lock);
	return open;
}

BOOL shadow_door_lets_in(rdpShadowDoor* door, int authStatus)
{
	return shadow_door_is_open(door) || (authStatus >= 0);
}

BOOL shadow_door_has_room(rdpShadowDoor* door, size_t clients)
{
	return shadow_door_is_open(door) || (clients < SHADOW_DOOR_CLIENTS_MAX);
}

UINT64 shadow_door_login_by(rdpShadowDoor* door, UINT64 now)
{
	return shadow_door_is_open(door) ? 0 : (now + SHADOW_DOOR_LOGIN_MS);
}

SHADOW_DOOR_ANSWER shadow_door_wait(rdpShadowDoor* door, HANDLE stop, UINT32 ms)
{
	WINPR_ASSERT(door);
	const UINT64 start = GetTickCount64();
	BOOL asked = FALSE;

	while (TRUE)
	{
		const UINT64 now = GetTickCount64();
		const UINT64 waited = now - start;
		EnterCriticalSection(&door->lock);
		if ((door->state == DOOR_WAITS) && !asked)
		{
			/* the first after a login; whoever comes while the desktop starts waits with it */
			asked = TRUE;
			if ((door->ctl >= 0) && sesman_door_ask(door->ctl))
			{
				door->asked = now;
				door_set_state(door, DOOR_ASKED);
				WLog_INFO(TAG, "a client logged in: asking the session manager for the desktop");
			}
		}
		else if (door->state == DOOR_ASKED)
			asked = TRUE;
		const DOOR_STATE state = door->state;
		if ((state == DOOR_ASKED) && (waited >= ms) && (now - door->asked >= ms))
			door_set_state(door, DOOR_WAITS); /* no answer: the next login asks again */
		LeaveCriticalSection(&door->lock);

		if (state == DOOR_OPEN)
			return SHADOW_DOOR_OPEN;
		if (state == DOOR_ENDS)
			return SHADOW_DOOR_ENDS;
		if ((state == DOOR_WAITS) || (waited >= ms))
			return SHADOW_DOOR_NO_DESKTOP;

		HANDLE events[] = { stop, door->answered };
		const DWORD status =
		    WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, (DWORD)(ms - waited));
		if ((status == WAIT_OBJECT_0) || (status == WAIT_FAILED))
			return SHADOW_DOOR_ENDS;
	}
}
