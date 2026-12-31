/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: the second seal, from helper to helper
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

#ifndef FREERDP_SESSION_HUB_SEAL_H
#define FREERDP_SESSION_HUB_SEAL_H

#include "hub_line.h"

/* The line ends at the hub. A TCP connection of the app begins with the user's name in clear, so
 * the two helpers put a TLS 1.3 of their own around it, with the keys the devices already have:
 * the hub passes on what it can't read. It opens no socket: sealed bytes go out through a call. */

typedef struct hubSealTls hubSealTls;
typedef struct hubSeal hubSeal;

typedef struct
{
	void* user;
	void (*sealed)(void* user, const uint8_t* data, size_t len); /* for the other helper */
	void (*plain)(void* user, const uint8_t* data, size_t len);
	/** may be NULL: both have shown their keys, and no plain byte was handed on yet */
	void (*greeted)(void* user, const char* fingerprint);
} hubSealCalls;

typedef enum
{
	HUB_SEAL_OK,
	HUB_SEAL_END,   /* the other helper said that nothing more comes */
	HUB_SEAL_BROKEN /* or a key that may not be */
} hubSealState;

hubSealTls* hub_seal_tls_new(int server, const char* keyFile, const char* certFile, hubMay may,
                             void* user);
/** For the words between a browser and the hub only: another name in the handshake, so nothing said
 * in it is worth anything between two devices. */
void hub_seal_tls_words(hubSealTls* tls);
/** TLS 1.3's own suites in another order: a browser has no AES in hardware here. */
void hub_seal_tls_prefer(hubSealTls* tls, const char* suites);
void hub_seal_tls_free(hubSealTls* tls);

/** The app's side speaks first: its first bytes go out in here. */
hubSeal* hub_seal_new(const hubSealTls* tls, const hubSealCalls* calls);

/** The same, but only to see the other side's key: it ends there and carries nothing. */
hubSeal* hub_seal_ask(const hubSealTls* tls, const hubSealCalls* calls);

/** The caller only wants to see our key. Known once the seal is open. */
int hub_seal_asked(const hubSeal* seal);

/** The same, for the words of the two helpers about a line without the hub: what they write never
 * reaches the app or the desktop server. */
hubSeal* hub_seal_way(const hubSealTls* tls, const hubSealCalls* calls);
int hub_seal_ways(const hubSeal* seal);
void hub_seal_free(hubSeal* seal);

hubSealState hub_seal_read(hubSeal* seal, const uint8_t* data, size_t len);

/** Both have shown their keys: only now anything of the app may go. */
int hub_seal_open(const hubSeal* seal);
const char* hub_seal_fingerprint(const hubSeal* seal);
int hub_seal_write(hubSeal* seal, const uint8_t* data, size_t len);

/** Nothing more comes from here. */
void hub_seal_end(hubSeal* seal);

#endif /* FREERDP_SESSION_HUB_SEAL_H */
