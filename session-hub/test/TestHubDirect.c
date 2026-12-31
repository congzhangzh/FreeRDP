/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: test of a line from device to device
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <openssl/rand.h>

#include "../hub_direct.h"
#include "TestHubOs.h"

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

enum
{
	APP,
	COMPUTER,
	OTHER,
	KEYS
};

typedef struct
{
	char dir[64];
	char key[KEYS][80];
	char crt[KEYS][80];
	char print[KEYS][HUB_FINGERPRINT];
} keys;

/* two devices and the road between them, in simulated time */
typedef struct flying
{
	struct flying* next;
	uint64_t at;
	int to;
	size_t len;
	uint8_t data[];
} flying;

typedef struct
{
	uint64_t now;
	uint64_t delay;
	int cut;
	int tcp[2];       /* this side's calls come up */
	uint64_t refused; /* until then they are refused */
	size_t calls[2];
	hubStream* came[2]; /* a call that this side has not read yet */
	flying* air;
	struct sockaddr_storage address[2];
	hubDirect* direct[2];
	size_t sent[2];
	size_t packets[2];
	char text[2][64];
} world;

typedef struct
{
	world* w;
	int at;
} side;

static void side_send(void* user, hubLine* line, const struct sockaddr* to, socklen_t toLen,
                      const uint8_t* data, size_t len)
{
	const side* s = user;
	(void)line;
	(void)toLen;
	s->w->sent[s->at]++;
	if (s->w->cut)
		return;
	const struct sockaddr_in* wanted = (const struct sockaddr_in*)to;
	const struct sockaddr_in* there = (const struct sockaddr_in*)&s->w->address[!s->at];
	if (wanted->sin_addr.s_addr != there->sin_addr.s_addr)
		return; /* nobody lives there */
	flying* f = malloc(sizeof(flying) + len);
	if (!f)
		return;
	*f = (flying){ .at = s->w->now + s->w->delay, .to = !s->at, .len = len };
	memcpy(f->data, data, len);
	flying** end = &s->w->air;
	while (*end)
		end = &(*end)->next;
	*end = f;
}

static void side_packet(void* user, hubLine* line, uint32_t flow, const uint8_t* data, size_t len)
{
	const side* s = user;
	(void)line;
	(void)data;
	s->w->packets[s->at] += (flow == 7) && (len == HUB_PACKET_MIN);
}

static void side_text(void* user, hubLine* line, const char* text)
{
	const side* s = user;
	(void)line;
	(void)snprintf(s->w->text[s->at], sizeof(s->w->text[0]), "%s", text);
}

static void side_pipe(void* user, hubLine* line, int64_t pipe, const uint8_t* data, size_t len,
                      int end)
{
	(void)user;
	(void)line;
	(void)pipe;
	(void)data;
	(void)len;
	(void)end;
}

static void side_pipe_sent(void* user, hubLine* line, int64_t pipe, size_t len)
{
	(void)user;
	(void)line;
	(void)pipe;
	(void)len;
}

static void side_pipe_gone(void* user, hubLine* line, int64_t pipe, int broken)
{
	(void)user;
	(void)line;
	(void)pipe;
	(void)broken;
}

static hubDirectState states[2];

/* a call: a pair of sockets stands for the TCP connection */
static hubStream* side_dial(void* user, const struct sockaddr_storage* to)
{
	const side* s = user;
	world* w = s->w;
	int pair[2] = { -1, -1 };
	(void)to;
	w->calls[s->at]++;
	if (!w->tcp[s->at] || (w->now < w->refused) || w->came[!s->at] || (test_pair(pair) != 0))
		return NULL;
	w->came[!s->at] = hub_stream_new(pair[1], 0);
	return hub_stream_new(pair[0], 0);
}

/* what came in the TCP connections of both sides; as often as something goes back and forth */
static void world_sockets(world* w)
{
	test_breath();
	for (int round = 0; round < 8; round++)
	{
		for (int x = 0; x < 2; x++)
		{
			struct pollfd fds[HUB_DIRECT_SOCKETS];
			size_t len = 0;
			if (w->direct[x] && w->came[x] && (hub_stream_fill(w->came[x]) != 0))
			{
				const uint8_t* data = hub_stream_next(w->came[x], &len);
				if (data &&
				    hub_direct_called(w->direct[x], w->came[x], &w->address[!x], data, len, w->now))
					hub_direct_socket(w->direct[x], w->came[x]->sock, w->now); /* the rest */
				else
					hub_stream_free(w->came[x]);
				w->came[x] = NULL;
			}
			const size_t count =
			    w->direct[x] ? hub_direct_poll(w->direct[x], fds, HUB_DIRECT_SOCKETS) : 0;
			if ((count == 0) || (hub_os_wait(fds, (nfds_t)count, 0) <= 0))
				continue;
			for (size_t y = 0; y < count; y++)
			{
				if (fds[y].revents)
					hub_direct_socket(w->direct[x], fds[y].fd, w->now);
			}
			(void)hub_direct_service(w->direct[x], w->now);
		}
	}
}

