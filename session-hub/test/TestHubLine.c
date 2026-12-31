/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: tests of the line, in simulated time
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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* memmem */
#endif

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../hub_line.h"
#include "../hub_register.h"
#include "../hub_queue.h"
#include "../hub_seal.h"

#define MS 1000000ULL
#define SEC (1000 * MS)
#define CHECK(x)                                                          \
	do                                                                    \
	{                                                                     \
		if (!(x))                                                         \
		{                                                                 \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
			return -1;                                                    \
		}                                                                 \
	} while (0)

/* A road between two ends: a delay, a speed, a largest size, a share of lost packets. */
typedef struct flying
{
	struct flying* next;
	uint64_t at;
	int toServer;
	size_t len;
	uint8_t data[];
} flying;

typedef struct
{
	uint64_t now;
	uint64_t delay;      /* one way */
	uint64_t bitsPerSec; /* 0: no limit */
	uint64_t busyUntil[2];
	uint64_t buffer; /* ns a packet may wait in front of the narrow place */
	size_t largest;
	unsigned lossOutOf1000;
	unsigned seed;
	flying* air;
	hubLine* client;
	hubLine* server;
	hubTls* serverTls;
	uint64_t queueLimit;
	uint8_t secret[32];
	struct sockaddr_in ca;
	struct sockaddr_in sa;
	/* seen */
	size_t strangerIn;
	size_t strangerOut;
	uint64_t packets[2]; /* at the client, at the server */
	uint64_t bytes[2];
	uint64_t late; /* longest way of a stamped packet */
	uint32_t flow;
	char text[2][64];
	int clientEnded;
	int serverEnded;
	int serverMade;
	/* pipes: what came out at each end */
	int64_t pipe[2];
	uint64_t pipeGot[2];
	uint64_t pipeWrong[2]; /* bytes that are not the ones expected at this place */
	uint64_t pipeSent[2];
	int pipeEnd[2];
	int pipeGone[2];
	int pipeBroken[2];
	int pipesSeen[2];
	int lazy;      /* the client passes nothing on */
	uint64_t held; /* what it holds */
} road;

static uint8_t pattern(uint64_t at)
{
	return (uint8_t)((at * 131) ^ (at >> 11));
}

static void road_pipe(void* user, hubLine* line, int64_t pipe, const uint8_t* data, size_t len,
                      int end)
{
	road* r = user;
	const int at = line == r->server;
	if (r->pipe[at] != pipe)
	{
		r->pipe[at] = pipe;
		r->pipeGot[at] = 0;
		r->pipesSeen[at]++;
	}
	for (size_t x = 0; x < len; x++)
		r->pipeWrong[at] += data[x] != pattern(r->pipeGot[at]++);
	r->pipeEnd[at] += end;
	if (r->lazy && !at)
		r->held += len;
	else
		hub_line_pipe_took(line, pipe, len);
}

static void road_pipe_sent(void* user, hubLine* line, int64_t pipe, size_t len)
{
	road* r = user;
	(void)pipe;
	r->pipeSent[line == r->server] += len;
}

static void road_pipe_gone(void* user, hubLine* line, int64_t pipe, int broken)
{
	road* r = user;
	(void)pipe;
	r->pipeGone[line == r->server]++;
	r->pipeBroken[line == r->server] += broken;
}

static void road_send(void* user, hubLine* line, const struct sockaddr* to, socklen_t toLen,
                      const uint8_t* data, size_t len)
{
	(void)line;
	(void)toLen;
	road* r = user;
	const int toServer = ((const struct sockaddr_in*)to)->sin_port == r->sa.sin_port;
	if (!line)
		r->strangerOut += len;
	if (len > r->largest)
		return;
	if ((unsigned)(rand_r(&r->seed) % 1000) < r->lossOutOf1000)
		return;
	uint64_t at = r->now;
	if (r->bitsPerSec > 0)
	{
		uint64_t* busy = &r->busyUntil[toServer];
		if (*busy < r->now)
			*busy = r->now;
		if (*busy - r->now > r->buffer)
			return;
		*busy += (len + 28) * 8 * SEC / r->bitsPerSec;
		at = *busy;
	}
	flying* f = malloc(sizeof(flying) + len);
	if (!f)
		abort();
	f->at = at + r->delay;
	f->toServer = toServer;
	f->len = len;
	memcpy(f->data, data, len);
	flying** p = &r->air;
	while (*p && ((*p)->at <= f->at))
		p = &(*p)->next;
	f->next = *p;
	*p = f;
}

static void road_packet(void* user, hubLine* line, uint32_t flow, const uint8_t* data, size_t len)
{
	road* r = user;
	const int atServer = line == r->server;
	r->packets[atServer]++;
	r->bytes[atServer] += len;
	r->flow = flow;
	if (len >= sizeof(uint64_t))
	{
		uint64_t since = 0;
		memcpy(&since, data, sizeof(since));
		if ((since > 0) && (r->now - since > r->late))
			r->late = r->now - since;
	}
}

