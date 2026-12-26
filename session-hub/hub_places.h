/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: who may wait at the door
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

#ifndef FREERDP_SESSION_HUB_PLACES_H
#define FREERDP_SESSION_HUB_PLACES_H

#include <stddef.h>
#include <sys/socket.h>

/* A new line holds one of the hub's places before anybody knows who it is. These two limits keep
 * one address, and all strangers together, from taking the places of the devices on the list. An
 * address is a proven one here: QUIC's Retry comes before a place is given. */
#define HUB_WAITING_ONE 8 /* lines from one address that have not said hello */
#define HUB_WAITING 32    /* lines in all whose key is not (yet) known to be on the list */

typedef struct
{
	size_t one;
	size_t all;
} hubWaiting;

/** The same sender, whatever the port. Of an IPv6 address the first 64 bits count: the rest its
 * owner chooses freely. */
int hub_same_host(const struct sockaddr* a, const struct sockaddr* b);

/** Counts a line that has not said hello, for a new one that comes from `from`.
 * @param listed its key was shown and is on the list */
void hub_waiting_add(hubWaiting* waiting, const struct sockaddr* line, int listed,
                     const struct sockaddr* from);

/** May the new one have a place? If not it gets no answer: it asks again by itself a second later,
 * and a device on the list has said hello long before. */
int hub_waiting_room(const hubWaiting* waiting);

#endif /* FREERDP_SESSION_HUB_PLACES_H */
