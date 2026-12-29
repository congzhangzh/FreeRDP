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

#include <stdlib.h>
#include <string.h>

#include "hub_direct.h"

#define MS (1000ULL * 1000)
#define KNOCK_SOON (50 * MS)
#define KNOCK_LATER (200 * MS)
#define KNOCK_SOON_TIME (500 * MS)
#define LEARNED 4 /* places from which somebody knocked who was not expected there */

struct hubDirectTls
{
	hubTls* tls;
	int server;
	const hubDirect* reading; /* whose line is in its handshake now */
};

typedef struct
{
	hubLine* line;
	int tried;
	struct sockaddr_storage to;
	uint64_t heard;
} hubWay;

struct hubDirect
{
	hubDirectTls* tls;
	hubDirectCalls calls;
	char key[HUB_FINGERPRINT];
	hubOffer mine;
	hubOffer theirs;
	struct sockaddr_storage learned[LEARNED];
	size_t learneds;
	struct sockaddr_storage local;
	socklen_t localLen;
	uint64_t queueLimit;
	uint64_t start; /* 0: not yet */
	uint64_t knock;
	uint64_t end;
	hubWay way;
	int taken;
};

/* Only the device that was introduced, whoever else finds the port. */
static int direct_may(void* user, const char* fingerprint)
{
	const hubDirectTls* tls = user;
	return tls->reading && (strcmp(tls->reading->key, fingerprint) == 0);
}

hubDirectTls* hub_direct_tls_new(int server, const char* keyFile, const char* certFile)
{
	hubDirectTls* tls = calloc(1, sizeof(hubDirectTls));
	if (!tls)
		return NULL;
	tls->server = server;
	tls->tls = hub_tls_new(server, keyFile, certFile, direct_may, tls);
	if (!tls->tls)
	{
		free(tls);
		return NULL;
	}
	hub_tls_direct(tls->tls);
	return tls;
}

void hub_direct_tls_pipe_window(hubDirectTls* tls, size_t bytes)
{
	hub_tls_pipe_window(tls->tls, bytes);
}

void hub_direct_tls_free(hubDirectTls* tls)
{
	if (!tls)
		return;
	hub_tls_free(tls->tls);
	free(tls);
}

/* ---- what its line calls ---- */

/* An app uses only the line it takes: a packet that overtakes the word says the same. */
static int direct_take(hubDirect* direct, const hubLine* line)
{
	if (line != direct->way.line)
		return 0;
	if (direct->tls->server)
		direct->taken = 1;
	return direct->taken;
}

static void direct_send(void* user, hubLine* line, const struct sockaddr* to, socklen_t toLen,
                        const uint8_t* data, size_t len)
{
	const hubDirect* direct = user;
	direct->calls.line.send(direct->calls.line.user, line, to, toLen, data, len);
}

static void direct_packet(void* user, hubLine* line, uint32_t flow, const uint8_t* data, size_t len)
{
	hubDirect* direct = user;
	if (direct_take(direct, line))
		direct->calls.line.packet(direct->calls.line.user, line, flow, data, len);
}

static void direct_text(void* user, hubLine* line, const char* text)
{
	hubDirect* direct = user;
	if (direct_take(direct, line) && (strcmp(text, "take") != 0))
		direct->calls.line.text(direct->calls.line.user, line, text);
}

static void direct_pipe(void* user, hubLine* line, int64_t pipe, const uint8_t* data, size_t len,
                        int end)
{
	hubDirect* direct = user;
	if (direct_take(direct, line))
		direct->calls.line.pipe(direct->calls.line.user, line, pipe, data, len, end);
}

static void direct_pipe_sent(void* user, hubLine* line, int64_t pipe, size_t len)
{
	const hubDirect* direct = user;
	direct->calls.line.pipe_sent(direct->calls.line.user, line, pipe, len);
}

static void direct_pipe_gone(void* user, hubLine* line, int64_t pipe, int broken)
{
	const hubDirect* direct = user;
	direct->calls.line.pipe_gone(direct->calls.line.user, line, pipe, broken);
}

static hubCalls direct_calls(hubDirect* direct)
{
	return (hubCalls){ .user = direct,
		               .send = direct_send,
		               .packet = direct_packet,
		               .text = direct_text,
		               .pipe = direct_pipe,
		               .pipe_sent = direct_pipe_sent,
		               .pipe_gone = direct_pipe_gone };
}

/* ---- trying ---- */

hubDirect* hub_direct_new(hubDirectTls* tls, const hubDirectCalls* calls, const char* key,
                          const hubOffer* mine, const hubOffer* theirs,
                          const struct sockaddr* local, socklen_t localLen, uint64_t queueLimit,
                          uint64_t now)
{
	hubDirect* direct = calloc(1, sizeof(hubDirect));
	if (!direct || (strlen(key) != HUB_FINGERPRINT - 1))
	{
		free(direct);
		return NULL;
	}
	direct->tls = tls;
	direct->calls = *calls;
	memcpy(direct->key, key, sizeof(direct->key));
	direct->mine = *mine;
	direct->theirs = *theirs;
	memcpy(&direct->local, local, localLen);
	direct->localLen = localLen;
	direct->queueLimit = queueLimit;
	direct->end = now + HUB_DIRECT_KEPT;
	return direct;
}

void hub_direct_start(hubDirect* direct, uint64_t at)
{
	direct->start = direct->knock = at;
	direct->end = at + (direct->tls->server ? HUB_DIRECT_KEPT : HUB_DIRECT_TIME);
}

static void direct_way_end(hubWay* way, uint64_t now)
{
	if (way->line)
		hub_line_close(way->line, now);
	hub_line_free(way->line);
	way->line = NULL;
}