static void road_text(void* user, hubLine* line, const char* text)
{
	road* r = user;
	(void)snprintf(r->text[line == r->server], sizeof(r->text[0]), "%s", text);
}

static hubCalls road_calls(road* r)
{
	hubCalls c = { .user = r,
		           .send = road_send,
		           .packet = road_packet,
		           .text = road_text,
		           .pipe = road_pipe,
		           .pipe_sent = road_pipe_sent,
		           .pipe_gone = road_pipe_gone };
	return c;
}

static void road_init(road* r)
{
	memset(r, 0, sizeof(*r));
	r->now = SEC;
	r->delay = MS;
	r->largest = 1472;
	r->seed = 7;
	r->queueLimit = 20 * MS;
	memset(r->secret, 0x5a, sizeof(r->secret));
	r->ca.sin_family = r->sa.sin_family = AF_INET;
	r->ca.sin_addr.s_addr = r->sa.sin_addr.s_addr = htonl(0xc0000201);
	r->ca.sin_port = htons(40000);
	r->sa.sin_port = htons(3388);
}

static void road_service(road* r)
{
	if (r->client && !r->clientEnded && (hub_line_service(r->client, r->now) != 0))
		r->clientEnded = 1;
	if (r->server && !r->serverEnded && (hub_line_service(r->server, r->now) != 0))
		r->serverEnded = 1;
}

/* everything that happens until then */
static void road_run(road* r, uint64_t until)
{
	road_service(r);
	while (r->now < until)
	{
		uint64_t next = until;
		if (r->air && (r->air->at < next))
			next = r->air->at;
		if (r->client && !r->clientEnded && (hub_line_due(r->client) < next))
			next = hub_line_due(r->client);
		if (r->server && !r->serverEnded && (hub_line_due(r->server) < next))
			next = hub_line_due(r->server);
		if (next > r->now)
			r->now = next;
		while (r->air && (r->air->at <= r->now))
		{
			flying* f = r->air;
			r->air = f->next;
			if (f->toServer)
			{
				if (r->server && !r->serverEnded && hub_line_owns(r->server, f->data, f->len))
				{
					if (hub_line_read(r->server, (struct sockaddr*)&r->ca, sizeof(r->ca), f->data,
					                  f->len, r->now) != 0)
						r->serverEnded = 1;
				}
				else if (!r->server)
				{
					const hubCalls c = road_calls(r);
					r->strangerIn += f->len;
					r->server = hub_line_accept(r->serverTls, &c, r->secret, sizeof(r->secret),
					                            (struct sockaddr*)&r->sa, sizeof(r->sa),
					                            (struct sockaddr*)&r->ca, sizeof(r->ca), f->data,
					                            f->len, r->queueLimit, r->now);
					if (r->server)
					{
						r->serverMade++;
						if (hub_line_read(r->server, (struct sockaddr*)&r->ca, sizeof(r->ca),
						                  f->data, f->len, r->now) != 0)
							r->serverEnded = 1;
					}
				}
			}
			else if (r->client && !r->clientEnded &&
			         (hub_line_read(r->client, (struct sockaddr*)&r->sa, sizeof(r->sa), f->data,
			                        f->len, r->now) != 0))
				r->clientEnded = 1;
			free(f);
		}
		road_service(r);
	}
}

static void road_clear(road* r)
{
	hub_line_free(r->client);
	hub_line_free(r->server);
	while (r->air)
	{
		flying* f = r->air;
		r->air = f->next;
		free(f);
	}
}

typedef struct
{
	char dir[64];
	char key[3][96]; /* hub, device, somebody else */
	char crt[3][96];
	char print[3][HUB_FINGERPRINT];
	hubTls* hub;
	hubTls* device;
	hubTls* other;
	hubTls* wrongHub; /* the device, told another hub's fingerprint */
} keys;

static int may_be(void* user, const char* fingerprint)
{
	return strcmp(user, fingerprint) == 0;
}

static int keys_make(keys* k)
{
	char dir[] = "./TestHubLine.XXXXXX";
	CHECK(mkdtemp(dir));
	memcpy(k->dir, dir, sizeof(dir));
	for (int x = 0; x < 3; x++)
	{
		(void)snprintf(k->key[x], sizeof(k->key[x]), "%s/%d.key", dir, x);
		(void)snprintf(k->crt[x], sizeof(k->crt[x]), "%s/%d.crt", dir, x);
		CHECK(hub_key_make(k->key[x], k->crt[x], k->print[x]) == 0);
		struct stat st;
		CHECK((stat(k->key[x], &st) == 0) && ((st.st_mode & 0777) == 0600));
		char again[HUB_FINGERPRINT];
		CHECK((hub_key_read(k->crt[x], again) == 0) && (strcmp(again, k->print[x]) == 0));
		/* a key is never overwritten */
		CHECK(hub_key_make(k->key[x], k->crt[x], again) != 0);
		CHECK((hub_key_read(k->crt[x], again) == 0) && (strcmp(again, k->print[x]) == 0));
	}
	k->hub = hub_tls_new(1, k->key[0], k->crt[0], may_be, k->print[1]);
	k->device = hub_tls_new(0, k->key[1], k->crt[1], may_be, k->print[0]);
	k->other = hub_tls_new(0, k->key[2], k->crt[2], may_be, k->print[0]);
	k->wrongHub = hub_tls_new(0, k->key[1], k->crt[1], may_be, k->print[2]);
	CHECK(k->hub && k->device && k->other && k->wrongHub);
	/* a key that is not the certificate's */
	CHECK(!hub_tls_new(0, k->key[1], k->crt[2], may_be, k->print[0]));
	return 0;
}

