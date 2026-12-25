/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow Server: test of what is heard on D-Bus when a session ends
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

/* A D-Bus daemon of its own stands for the user's and the system's bus. One connection plays the
 * desktop (its real names and signals), one logind. */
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

#include "../session_end.h"

#define GNOME_MANAGER "org.gnome.SessionManager"
#define GNOME_PATH "/org/gnome/SessionManager"
#define GNOME_DESKTOP "org.gnome.Mutter.RemoteDesktop"
#define KDE_MANAGER "org.kde.ksmserver"
#define KDE_DESKTOP "org.kde.KWin"
#define KDE_SHUTDOWN "org.kde.Shutdown"

static LONG preparing = 0;
static LONG stopLogind = 0;
static sd_bus* desktop = nullptr;
static int failed = 0;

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

static int get_preparing(WINPR_ATTR_UNUSED sd_bus* bus, WINPR_ATTR_UNUSED const char* path,
                         WINPR_ATTR_UNUSED const char* interface,
                         WINPR_ATTR_UNUSED const char* property, sd_bus_message* reply,
                         WINPR_ATTR_UNUSED void* data, WINPR_ATTR_UNUSED sd_bus_error* err)
{
	return sd_bus_message_append(reply, "b", (int)InterlockedCompareExchange(&preparing, 0, 0));
}

static const sd_bus_vtable logindTable[] = {
	SD_BUS_VTABLE_START(0), SD_BUS_PROPERTY("PreparingForShutdown", "b", get_preparing, 0, 0),
	SD_BUS_VTABLE_END
};

static DWORD WINAPI logind_thread(LPVOID arg)
{
	sd_bus* bus = (sd_bus*)arg;
	while (InterlockedCompareExchange(&stopLogind, 0, 0) == 0)
	{
		while (sd_bus_process(bus, nullptr) > 0)
		{
		}
		(void)sd_bus_wait(bus, 20000);
	}
	return 0;
}

static void take(const char* name)
{
	if (sd_bus_request_name(desktop, name, 0) < 0)
	{
		(void)printf("FAILED: cannot take %s\n", name);
		failed++;
	}
}

/* a name may be free already */
static void leave(const char* name)
{
	(void)sd_bus_release_name(desktop, name);
}

static void say(const char* path, const char* interface, const char* member)
{
	if ((sd_bus_emit_signal(desktop, path, interface, member, "") < 0) ||
	    (sd_bus_flush(desktop) < 0))
	{
		(void)printf("FAILED: cannot say %s\n", member);
		failed++;
	}
}

static void expect(sessionEndBus* bus, const char* name, BOOL logoff)
{
	session_end_bus_wait_gone(bus, 200);
	const BOOL got = session_end_bus_is_logoff(bus);
	(void)printf("%s: %s: %s\n", (got == logoff) ? "ok" : "FAILED", name,
	             got ? "logged off" : "no reason");
	if (got != logoff)
		failed++;
}

static void test_kde(void)
{
	take(KDE_DESKTOP);
	take(KDE_MANAGER);
	sessionEndBus* bus = session_end_bus_new(SESSION_END_KDE);
	if (!bus)
	{
		(void)printf("FAILED: KDE's bus can't be watched\n");
		failed++;
		return;
	}
	expect(bus, "KDE runs, the server is stopped", FALSE);

	leave(KDE_MANAGER);
	leave(KDE_DESKTOP);
	expect(bus, "KDE, logout", TRUE);
	(void)InterlockedExchange(&preparing, 1);
	expect(bus, "KDE, logind restarts the computer", FALSE);
	(void)InterlockedExchange(&preparing, 0);

	take(KDE_DESKTOP);
	expect(bus, "a new KDE after the logout", FALSE);
	take(KDE_MANAGER);
	leave(KDE_DESKTOP);
	leave(KDE_MANAGER);
	expect(bus, "KWin crashed, then ksmserver ended", FALSE);

	take(KDE_DESKTOP);
	take(KDE_MANAGER);
	leave(KDE_MANAGER);
	take(KDE_MANAGER);
	leave(KDE_DESKTOP);
	expect(bus, "ksmserver came back before KWin crashed", FALSE);

	take(KDE_DESKTOP);
	take(KDE_SHUTDOWN);
	leave(KDE_MANAGER);
	leave(KDE_DESKTOP);
	expect(bus, "KDE, restart from its menu, logind not asked yet", FALSE);
	leave(KDE_SHUTDOWN);
	leave(KDE_MANAGER);
	session_end_bus_free(bus);
}