static void world_run(world* w, uint64_t time)
{
	const uint64_t until = w->now + time;
	while (w->now < until)
	{
		uint64_t next = until;
		for (int x = 0; x < 2; x++)
		{
			if (!w->direct[x])
				continue;
			states[x] = hub_direct_service(w->direct[x], w->now);
			if (states[x] == HUB_DIRECT_OVER)
			{
				hub_direct_free(w->direct[x], w->now);
				w->direct[x] = NULL;
				continue;
			}
			const uint64_t due = hub_direct_due(w->direct[x]);
			next = due < next ? due : next;
		}
		if (w->air && (w->air->at < next))
			next = w->air->at;
		/* the sockets don't say when something comes: look often */
		const int tcp = w->tcp[0] || w->tcp[1];
		const uint64_t step =
		    (states[0] == HUB_DIRECT_OPEN) && (states[1] == HUB_DIRECT_OPEN) ? 50 * MS : 5 * MS;
		if (tcp && (next > w->now + step))
			next = w->now + step;
		w->now = next > w->now ? next : w->now + 1000;
		if (tcp)
			world_sockets(w);
		while (w->air && (w->air->at <= w->now))
		{
			flying* f = w->air;
			w->air = f->next;
			if (w->direct[f->to])
				(void)hub_direct_packet(w->direct[f->to], &w->address[!f->to], f->data, f->len,
				                        w->now);
			free(f);
		}
	}
}

static void world_end(world* w)
{
	for (int x = 0; x < 2; x++)
	{
		hub_direct_free(w->direct[x], w->now);
		w->direct[x] = NULL;
		hub_stream_free(w->came[x]);
		w->came[x] = NULL;
	}
	while (w->air)
	{
		flying* f = w->air;
		w->air = f->next;
		free(f);
	}
}

/* @param shown the key the computer has; @param expected the one the app knows from the seal */
static int world_begin(world* w, side s[2], hubDirectTls* tls[2], const keys* k, int shown,
                       int expected)
{
	hubOffer offer[2] = { 0 };
	memset(w, 0, sizeof(*w));
	w->now = SEC;
	w->delay = 10 * MS;
	CHECK(hub_address_read("192.0.2.1", "4001", &w->address[APP]) == 0);
	CHECK(hub_address_read("198.51.100.2", "4002", &w->address[COMPUTER]) == 0);
	for (int x = 0; x < 2; x++)
	{
		s[x] = (side){ .w = w, .at = x };
		CHECK(RAND_bytes(offer[x].secret, sizeof(offer[x].secret)) == 1);
		CHECK(hub_offer_add(&offer[x], &w->address[x], 0) == 0);
		CHECK(hub_offer_add(&offer[x], &w->address[x], 1) == 0);
	}
	tls[APP] = hub_direct_tls_new(0, k->key[APP], k->crt[APP]);
	tls[COMPUTER] = hub_direct_tls_new(1, k->key[shown], k->crt[shown]);
	CHECK(tls[APP] && tls[COMPUTER]);
	for (int x = 0; x < 2; x++)
	{
		const hubDirectCalls calls = { .line = { .user = &s[x],
			                                     .send = side_send,
			                                     .packet = side_packet,
			                                     .text = side_text,
			                                     .pipe = side_pipe,
			                                     .pipe_sent = side_pipe_sent,
			                                     .pipe_gone = side_pipe_gone },
			                           .dial = side_dial };
		w->direct[x] = hub_direct_new(tls[x], &calls, k->print[x == APP ? expected : APP],
		                              &offer[x], &offer[!x], (const struct sockaddr*)&w->address[x],
		                              hub_address_len(&w->address[x]), 20 * MS, w->now);
		CHECK(w->direct[x]);
		hub_direct_start(w->direct[x], w->now);
	}
	return 0;
}

