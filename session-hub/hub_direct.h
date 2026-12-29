/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: a line from device to device, without the hub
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

#ifndef FREERDP_SESSION_HUB_DIRECT_H
#define FREERDP_SESSION_HUB_DIRECT_H

#include <poll.h>

#include "hub_line.h"
#include "hub_offer.h"
#include "hub_stream.h"

/* Two devices that the hub has introduced try to reach each other without it. Both knock at all
 * the other's places (hub_offer.h). At the first one that answers the app opens a line, as the one
 * to the hub is: both show their keys, and it counts only with the keys the two know from the seal.
 * Once it carries a session's packets the app says "take", and it is the direct line.
 *
 * Beside it both call all the other's TCP places, and listen there. The same knock and the same
 * line go through the first TCP connection that comes up (hub_stream.h); it is taken when UDP gives
 * no answer. Because both call at the same moments, from the port the hub has seen, this goes
 * through two routers as well: each takes the other's call for the answer to its own, and the two
 * calls become one connection.
 *
 * When nothing comes up in time it is over, and the way through the hub stays. This opens no socket
 * and reads no clock. */

#define HUB_DIRECT_TIME (1000ULL * 1000 * 1000)      /* the app waits no longer for an answer */
#define HUB_DIRECT_MORE (500ULL * 1000 * 1000)       /* and so much more once there was one */
#define HUB_DIRECT_UDP (400ULL * 1000 * 1000)        /* so long only UDP is taken */
#define HUB_DIRECT_KEPT (10ULL * 1000 * 1000 * 1000) /* the computer's side */

typedef struct hubDirectTls hubDirectTls;
typedef struct hubDirect hubDirect;

typedef struct
{
	/** As for every line, only for the one that was taken; its send is for UDP. */
	hubCalls line;
	/** Calls this place, from the port that was offered. @return NULL: it can't be called now */
	hubStream* (*dial)(void* user, const struct sockaddr_storage* to);
} hubDirectCalls;

typedef enum
{
	HUB_DIRECT_TRYING,
	HUB_DIRECT_OPEN,
	HUB_DIRECT_OVER
} hubDirectState;

hubDirectTls* hub_direct_tls_new(int server, const char* keyFile, const char* certFile);
void hub_direct_tls_pipe_window(hubDirectTls* tls, size_t bytes);
void hub_direct_tls_free(hubDirectTls* tls);

/** @param key the other device's, as the seal has shown it: the line opens with no other */
hubDirect* hub_direct_new(hubDirectTls* tls, const hubDirectCalls* calls, const char* key,
                          const hubOffer* mine, const hubOffer* theirs,
                          const struct sockaddr* local, socklen_t localLen, uint64_t queueLimit,
                          uint64_t now);
/** Both sides should begin at the same moment: then neither knock comes too early. */
void hub_direct_start(hubDirect* direct, uint64_t at);
/** Says goodbye. */
void hub_direct_free(hubDirect* direct, uint64_t now);

/** @return 1: this packet was for it */
int hub_direct_packet(hubDirect* direct, const struct sockaddr_storage* from, const uint8_t* data,
                      size_t len, uint64_t now);

/** Somebody called our port, and this was the first packet in it.
 * @return 1: it knew the secret; the connection is ours now */
int hub_direct_called(hubDirect* direct, hubStream* stream, const struct sockaddr_storage* from,
                      const uint8_t* data, size_t len, uint64_t now);

/** The sockets of its TCP connections. @return how many */
size_t hub_direct_poll(const hubDirect* direct, struct pollfd* fds, size_t max);
/** One of them has something. */
void hub_direct_socket(hubDirect* direct, int sock, uint64_t now);
#define HUB_DIRECT_SOCKETS (HUB_PLACES + 8)

hubDirectState hub_direct_service(hubDirect* direct, uint64_t now);
uint64_t hub_direct_due(const hubDirect* direct);

/** The one that was taken, or NULL. */
hubLine* hub_direct_line(const hubDirect* direct);
int hub_direct_is_tcp(const hubDirect* direct);
/** When its other side was heard last. */
uint64_t hub_direct_heard(const hubDirect* direct);
#endif /* FREERDP_SESSION_HUB_DIRECT_H */
