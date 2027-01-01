/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: one page and its connection to the desktop server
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

#ifndef FREERDP_WEB_GATEWAY_LINK_H
#define FREERDP_WEB_GATEWAY_LINK_H

#include <netinet/in.h>
#include <poll.h>

#include "gw_frame.h"
#include "gw_request.h"

/* ms. The tests build the program a second time with short ones. */
#ifndef GW_SILENT_TIME
/* A browser connects first and then asks the person whether the page may: it is silent meanwhile,
 * and the page itself waits 60 s for the answer */
#define GW_SILENT_TIME 60000
#endif
#ifndef GW_REQUEST_TIME
#define GW_REQUEST_TIME 10000 /* for the whole request, from its first byte on */
#endif
#ifndef GW_CONNECT_TIME
#define GW_CONNECT_TIME 10000 /* the server is on this computer */
#endif
#ifndef GW_STALL_TIME
#define GW_STALL_TIME 30000 /* one side takes nothing of what waits for it */
#endif
#ifndef GW_END_TIME
#define GW_END_TIME 30000 /* from the first side that ended to the last byte of the other */
#endif
#define GW_REFUSED_TIME 2000 /* to fetch the answer */
#define GW_STOP_TIME 2000    /* to say goodbye when the program ends */

typedef struct
{
	struct sockaddr_in server;
	struct sockaddr_in from; /* our own address towards it */
	const char* origins;
	bool full; /* no place left for one more page */
} gwConfig;

typedef enum
{
	GW_IS_SILENT,  /* not a byte yet */
	GW_IS_ASKING,  /* in its request */
	GW_IS_CALLING, /* let in; the server is being called */
	GW_IS_OPEN     /* bytes go through; or only the end is left, after a refusal too */
} gwStage;

/* Two ways, each with one buffer of fixed size: it is filled again only once it is empty, so
 * whoever reads slowly slows down the one who writes, and nobody fills our memory. */
typedef struct
{
	gwStage stage;
	int page;
	int server; /* -1: none (yet) */
	uint64_t since;
	uint64_t asked;    /* its first byte came, or its refusal went */
	uint64_t deadline; /* whatever happens until then; 0: none */
	char name[INET6_ADDRSTRLEN + 10];
	gwRequest request;
	bool refused;
	gwFrames frames;
	const char* why; /* it ends, in words */

	uint8_t up[GW_DATA_MAX]; /* to the server */
	size_t upAt, upEnd;
	uint64_t upTime; /* when the last byte of it went, or it was filled */
	uint64_t upBytes;
	uint8_t down[GW_HEAD_MAX + GW_DATA_MAX]; /* to the page */
	size_t downAt, downEnd;
	uint64_t downTime;
	uint64_t downBytes;

	bool pageTalks; /* its frames are still read; else what comes is thrown away */
	bool pageEnded; /* nothing comes from it any more */
	bool pageShut;  /* nothing goes to it any more */
	bool lastSent;  /* the last bytes for it (a close, a refusal) are in "down" or gone */
	uint16_t code;  /* the code to close with, once it is time to; 0: not yet */
	bool serverEnded;
	bool serverShut;
} gwLink;

/** One line to stderr. */
void gw_log(const char* format, ...) __attribute__((format(printf, 1, 2)));

/** The same for what anybody can cause without being let in: a few lines a second, and then how
 * many more there were. Else they could fill the log until the lines that matter are dropped. */
void gw_log_some(uint64_t now, const char* format, ...) __attribute__((format(printf, 2, 3)));

/** @return an accepted connection, which it owns from now on, or NULL: closed again */
gwLink* gw_link_new(int page, const struct sockaddr_storage* peer, uint64_t now);

/** What to wait for; an fd of -1: nothing. */
void gw_link_wait(const gwLink* l, struct pollfd* page, struct pollfd* server);

/** @return when to call gw_link_go() at the latest; 0: no need to */
uint64_t gw_link_deadline(const gwLink* l);

/** Something has come that gw_link_wait() asked for, or the deadline has.
 * @return false: it is over, for gw_link_free() */
bool gw_link_go(gwLink* l, const gwConfig* cfg, uint64_t now);

/** The program ends: says so to the page.
 * @return false: it is over */
bool gw_link_stop(gwLink* l, const gwConfig* cfg, uint64_t now);

void gw_link_free(gwLink* l);

#endif /* FREERDP_WEB_GATEWAY_LINK_H */