static void keys_free(keys* k)
{
	hub_tls_free(k->hub);
	hub_tls_free(k->device);
	hub_tls_free(k->other);
	hub_tls_free(k->wrongHub);
	for (int x = 0; x < 3; x++)
	{
		(void)unlink(k->key[x]);
		(void)unlink(k->crt[x]);
	}
	(void)rmdir(k->dir);
}

static int road_connect(road* r, const keys* k, const hubTls* device)
{
	const hubCalls c = road_calls(r);
	r->serverTls = k->hub;
	r->client = hub_line_connect(device, &c, (struct sockaddr*)&r->ca, sizeof(r->ca),
	                             (struct sockaddr*)&r->sa, sizeof(r->sa), r->queueLimit, r->now);
	return r->client ? 0 : -1;
}

static int test_queue(void)
{
	static hubQueue q;
	const uint8_t b[3] = { 1, 2, 3 };
	hub_queue_init(&q, 5 * MS);
	CHECK(!hub_queue_peek(&q, 0));
	for (uint32_t x = 0; x < 3; x++)
		CHECK(hub_queue_push(&q, x, b, x + 1, x * 2 * MS) == 0);
	/* at 6 ms the first has waited 6, the second 4: only the oldest goes */
	const hubPacket* p = hub_queue_peek(&q, 6 * MS);
	CHECK(p && (p->flow == 1) && (p->len == 2) && (q.dropped == 1));
	hub_queue_pop(&q);
	p = hub_queue_peek(&q, 6 * MS);
	CHECK(p && (p->flow == 2));
	CHECK(!hub_queue_peek(&q, 60 * MS) && (q.dropped == 2) && (q.count == 0));
	for (uint32_t x = 0; x < HUB_QUEUE_SLOTS + 5; x++)
		CHECK(hub_queue_push(&q, x, b, 1, 100 * MS) == 0);
	p = hub_queue_peek(&q, 100 * MS);
	CHECK(p && (p->flow == 5) && (q.dropped == 7) && (q.count == HUB_QUEUE_SLOTS));
	hub_queue_clear(&q);
	CHECK(q.count == 0);
	return 0;
}

/* the line opens, text and a session's largest first packet go both ways */
static int test_opens(const keys* k)
{
	road r;
	road_init(&r);
	CHECK(road_connect(&r, k, k->device) == 0);
	CHECK(hub_line_text(r.client, "hello 1 app") == 0);
	road_run(&r, r.now + SEC);
	CHECK(r.serverMade == 1);
	CHECK(hub_line_open(r.client) && hub_line_open(r.server));
	CHECK(strcmp(hub_line_fingerprint(r.server), k->print[1]) == 0);
	CHECK(strcmp(hub_line_fingerprint(r.client), k->print[0]) == 0);
	CHECK(strcmp(r.text[1], "hello 1 app") == 0);
	CHECK(hub_line_text(r.server, "welcome") == 0);
	road_run(&r, r.now + SEC);
	CHECK(strcmp(r.text[0], "welcome") == 0);
	CHECK(hub_line_fits(r.client) && hub_line_fits(r.server));

	uint8_t big[HUB_PACKET_MIN] = { 0 };
	CHECK(hub_line_packet(r.client, 0x1234, big, sizeof(big), r.now) == 0);
	road_run(&r, r.now + SEC);
	CHECK((r.packets[1] == 1) && (r.bytes[1] == sizeof(big)) && (r.flow == 0x1234));
	CHECK(hub_line_packet(r.server, 7, big, sizeof(big), r.now) == 0);
	road_run(&r, r.now + SEC);
	CHECK((r.packets[0] == 1) && (r.flow == 7));

	/* it stays up without a word: the keep-alive */
	road_run(&r, r.now + 120 * SEC);
	CHECK(!r.clientEnded && !r.serverEnded);
	/* an end is said, not waited for */
	hub_line_close(r.server, r.now);
	road_run(&r, r.now + 10 * MS);
	CHECK(r.clientEnded);
	road_clear(&r);
	return 0;
}

