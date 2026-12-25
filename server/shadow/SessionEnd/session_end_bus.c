/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow Server: what GNOME and KDE say on D-Bus when their session ends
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

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <time.h>

#include <systemd/sd-bus.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/log.h>
#include <freerdp/types.h>

#include "session_end.h"

#define TAG SERVER_TAG("shadow.session_end")

#define GNOME_MANAGER "org.gnome.SessionManager"
#define GNOME_DESKTOP "org.gnome.Mutter.RemoteDesktop"
#define KDE_MANAGER "org.kde.ksmserver"
#define KDE_DESKTOP "org.kde.KWin"
/* there from the user's choice until the logout, the restart or the power-off is through */
#define KDE_SHUTDOWN "org.kde.Shutdown"

/* for each question at the server's end: its clients wait for the answer */
#define SESSION_END_CALL_USEC (300ull * 1000ull)

struct session_end_bus
{
	SESSION_END_DESKTOP desktop;
	SESSION_END end;
	CRITICAL_SECTION lock;
	sd_bus* bus;

	/* session_end_bus_watch() */
	HANDLE thread;
	HANDLE stop;
	sessionEndCallback ends;
	void* context;
};

/* GNOME: org.gnome.SessionManager.SessionOver */
WINPR_ATTR_NODISCARD
static int session_end_on_over(WINPR_ATTR_UNUSED sd_bus_message* msg, void* data,
                               WINPR_ATTR_UNUSED sd_bus_error* err)
{
	sessionEndBus* bus = (sessionEndBus*)data;
	WINPR_ASSERT(bus);
	session_end_heard_over(&bus->end, GetTickCount64());
	return 0;
}

/* GNOME: the answer to "Log Out?", "Restart?", "Power Off?" */
WINPR_ATTR_NODISCARD
static int session_end_on_answer(sd_bus_message* msg, void* data,
                                 WINPR_ATTR_UNUSED sd_bus_error* err)
{
	sessionEndBus* bus = (sessionEndBus*)data;
	WINPR_ASSERT(bus);
	const char* member = sd_bus_message_get_member(msg);
	if (!member)
		return 0;
	if ((strcmp(member, "ConfirmedReboot") == 0) || (strcmp(member, "ConfirmedShutdown") == 0))
		session_end_heard_restart(&bus->end, TRUE);
	else if ((strcmp(member, "ConfirmedLogout") == 0) || (strcmp(member, "Canceled") == 0))
		session_end_heard_restart(&bus->end, FALSE);
	return 0;
}

WINPR_ATTR_NODISCARD
static int session_end_on_owner(sd_bus_message* msg, void* data,
                                WINPR_ATTR_UNUSED sd_bus_error* err)
{
	sessionEndBus* bus = (sessionEndBus*)data;
	WINPR_ASSERT(bus);

	const char* name = nullptr;
	const char* oldOwner = nullptr;
	const char* newOwner = nullptr;
	if ((sd_bus_message_read(msg, "sss", &name, &oldOwner, &newOwner) < 0) || !name || !newOwner)
		return 0;

	/* the desktop, or the part that ends the session, is (back) there: what was heard belongs to
	 * the one before */
	if (newOwner[0] != '\0')
		session_end_reset(&bus->end);
	else if ((strcmp(name, KDE_DESKTOP) == 0) || (strcmp(name, GNOME_DESKTOP) == 0))
		session_end_heard_gone(&bus->end, GetTickCount64());
	/* KDE has no word of its own: at a logout ksmserver ends first, then KWin; in a crash of KWin
	 * it is still there. GNOME's has one (SessionOver), its end alone says nothing */
	else if (strcmp(name, KDE_MANAGER) == 0)
		session_end_heard_over(&bus->end, GetTickCount64());
	return 0;
}

WINPR_ATTR_NODISCARD
static BOOL session_end_watch_name(sessionEndBus* bus, const char* name)
{
	char match[256] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(match, sizeof(match),
	                "type='signal',sender='org.freedesktop.DBus',"
	                "path='/org/freedesktop/DBus',interface='org.freedesktop.DBus',"
	                "member='NameOwnerChanged',arg0='%s'",
	                name);
	return sd_bus_add_match(bus->bus, nullptr, match, session_end_on_owner, bus) >= 0;
}