/* both sides knock, the app takes the line, and a session's packet and a word go over it */
static int test_opens(const keys* k)
{
	world w;
	side s[2];
	hubDirectTls* tls[2];
	uint8_t packet[HUB_PACKET_MIN] = { 0 };
	CHECK(world_begin(&w, s, tls, k, COMPUTER, COMPUTER) == 0);
	world_run(&w, 300 * MS);
	CHECK((states[APP] == HUB_DIRECT_OPEN) && (states[COMPUTER] == HUB_DIRECT_OPEN));
	CHECK(strcmp(hub_line_fingerprint(hub_direct_line(w.direct[COMPUTER])), k->print[APP]) == 0);
	CHECK(strcmp(hub_line_fingerprint(hub_direct_line(w.direct[APP])), k->print[COMPUTER]) == 0);
	CHECK(w.text[COMPUTER][0] == '\0'); /* "take" is the line's own */
	CHECK(hub_line_text(hub_direct_line(w.direct[COMPUTER]), "wait 5") == 0);
	CHECK(hub_line_packet(hub_direct_line(w.direct[APP]), 7, packet, sizeof(packet), w.now) == 0);
	world_run(&w, 100 * MS);
	CHECK((w.packets[COMPUTER] == 1) && (strcmp(w.text[APP], "wait 5") == 0));
	/* much later it still lives; when one side goes the other hears it */
	world_run(&w, 60 * SEC);
	CHECK((states[APP] == HUB_DIRECT_OPEN) && (states[COMPUTER] == HUB_DIRECT_OPEN));
	hub_direct_free(w.direct[COMPUTER], w.now);
	w.direct[COMPUTER] = NULL;
	world_run(&w, 100 * MS);
	CHECK(states[APP] == HUB_DIRECT_OVER);
	world_end(&w);
	hub_direct_tls_free(tls[0]);
	hub_direct_tls_free(tls[1]);
	return 0;
}

/* no road between the two: the app knows after a second, and the knocks are few */
static int test_no_road(const keys* k)
{
	world w;
	side s[2];
	hubDirectTls* tls[2];
	CHECK(world_begin(&w, s, tls, k, COMPUTER, COMPUTER) == 0);
	w.cut = 1;
	world_run(&w, 990 * MS);
	CHECK(states[APP] == HUB_DIRECT_TRYING);
	world_run(&w, 20 * MS);
	CHECK((states[APP] == HUB_DIRECT_OVER) && (w.sent[APP] < 20));
	world_run(&w, 10 * SEC);
	CHECK((states[COMPUTER] == HUB_DIRECT_OVER) && (w.sent[COMPUTER] < 80));
	world_end(&w);
	hub_direct_tls_free(tls[0]);
	hub_direct_tls_free(tls[1]);
	return 0;
}

/* over TCP: when UDP gives no answer, whoever of the two can be called */
static int test_tcp(const keys* k)
{
	uint8_t packet[HUB_PACKET_MIN] = { 0 };
	for (int who = 1; who < 4; who++)
	{
		world w;
		side s[2];
		hubDirectTls* tls[2];
		CHECK(world_begin(&w, s, tls, k, COMPUTER, COMPUTER) == 0);
		w.cut = 1;
		w.tcp[APP] = who & 1;
		w.tcp[COMPUTER] = who >> 1;
		w.refused = who == 3 ? w.now + 300 * MS : 0; /* a router that opens a little later */
		world_run(&w, 390 * MS);
		CHECK((states[APP] == HUB_DIRECT_TRYING) && (states[COMPUTER] == HUB_DIRECT_TRYING));
		world_run(&w, 300 * MS);
		CHECK((states[APP] == HUB_DIRECT_OPEN) && (states[COMPUTER] == HUB_DIRECT_OPEN));
		CHECK(hub_direct_is_tcp(w.direct[APP]) && hub_direct_is_tcp(w.direct[COMPUTER]));
		CHECK(hub_line_packet(hub_direct_line(w.direct[APP]), 7, packet, sizeof(packet), w.now) ==
		      0);
		world_run(&w, 20 * SEC);
		CHECK((w.packets[COMPUTER] == 1) && (states[APP] == HUB_DIRECT_OPEN));
		/* one connection is left, and nobody calls any more */
		struct pollfd fds[HUB_DIRECT_SOCKETS];
		const size_t calls = w.calls[APP] + w.calls[COMPUTER];
		CHECK(hub_direct_poll(w.direct[APP], fds, HUB_DIRECT_SOCKETS) == 1);
		CHECK(hub_direct_poll(w.direct[COMPUTER], fds, HUB_DIRECT_SOCKETS) == 1);
		/* it breaks: both know at once */
		(void)shutdown(fds[0].fd, SHUT_RDWR);
		world_run(&w, 100 * MS);
		CHECK((states[APP] == HUB_DIRECT_OVER) && (states[COMPUTER] == HUB_DIRECT_OVER));
		CHECK(w.calls[APP] + w.calls[COMPUTER] == calls);
		world_end(&w);
		hub_direct_tls_free(tls[0]);
		hub_direct_tls_free(tls[1]);
	}
	return 0;
}