/* a stranger's first packet: one answer, smaller than what came in, and nothing is kept */
static int test_stranger(const keys* k)
{
	road r;
	road_init(&r);
	CHECK(road_connect(&r, k, k->device) == 0);
	r.now += MS;
	CHECK(hub_line_service(r.client, r.now) == 0);
	size_t first = 0;
	const hubCalls c = road_calls(&r);
	for (flying* f = r.air; f; f = r.air)
	{
		r.air = f->next;
		const size_t before = r.strangerOut;
		first++;
		/* asked again and again: every time only the small answer, never a line */
		for (int x = 0; x < 3; x++)
		{
			const size_t had = r.strangerOut;
			CHECK(!hub_line_accept(k->hub, &c, r.secret, sizeof(r.secret), (struct sockaddr*)&r.sa,
			                       sizeof(r.sa), (struct sockaddr*)&r.ca, sizeof(r.ca), f->data,
			                       f->len, r.queueLimit, r.now));
			CHECK((r.strangerOut > had) && (r.strangerOut - had < f->len));
		}
		(void)printf("stranger: %zu bytes in, %zu out\n", f->len, (r.strangerOut - before) / 3);
		/* too short to be a first packet, or noise: no answer */
		const size_t had = r.strangerOut;
		CHECK(!hub_line_accept(k->hub, &c, r.secret, sizeof(r.secret), (struct sockaddr*)&r.sa,
		                       sizeof(r.sa), (struct sockaddr*)&r.ca, sizeof(r.ca), f->data, 1000,
		                       r.queueLimit, r.now));
		memset(f->data, 0xa5, f->len);
		CHECK(!hub_line_accept(k->hub, &c, r.secret, sizeof(r.secret), (struct sockaddr*)&r.sa,
		                       sizeof(r.sa), (struct sockaddr*)&r.ca, sizeof(r.ca), f->data, f->len,
		                       r.queueLimit, r.now));
		CHECK(r.strangerOut == had);
		free(f);
		break;
	}
	CHECK(first == 1);
	road_clear(&r);
	return 0;
}

static int test_keys(const keys* k)
{
	/* a device the hub doesn't know: nothing of it gets through, not a word */
	road r;
	road_init(&r);
	CHECK(road_connect(&r, k, k->other) == 0);
	CHECK(hub_line_text(r.client, "hello 1 app") == 0);
	road_run(&r, r.now + 10 * SEC);
	CHECK(r.clientEnded && r.serverEnded);
	CHECK(!hub_line_open(r.server) && (r.text[1][0] == '\0') && (r.text[0][0] == '\0'));
	road_clear(&r);

	/* another hub than the one the device was told: the device says nothing to it */
	road_init(&r);
	CHECK(road_connect(&r, k, k->wrongHub) == 0);
	CHECK(hub_line_text(r.client, "hello 1 app") == 0);
	road_run(&r, r.now + 10 * SEC);
	CHECK(r.clientEnded && !hub_line_open(r.client) && (r.text[1][0] == '\0'));
	road_clear(&r);
	return 0;
}

/* A text is printed as it comes: only printable ASCII is one, anything else ends the line */
static int test_text(const keys* k)
{
	static const char* const bad[] = { "a\033[2Jb",     "a\177b", "a\233 2Jb",
		                               "a\302\233 2Jb", "a\rb",   "caf\303\251" };
	for (size_t x = 0; x < sizeof(bad) / sizeof(bad[0]); x++)
	{
		road r;
		road_init(&r);
		CHECK(road_connect(&r, k, k->device) == 0);
		CHECK(hub_line_text(r.client, "hello 1 app ~") == 0);
		road_run(&r, r.now + SEC);
		CHECK((strcmp(r.text[1], "hello 1 app ~") == 0) && !r.clientEnded);
		CHECK(hub_line_text(r.server, bad[x]) == 0);
		road_run(&r, r.now + SEC);
		CHECK((r.text[0][0] == '\0') && r.clientEnded);
		road_clear(&r);
	}
	return 0;
}

/* a road too narrow for a session's first packet is said by its size, not guessed */
static int test_narrow(const keys* k)
{
	uint8_t big[HUB_PACKET_MIN] = { 0 };
	road r;
	road_init(&r);
	r.largest = 1230;
	CHECK(road_connect(&r, k, k->device) == 0);
	road_run(&r, r.now + 10 * SEC);
	CHECK(hub_line_open(r.client) && !hub_line_fits(r.client));
	CHECK(hub_line_packet(r.client, 1, big, sizeof(big), r.now) != 0);
	hubNumbers n;
	hub_line_numbers(r.client, &n);
	CHECK((n.tooBig == 1) && (n.byWindow == 0) && (n.byPacing == 0));
	CHECK(hub_line_packet(r.client, 1, big, 500, r.now) == 0);
	road_run(&r, r.now + SEC);
	CHECK(r.packets[1] == 1);
	road_clear(&r);

	/* just wide enough */
	road_init(&r);
	r.largest = 1252;
	CHECK(road_connect(&r, k, k->device) == 0);
	road_run(&r, r.now + 10 * SEC);
	CHECK(hub_line_fits(r.client));
	CHECK(hub_line_packet(r.client, 1, big, sizeof(big), r.now) == 0);
	road_run(&r, r.now + SEC);
	CHECK(r.packets[1] == 1);
	road_clear(&r);
	return 0;
}