WINPR_ATTR_NODISCARD
static BOOL session_end_watch(sessionEndBus* bus)
{
	if (bus->desktop == SESSION_END_KDE)
		return session_end_watch_name(bus, KDE_DESKTOP) && session_end_watch_name(bus, KDE_MANAGER);

	return session_end_watch_name(bus, GNOME_DESKTOP) &&
	       session_end_watch_name(bus, GNOME_MANAGER) &&
	       (sd_bus_match_signal(bus->bus, nullptr, GNOME_MANAGER, "/org/gnome/SessionManager",
	                            GNOME_MANAGER, "SessionOver", session_end_on_over, bus) >= 0) &&
	       (sd_bus_match_signal(
	            bus->bus, nullptr, nullptr, "/org/gnome/SessionManager/EndSessionDialog",
	            GNOME_MANAGER ".EndSessionDialog", nullptr, session_end_on_answer, bus) >= 0);
}

sessionEndBus* session_end_bus_new(SESSION_END_DESKTOP desktop)
{
	sessionEndBus* bus = (sessionEndBus*)calloc(1, sizeof(sessionEndBus));
	if (!bus)
		return nullptr;
	if (!InitializeCriticalSectionAndSpinCount(&bus->lock, 4000))
	{
		free(bus);
		return nullptr;
	}
	bus->desktop = desktop;

	const int rc = sd_bus_open_user(&bus->bus);
	if ((rc < 0) || (sd_bus_set_method_call_timeout(bus->bus, SESSION_END_CALL_USEC) < 0) ||
	    !session_end_watch(bus))
	{
		WLog_WARN(TAG, "the user's D-Bus can't be watched: a client can't be told that its user "
		               "logged off, it connects again");
		WINPR_PRAGMA_DIAG_PUSH
		WINPR_PRAGMA_DIAG_IGNORED_MISMATCHED_DEALLOC
		session_end_bus_free(bus);
		WINPR_PRAGMA_DIAG_POP
		return nullptr;
	}
	return bus;
}

