/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow Server: did GNOME close the sharing because its user stopped it?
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
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <systemd/sd-bus.h>
#include <systemd/sd-login.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include <freerdp/types.h>

#include "sharing_end.h"

#define DBUS_NAME "org.freedesktop.DBus"
#define DBUS_PATH "/org/freedesktop/DBus"
#define MUTTER_NAME "org.gnome.Mutter.RemoteDesktop"
#define MUTTER_PATH "/org/gnome/Mutter/RemoteDesktop"
#define LOGIND_NAME "org.freedesktop.login1"
#define LOGIND_PATH "/org/freedesktop/login1"

#define SHARING_END_LOOK_MS 20

BOOL sharing_end_is_headless(const char* args, size_t length)
{
	static const char headless[] = "--headless";
	WINPR_ASSERT(args || (length == 0));

	/* the first one is the program */
	size_t at = strnlen(args, length) + 1;
	while (at < length)
	{
		const size_t len = strnlen(&args[at], length - at);
		if ((len == sizeof(headless) - 1) && (memcmp(&args[at], headless, len) == 0))
			return TRUE;
		at += len + 1;
	}
	return FALSE;
}

BOOL sharing_end_no_seat(const SHARING_END_LOGIN* logins, size_t count)
{
	WINPR_ASSERT(logins || (count == 0));
	BOOL graphical = FALSE;
	for (size_t x = 0; x < count; x++)
	{
		if (logins[x].seat)
			return FALSE;
		graphical = graphical || logins[x].graphical;
	}
	return graphical;
}

WINPR_ATTR_NODISCARD
static BOOL sharing_end_started_headless(pid_t pid)
{
	char path[64] = WINPR_C_ARRAY_INIT;
	char args[4096] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return FALSE;
	const ssize_t got = read(fd, args, sizeof(args));
	(void)close(fd);
	return (got > 0) && sharing_end_is_headless(args, (size_t)got);
}

/* the user's logins as logind has them now */
WINPR_ATTR_NODISCARD
static BOOL sharing_end_user_has_no_seat(void)
{
	char** names = nullptr;
	const int count = sd_uid_get_sessions(getuid(), 0, &names);
	SHARING_END_LOGIN* logins = nullptr;
	BOOL rc = FALSE;
	if ((count > 0) && names)
		logins = (SHARING_END_LOGIN*)calloc((size_t)count, sizeof(SHARING_END_LOGIN));

	size_t x = 0;
	for (; names && names[x]; x++)
	{
		if (logins && (x < (size_t)count))
		{
			char* type = nullptr;
			char* kind = nullptr;
			char* seat = nullptr;
			logins[x].graphical = (sd_session_get_type(names[x], &type) >= 0) &&
			                      (sd_session_get_class(names[x], &kind) >= 0) &&
			                      ((strcmp(type, "wayland") == 0) || (strcmp(type, "x11") == 0)) &&
			                      (strcmp(kind, "user") == 0);
			logins[x].seat = sd_session_get_seat(names[x], &seat) != -ENODATA;
			free(type);
			free(kind);
			free(seat);
		}
		free(names[x]);
	}
	free((void*)names);
	if (logins)
		rc = (x == (size_t)count) && sharing_end_no_seat(logins, x);
	free(logins);
	return rc;
}

const char* sharing_end_screen(pid_t pid)
{
	if (sharing_end_started_headless(pid) || sharing_end_user_has_no_seat())
		return nullptr;
	return "the desktop may have a screen of its own";
}

/* the ms left, at least 1: sd-bus takes 0 as its own, long timeout */
WINPR_ATTR_NODISCARD
static UINT64 sharing_end_left(UINT64 until)
{
	const UINT64 now = GetTickCount64();
	return (now < until) ? (until - now) : 1;
}

/* A connection of its own that is ready, by until: the first call on a new one would wait for the
 * bus without a limit. */
WINPR_ATTR_NODISCARD
static sd_bus* sharing_end_connect(BOOL user, UINT64 until)
{
	sd_bus* bus = nullptr;
	int rc = user ? sd_bus_open_user(&bus) : sd_bus_open_system(&bus);
	while (rc >= 0)
	{
		rc = sd_bus_is_ready(bus);
		if (rc > 0)
			return bus;
		if (GetTickCount64() >= until)
			break;
		if (rc == 0)
			rc = sd_bus_process(bus, nullptr);
		if (rc == 0)
		{
			rc = sd_bus_wait(bus, sharing_end_left(until) * 1000ull);
			if (rc == -EINTR)
				rc = 0;
		}
	}
	(void)sd_bus_close_unref(bus);
	return nullptr;
}

/* A call with no argument or a string, answered by until: >= 0 and the reply */
WINPR_ATTR_NODISCARD
static int sharing_end_call(sd_bus* bus, UINT64 until, const char* name, const char* path,
                            const char* interface, const char* member, const char* arg,
                            sd_bus_message** reply)
{
	sd_bus_message* call = nullptr;
	int rc = sd_bus_message_new_method_call(bus, &call, name, path, interface, member);
	if ((rc >= 0) && arg)
		rc = sd_bus_message_append(call, "s", arg);
	if (rc >= 0)
		rc = sd_bus_call(bus, call, sharing_end_left(until) * 1000ull, nullptr, reply);
	(void)sd_bus_message_unref(call);
	return rc;
}

