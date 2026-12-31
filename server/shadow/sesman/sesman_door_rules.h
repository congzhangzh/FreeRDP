/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: when a shadow server waits for a login without a desktop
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_DOOR_RULES_H
#define FREERDP_SERVER_SHADOW_SESMAN_DOOR_RULES_H

/* The session manager's rules for the server that waits "at the door" (sesman_door.h): for whom
 * there is one, when to look again, and whose desktop it may ask for. Only decisions here; what
 * they are made from is read in sesman.c. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/** A door that has to stay shut, or that waits, is looked at again after this */
#define SESMAN_DOOR_LOOK_MS 300000u
/** The first try after one that failed; doubled each time, up to SESMAN_DOOR_LOOK_MS */
#define SESMAN_DOOR_RETRY_MS 10000u
/** The most a desktop may take to start for a door */
#define SESMAN_DOOR_START_MS 120000u

	/** What decides whether a server waits at the door */
	typedef struct
	{
		bool quic;        /**< --udp and --quic, and the port is ours */
		bool served;      /**< a server serves QUIC now */
		int64_t last;     /**< the user whose server served QUIC last, -1: none yet */
		bool member;      /**< that user may get a headless desktop */
		bool desktop;     /**< that user's desktop runs */
		bool others;      /**< another user could be meant: a second member of the group, or an
		                       account with a server certificate. A server waits then too, but only
		                       for the QUIC clients with a ticket for its user (sesman_ticket.h) */
		bool certificate; /**< that user's certificate and key are there, whole and readable */
	} SesmanDoorFacts;

	typedef enum
	{
		SESMAN_DOOR_OPEN = 0,
		SESMAN_DOOR_OPEN_TICKET, /**< for the clients with a ticket for that user: others can be
		                            meant */
		SESMAN_DOOR_NO_QUIC,
		SESMAN_DOOR_SERVED,
		SESMAN_DOOR_NOBODY,
		SESMAN_DOOR_NO_MEMBER,
		SESMAN_DOOR_DESKTOP,
		SESMAN_DOOR_NO_CERTIFICATE
	} SesmanDoorWhy;

	/** SESMAN_DOOR_OPEN, SESMAN_DOOR_OPEN_TICKET, or the first reason against it */
	SesmanDoorWhy sesman_door_why(const SesmanDoorFacts* facts);

	/** Whether a server may wait */
	bool sesman_door_is_open(SesmanDoorWhy why);

	/** That reason for a log line, without a user's name */
	const char* sesman_door_why_text(SesmanDoorWhy why);

	/** ms until the next look; failed: door servers in a row that ended without serving QUIC */
	unsigned sesman_door_wait(SesmanDoorWhy why, unsigned failed);

	/** The door that waits, and the desktop that starts for it */
	typedef struct
	{
		int64_t user;     /**< whose server waits, -1: none */
		bool starting;    /**< its desktop starts */
		uint64_t started; /**< since when, ms */
	} SesmanDoor;

	/** uid, named by the kernel, asks for the desktop at now (ms): whether to start it. Only the
	 *  door's own user, and one start at a time. */
	bool sesman_door_start(SesmanDoor* door, int64_t uid, uint64_t now);

	/** uid, named by the kernel, has logged in over TCP and needs QUIC: whether the server at the
	 *  door is asked to go. Only for another user, and not once somebody has logged in there. */
	bool sesman_door_yields(const SesmanDoor* door, int64_t uid);

#define SESMAN_DOOR_SWAPS 4
#define SESMAN_DOOR_SWAPS_MS 600000u

	/** When a ticket last made the server at the door go, ms; 0: never */
	typedef struct
	{
		uint64_t at[SESMAN_DOOR_SWAPS];
		size_t next;
	} SesmanDoorSwaps;

	/** Whether a ticket for another user may do it now: SESMAN_DOOR_SWAPS times in
	 *  SESMAN_DOOR_SWAPS_MS, whoever they are for, however many tickets somebody has. Counts it. */
	bool sesman_door_swap(SesmanDoorSwaps* swaps, uint64_t now);

	/** Whether the desktop that starts has taken too long */
	bool sesman_door_late(const SesmanDoor* door, uint64_t now);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_DOOR_RULES_H */