/* both ways are there: UDP it is */
static int test_udp_first(const keys* k)
{
	world w;
	side s[2];
	hubDirectTls* tls[2];
	CHECK(world_begin(&w, s, tls, k, COMPUTER, COMPUTER) == 0);
	w.tcp[APP] = w.tcp[COMPUTER] = 1;
	world_run(&w, 600 * MS);
	CHECK((states[APP] == HUB_DIRECT_OPEN) && (states[COMPUTER] == HUB_DIRECT_OPEN));
	CHECK(!hub_direct_is_tcp(w.direct[APP]) && !hub_direct_is_tcp(w.direct[COMPUTER]));
	world_end(&w);
	hub_direct_tls_free(tls[0]);
	hub_direct_tls_free(tls[1]);
	return 0;
}

/* somebody else answers there: the line doesn't open, whichever side is the wrong one */
static int test_other_key(const keys* k)
{
	for (int x = 0; x < 2; x++)
	{
		world w;
		side s[2];
		hubDirectTls* tls[2];
		CHECK(world_begin(&w, s, tls, k, x ? OTHER : COMPUTER, x ? COMPUTER : OTHER) == 0);
		world_run(&w, 3 * SEC);
		CHECK((states[APP] == HUB_DIRECT_OVER) && !w.direct[APP]);
		CHECK((states[COMPUTER] != HUB_DIRECT_OPEN) && (w.packets[COMPUTER] == 0));
		world_end(&w);
		hub_direct_tls_free(tls[0]);
		hub_direct_tls_free(tls[1]);
	}
	return 0;
}

/* who doesn't know the secret gets nothing, not even a word that somebody is there */
static int test_stranger(const keys* k)
{
	world w;
	side s[2];
	hubDirectTls* tls[2];
	struct sockaddr_storage from;
	uint8_t knock[HUB_KNOCK];
	uint8_t wrong[HUB_KNOCK_SECRET] = { 1 };
	uint8_t first[1200] = { 0xc0, 0, 0, 0, 1, 16, 1, 2, 3 };
	CHECK(world_begin(&w, s, tls, k, COMPUTER, COMPUTER) == 0);
	CHECK(hub_address_read("203.0.113.9", "9", &from) == 0);
	hub_knock_write(knock, 0, wrong);
	CHECK(hub_direct_packet(w.direct[COMPUTER], &from, knock, sizeof(knock), w.now) == 0);
	CHECK(hub_direct_packet(w.direct[COMPUTER], &from, first, sizeof(first), w.now) == 0);
	CHECK(hub_direct_packet(w.direct[COMPUTER], &from, knock, 0, w.now) == 0);
	CHECK(w.sent[COMPUTER] == 0);
	world_end(&w);
	hub_direct_tls_free(tls[0]);
	hub_direct_tls_free(tls[1]);
	return 0;
}

