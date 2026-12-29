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

#include "hub_line.h"
#include "hub_offer.h"

/* Two devices that the hub has introduced try to reach each other without it. Both knock at all
 * the other's places (hub_offer.h). At the first one that answers the app opens a line, as the one
 * to the hub is: both show their keys, and it counts only with the keys the two know from the seal.
 * Once it carries a session's packets the app says "take", and it is the direct line.
 *
 * When nothing comes up in time it is over, and the way through the hub stays. This opens no socket
 * and reads no clock. */

#define HUB_DIRECT_TIME (1000ULL * 1000 * 1000)      /* the app waits no longer for an answer */
#define HUB_DIRECT_MORE (500ULL * 1000 * 1000)       /* and so much more once there was one */
#define HUB_DIRECT_KEPT (10ULL * 1000 * 1000 * 1000) /* the computer's side */

typedef struct hubDirectTls hubDirectTls;
typedef struct hubDirect hubDirect;

typedef struct
{
	/** As for every line, only for the one that was taken; its send is for UDP. */
	hubCalls line;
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

hubDirectState hub_direct_service(hubDirect* direct, uint64_t now);
uint64_t hub_direct_due(const hubDirect* direct);

/** The one that was taken, or NULL. */
hubLine* hub_direct_line(const hubDirect* direct);
/** When its other side was heard last. */
uint64_t hub_direct_heard(const hubDirect* direct);
/** Where the other side is. */
void hub_direct_remote(const hubDirect* direct, struct sockaddr_storage* remote);

#endif /* FREERDP_SESSION_HUB_DIRECT_H */
