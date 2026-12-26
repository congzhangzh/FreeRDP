/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Tests: did GNOME close the sharing because its user stopped it?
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

/* A D-Bus daemon of its own stands for the user's and the system's bus. A thread plays GNOME (its
 * real names, its answer to CreateSession) and logind; what happens after the close comes at its
 * time. */
#include <freerdp/config.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <systemd/sd-bus.h>

#include <winpr/crt.h>
#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/types.h>

#include "../sharing_end.h"

#define GNOME_MANAGER "org.gnome.SessionManager"
#define GNOME_DESKTOP "org.gnome.Mutter.RemoteDesktop"
#define NEVER UINT32_MAX

typedef struct
{
	const char* name;
	BOOL user;      /* the user stopped it, for certain */
	UINT32 refuses; /* GNOME refuses a session this many ms after the close (0: from the start) */
	UINT32 silent;  /* it doesn't answer from then on */
	UINT32 leaves;  /* it leaves the bus */
	UINT32 next;    /* another GNOME has the name */
	UINT32 over;    /* it says that the session is over */
	BOOL preparing; /* the computer restarts */
	BOOL screen;
	UINT32 from; /* the answer comes in this time */
	UINT32 to;
	BOOL replaced; /* another GNOME has the name, this one still answers */
} TEST_CASE;

typedef struct
{
	const TEST_CASE* test;
	UINT64 closedAt;
	sd_bus* gnome;
	sd_bus* second;
	BOOL left;
	BOOL taken;
	BOOL said;
	LONG asked;
	char askers[4][64]; /* who asked for a session */
	volatile LONG stop;
} TEST_GNOME;

static pid_t start_daemon(char* address, size_t size)
{
	int out[2] = { -1, -1 };
	if (pipe(out) != 0)
		return -1;
	const pid_t pid = fork();
	if (pid == 0)
	{
		(void)dup2(out[1], STDOUT_FILENO);
		(void)close(out[0]);
		(void)close(out[1]);
		(void)execlp("dbus-daemon", "dbus-daemon", "--session", "--nofork", "--nopidfile",
		             "--print-address", (char*)nullptr);
		_exit(127);
	}
	(void)close(out[1]);
	size_t have = 0;
	while (have + 1 < size)
	{
		const ssize_t got = read(out[0], &address[have], 1);
		if ((got <= 0) || (address[have] == '\n'))
			break;
		have++;
	}
	address[have] = '\0';
	(void)close(out[0]);
	return pid;
}

static BOOL due(const TEST_GNOME* gnome, UINT32 ms)
{
	return (ms != NEVER) && (GetTickCount64() >= gnome->closedAt + ms);
}

static int on_create(sd_bus_message* call, void* data, WINPR_ATTR_UNUSED sd_bus_error* err)
{
	TEST_GNOME* gnome = (TEST_GNOME*)data;
	const char* sender = sd_bus_message_get_sender(call);
	if (sender && (gnome->asked < (LONG)ARRAYSIZE(gnome->askers)))
		(void)_snprintf(gnome->askers[gnome->asked], sizeof(gnome->askers[0]), "%s", sender);
	gnome->asked++;
	if (due(gnome, gnome->test->silent))
		return 1;
	if (due(gnome, gnome->test->refuses))
		return sd_bus_reply_method_errorf(call, SD_BUS_ERROR_FAILED, "Session creation inhibited");
	return sd_bus_reply_method_return(call, "o", "/org/gnome/Mutter/RemoteDesktop/Session/u1");
}

static const sd_bus_vtable gnomeTable[] = { SD_BUS_VTABLE_START(0),
	                                        SD_BUS_METHOD("CreateSession", "", "o", on_create,
	                                                      SD_BUS_VTABLE_UNPRIVILEGED),
	                                        SD_BUS_VTABLE_END };

static int get_preparing(WINPR_ATTR_UNUSED sd_bus* bus, WINPR_ATTR_UNUSED const char* path,
                         WINPR_ATTR_UNUSED const char* interface,
                         WINPR_ATTR_UNUSED const char* property, sd_bus_message* reply, void* data,
                         WINPR_ATTR_UNUSED sd_bus_error* err)
{
	const TEST_GNOME* gnome = (const TEST_GNOME*)data;
	return sd_bus_message_append(reply, "b", (int)gnome->test->preparing);
}