static void test_gnome(void)
{
	const char* question = GNOME_PATH "/EndSessionDialog";
	const char* questions = GNOME_MANAGER ".EndSessionDialog";

	take(GNOME_DESKTOP);
	take(GNOME_MANAGER);
	sessionEndBus* bus = session_end_bus_new(SESSION_END_GNOME);
	if (!bus)
	{
		(void)printf("FAILED: GNOME's bus can't be watched\n");
		failed++;
		return;
	}
	say(question, questions, "Canceled");
	expect(bus, "GNOME, the question cancelled", FALSE);

	say(question, questions, "ConfirmedLogout");
	say(GNOME_PATH, GNOME_MANAGER, "SessionOver");
	expect(bus, "GNOME, logout, GNOME Shell still there", TRUE);
	leave(GNOME_MANAGER);
	leave(GNOME_DESKTOP);
	expect(bus, "GNOME, logout", TRUE);

	take(GNOME_DESKTOP);
	take(GNOME_MANAGER);
	expect(bus, "a new GNOME after the logout", FALSE);
	leave(GNOME_DESKTOP);
	say(GNOME_PATH, GNOME_MANAGER, "SessionOver");
	expect(bus, "GNOME Shell crashed, then the session ended", FALSE);

	take(GNOME_DESKTOP);
	say(question, questions, "ConfirmedReboot");
	say(GNOME_PATH, GNOME_MANAGER, "SessionOver");
	leave(GNOME_DESKTOP);
	expect(bus, "GNOME, restart from its menu, logind not asked yet", FALSE);

	take(GNOME_DESKTOP);
	say(question, questions, "ConfirmedShutdown");
	say(GNOME_PATH, GNOME_MANAGER, "SessionOver");
	leave(GNOME_DESKTOP);
	expect(bus, "GNOME, power-off from its menu, logind not asked yet", FALSE);
	leave(GNOME_MANAGER);
	session_end_bus_free(bus);
}

/* what the server is told, without anyone calling session_end_bus_process() */
static volatile LONG told = -1;

static void on_ends(WINPR_ATTR_UNUSED void* context, BOOL ends)
{
	(void)InterlockedExchange(&told, ends ? 1 : 0);
}

static void expect_told(const char* name, LONG want, UINT32 from, UINT32 to)
{
	const UINT64 start = GetTickCount64();
	while ((InterlockedCompareExchange(&told, 0, 0) != want) && (GetTickCount64() - start < to))
		Sleep(5);
	const UINT64 took = GetTickCount64() - start;
	const LONG got = InterlockedCompareExchange(&told, 0, 0);
	const BOOL ok = (got == want) && (took >= from) && (took <= to);
	(void)printf("%s: %s: told %" PRId32 " after %" PRIu64 " ms\n", ok ? "ok" : "FAILED", name,
	             (INT32)got, took);
	if (!ok)
		failed++;
}

