/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: how many new connections one device may make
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

#ifndef FREERDP_SESSION_HUB_LIMIT_H
#define FREERDP_SESSION_HUB_LIMIT_H

#include <stddef.h>
#include <stdint.h>

#include "hub_register.h"

/* A device that is in the circle still must not try passwords for ever. One password goes with one
 * connection to our desktop server, so new connections are counted, for each device's whole key:
 * so many at once, then one more each time. Not by address: many devices may share one, and one
 * device may have many. */
#define HUB_TRIES 30
#define HUB_TRY_TIME (30ULL * 1000 * 1000 * 1000)
#define HUB_LIMIT_KEYS (2 * HUB_DEVICES)

typedef struct
{
	char key[HUB_FINGERPRINT];
	uint64_t until; /* when it has all its tries again; before now: nothing to remember */
} hubStore;

/* all zero: nobody has tried anything */
typedef struct
{
	hubStore stores[HUB_LIMIT_KEYS];
} hubLimit;

/** @return 0: one more may go; else how long this device has to wait (ns) */
uint64_t hub_limit_wait(const hubLimit* limit, const char* key, uint64_t now);

/** One went. Only after hub_limit_wait() returned 0. */
void hub_limit_count(hubLimit* limit, const char* key, uint64_t now);

/** It never reached a desktop server, so no password could follow: it doesn't count. */
void hub_limit_back(hubLimit* limit, const char* key);

#define HUB_CID_MAX 20

/* the QUIC connection an app has from one port */
typedef struct
{
	uint8_t cid[HUB_CID_MAX]; /* the number the server gave it, the newest only */
	uint8_t len;              /* 0: none yet */
	uint8_t counted;
} hubSeen;

/** Looks at a packet from the server, which names the number it gives a new connection. */
void hub_seen_server(hubSeen* seen, const uint8_t* data, size_t len);

/** Looks at a packet from the app. A QUIC connection counts when the app uses the server's number
 * to finish the handshake: before that no password can be sent, and a packet that comes twice, or
 * a first packet that gets no answer, is no connection. A number that the server did not give, or
 * gave to an earlier connection, finishes none.
 * @param room may a new one go?
 * @return 0: pass it on, nothing new; 1: pass it on, a new connection; -1: don't */
int hub_seen_packet(hubSeen* seen, const uint8_t* data, size_t len, int room);

#endif /* FREERDP_SESSION_HUB_LIMIT_H */