static const sd_bus_vtable logindTable[] = {
	SD_BUS_VTABLE_START(0), SD_BUS_PROPERTY("PreparingForShutdown", "b", get_preparing, 0, 0),
	SD_BUS_VTABLE_END
};

/* GNOME and logind, on one connection: only its thread uses it while it runs */
static DWORD WINAPI gnome_thread(LPVOID arg)
{
	TEST_GNOME* gnome = (TEST_GNOME*)arg;
	const TEST_CASE* test = gnome->test;
	while (InterlockedCompareExchange(&gnome->stop, 0, 0) == 0)
	{
		while (sd_bus_process(gnome->gnome, nullptr) > 0)
		{
		}
		if (!gnome->said && due(gnome, test->over))
			gnome->said = sd_bus_emit_signal(gnome->gnome, "/org/gnome/SessionManager",
			                                 GNOME_MANAGER, "SessionOver", "") >= 0;
		if (!gnome->left && due(gnome, test->leaves))
			gnome->left = sd_bus_release_name(gnome->gnome, GNOME_DESKTOP) >= 0;
		if (!gnome->taken && due(gnome, test->next))
			gnome->taken = sd_bus_request_name(gnome->second, GNOME_DESKTOP, 0) >= 0;
		(void)sd_bus_flush(gnome->gnome);
		(void)sd_bus_wait(gnome->gnome, 5000);
	}
	return 0;
}

static const char* no_screen(pid_t pid)
{
	return (pid == getpid()) ? nullptr : "not the process of this GNOME";
}

static const char* a_screen(WINPR_ATTR_UNUSED pid_t pid)
{
	return "a screen";
}

static BOOL on_bus(sd_bus* bus, const char* name)
{
	sd_bus_message* reply = nullptr;
	int there = 1;
	if (sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
	                       "org.freedesktop.DBus", "NameHasOwner", nullptr, &reply, "s", name) >= 0)
		(void)sd_bus_message_read(reply, "b", &there);
	(void)sd_bus_message_unref(reply);
	return there != 0;
}

/* logind: FALSE, there is none; watched: FALSE, a logout cannot be heard */
static BOOL run(const TEST_CASE* test, BOOL logind, BOOL watched)
{
	BOOL rc = FALSE;
	HANDLE thread = nullptr;
	sessionEndBus* session = nullptr;
	const char* name = nullptr;
	TEST_GNOME gnome = { .test = test };

	if ((sd_bus_open_user(&gnome.gnome) < 0) || (sd_bus_open_user(&gnome.second) < 0) ||
	    (sd_bus_add_object_vtable(gnome.gnome, nullptr, "/org/gnome/Mutter/RemoteDesktop",
	                              GNOME_DESKTOP, gnomeTable, &gnome) < 0) ||
	    (sd_bus_request_name(gnome.gnome, GNOME_DESKTOP, 0) < 0) ||
	    (sd_bus_request_name(gnome.gnome, GNOME_MANAGER, 0) < 0) ||
	    (sd_bus_get_unique_name(gnome.gnome, &name) < 0) ||
	    (logind &&
	     ((sd_bus_add_object_vtable(gnome.gnome, nullptr, "/org/freedesktop/login1",
	                                "org.freedesktop.login1.Manager", logindTable, &gnome) < 0) ||
	      (sd_bus_request_name(gnome.gnome, "org.freedesktop.login1", 0) < 0))))
	{
		(void)printf("FAILED: %s: cannot play GNOME\n", test->name);
		goto out;
	}
	if (test->replaced && ((sd_bus_release_name(gnome.gnome, GNOME_DESKTOP) < 0) ||
	                       (sd_bus_request_name(gnome.second, GNOME_DESKTOP, 0) < 0)))
		goto out;
	if (watched && !(session = session_end_bus_new(SESSION_END_GNOME)))
		goto out;

	gnome.closedAt = GetTickCount64();
	thread = CreateThread(nullptr, 0, gnome_thread, &gnome, 0, nullptr);
	if (!thread)
		goto out;

	const SHARING_END end = { .gnome = name,
		                      .closedAt = gnome.closedAt,
		                      .session = session,
		                      .screen = test->screen ? a_screen : no_screen };
	const char* doubt = sharing_end_doubt(&end);
	const UINT64 took = GetTickCount64() - gnome.closedAt;
	rc = ((doubt == nullptr) == test->user) && (took >= test->from) && (took <= test->to);

	(void)InterlockedExchange(&gnome.stop, 1);
	(void)WaitForSingleObject(thread, INFINITE);

	/* every session is given back: whoever asked for it has left the bus */
	size_t kept = 0;
	for (LONG x = 0; x < MIN(gnome.asked, (LONG)ARRAYSIZE(gnome.askers)); x++)
	{
		if (on_bus(gnome.second, gnome.askers[x]))
			kept++;
	}
	rc = rc && (kept == 0);
	(void)printf("%s: %s: %s, after %" PRIu64 " ms, asked %" PRId32 " time(s), kept %" PRIuz "\n",
	             rc ? "ok" : "FAILED", test->name, doubt ? doubt : "its user stopped it", took,
	             (INT32)gnome.asked, kept);
out:
	if (thread)
		(void)CloseHandle(thread);
	session_end_bus_free(session);
	(void)sd_bus_flush_close_unref(gnome.gnome);
	(void)sd_bus_flush_close_unref(gnome.second);
	return rc;
}

