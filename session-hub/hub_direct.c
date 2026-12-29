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
#define DIAL_AGAIN (250 * MS) /* a place that refused: its port may not be open yet */
#define LEARNED 4             /* places from which somebody knocked who was not expected there */

struct hubDirectTls
{
	hubTls* tls;
	int server;
	const hubDirect* reading; /* whose line is in its handshake now */
};

enum
{
	WAY_UDP,
	WAY_TCP,
	WAYS
};

typedef struct
{
	hubLine* line;
	hubStream* stream; /* of WAY_TCP: one of the connections below */
	struct sockaddr_storage to;
	uint64_t heard;
} hubWay;

/* one TCP connection, or a place that is called again */
typedef struct
{
	hubStream* stream;
	struct sockaddr_storage to;
	int knocked;
	int gone;       /* it was up, and ended: not again */
	uint64_t again; /* when to call it (again); 0: never */
} hubCall;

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
	hubWay ways[WAYS];
	hubCall called[HUB_DIRECT_SOCKETS];
	size_t callCount;
	const hubWay* taken;
	int failed[WAYS]; /* a line that did not open: one try each */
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
	for (size_t x = 0; direct->tls->server && !direct->taken && (x < WAYS); x++)
	{
		if (direct->ways[x].line == line)
			direct->taken = &direct->ways[x];
	}
	return direct->taken && (direct->taken->line == line);
}

static void direct_send(void* user, hubLine* line, const struct sockaddr* to, socklen_t toLen,
                        const uint8_t* data, size_t len)
{
	const hubDirect* direct = user;
	const hubWay* tcp = &direct->ways[WAY_TCP];
	if (tcp->line && (tcp->line == line))
	{
		if (tcp->stream) /* one that is over: seen when it is read */
			(void)hub_stream_send(tcp->stream, data, len);
	}
	else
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
	for (size_t x = 0; x < direct->theirs.count; x++)
	{
		if (direct->theirs.places[x].tcp && (direct->callCount < HUB_PLACES))
			direct->called[direct->callCount++] =
			    (hubCall){ .to = direct->theirs.places[x].address, .again = at };
	}
}

static void direct_way_end(hubDirect* direct, size_t x, uint64_t now)
{
	hubWay* way = &direct->ways[x];
	if (way->line)
		hub_line_close(way->line, now);
	hub_line_free(way->line);
	way->line = NULL;
	way->stream = NULL;
	direct->failed[x] = 1;
}

/* closes the TCP connections, all but this one */
static void direct_hang_up(hubDirect* direct, const hubStream* but)
{
	for (size_t x = 0; x < direct->callCount; x++)
	{
		hubCall* call = &direct->called[x];
		call->again = 0;
		if (but && (call->stream == but))
			continue;
		hub_stream_free(call->stream);
		call->stream = NULL;
	}
}