void hub_direct_free(hubDirect* direct, uint64_t now)
{
	if (!direct)
		return;
	direct_way_end(&direct->way, now);
	free(direct);
}

static void direct_knock(const hubDirect* direct, const struct sockaddr_storage* to, int answer)
{
	uint8_t knock[HUB_KNOCK];
	hub_knock_write(knock, answer, direct->theirs.secret);
	direct->calls.line.send(direct->calls.line.user, NULL, (const struct sockaddr*)to,
	                        hub_address_len(to), knock, sizeof(knock));
}

static void direct_learn(hubDirect* direct, const struct sockaddr_storage* from)
{
	for (size_t x = 0; x < direct->theirs.count; x++)
	{
		if (!direct->theirs.places[x].tcp &&
		    hub_address_same(&direct->theirs.places[x].address, from))
			return;
	}
	for (size_t x = 0; x < direct->learneds; x++)
	{
		if (hub_address_same(&direct->learned[x], from))
			return;
	}
	if (direct->learneds < LEARNED)
		direct->learned[direct->learneds++] = *from;
}

/* The app opens a line at the first place that answers. */
static void direct_call(hubDirect* direct, const struct sockaddr_storage* to, uint64_t now)
{
	hubWay* way = &direct->way;
	if (direct->tls->server || way->tried)
		return;
	const hubCalls calls = direct_calls(direct);
	way->tried = 1;
	way->to = *to;
	way->heard = now;
	way->line = hub_line_connect_as(
	    direct->tls->tls, &calls, direct->theirs.secret, (const struct sockaddr*)&direct->local,
	    direct->localLen, (const struct sockaddr*)to, hub_address_len(to), direct->queueLimit, now);
	if (way->line && (direct->end < now + HUB_DIRECT_MORE))
		direct->end = now + HUB_DIRECT_MORE;
}

/* what belongs to a line */
static void direct_read(hubDirect* direct, hubWay* way, const struct sockaddr_storage* from,
                        const uint8_t* data, size_t len, uint64_t now)
{
	way->heard = now;
	direct->tls->reading = direct;
	(void)hub_line_read(way->line, (const struct sockaddr*)from, hub_address_len(from), data, len,
	                    now); /* one that ended: hub_direct_service() */
	direct->tls->reading = NULL;
}

int hub_direct_packet(hubDirect* direct, const struct sockaddr_storage* from, const uint8_t* data,
                      size_t len, uint64_t now)
{
	hubWay* way = &direct->way;
	const int knock = hub_knock_read(data, len, direct->mine.secret);
	if (knock == 1)
	{
		direct_knock(direct, from, 1);
		if (!way->line)
			direct_learn(direct, from);
	}
	else if (knock == 2)
		direct_call(direct, from, now);
	if (knock)
		return 1;
	if (way->line && hub_line_owns(way->line, data, len))
	{
		direct_read(direct, way, from, data, len, now);
		return 1;
	}
	if (!direct->tls->server || way->line || !hub_line_is_first(data, len, direct->mine.secret))
		return 0;
	const hubCalls calls = direct_calls(direct);
	way->line = hub_line_accept(
	    direct->tls->tls, &calls, NULL, 0, (const struct sockaddr*)&direct->local, direct->localLen,
	    (const struct sockaddr*)from, hub_address_len(from), data, len, direct->queueLimit, now);
	if (way->line)
		direct_read(direct, way, from, data, len, now);
	return 1;
}

hubDirectState hub_direct_service(hubDirect* direct, uint64_t now)
{
	hubWay* way = &direct->way;
	const int over = way->line && (hub_line_service(way->line, now) != 0);
	/* one that was taken stays until hub_direct_free(): its pipes belong to somebody */
	if (direct->taken)
		return over ? HUB_DIRECT_OVER : HUB_DIRECT_OPEN;
	if (over)
		direct_way_end(way, now);
	/* it fits only when the other side has answered in the line: so it took our key as well */
	if (!direct->tls->server && way->line && hub_line_fits(way->line))
	{
		direct->taken = 1;
		(void)hub_line_text(way->line, "take");
		return hub_line_service(way->line, now) == 0 ? HUB_DIRECT_OPEN : HUB_DIRECT_OVER;
	}
	if ((now >= direct->end) || (way->tried && !way->line))
		return HUB_DIRECT_OVER;
	if (!direct->start || (now < direct->knock) || way->line)
		return HUB_DIRECT_TRYING;
	for (size_t x = 0; x < direct->theirs.count; x++)
	{
		if (!direct->theirs.places[x].tcp)
			direct_knock(direct, &direct->theirs.places[x].address, 0);
	}
	for (size_t x = 0; x < direct->learneds; x++)
		direct_knock(direct, &direct->learned[x], 0);
	direct->knock = now + (now - direct->start < KNOCK_SOON_TIME ? KNOCK_SOON : KNOCK_LATER);
	return HUB_DIRECT_TRYING;
}

uint64_t hub_direct_due(const hubDirect* direct)
{
	uint64_t due = direct->taken ? UINT64_MAX : direct->end;
	if (direct->way.line)
	{
		const uint64_t line = hub_line_due(direct->way.line);
		return line < due ? line : due;
	}
	return direct->start && (direct->knock < due) ? direct->knock : due;
}

hubLine* hub_direct_line(const hubDirect* direct)
{
	return direct->taken ? direct->way.line : NULL;
}

uint64_t hub_direct_heard(const hubDirect* direct)
{
	return direct->way.heard;
}

void hub_direct_remote(const hubDirect* direct, struct sockaddr_storage* remote)
{
	hub_line_remote(direct->way.line, remote);
}