/* A desktop's day: quiet, then a burst of pictures. The line that carries only datagrams must not
 * take the quiet for a slow road. */
static int test_burst(const keys* k, unsigned loss, uint64_t* tookMs, hubNumbers* n)
{
	uint8_t data[HUB_PACKET_MIN] = { 0 };
	road r;
	road_init(&r);
	r.delay = 20 * MS;
	r.bitsPerSec = 100000000;
	r.buffer = 50 * MS;
	r.queueLimit = SEC; /* here the speed is measured, not what is thrown away */
	CHECK(road_connect(&r, k, k->device) == 0);
	road_run(&r, r.now + SEC);
	CHECK(hub_line_fits(r.client) && hub_line_fits(r.server));
	r.lossOutOf1000 = loss;
	/* a cursor that blinks for a minute: a small packet twice a second */
	for (int x = 0; x < 120; x++)
	{
		CHECK(hub_line_packet(r.server, 1, data, 200, r.now) == 0);
		road_run(&r, r.now + SEC / 2);
	}
	const uint64_t had = r.packets[0];
	const uint64_t start = r.now;
	const uint64_t count = 400; /* about half a megabyte */
	for (uint64_t x = 0; x < count; x++)
		CHECK(hub_line_packet(r.server, 1, data, sizeof(data), r.now) == 0);
	while ((r.packets[0] - had < count * (1000 - 3 * loss) / 1000) && (r.now - start < 5 * SEC))
		road_run(&r, r.now + MS);
	*tookMs = (r.now - start) / MS;
	hub_line_numbers(r.server, n);
	/* 60 ms is the road alone. A line that never makes the call without a message needs more than
	 * 5 s here (measured): BBR has learned the speed of a blinking cursor. */
	CHECK(*tookMs < 300);
	road_clear(&r);
	return 0;
}

static int road_open(road* r, const keys* k)
{
	CHECK(road_connect(r, k, k->device) == 0);
	CHECK(hub_line_text(r->client, "hello 1 app") == 0);
	road_run(r, r->now + SEC);
	CHECK(hub_line_open(r->client) && hub_line_open(r->server));
	return 0;
}

/* writes as a helper does: only while little waits. @return how much is written now */
static uint64_t pipe_feed(hubLine* line, int64_t pipe, uint64_t at, uint64_t whole)
{
	uint8_t data[16384];
	while ((at < whole) && (hub_line_pipe_waits(line, pipe) < 64 * 1024))
	{
		size_t n = sizeof(data);
		if (n > whole - at)
			n = (size_t)(whole - at);
		for (size_t x = 0; x < n; x++)
			data[x] = pattern(at + x);
		if (hub_line_pipe_write(line, pipe, data, n, at + n == whole) != 0)
			return whole + 1;
		at += n;
	}
	return at;
}

/* every byte, in order, both ways, over a road that loses packets; then the ends */
static int test_pipe(const keys* k, unsigned loss)
{
	/* more than the limit of the whole line: it must be given back too */
	const uint64_t whole = (uint64_t)HUB_PIPES * HUB_PIPE_WINDOW + 1000000;
	road r;
	road_init(&r);
	r.delay = 20 * MS;
	r.bitsPerSec = 100000000;
	r.buffer = 50 * MS;
	CHECK(road_open(&r, k) == 0);
	r.lossOutOf1000 = loss;
	const int64_t pipe = hub_line_pipe_open(r.client);
	CHECK(pipe > 0);
	uint64_t there = pipe_feed(r.client, pipe, 0, whole);
	uint64_t back = 0;
	const uint64_t start = r.now;
	while (((r.pipeGone[0] == 0) || (r.pipeGone[1] == 0)) && (r.now - start < 60 * SEC))
	{
		road_run(&r, r.now + MS);
		there = pipe_feed(r.client, pipe, there, whole);
		if (r.pipesSeen[1] > 0)
			back = pipe_feed(r.server, r.pipe[1], back, whole);
		CHECK((there <= whole) && (back <= whole));
	}
	(void)printf("     %llu KB each way, %u in 1000 lost: %llu ms\n",
	             (unsigned long long)(whole / 1024), loss,
	             (unsigned long long)((r.now - start) / MS));
	for (int x = 0; x < 2; x++)
	{
		CHECK((r.pipeGot[x] == whole) && (r.pipeWrong[x] == 0) && (r.pipeSent[x] == whole));
		CHECK((r.pipeEnd[x] == 1) && (r.pipeGone[x] == 1) && (r.pipeBroken[x] == 0));
	}
	/* its number is void now */
	CHECK(hub_line_pipe_write(r.client, pipe, (const uint8_t*)"x", 1, 0) != 0);
	road_clear(&r);
	return 0;
}