static BOOL test_logins(void)
{
	static const struct
	{
		const char* name;
		SHARING_END_LOGIN logins[3];
		size_t count;
		BOOL none;
	} tests[] = {
		{ "no login", { { FALSE, FALSE } }, 0, FALSE },
		{ "a desktop without a seat", { { TRUE, FALSE } }, 1, TRUE },
		{ "and ssh beside it", { { FALSE, FALSE }, { TRUE, FALSE } }, 2, TRUE },
		{ "only ssh", { { FALSE, FALSE } }, 1, FALSE },
		{ "a desktop at a seat", { { TRUE, TRUE } }, 1, FALSE },
		{ "one without a seat, one with", { { TRUE, FALSE }, { TRUE, TRUE } }, 2, FALSE },
		{ "a text login at a seat", { { TRUE, FALSE }, { FALSE, TRUE } }, 2, FALSE },
	};
	BOOL rc = TRUE;
	for (size_t x = 0; x < ARRAYSIZE(tests); x++)
	{
		const BOOL ok = sharing_end_no_seat(tests[x].logins, tests[x].count) == tests[x].none;
		(void)printf("%s: %s\n", ok ? "ok" : "FAILED", tests[x].name);
		rc = rc && ok;
	}
	return rc;
}

static BOOL test_arguments(void)
{
	static const char shell[] = "/usr/bin/gnome-shell\0--mode=user";
	static const char headless[] =
	    "/usr/bin/gnome-shell\0--headless\0--virtual-monitor\0001280x800";
	static const char last[] = "gnome-shell\0--headless";
	static const char longer[] = "gnome-shell\0--headless-not";
	static const char program[] = "--headless";
	const BOOL rc = !sharing_end_is_headless(shell, sizeof(shell)) &&
	                sharing_end_is_headless(headless, sizeof(headless)) &&
	                sharing_end_is_headless(last, sizeof(last)) &&
	                sharing_end_is_headless(last, sizeof(last) - 1) &&
	                !sharing_end_is_headless(longer, sizeof(longer)) &&
	                !sharing_end_is_headless(program, sizeof(program)) &&
	                !sharing_end_is_headless("", 0);
	(void)printf("%s: how GNOME was started\n", rc ? "ok" : "FAILED");
	return rc;
}

