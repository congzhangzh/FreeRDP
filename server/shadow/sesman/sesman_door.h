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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_DOOR_H
#define FREERDP_SERVER_SHADOW_SESMAN_DOOR_H

/* A QUIC connection reaches a user's shadow server, not the session manager, and a shadow server
 * runs beside a desktop. So that a QUIC connection can start the desktop, the session manager
 * starts the server of the user who served QUIC last without one: it waits "at the door".
 *
 * It shows that user's own certificate, the one clients know already, and checks the login. Then
 * it asks for the desktop on its control socket (sesman_udp.h, the preamble's version 3): the 4
 * bytes "DESK". The session manager starts the desktop as for a TCP connection and answers with
 * what the server needs to know of it, or that there is none. The same process then opens the
 * desktop and goes on as every other shadow server, with the connection that waited.
 *
 * It has the QUIC port meanwhile. When another user has logged in over TCP, the session manager
 * asks it to go: "L". It does while nobody is connected to it, else it stays.
 *
 * The kernel names the user who asks (sesman_udp_name_senders), and only that user's desktop is
 * started for it. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/** The waiting server's question, without its terminating zero */
#define SESMAN_DOOR_ASK "DESK"
#define SESMAN_DOOR_ASK_LEN 4
#define SESMAN_DOOR_SIZE_MAX 16
#define SESMAN_DOOR_WAYLAND_MAX 64

	typedef enum
	{
		SESMAN_DOOR_GNOME = 1,
		SESMAN_DOOR_PLASMA = 2,
		SESMAN_DOOR_SWAY = 3
	} SesmanDoorKind;

	/** What a server that was started beside its desktop gets in its environment */
	typedef struct
	{
		SesmanDoorKind kind;
		bool headless;                         /**< its outputs follow the clients */
		char size[SESMAN_DOOR_SIZE_MAX];       /**< the monitor to add, "1920x1080", or "" */
		char wayland[SESMAN_DOOR_WAYLAND_MAX]; /**< the Wayland socket's name, or "" */
	} SesmanDoorDesktop;

	/** The waiting server: asks for its user's desktop. Does not wait for the answer. */
	bool sesman_door_ask(int ctl);

	/** The session manager's answer: the desktop, or NULL when there is none.
	 *  @return false for a desktop that cannot be told (nothing was sent) or a failed send */
	bool sesman_door_answer(int ctl, const SesmanDoorDesktop* desktop);

	/** The session manager: another user needs the port, the waiting server is to go if it can. */
	bool sesman_door_leave(int ctl);

	/** The waiting server, when ctl is readable. Does not wait.
	 *  @return 1 with the desktop, 0 when there is none, 2 for sesman_door_leave(), -1 when the
	 * session manager is gone or sent something else */
	int sesman_door_receive(int ctl, SesmanDoorDesktop* desktop);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_DOOR_H */