/* One reader passes nothing on: its sender stops after one window. The other pipe, the words and
 * the packets go on as if nothing were. When it reads again, the rest comes. */
static int test_pipe_slow(const keys* k, size_t window)
{
	const uint64_t whole = 4 * (uint64_t)window;
	uint8_t data[HUB_PACKET_MIN] = { 0 };
	road r;
	road_init(&r);
	r.bitsPerSec = 100000000;
	r.buffer = 50 * MS;
	hub_tls_pipe_window(k->device, window);
	CHECK(road_open(&r, k) == 0);
	r.lazy = 1;
	const int64_t pipe = hub_line_pipe_open(r.server);
	CHECK(pipe > 0);
	uint64_t at = 0;
	for (int x = 0; x < 2000; x++)
	{
		at = pipe_feed(r.server, pipe, at, whole);
		road_run(&r, r.now + MS);
	}
	CHECK(r.pipeGot[0] == window);
	CHECK(hub_line_pipe_waits(r.server, pipe) < 64 * 1024 + 16384);
	hubNumbers n;
	hub_line_numbers(r.server, &n);
	CHECK((n.pileMax >= 64 * 1024) && (n.pileMax < 64 * 1024 + 16384));

	const int64_t other = hub_line_pipe_open(r.client);
	CHECK((other > 0) && (pipe_feed(r.client, other, 0, 50000) == 50000));
	CHECK(hub_line_text(r.server, "still here") == 0);
	CHECK(hub_line_packet(r.server, 5, data, sizeof(data), r.now) == 0);
	road_run(&r, r.now + 100 * MS);
	CHECK((r.pipe[1] == other) && (r.pipeGot[1] == 50000) && (r.pipeEnd[1] == 1));
	CHECK((strcmp(r.text[0], "still here") == 0) && (r.packets[0] == 1));

	r.lazy = 0;
	hub_line_pipe_took(r.client, pipe, (size_t)r.held);
	for (int x = 0; x < 2000; x++)
	{
		at = pipe_feed(r.server, pipe, at, whole);
		road_run(&r, r.now + MS);
	}
	CHECK((r.pipeGot[0] == whole) && (r.pipeWrong[0] == 0) && (r.pipeEnd[0] == 1));
	road_clear(&r);
	return 0;
}

/* one that asks and never reads: its answers don't pile up for ever, the line ends. The longest
 * list there is still goes through */
static int test_words_pile(const keys* k)
{
	char text[HUB_TEXT_MAX];
	size_t n = 0;
	road r;
	road_init(&r);
	CHECK(road_open(&r, k) == 0);
	(void)snprintf(text, sizeof(text), "computer 482913007 %032d closed", 1);
	for (size_t x = 0; x < HUB_DEVICES; x++)
		CHECK(hub_line_text(r.server, text) == 0);
	road_run(&r, r.now + SEC);
	CHECK(hub_line_open(r.server) && hub_line_open(r.client));
	while ((n < 100000) && (hub_line_text(r.server, text) == 0))
		n++;
	CHECK((n > HUB_DEVICES) && (n * (strlen(text) + 1) < HUB_TEXT_WAITS + HUB_TEXT_MAX));
	CHECK(hub_line_text(r.server, "end") != 0);
	road_run(&r, r.now + SEC);
	CHECK(!hub_line_open(r.server) && !hub_line_open(r.client));
	road_clear(&r);
	return 0;
}

/* places: 16 at once, given back however a pipe ended; a break is told as one */
static int test_pipe_places(const keys* k)
{
	road r;
	road_init(&r);
	CHECK(road_connect(&r, k, k->device) == 0);
	CHECK(hub_line_pipe_open(r.client) < 0); /* not before the line is open */
	road_clear(&r);
	road_init(&r);
	CHECK(road_open(&r, k) == 0);
	for (int round = 0; round < 5; round++)
	{
		int64_t pipe[HUB_PIPES];
		const int seen = r.pipesSeen[1];
		for (int x = 0; x < HUB_PIPES; x++)
		{
			pipe[x] = hub_line_pipe_open(r.client);
			CHECK(pipe[x] > 0);
			CHECK(hub_line_pipe_write(r.client, pipe[x], (const uint8_t*)"\0", 1, 0) == 0);
		}
		CHECK(hub_line_pipe_open(r.client) < 0);
		road_run(&r, r.now + 100 * MS);
		CHECK(r.pipesSeen[1] == seen + HUB_PIPES);
		const int broken = r.pipeBroken[1];
		for (int x = 0; x < HUB_PIPES; x++)
			hub_line_pipe_end(r.client, pipe[x], HUB_PIPE_BROKEN);
		road_run(&r, r.now + SEC);
		CHECK((r.pipeBroken[1] == broken + HUB_PIPES) && (r.pipeGone[0] == 0));
	}
	CHECK(!r.clientEnded && !r.serverEnded);
	road_clear(&r);
	return 0;
}