int TestShadowSharingEnd(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	/* user, refuses, silent, leaves, next, over, preparing, screen, from, to */
	static const TEST_CASE tests[] = {
		{ "its user stopped it", TRUE, NEVER, NEVER, NEVER, NEVER, NEVER, FALSE, FALSE,
		  SHARING_END_AGAIN_MS, SHARING_END_AGAIN_MS + 700 },
		{ "remote access is forbidden", FALSE, 0, NEVER, NEVER, NEVER, NEVER, FALSE, FALSE, 0,
		  700 },
		{ "it is forbidden a second later", FALSE, 1000, NEVER, NEVER, NEVER, NEVER, FALSE, FALSE,
		  SHARING_END_AGAIN_MS, SHARING_END_AGAIN_MS + 700 },
		{ "GNOME never answers", FALSE, NEVER, 0, NEVER, NEVER, NEVER, FALSE, FALSE, 0,
		  SHARING_END_ASK_MS + 700 },
		{ "GNOME answers once", FALSE, NEVER, 1000, NEVER, NEVER, NEVER, FALSE, FALSE,
		  SHARING_END_AGAIN_MS, SHARING_END_LIMIT_MS + 200 },
		{ "GNOME has left", FALSE, NEVER, NEVER, 0, NEVER, NEVER, FALSE, FALSE, 0, 700 },
		{ "GNOME leaves 0.4 s later", FALSE, NEVER, NEVER, 400, NEVER, NEVER, FALSE, FALSE, 300,
		  1100 },
		{ "another GNOME is there", FALSE, NEVER, NEVER, 400, 420, NEVER, FALSE, FALSE, 300,
		  SHARING_END_LIMIT_MS + 200 },
		{ "another GNOME has the name, the old one still answers", FALSE, NEVER, NEVER, NEVER,
		  NEVER, NEVER, FALSE, FALSE, 0, 700, TRUE },
		{ "a logout 0.5 s later", FALSE, NEVER, NEVER, NEVER, NEVER, 500, FALSE, FALSE, 400, 1200 },
		{ "the computer restarts", FALSE, NEVER, NEVER, NEVER, NEVER, NEVER, TRUE, FALSE,
		  SHARING_END_AGAIN_MS, SHARING_END_AGAIN_MS + 700 },
		{ "a screen", FALSE, NEVER, NEVER, NEVER, NEVER, NEVER, FALSE, TRUE, 0, 700 },
	};
	static const TEST_CASE unheard = {
		"a logout can't be heard", FALSE, NEVER, NEVER, NEVER, NEVER, NEVER, FALSE, FALSE, 0, 700
	};
	static const TEST_CASE alone = { "no logind",
		                             FALSE,
		                             NEVER,
		                             NEVER,
		                             NEVER,
		                             NEVER,
		                             NEVER,
		                             FALSE,
		                             FALSE,
		                             SHARING_END_AGAIN_MS,
		                             SHARING_END_LIMIT_MS + 200 };

	BOOL ok = test_logins();
	ok = test_arguments() && ok;

	char address[512] = WINPR_C_ARRAY_INIT;
	const pid_t daemon = start_daemon(address, sizeof(address));
	if ((daemon < 0) || !address[0])
	{
		if (daemon > 0)
			(void)waitpid(daemon, nullptr, 0);
		(void)printf("no dbus-daemon here: GNOME not tested\n");
		return ok ? 0 : -1;
	}
	if ((setenv("DBUS_SESSION_BUS_ADDRESS", address, 1) != 0) ||
	    (setenv("DBUS_SYSTEM_BUS_ADDRESS", address, 1) != 0))
		ok = FALSE;

	for (size_t x = 0; x < ARRAYSIZE(tests); x++)
		ok = run(&tests[x], TRUE, TRUE) && ok;
	ok = run(&unheard, TRUE, FALSE) && ok;
	ok = run(&alone, FALSE, TRUE) && ok;

	/* the bus itself is gone */
	sessionEndBus* session = session_end_bus_new(SESSION_END_GNOME);
	(void)kill(daemon, SIGTERM);
	(void)waitpid(daemon, nullptr, 0);
	const SHARING_END end = {
		.gnome = ":1.1", .closedAt = GetTickCount64(), .session = session, .screen = no_screen
	};
	const char* doubt = session ? sharing_end_doubt(&end) : nullptr;
	(void)printf("%s: no bus: %s\n", doubt ? "ok" : "FAILED", doubt ? doubt : "no doubt");
	ok = doubt && ok;
	session_end_bus_free(session);
	return ok ? 0 : -1;
}