/* Is this GNOME still the one on the bus, and its process? */
WINPR_ATTR_NODISCARD
static BOOL sharing_end_find(sd_bus* bus, UINT64 until, const char* gnome, pid_t* pid)
{
	sd_bus_message* reply = nullptr;
	const char* owner = nullptr;
	BOOL same = (sharing_end_call(bus, until, DBUS_NAME, DBUS_PATH, DBUS_NAME, "GetNameOwner",
	                              MUTTER_NAME, &reply) >= 0) &&
	            (sd_bus_message_read(reply, "s", &owner) >= 0) && owner &&
	            (strcmp(owner, gnome) == 0);
	reply = sd_bus_message_unref(reply);

	uint32_t id = 0;
	same = same &&
	       (sharing_end_call(bus, until, DBUS_NAME, DBUS_PATH, DBUS_NAME,
	                         "GetConnectionUnixProcessID", gnome, &reply) >= 0) &&
	       (sd_bus_message_read(reply, "u", &id) >= 0);
	(void)sd_bus_message_unref(reply);
	*pid = (pid_t)id;
	return same;
}

/* Asks GNOME for a session. One that was never started can't be stopped: the end of the connection
 * it was asked on gives it back. */
WINPR_ATTR_NODISCARD
static const char* sharing_end_ask(const SHARING_END* end, BOOL first)
{
	const UINT64 until =
	    MIN(GetTickCount64() + SHARING_END_ASK_MS, end->closedAt + SHARING_END_LIMIT_MS);
	const char* doubt = nullptr;
	pid_t pid = 0;
	sd_bus* bus = sharing_end_connect(TRUE, until);
	if (!bus)
		return "the user's D-Bus did not answer";

	if (!sharing_end_find(bus, until, end->gnome, &pid))
		doubt = "it is not the same GNOME any more";
	else if (first)
		doubt = end->screen ? end->screen(pid) : sharing_end_screen(pid);

	if (!doubt)
	{
		sd_bus_message* reply = nullptr;
		const char* path = nullptr;
		const int rc = sharing_end_call(bus, until, end->gnome, MUTTER_PATH, MUTTER_NAME,
		                                "CreateSession", nullptr, &reply);
		if (rc == -ETIMEDOUT)
			doubt = "GNOME did not answer";
		else if ((rc < 0) || (sd_bus_message_read(reply, "o", &path) < 0) || !path)
			doubt = first ? "GNOME gave no new session" : "GNOME gave no second session";
		(void)sd_bus_message_unref(reply);
	}
	(void)sd_bus_close_unref(bus);
	return doubt;
}

WINPR_ATTR_NODISCARD
static BOOL sharing_end_session_ends(const SHARING_END* end)
{
	session_end_bus_process(end->session);
	return session_end_bus_ends(end->session);
}

/* a restart or a power-off that logind knows of */
WINPR_ATTR_NODISCARD
static BOOL sharing_end_computer_stays(const SHARING_END* end)
{
	const UINT64 until = end->closedAt + SHARING_END_LIMIT_MS;
	sd_bus* bus = sharing_end_connect(FALSE, until);
	if (!bus)
		return FALSE;

	int preparing = 1;
	sd_bus_message* reply = nullptr;
	sd_bus_message* call = nullptr;
	int rc = sd_bus_message_new_method_call(bus, &call, LOGIND_NAME, LOGIND_PATH,
	                                        "org.freedesktop.DBus.Properties", "Get");
	if (rc >= 0)
		rc = sd_bus_message_append(call, "ss", LOGIND_NAME ".Manager", "PreparingForShutdown");
	if (rc >= 0)
		rc = sd_bus_call(bus, call, sharing_end_left(until) * 1000ull, nullptr, &reply);
	if (rc >= 0)
		rc = sd_bus_message_read(reply, "v", "b", &preparing);
	(void)sd_bus_message_unref(reply);
	(void)sd_bus_message_unref(call);
	(void)sd_bus_close_unref(bus);
	return (rc >= 0) && !preparing;
}

const char* sharing_end_doubt(const SHARING_END* end)
{
	WINPR_ASSERT(end);
	WINPR_ASSERT(end->gnome);
	if (!end->session)
		return "a logout could not be heard";

	const char* doubt = sharing_end_ask(end, TRUE);
	if (doubt)
		return doubt;

	while (GetTickCount64() < end->closedAt + SHARING_END_AGAIN_MS)
	{
		if (sharing_end_session_ends(end))
			return "the desktop ends";
		Sleep(SHARING_END_LOOK_MS);
	}

	doubt = sharing_end_ask(end, FALSE);
	if (doubt)
		return doubt;
	if (!sharing_end_computer_stays(end))
		return "the computer may be shutting down";
	if (sharing_end_session_ends(end))
		return "the desktop ends";
	return nullptr;
}