/* a session's packets don't wait behind a pipe that is always full */
static int test_pipe_beside(const keys* k)
{
	const uint64_t whole = 1ULL << 40;
	uint8_t data[HUB_PACKET_MIN] = { 0 };
	road r;
	road_init(&r);
	r.delay = 5 * MS;
	r.bitsPerSec = 50000000;
	r.buffer = 50 * MS;
	CHECK(road_open(&r, k) == 0);
	const int64_t pipe = hub_line_pipe_open(r.server);
	uint64_t at = 0;
	for (int x = 0; x < 3000; x++)
	{
		at = pipe_feed(r.server, pipe, at, whole);
		memcpy(data, &r.now, sizeof(r.now));
		CHECK(hub_line_packet(r.server, 5, data, sizeof(data), r.now) == 0);
		road_run(&r, r.now + MS);
	}
	road_run(&r, r.now + 100 * MS);
	(void)printf("     beside a full pipe (50 Mbit/s): %llu of 3000 packets, the slowest took %llu "
	             "ms, the pipe carried %llu KB\n",
	             (unsigned long long)r.packets[0], (unsigned long long)(r.late / MS),
	             (unsigned long long)(r.pipeGot[0] / 1024));
	CHECK((r.packets[0] >= 2940) && (r.pipeGot[0] > 5000000) && (r.pipeWrong[0] == 0));
	road_clear(&r);
	return 0;
}

/* the second seal: two helpers, and everything the hub would see between them */
typedef struct
{
	uint8_t wire[2][65536]; /* from the app's helper, from the computer's */
	size_t wireLen[2];
	uint8_t plain[2][256];
	size_t plainLen[2];
} sealed;

typedef struct
{
	sealed* s;
	int side;
} sealSide;

static void seal_wire(void* user, const uint8_t* data, size_t len)
{
	const sealSide* side = user;
	if (side->s->wireLen[side->side] + len > sizeof(side->s->wire[0]))
		abort();
	memcpy(&side->s->wire[side->side][side->s->wireLen[side->side]], data, len);
	side->s->wireLen[side->side] += len;
}

static void seal_plain(void* user, const uint8_t* data, size_t len)
{
	const sealSide* side = user;
	if (side->s->plainLen[side->side] + len > sizeof(side->s->plain[0]))
		abort();
	memcpy(&side->s->plain[side->side][side->s->plainLen[side->side]], data, len);
	side->s->plainLen[side->side] += len;
}

static int test_seal(const keys* k)
{
	static const char name[] = "Cookie: mstshash=somebody";
	static sealed s;
	sealSide side[2] = { { &s, 0 }, { &s, 1 } };
	const hubSealCalls calls[2] = { { &side[0], seal_wire, seal_plain },
		                            { &side[1], seal_wire, seal_plain } };
	/* told: the right computer's key, another one's */
	for (int right = 1; right >= 0; right--)
	{
		memset(&s, 0, sizeof(s));
		hubSealTls* a =
		    hub_seal_tls_new(0, k->key[1], k->crt[1], may_be, (void*)k->print[right ? 2 : 0]);
		hubSealTls* b = hub_seal_tls_new(1, k->key[2], k->crt[2], may_be, (void*)k->print[1]);
		CHECK(a && b);
		hubSeal* app = hub_seal_new(a, &calls[0]);
		hubSeal* pc = hub_seal_new(b, &calls[1]);
		CHECK(app && pc && !hub_seal_open(app));
		/* the app's bytes can't go before the other side is known */
		CHECK(hub_seal_write(app, (const uint8_t*)name, sizeof(name)) != 0);
		size_t done[2] = { 0, 0 };
		int wrote = 0;
		hubSealState state[2] = { HUB_SEAL_OK, HUB_SEAL_OK };
		for (int round = 0; round < 8; round++)
		{
			for (int from = 0; from < 2; from++)
			{
				/* cut into small pieces: the line may do that */
				while ((done[from] < s.wireLen[from]) && (state[!from] == HUB_SEAL_OK))
				{
					size_t n = s.wireLen[from] - done[from];
					n = n > 97 ? 97 : n;
					state[!from] = hub_seal_read(from ? app : pc, &s.wire[from][done[from]], n);
					done[from] += n;
				}
			}
			if (!wrote && hub_seal_open(app))
			{
				wrote = 1;
				CHECK(hub_seal_write(app, (const uint8_t*)name, sizeof(name)) == 0);
				hub_seal_end(app);
			}
		}
		if (right)
		{
			CHECK(wrote && (s.plainLen[1] == sizeof(name)) &&
			      (memcmp(s.plain[1], name, sizeof(name)) == 0));
			CHECK((state[1] == HUB_SEAL_END) && (state[0] == HUB_SEAL_OK));
			CHECK(strcmp(hub_seal_fingerprint(pc), k->print[1]) == 0);
			CHECK(strcmp(hub_seal_fingerprint(app), k->print[2]) == 0);
			CHECK(hub_seal_write(pc, (const uint8_t*)"back", 4) == 0);
		}
		else
			CHECK(!wrote && (state[0] == HUB_SEAL_BROKEN) && (s.plainLen[1] == 0));
		for (int from = 0; from < 2; from++)
			CHECK(!memmem(s.wire[from], s.wireLen[from], "mstshash", 8) &&
			      !memmem(s.wire[from], s.wireLen[from], "somebody", 8));
		hub_seal_free(app);
		/* bytes without a seal */
		hubSeal* fresh = hub_seal_new(b, &calls[1]);
		const size_t had = s.plainLen[1];
		CHECK(hub_seal_read(fresh, (const uint8_t*)name, sizeof(name)) == HUB_SEAL_BROKEN);
		CHECK((s.plainLen[1] == had) && !hub_seal_open(fresh));
		hub_seal_free(fresh);
		hub_seal_free(pc);
		hub_seal_tls_free(a);
		hub_seal_tls_free(b);
	}
	return 0;
}