/* how long the watch may sleep, in ms: until sd-bus wants to run or the word gets old */
WINPR_ATTR_NODISCARD
static UINT64 session_end_sleep(sessionEndBus* bus, UINT64 now)
{
	UINT64 ms = 1000;
	uint64_t usec = UINT64_MAX;
	if ((sd_bus_get_timeout(bus->bus, &usec) >= 0) && (usec != UINT64_MAX))
	{
		struct timespec ts = WINPR_C_ARRAY_INIT;
		(void)clock_gettime(CLOCK_MONOTONIC, &ts);
		const uint64_t at = (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
		ms = MIN(ms, (usec > at) ? (usec - at + 999) / 1000 : 0);
	}
	if (session_end_is_ending(&bus->end, now) && !bus->end.gone)
		ms = MIN(ms, bus->end.overAt + SESSION_END_FRESH_MS + 1 - now);
	return ms;
}

static DWORD WINAPI session_end_thread(LPVOID arg)
{
	sessionEndBus* bus = (sessionEndBus*)arg;
	WINPR_ASSERT(bus);

	BOOL told = FALSE;
	while (1)
	{
		session_end_bus_process(bus);

		EnterCriticalSection(&bus->lock);
		const UINT64 now = GetTickCount64();
		const BOOL open = sd_bus_is_open(bus->bus) > 0;
		/* the user's bus went during the end: nothing says any more that the desktop stays */
		const BOOL ends = session_end_is_ending(&bus->end, now) || (told && !open);
		const int events = sd_bus_get_events(bus->bus);
		const UINT64 ms = session_end_sleep(bus, now);
		struct pollfd fds[2] = { { .fd = GetEventFileDescriptor(bus->stop), .events = POLLIN },
			                     { .fd = open ? sd_bus_get_fd(bus->bus) : -1,
			                       .events = (short)((events > 0) ? events : POLLIN) } };
		LeaveCriticalSection(&bus->lock);

		/* outside the lock: whoever is told may ask back */
		if (ends != told)
			bus->ends(bus->context, ends);
		told = ends;

		if ((poll(fds, ARRAYSIZE(fds), (int)ms) < 0) && (errno != EINTR))
			break;
		if (WaitForSingleObject(bus->stop, 0) == WAIT_OBJECT_0)
			break;
	}
	ExitThread(0);
	return 0;
}

BOOL session_end_bus_watch(sessionEndBus* bus, sessionEndCallback ends, void* context)
{
	WINPR_ASSERT(ends);
	if (!bus || bus->thread)
		return FALSE;
	bus->ends = ends;
	bus->context = context;
	bus->stop = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (bus->stop)
		bus->thread = CreateThread(nullptr, 0, session_end_thread, bus, 0, nullptr);
	if (!bus->thread)
		WLog_WARN(TAG, "no thread for the end of the desktop: a login at that moment may still "
		               "find this server");
	return bus->thread != nullptr;
}

BOOL session_end_bus_ends(sessionEndBus* bus)
{
	if (!bus)
		return FALSE;
	EnterCriticalSection(&bus->lock);
	const BOOL ends = session_end_is_ending(&bus->end, GetTickCount64());
	LeaveCriticalSection(&bus->lock);
	return ends;
}

void session_end_bus_free(sessionEndBus* bus)
{
	if (!bus)
		return;
	if (bus->thread)
	{
		(void)SetEvent(bus->stop);
		(void)WaitForSingleObject(bus->thread, INFINITE);
		(void)CloseHandle(bus->thread);
	}
	if (bus->stop)
		(void)CloseHandle(bus->stop);
	(void)sd_bus_flush_close_unref(bus->bus);
	DeleteCriticalSection(&bus->lock);
	free(bus);
}

void session_end_bus_process(sessionEndBus* bus)
{
	if (!bus)
		return;
	EnterCriticalSection(&bus->lock);
	while (sd_bus_process(bus->bus, nullptr) > 0)
	{
	}
	LeaveCriticalSection(&bus->lock);
}

void session_end_bus_wait_gone(sessionEndBus* bus, UINT32 ms)
{
	if (!bus)
		return;
	const UINT64 start = GetTickCount64();
	while (1)
	{
		session_end_bus_process(bus);
		EnterCriticalSection(&bus->lock);
		const BOOL done = bus->end.gone || (sd_bus_is_open(bus->bus) <= 0);
		LeaveCriticalSection(&bus->lock);
		if (done || (GetTickCount64() - start >= ms))
			return;
		Sleep(10);
	}
}

/* KDE ends its session the same way for a logout, a restart and a power-off, and asks logind only
 * after KWin went. The program that does it leaves the bus at once after a logout. */
WINPR_ATTR_NODISCARD
static BOOL session_end_kde_shuts_down(sd_bus* bus)
{
	sd_bus_message* reply = nullptr;
	int there = 1;
	int rc = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
	                            "org.freedesktop.DBus", "NameHasOwner", nullptr, &reply, "s",
	                            KDE_SHUTDOWN);
	if (rc >= 0)
		rc = sd_bus_message_read(reply, "b", &there);
	(void)sd_bus_message_unref(reply);
	return (rc < 0) || there;
}

/* a restart or a power-off that logind knows of, whoever asked for it */
WINPR_ATTR_NODISCARD
static BOOL session_end_computer_shuts_down(void)
{
	sd_bus* bus = nullptr;
	int preparing = 1;
	int rc = sd_bus_open_system(&bus);
	if (rc >= 0)
		rc = sd_bus_set_method_call_timeout(bus, SESSION_END_CALL_USEC);
	if (rc >= 0)
		rc = sd_bus_get_property_trivial(bus, "org.freedesktop.login1", "/org/freedesktop/login1",
		                                 "org.freedesktop.login1.Manager", "PreparingForShutdown",
		                                 nullptr, 'b', &preparing);
	(void)sd_bus_flush_close_unref(bus);
	return (rc < 0) || preparing;
}

BOOL session_end_bus_is_logoff(sessionEndBus* bus)
{
	if (!bus)
		return FALSE;

	session_end_bus_process(bus);
	EnterCriticalSection(&bus->lock);
	BOOL logoff = session_end_is_logoff(&bus->end, GetTickCount64());
	/* KDE's first: when it has gone, logind has been told already */
	if (logoff && (bus->desktop == SESSION_END_KDE) && session_end_kde_shuts_down(bus->bus))
		logoff = FALSE;
	LeaveCriticalSection(&bus->lock);

	return logoff && !session_end_computer_shuts_down();
}