void hub_direct_free(hubDirect* direct, uint64_t now)
{
	if (!direct)
		return;
	direct_way_end(direct, WAY_UDP, now);
	direct_way_end(direct, WAY_TCP, now);
	direct_hang_up(direct, NULL);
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

/* The app opens a line at the first place that answers, one over UDP and one over TCP. */
static void direct_open(hubDirect* direct, size_t x, hubStream* stream,
                        const struct sockaddr_storage* to, uint64_t now)
{
	hubWay* way = &direct->ways[x];
	if (direct->tls->server || direct->taken || way->line || direct->failed[x])
		return;
	const hubCalls calls = direct_calls(direct);
	*way = (hubWay){ .stream = stream, .to = *to, .heard = now };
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

/* The computer's side: a first packet with our secret for a number opens a line. */
static int direct_accept(hubDirect* direct, size_t x, hubStream* stream,
                         const struct sockaddr_storage* from, const uint8_t* data, size_t len,
                         uint64_t now)
{
	hubWay* way = &direct->ways[x];
	if (!direct->tls->server || direct->taken || way->line ||
	    !hub_line_is_first(data, len, direct->mine.secret))
		return 0;
	const hubCalls calls = direct_calls(direct);
	*way = (hubWay){ .stream = stream, .to = *from, .heard = now };
	way->line = hub_line_accept(
	    direct->tls->tls, &calls, NULL, 0, (const struct sockaddr*)&direct->local, direct->localLen,
	    (const struct sockaddr*)from, hub_address_len(from), data, len, direct->queueLimit, now);
	if (way->line)
		direct_read(direct, way, from, data, len, now);
	return 1;
}

int hub_direct_packet(hubDirect* direct, const struct sockaddr_storage* from, const uint8_t* data,
                      size_t len, uint64_t now)
{
	hubWay* way = &direct->ways[WAY_UDP];
	const int knock = hub_knock_read(data, len, direct->mine.secret);
	if (knock == 1)
	{
		direct_knock(direct, from, 1);
		if (!way->line)
			direct_learn(direct, from);
	}
	else if (knock == 2)
		direct_open(direct, WAY_UDP, NULL, from, now);
	if (knock)
		return 1;
	if (way->line && hub_line_owns(way->line, data, len))
	{
		direct_read(direct, way, from, data, len, now);
		return 1;
	}
	return direct_accept(direct, WAY_UDP, NULL, from, data, len, now);
}

/* ---- over TCP ---- */

static void call_knock(const hubDirect* direct, hubCall* call, int answer)
{
	uint8_t knock[HUB_KNOCK];
	hub_knock_write(knock, answer, direct->theirs.secret);
	(void)hub_stream_send(call->stream, knock, sizeof(knock));
}

static void call_packet(hubDirect* direct, hubCall* call, const uint8_t* data, size_t len,
                        uint64_t now)
{
	hubWay* way = &direct->ways[WAY_TCP];
	const int knock = hub_knock_read(data, len, direct->mine.secret);
	if (knock == 1)
		call_knock(direct, call, 1);
	else if (knock == 2)
		direct_open(direct, WAY_TCP, call->stream, &call->to, now);
	else if (way->line && (way->stream == call->stream))
		direct_read(direct, way, &call->to, data, len, now);
	else
		(void)direct_accept(direct, WAY_TCP, call->stream, &call->to, data, len, now);
}

static void call_end(hubDirect* direct, hubCall* call, uint64_t now)
{
	hubWay* way = &direct->ways[WAY_TCP];
	const int ours = way->stream == call->stream;
	if (ours && (direct->taken == way))
	{
		/* hub_direct_service() says that it is over; its pipes belong to somebody */
		hub_line_close(way->line, now);
		way->stream = NULL;
	}
	else if (ours)
		direct_way_end(direct, WAY_TCP, now);
	call->gone = call->gone || !call->stream->connecting;
	hub_stream_free(call->stream);
	call->stream = NULL;
	/* both sides call again at the same moments: a router that refuses may have let ours out by
	 * then */
	const uint64_t since = now > direct->start ? now - direct->start : 0;
	call->again =
	    direct->taken || call->gone ? 0 : direct->start + (since / DIAL_AGAIN + 1) * DIAL_AGAIN;
}

/* a place that can be called is called; what has come up knocks */
static void calls_service(hubDirect* direct, uint64_t now)
{
	for (size_t x = 0; !direct->taken && (x < direct->callCount); x++)
	{
		hubCall* call = &direct->called[x];
		if (!call->stream && call->again && (now >= call->again))
		{
			call->again = now + DIAL_AGAIN;
			call->stream = direct->calls.dial(direct->calls.line.user, &call->to);
			call->knocked = 0;
		}
		if (call->stream && !call->stream->connecting && !call->knocked)
		{
			call->knocked = 1;
			call_knock(direct, call, 0);
		}
	}
}

int hub_direct_called(hubDirect* direct, hubStream* stream, const struct sockaddr_storage* from,
                      const uint8_t* data, size_t len, uint64_t now)
{
	if (direct->taken || (direct->callCount == HUB_DIRECT_SOCKETS) ||
	    (hub_knock_read(data, len, direct->mine.secret) != 1))
		return 0;
	hubCall* call = &direct->called[direct->callCount++];
	*call = (hubCall){ .stream = stream, .to = *from };
	call_packet(direct, call, data, len, now);
	return 1;
}

size_t hub_direct_poll(const hubDirect* direct, struct pollfd* fds, size_t max)
{
	size_t count = 0;
	for (size_t x = 0; (x < direct->callCount) && (count < max); x++)
	{
		const hubStream* stream = direct->called[x].stream;
		if (stream)
			fds[count++] =
			    (struct pollfd){ .fd = stream->sock, .events = hub_stream_events(stream) };
	}
	return count;
}

void hub_direct_socket(hubDirect* direct, int sock, uint64_t now)
{
	for (size_t x = 0; x < direct->callCount; x++)
	{
		hubCall* call = &direct->called[x];
		const uint8_t* data = NULL;
		size_t len = 0;
		if (!call->stream || (call->stream->sock != sock))
			continue;
		const int was = call->stream->connecting;
		int rc = hub_stream_flush(call->stream);
		if ((rc == 0) && !was)
			rc = hub_stream_fill(call->stream);
		/* a packet may end this connection: another one was taken */
		while (call->stream && (data = hub_stream_next(call->stream, &len)))
			call_packet(direct, call, data, len, now);
		if (call->stream && ((rc < 0) || (len > 0)))
			call_end(direct, call, now);
		return;
	}
}

/* ---- both ---- */

/* The app's choice: UDP as soon as it carries a session, TCP only when UDP gives no answer. It fits
 * only when the other side has answered in the line: so it took our key as well. */
static const hubWay* direct_choose(const hubDirect* direct, uint64_t now)
{
	const hubWay* udp = &direct->ways[WAY_UDP];
	const hubWay* tcp = &direct->ways[WAY_TCP];
	if (udp->line && hub_line_fits(udp->line))
		return udp;
	if (!tcp->line || !hub_line_fits(tcp->line))
		return NULL;
	return (now >= direct->end) || (!udp->line && (now >= direct->start + HUB_DIRECT_UDP)) ? tcp
	                                                                                       : NULL;
}

hubDirectState hub_direct_service(hubDirect* direct, uint64_t now)
{
	if (!direct->taken && direct->start)
		calls_service(direct, now);
	for (size_t x = 0; x < WAYS; x++)
	{
		const hubWay* way = &direct->ways[x];
		const int over = way->line && (hub_line_service(way->line, now) != 0);
		/* one that was taken stays until hub_direct_free(): its pipes belong to somebody */
		if (over && (direct->taken == way))
			return HUB_DIRECT_OVER;
		if (over)
			direct_way_end(direct, x, now);
	}
	if (!direct->taken && !direct->tls->server)
	{
		direct->taken = direct_choose(direct, now);
		if (direct->taken)
		{
			(void)hub_line_text(direct->taken->line, "take");
			if (hub_line_service(direct->taken->line, now) != 0)
				return HUB_DIRECT_OVER;
		}
	}
	if (direct->taken)
	{
		const size_t other = direct->taken == &direct->ways[WAY_UDP] ? WAY_TCP : WAY_UDP;
		if (direct->ways[other].line)
			direct_way_end(direct, other, now);
		direct_hang_up(direct, direct->taken->stream);
		return HUB_DIRECT_OPEN;
	}
	if (now >= direct->end)
		return HUB_DIRECT_OVER;
	if (!direct->start || (now < direct->knock) || direct->ways[WAY_UDP].line)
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
	for (size_t x = 0; x < WAYS; x++)
	{
		const hubWay* way = &direct->ways[x];
		const uint64_t line = way->line ? hub_line_due(way->line) : UINT64_MAX;
		due = line < due ? line : due;
	}
	if (direct->taken || !direct->start)
		return due;
	if (!direct->ways[WAY_UDP].line && (direct->knock < due))
		due = direct->knock;
	for (size_t x = 0; x < direct->callCount; x++)
	{
		const hubCall* call = &direct->called[x];
		if (!call->stream && call->again && (call->again < due))
			due = call->again;
	}
	/* a line on TCP that waits for UDP */
	const uint64_t udp = direct->start + HUB_DIRECT_UDP;
	const hubLine* tcp = direct->ways[WAY_TCP].line;
	return tcp && hub_line_fits(tcp) && !direct->ways[WAY_UDP].line && (udp < due) ? udp : due;
}

hubLine* hub_direct_line(const hubDirect* direct)
{
	return direct->taken ? direct->taken->line : NULL;
}

int hub_direct_is_tcp(const hubDirect* direct)
{
	return direct->taken == &direct->ways[WAY_TCP];
}

uint64_t hub_direct_heard(const hubDirect* direct)
{
	return direct->taken ? direct->taken->heard : 0;
}