/* only for the key: the app sees it, the computer knows that nothing follows */
static int test_seal_ask(const keys* k)
{
	for (int ask = 0; ask < 2; ask++)
	{
		static sealed s;
		memset(&s, 0, sizeof(s));
		sealSide side[2] = { { &s, 0 }, { &s, 1 } };
		const hubSealCalls calls[2] = { { &side[0], seal_wire, seal_plain },
			                            { &side[1], seal_wire, seal_plain } };
		hubSealTls* a = hub_seal_tls_new(0, k->key[1], k->crt[1], may_be, (void*)k->print[2]);
		hubSealTls* b = hub_seal_tls_new(1, k->key[2], k->crt[2], may_be, (void*)k->print[1]);
		CHECK(a && b);
		hubSeal* app = ask ? hub_seal_ask(a, &calls[0]) : hub_seal_new(a, &calls[0]);
		hubSeal* pc = hub_seal_new(b, &calls[1]);
		CHECK(app && pc && !hub_seal_asked(pc));
		size_t done[2] = { 0, 0 };
		for (int round = 0; round < 8; round++)
		{
			for (int from = 0; from < 2; from++)
			{
				const size_t n = s.wireLen[from] - done[from];
				if (n > 0)
					CHECK(hub_seal_read(from ? app : pc, &s.wire[from][done[from]], n) ==
					      HUB_SEAL_OK);
				done[from] += n;
			}
		}
		CHECK(hub_seal_open(app) && hub_seal_open(pc) && (hub_seal_asked(pc) == ask));
		CHECK(strcmp(hub_seal_fingerprint(app), k->print[2]) == 0);
		CHECK(strcmp(hub_seal_fingerprint(pc), k->print[1]) == 0);
		CHECK((s.plainLen[0] == 0) && (s.plainLen[1] == 0));
		hub_seal_free(app);
		hub_seal_free(pc);
		hub_seal_tls_free(a);
		hub_seal_tls_free(b);
	}
	return 0;
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	keys k = { 0 };
	int bad = 0;
	if (keys_make(&k) != 0)
		return 1;
#define RUN(x)                                             \
	do                                                     \
	{                                                      \
		const int rc = (x);                                \
		(void)printf("%s %s\n", rc ? "FAIL" : "ok  ", #x); \
		bad += rc != 0;                                    \
	} while (0)
	RUN(test_queue());
	RUN(test_opens(&k));
	RUN(test_stranger(&k));
	RUN(test_keys(&k));
	RUN(test_text(&k));
	RUN(test_narrow(&k));
	RUN(test_pipe(&k, 0));
	RUN(test_pipe(&k, 10));
	RUN(test_pipe_slow(&k, 128 * 1024));
	RUN(test_pipe_slow(&k, HUB_PIPE_WINDOW));
	RUN(test_words_pile(&k));
	RUN(test_pipe_places(&k));
	RUN(test_pipe_beside(&k));
	RUN(test_seal(&k));
	RUN(test_seal_ask(&k));
	for (unsigned loss = 0; loss <= 10; loss += 10)
	{
		uint64_t ms = 0;
		hubNumbers n = { 0 };
		RUN(test_burst(&k, loss, &ms, &n));
		(void)printf(
		    "     burst after a quiet minute, %u in 1000 lost: %llu ms; window %llu, stopped by "
		    "window %llu, by pacing %llu, quiet said %llu\n",
		    loss, (unsigned long long)ms, (unsigned long long)n.window,
		    (unsigned long long)n.byWindow, (unsigned long long)n.byPacing,
		    (unsigned long long)n.quiet);
	}
	keys_free(&k);
	return bad ? 1 : 0;
}
