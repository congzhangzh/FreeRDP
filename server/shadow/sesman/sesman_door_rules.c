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

#include "sesman_door_rules.h"

SesmanDoorWhy sesman_door_why(const SesmanDoorFacts* facts)
{
	if (!facts->quic)
		return SESMAN_DOOR_NO_QUIC;
	if (facts->served)
		return SESMAN_DOOR_SERVED;
	if (facts->last < 0)
		return SESMAN_DOOR_NOBODY;
	if (!facts->member)
		return SESMAN_DOOR_NO_MEMBER;
	if (facts->desktop)
		return SESMAN_DOOR_DESKTOP;
	/* a server that finds none makes one: a new question for every client that knows the old one */
	if (!facts->certificate)
		return SESMAN_DOOR_NO_CERTIFICATE;
	/* a client of the other user, one from before 2026-12-12, would see the first user's
	 * certificate as a changed one: only who has a ticket for the first user gets there */
	return facts->others ? SESMAN_DOOR_OPEN_TICKET : SESMAN_DOOR_OPEN;
}

bool sesman_door_is_open(SesmanDoorWhy why)
{
	return (why == SESMAN_DOOR_OPEN) || (why == SESMAN_DOOR_OPEN_TICKET);
}

const char* sesman_door_why_text(SesmanDoorWhy why)
{
	switch (why)
	{
		case SESMAN_DOOR_OPEN:
			return "a server waits for a login";
		case SESMAN_DOOR_OPEN_TICKET:
			return "a server waits for a login, over QUIC only of the clients with a ticket for "
			       "its user";
		case SESMAN_DOOR_NO_QUIC:
			return "this session manager does not relay QUIC";
		case SESMAN_DOOR_SERVED:
			return "a server serves QUIC";
		case SESMAN_DOOR_NOBODY:
			return "no user's server has served QUIC yet";
		case SESMAN_DOOR_NO_MEMBER:
			return "the user who served QUIC last gets no headless desktop";
		case SESMAN_DOOR_DESKTOP:
			return "the desktop of the user who served QUIC last runs";
		case SESMAN_DOOR_NO_CERTIFICATE:
			return "the certificate of the user who served QUIC last cannot be read";
	}
	return "?";
}

unsigned sesman_door_wait(SesmanDoorWhy why, unsigned failed)
{
	if (!sesman_door_is_open(why) || (failed == 0))
		return SESMAN_DOOR_LOOK_MS;
	unsigned wait = SESMAN_DOOR_RETRY_MS;
	for (unsigned x = 1; (x < failed) && (wait < SESMAN_DOOR_LOOK_MS); x++)
		wait *= 2;
	return (wait < SESMAN_DOOR_LOOK_MS) ? wait : SESMAN_DOOR_LOOK_MS;
}

bool sesman_door_start(SesmanDoor* door, int64_t uid, uint64_t now)
{
	if ((uid < 0) || (door->user != uid) || door->starting)
		return false;
	door->starting = true;
	door->started = now;
	return true;
}

bool sesman_door_yields(const SesmanDoor* door, int64_t uid)
{
	return (uid >= 0) && (door->user >= 0) && (door->user != uid) && !door->starting;
}

bool sesman_door_swap(SesmanDoorSwaps* swaps, uint64_t now)
{
	uint64_t* oldest = &swaps->at[swaps->next];
	if ((*oldest != 0) && (now - *oldest < SESMAN_DOOR_SWAPS_MS))
		return false;
	*oldest = now;
	swaps->next = (swaps->next + 1) % SESMAN_DOOR_SWAPS;
	return true;
}

bool sesman_door_late(const SesmanDoor* door, uint64_t now)
{
	return door->starting && (now >= door->started) &&
	       (now - door->started >= SESMAN_DOOR_START_MS);
}
