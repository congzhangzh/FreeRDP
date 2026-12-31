/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: a shadow server that waits for a login without a desktop
 *
 * Copyright 2026 Cong Zhang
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

#include <ctype.h>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>

#include "sesman_door.h"

/* the answer: 'G', the kind, headless (0 or 1), the size and the socket's name, both filled up with
 * zeros; or 'N' alone. 'L' alone is no answer: leave */
#define DOOR_GO_LEN (3 + SESMAN_DOOR_SIZE_MAX + SESMAN_DOOR_WAYLAND_MAX)

static bool door_send(int ctl, const void* data, size_t len)
{
	ssize_t rc = 0;
	do
		rc = send(ctl, data, len, MSG_NOSIGNAL | MSG_DONTWAIT);
	while ((rc < 0) && (errno == EINTR));
	return rc == (ssize_t)len;
}

/* "" or <1 to 5 digits>x<1 to 5 digits> */
static bool door_size_ok(const char* size)
{
	if (!memchr(size, 0, SESMAN_DOOR_SIZE_MAX))
		return false;
	if (!size[0])
		return true;
	for (int part = 0; part < 2; part++)
	{
		size_t digits = 0;
		while (isdigit((unsigned char)size[digits]))
			digits++;
		if ((digits < 1) || (digits > 5) || (size[digits] != (part ? 0 : 'x')))
			return false;
		size += digits + 1;
	}
	return true;
}

/* "" or a name in the user's runtime directory, never a path */
static bool door_wayland_ok(const char* name)
{
	if (!memchr(name, 0, SESMAN_DOOR_WAYLAND_MAX))
		return false;
	for (const char* c = name; *c; c++)
	{
		if (!isalnum((unsigned char)*c) && !strchr("-_.", *c))
			return false;
	}
	return name[0] != '.';
}

static bool door_desktop_ok(const SesmanDoorDesktop* desktop)
{
	return (desktop->kind >= SESMAN_DOOR_GNOME) && (desktop->kind <= SESMAN_DOOR_SWAY) &&
	       door_size_ok(desktop->size) && door_wayland_ok(desktop->wayland);
}

bool sesman_door_ask(int ctl)
{
	return door_send(ctl, SESMAN_DOOR_ASK, SESMAN_DOOR_ASK_LEN);
}

bool sesman_door_answer(int ctl, const SesmanDoorDesktop* desktop)
{
	if (!desktop)
		return door_send(ctl, "N", 1);
	if (!door_desktop_ok(desktop))
		return false;
	uint8_t go[DOOR_GO_LEN] = { 'G', (uint8_t)desktop->kind, desktop->headless ? 1 : 0 };
	memcpy(&go[3], desktop->size, strlen(desktop->size));
	memcpy(&go[3 + SESMAN_DOOR_SIZE_MAX], desktop->wayland, strlen(desktop->wayland));
	return door_send(ctl, go, sizeof(go));
}

bool sesman_door_leave(int ctl)
{
	return door_send(ctl, "L", 1);
}

int sesman_door_receive(int ctl, SesmanDoorDesktop* desktop)
{
	memset(desktop, 0, sizeof(*desktop));
	/* one byte more: a longer message is not ours */
	uint8_t got[DOOR_GO_LEN + 1] = { 0 };
	ssize_t rc = 0;
	do
		rc = recv(ctl, got, sizeof(got), MSG_DONTWAIT);
	while ((rc < 0) && (errno == EINTR));
	if ((rc == 1) && (got[0] == 'N'))
		return 0;
	if ((rc == 1) && (got[0] == 'L'))
		return 2;
	if ((rc != DOOR_GO_LEN) || (got[0] != 'G') || (got[2] > 1))
		return -1;

	SesmanDoorDesktop told = { .kind = (SesmanDoorKind)got[1], .headless = got[2] == 1 };
	memcpy(told.size, &got[3], sizeof(told.size));
	memcpy(told.wayland, &got[3 + SESMAN_DOOR_SIZE_MAX], sizeof(told.wayland));
	if (!door_desktop_ok(&told))
		return -1;
	*desktop = told;
	return 1;
}