static int test_offer(void)
{
	static const char* const bad[] = {
		"127.0.0.1", "0.0.0.0", "224.0.0.1", "255.255.255.255", "169.254.1.1",
		"::1",       "::",      "fe80::1",   "ff02::1",         "::ffff:127.0.0.1"
	};
	static const char head[] = "way 1 000102030405060708090a0b0c0d0e0f udp\n";
	struct sockaddr_storage at;
	hubOffer offer = { 0 };
	hubOffer read;
	char text[HUB_OFFER_TEXT];
	for (size_t x = 0; x < sizeof(bad) / sizeof(bad[0]); x++)
	{
		CHECK(hub_address_read(bad[x], "4001", &at) == 0);
		CHECK((hub_offer_add(&offer, &at, 0) == -1) && (offer.count == 0));
	}
	CHECK(hub_address_read("192.0.2.1", "0", &at) == 0);
	CHECK(hub_offer_add(&offer, &at, 0) == -1);
	CHECK(hub_address_read("::ffff:192.0.2.1", "4001", &at) == 0);
	CHECK((hub_offer_add(&offer, &at, 0) == 0) && (offer.count == 1));
	CHECK(hub_address_read("192.0.2.1", "4001", &at) == 0);
	CHECK((hub_offer_add(&offer, &at, 0) == 0) && (offer.count == 1)); /* the same place */
	CHECK((hub_offer_add(&offer, &at, 1) == 0) && (offer.count == 2));
	CHECK(hub_address_read("2001:db8::7", "65535", &at) == 0);
	CHECK((hub_offer_add(&offer, &at, 1) == 0) && (offer.count == 3));
	memset(offer.secret, 0xa5, sizeof(offer.secret));
	offer.tcp = 1;
	const size_t len = hub_offer_write(&offer, text, sizeof(text));
	CHECK((len > 0) && (len == strlen(text)));
	CHECK(strstr(text, "at udp 192.0.2.1 4001\nat tcp 192.0.2.1 4001\nat tcp 2001:db8::7 65535\n"
	                   "end\n"));
	CHECK((hub_offer_read(&read, text) == 0) && (read.count == 3) && read.tcp);
	CHECK(memcmp(read.secret, offer.secret, sizeof(read.secret)) == 0);
	CHECK(hub_offer_write(&offer, text, 60) == 0);
	/* the most there can be fits in the text */
	for (unsigned x = 0; x < 40; x++)
	{
		char host[64];
		(void)snprintf(host, sizeof(host), "2001:db8:ffff:ffff:ffff:ffff:ffff:%x", 0xf000 + x);
		CHECK(hub_address_read(host, "65535", &at) == 0);
		CHECK((hub_offer_add(&offer, &at, 0) == 0) == (x < HUB_PLACES - 3));
	}
	CHECK(hub_offer_write(&offer, text, sizeof(text)) > 0);

	(void)snprintf(text, sizeof(text), "%send\n", head);
	CHECK((hub_offer_read(&read, text) == 0) && (read.count == 0));
	(void)snprintf(text, sizeof(text), "%sat udp 127.0.0.1 22\nend\n", head);
	CHECK((hub_offer_read(&read, text) == 0) && (read.count == 0)); /* left out */
	static const char* const wrong[] = { "",
		                                 "at udp 192.0.2.1 1\n",
		                                 "at quic 192.0.2.1 1\nend\n",
		                                 "at udp example.org 1\nend\n",
		                                 "at udp 192.0.2.1\nend\n",
		                                 "nonsense\nend\n" };
	for (size_t x = 0; x < sizeof(wrong) / sizeof(wrong[0]); x++)
	{
		(void)snprintf(text, sizeof(text), "%s%s", head, wrong[x]);
		CHECK(hub_offer_read(&read, text) == -1);
	}
	CHECK(hub_offer_read(&read, "way 1 00 udp\nend\n") == -1);
	CHECK(hub_offer_read(&read, "way 2 000102030405060708090a0b0c0d0e0f udp\nend\n") == -1);
	return 0;
}

static int keys_make(keys* k)
{
	static const char* const names[KEYS] = { "app", "computer", "other" };
	(void)snprintf(k->dir, sizeof(k->dir), "hub-direct-XXXXXX");
	if (!mkdtemp(k->dir))
		return -1;
	for (int x = 0; x < KEYS; x++)
	{
		(void)snprintf(k->key[x], sizeof(k->key[x]), "%.40s/%s.key", k->dir, names[x]);
		(void)snprintf(k->crt[x], sizeof(k->crt[x]), "%.40s/%s.crt", k->dir, names[x]);
		if (hub_key_make(k->key[x], k->crt[x], k->print[x]) != 0)
			return -1;
	}
	return 0;
}

int main(void)
{
	keys k = { 0 };
	int rc = (hub_os_start() == 0) ? keys_make(&k) : -1;
	if (rc == 0)
		rc = test_offer() | test_opens(&k) | test_no_road(&k) | test_tcp(&k) | test_udp_first(&k) |
		     test_other_key(&k) | test_stranger(&k);
	for (int x = 0; x < KEYS; x++)
	{
		(void)unlink(k.key[x]);
		(void)unlink(k.crt[x]);
	}
	(void)rmdir(k.dir);
	if (rc == 0)
		(void)printf("ok\n");
	return rc == 0 ? 0 : 1;
}
