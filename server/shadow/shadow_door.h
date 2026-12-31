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

#ifndef FREERDP_SERVER_SHADOW_DOOR_H
#define FREERDP_SERVER_SHADOW_DOOR_H

#include <freerdp/config.h>
#include <freerdp/server/shadow.h>

#include "sesman/sesman_door.h"

/* /sesman-door: the session manager starts this server while its user has no desktop
 * (sesman/sesman_door.h). It takes clients and checks their login with a subsystem that can do
 * nothing else. After a good login it asks for the desktop, and the client waits, connected. With
 * the session manager's answer the server's own thread opens the desktop with the real subsystem,
 * and this server is one like every other. Built only with WITH_SHADOW_SESMAN_UDP. */

/** Clients at the door, the most: any other is refused at once */
#define SHADOW_DOOR_CLIENTS_MAX 16
/** From the connection to the login: a person may still be reading about the certificate */
#define SHADOW_DOOR_LOGIN_MS 120000
/** From the login to the desktop */
#define SHADOW_DOOR_DESKTOP_MS 120000
/** How often a server without a client looks whether an update has replaced its program */
#define SHADOW_DOOR_LOOK_MS 60000
/** The session manager comes within this time after the start, or the server ends */
#define SHADOW_DOOR_SESMAN_MS 30000

typedef struct rdp_shadow_door rdpShadowDoor;

typedef enum
{
	SHADOW_DOOR_NOTHING, /**< nothing new */
	SHADOW_DOOR_GO,      /**< the desktop is there: to be opened */
	SHADOW_DOOR_LEAVE,   /**< another user needs QUIC: the server ends if nobody is connected */
	SHADOW_DOOR_OVER     /**< the session manager is gone, or never came: the server ends */
} SHADOW_DOOR_NEWS;

typedef enum
{
	SHADOW_DOOR_OPEN,       /**< the desktop is open */
	SHADOW_DOOR_NO_DESKTOP, /**< it did not start, or not in time */
	SHADOW_DOOR_ENDS        /**< the server ends */
} SHADOW_DOOR_ANSWER;

#ifdef __cplusplus
extern "C"
{
#endif

	void shadow_door_free(rdpShadowDoor* door);

	WINPR_ATTR_MALLOC(shadow_door_free, 1)
	WINPR_ATTR_NODISCARD
	rdpShadowDoor* shadow_door_new(void);

	/** The subsystem of a server without a desktop: a login check, one at a time, and nothing
	 *  else. The door's own, freed with it; it has to be initialised (shadow_subsystem_init()). */
	WINPR_ATTR_NODISCARD
	rdpShadowSubsystem* shadow_door_subsystem(rdpShadowDoor* door);

	/* the server's thread */

	/** The session manager's control socket, the door's from here on. serves: this server got
	 *  QUIC; without it the door is over. Only the first one is kept. */
	void shadow_door_take(rdpShadowDoor* door, int ctl, BOOL serves);

	/** Signalled when shadow_door_check() has something to read; nullptr: nothing to wait for */
	WINPR_ATTR_NODISCARD
	HANDLE shadow_door_event(rdpShadowDoor* door);

	/** Never waits. now: GetTickCount64() */
	WINPR_ATTR_NODISCARD
	SHADOW_DOOR_NEWS shadow_door_check(rdpShadowDoor* door, UINT64 now, SesmanDoorDesktop* desktop);

	/** Whether an update has replaced this server's program on disk. exe: "/proc/self/exe" */
	WINPR_ATTR_NODISCARD
	BOOL shadow_door_is_replaced(const char* exe);

	/** The desktop is open, or (FALSE) will never be: whoever waits goes on */
	void shadow_door_opened(rdpShadowDoor* door, BOOL opened);

	/* any thread */

	/** Whether one more client may come to the clients that are here */
	WINPR_ATTR_NODISCARD
	BOOL shadow_door_has_room(rdpShadowDoor* door, size_t clients);

	/** When a client that connects now has to be logged in; 0: no limit, the desktop is open */
	WINPR_ATTR_NODISCARD
	UINT64 shadow_door_login_by(rdpShadowDoor* door, UINT64 now);

	WINPR_ATTR_NODISCARD
	BOOL shadow_door_is_open(rdpShadowDoor* door);

	/** Whether a client with this authStatus may go on: at the door only one whose login was
	 *  checked here and is good (0 or more), whatever the connection's security says. */
	WINPR_ATTR_NODISCARD
	BOOL shadow_door_lets_in(rdpShadowDoor* door, int authStatus);

	/** After a good login: asks for the desktop, unless somebody did, and waits up to ms.
	 *  stop: the server's StopEvent */
	WINPR_ATTR_NODISCARD
	SHADOW_DOOR_ANSWER shadow_door_wait(rdpShadowDoor* door, HANDLE stop, UINT32 ms);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_DOOR_H */