static void test_word(SESSION_END_DESKTOP which, const char* name, const char* manager,
                      const char* shell)
{
	take(shell);
	take(manager);
	(void)InterlockedExchange(&told, -1);
	sessionEndBus* bus = session_end_bus_new(which);
	if (!bus || !session_end_bus_watch(bus, on_ends, nullptr))
	{
		(void)printf("FAILED: %s: the end can't be watched\n", name);
		failed++;
		session_end_bus_free(bus);
		return;
	}
	Sleep(200);
	expect_told(name, -1, 0, 100);

	/* a logout that gets stuck: the logins come back */
	if (which == SESSION_END_GNOME)
		say(GNOME_PATH, GNOME_MANAGER, "SessionOver");
	else
		leave(manager);
	expect_told(name, 1, 0, 1000);
	if (!session_end_bus_ends(bus))
	{
		(void)printf("FAILED: %s: the bus does not say that it ends\n", name);
		failed++;
	}
	expect_told(name, 0, SESSION_END_FRESH_MS - 1000, SESSION_END_FRESH_MS + 2000);

	/* one that goes through: they don't, also long after it */
	if (which == SESSION_END_GNOME)
		say(GNOME_PATH, GNOME_MANAGER, "SessionOver");
	else
	{
		take(manager);
		leave(manager);
	}
	expect_told(name, 1, 0, 1000);
	leave(shell);
	Sleep(SESSION_END_FRESH_MS + 500);
	expect_told(name, 1, 0, 100);

	/* the next desktop on the same bus */
	take(shell);
	expect_told(name, 0, 0, 1000);

	/* the desktop's process goes without a word */
	leave(shell);
	expect_told(name, 1, 0, 1000);
	leave(manager);
	session_end_bus_free(bus);
}

int TestShadowSessionEndBus(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	char address[512] = WINPR_C_ARRAY_INIT;
	const pid_t daemon = start_daemon(address, sizeof(address));
	if ((daemon < 0) || !address[0])
	{
		if (daemon > 0)
			(void)waitpid(daemon, nullptr, 0);
		(void)printf("no dbus-daemon here: not tested\n");
		return 0;
	}

	int rc = -1;
	sd_bus* logind = nullptr;
	HANDLE thread = nullptr;
	if ((setenv("DBUS_SESSION_BUS_ADDRESS", address, 1) != 0) ||
	    (setenv("DBUS_SYSTEM_BUS_ADDRESS", address, 1) != 0) || (sd_bus_open_user(&desktop) < 0) ||
	    (sd_bus_open_system(&logind) < 0))
	{
		(void)printf("FAILED: cannot connect to %s\n", address);
		goto out;
	}

	/* logind doesn't answer: it can't be told whether the computer restarts */
	take(KDE_DESKTOP);
	take(KDE_MANAGER);
	sessionEndBus* bus = session_end_bus_new(SESSION_END_KDE);
	leave(KDE_MANAGER);
	leave(KDE_DESKTOP);
	expect(bus, "KDE, logout, no logind", FALSE);
	session_end_bus_free(bus);

	if ((sd_bus_add_object_vtable(logind, nullptr, "/org/freedesktop/login1",
	                              "org.freedesktop.login1.Manager", logindTable, nullptr) < 0) ||
	    (sd_bus_request_name(logind, "org.freedesktop.login1", 0) < 0))
	{
		(void)printf("FAILED: cannot play logind\n");
		goto out;
	}
	thread = CreateThread(nullptr, 0, logind_thread, logind, 0, nullptr);
	if (!thread)
		goto out;

	test_kde();
	test_gnome();
	test_word(SESSION_END_GNOME, "GNOME's word", GNOME_MANAGER, GNOME_DESKTOP);
	test_word(SESSION_END_KDE, "KDE's word", KDE_MANAGER, KDE_DESKTOP);
	expect(nullptr, "the user's bus can't be watched", FALSE);
	rc = (failed == 0) ? 0 : -1;

out:
	if (thread)
	{
		(void)InterlockedExchange(&stopLogind, 1);
		(void)WaitForSingleObject(thread, INFINITE);
		(void)CloseHandle(thread);
	}
	(void)sd_bus_flush_close_unref(logind);
	(void)sd_bus_flush_close_unref(desktop);
	(void)kill(daemon, SIGTERM);
	(void)waitpid(daemon, nullptr, 0);
	return rc;
}
