/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: tests of how many new connections one device may make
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
#include <string.h>

#include "../hub_limit.h"

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

#define SEC 1000000000ULL

static const char one[] = "1111111111111111111111111111111111111111111111111111111111111111";
static const char two[] = "2222222222222222222222222222222222222222222222222222222222222222";

static int go(hubLimit* l, const char* key, uint64_t now)
{
	if (hub_limit_wait(l, key, now) != 0)
		return 0;
	hub_limit_count(l, key, now);
	return 1;
}

/* the last try goes, the next one doesn't; one comes back after its time, all after all of it */
static int test_tries(void)
{
	static hubLimit l;
	uint64_t now = 5 * SEC;
	memset(&l, 0, sizeof(l));
	for (int x = 0; x < HUB_TRIES; x++)
		CHECK(go(&l, one, now));
	CHECK(hub_limit_wait(&l, one, now) == HUB_TRY_TIME);
	CHECK(!go(&l, one, now));
	CHECK(hub_limit_wait(&l, one, now + 18 * SEC) == 12 * SEC);
	CHECK(go(&l, two, now)); /* another device doesn't notice */

	now += HUB_TRY_TIME;
	CHECK(go(&l, one, now));
	CHECK(!go(&l, one, now));

	now += HUB_TRIES * HUB_TRY_TIME;
	for (int x = 0; x < HUB_TRIES; x++)
		CHECK(go(&l, one, now));
	CHECK(!go(&l, one, now));
	return 0;
}

/* what never reached a desktop server doesn't count, and nobody gets more than all tries */
static int test_back(void)
{
	static hubLimit l;
	const uint64_t now = 5 * SEC;
	memset(&l, 0, sizeof(l));
	for (int x = 0; x < 10 * HUB_TRIES; x++)
	{
		CHECK(go(&l, one, now));
		hub_limit_back(&l, one);
	}
	hub_limit_back(&l, one);
	for (int x = 0; x < HUB_TRIES; x++)
		CHECK(go(&l, one, now));
	CHECK(!go(&l, one, now));
	return 0;
}

/* a device that has to wait isn't forgotten because others come; without a place nobody is let by
 */
static int test_keys(void)
{
	static hubLimit l;
	const uint64_t now = 5 * SEC;
	char key[HUB_FINGERPRINT];
	memset(&l, 0, sizeof(l));
	for (int x = 0; x < HUB_TRIES; x++)
		CHECK(go(&l, one, now));
	for (int x = 1; x < HUB_LIMIT_KEYS; x++)
	{
		(void)snprintf(key, sizeof(key), "%064x", x);
		CHECK(go(&l, key, now));
	}
	CHECK(!go(&l, one, now));
	CHECK(!go(&l, two, now));
	CHECK(go(&l, two, now + HUB_TRY_TIME));
	CHECK(!go(&l, one, now + SEC));
	return 0;
}

enum
{
	FIRST,
	EARLY,
	HANDSHAKE,
	RETRY
};

/* a QUIC packet with a long head, as far as the hub reads it. @return its end */
static size_t put(uint8_t* out, size_t at, int type, const char* to, const char* from, size_t body)
{
	out[at++] = (uint8_t)(0xc0 | (type << 4));
	memcpy(&out[at], "\0\0\0\1", 4);
	at += 4;
	out[at++] = (uint8_t)strlen(to);
	memcpy(&out[at], to, strlen(to));
	at += strlen(to);
	out[at++] = (uint8_t)strlen(from);
	memcpy(&out[at], from, strlen(from));
	at += strlen(from);
	if (type == FIRST)
	{
		out[at++] = 0x40; /* a Retry's word in it, 60 bytes */
		out[at++] = 60;
		memset(&out[at], 0xaa, 60);
		at += 60;
	}
	if (type != RETRY)
	{
		out[at++] = (uint8_t)(0x40 | (body >> 8));
		out[at++] = (uint8_t)body;
	}
	memset(&out[at], 0xbb, body);
	return at + body;
}

/* the app's packet to `to`. @return as hub_seen_packet() */
static int app(hubSeen* s, int type, const char* to, int room)
{
	uint8_t d[2048];
	const size_t len = put(d, 0, type, to, "app", 300);
	return hub_seen_packet(s, d, len, room);
}

/* the server's, with the number it gives */
static void server(hubSeen* s, int type, const char* from)
{
	uint8_t d[2048];
	hub_seen_server(s, d, put(d, 0, type, "app", from, 300));
}

/* one connection: first packet, the same after a Retry, the handshake, everything twice */
static int test_connection(void)
{
	hubSeen s = { 0 };
	uint8_t d[2048];
	CHECK(app(&s, FIRST, "random00", 1) == 0);
	server(&s, RETRY, "retry000");
	CHECK(app(&s, FIRST, "retry000", 1) == 0);
	CHECK(app(&s, HANDSHAKE, "retry000", 1) == -1); /* a Retry gives no number to finish with */
	server(&s, FIRST, "server-1");
	size_t len = put(d, 0, FIRST, "server-1", "app", 40);
	len = put(d, len, HANDSHAKE, "server-1", "app", 300); /* behind another one */
	CHECK(hub_seen_packet(&s, d, len, 1) == 1);
	CHECK(hub_seen_packet(&s, d, len, 1) == 0);
	server(&s, HANDSHAKE, "server-1");
	CHECK(app(&s, HANDSHAKE, "server-1", 1) == 0);
	/* a second one from the same port */
	CHECK(app(&s, FIRST, "random01", 1) == 0);
	server(&s, FIRST, "server-2");
	CHECK(app(&s, HANDSHAKE, "server-2", 1) == 1);
	CHECK(app(&s, HANDSHAKE, "server-2", 1) == 0);
	return 0;
}

/* only the number that the server gave this connection finishes it */
static int test_numbers(void)
{
	hubSeen s = { 0 };
	CHECK(app(&s, FIRST, "my-own-1", 1) == 0);
	CHECK(app(&s, HANDSHAKE, "my-own-1", 1) == -1);
	server(&s, FIRST, "server-1");
	CHECK(app(&s, HANDSHAKE, "my-own-1", 1) == -1);
	CHECK(app(&s, HANDSHAKE, "server-1", 1) == 1);

	/* the next one, begun with the number of the last: that is void once the server gives a new */
	CHECK(app(&s, FIRST, "server-1", 1) == 0);
	server(&s, FIRST, "server-2");
	CHECK(app(&s, HANDSHAKE, "server-1", 1) == -1);
	CHECK(app(&s, HANDSHAKE, "server-2", 1) == 1);

	/* a late packet of the first one: its number would be counted again, not let by */
	server(&s, HANDSHAKE, "server-1");
	CHECK(app(&s, HANDSHAKE, "server-1", 0) == -1);
	CHECK(app(&s, HANDSHAKE, "server-1", 1) == 1);

	/* a server without a number gives none */
	s = (hubSeen){ 0 };
	server(&s, FIRST, "");
	CHECK(app(&s, HANDSHAKE, "", 1) == -1);
	return 0;
}

/* no new one may go: what runs goes on */
static int test_no_room(void)
{
	hubSeen s = { 0 };
	uint8_t d[2048];
	CHECK(app(&s, FIRST, "random00", 0) == -1);
	server(&s, FIRST, "server-1");
	CHECK(app(&s, HANDSHAKE, "server-1", 0) == -1);
	CHECK(app(&s, FIRST, "server-1", 0) == -1);
	CHECK(app(&s, HANDSHAKE, "server-1", 1) == 1); /* it was not remembered as passed */
	CHECK(app(&s, HANDSHAKE, "server-1", 0) == 0);
	CHECK(app(&s, FIRST, "server-1", 0) == 0);
	CHECK(app(&s, FIRST, "random00", 0) == -1);
	size_t len = put(d, 0, FIRST, "server-1", "app", 40);
	len = put(d, len, HANDSHAKE, "server-2", "app", 300);
	CHECK(hub_seen_packet(&s, d, len, 0) == -1);
	d[0] = 0x40; /* a short head: the session itself */
	CHECK(hub_seen_packet(&s, d, 1200, 0) == 0);
	return 0;
}

/* RDP's own UDP is no QUIC and passes. QUIC's version 2, and what can't be read to its end,
 * doesn't, alone or behind a packet that is right. */
static int test_others(void)
{
	hubSeen s = { 0 };
	uint8_t d[2048] = { 0xff, 0xff, 0xff, 0xff, 0x00, 0x40, 0x00, 0x01 };
	uint8_t cut[2048];
	CHECK(hub_seen_packet(&s, d, 1232, 0) == 0);
	CHECK(hub_seen_packet(&s, d, 0, 0) == 0);

	server(&s, FIRST, "server-1");
	CHECK(app(&s, HANDSHAKE, "server-1", 1) == 1);
	const size_t one_ = put(d, 0, FIRST, "server-1", "app", 30);
	const size_t both = put(d, one_, HANDSHAKE, "server-1", "app", 30);
	CHECK(hub_seen_packet(&s, d, both, 1) == 0);
	for (size_t len = 1; len < both; len++)
	{
		memcpy(cut, d, len);
		CHECK(hub_seen_packet(&s, cut, len, 1) == (len == one_ ? 0 : -1));
	}
	for (size_t at = 0; at <= one_; at += one_)
	{
		memcpy(cut, d, both);
		memcpy(&cut[at + 1], "\x6b\x33\x43\xcf", 4);
		CHECK(hub_seen_packet(&s, cut, both, 1) == -1);
	}
	memcpy(cut, d, both);
	memcpy(&cut[one_ + 1], "\xff\xff\xff\x00", 4); /* RDP's own doesn't stand behind QUIC */
	CHECK(hub_seen_packet(&s, cut, both, 1) == -1);
	CHECK(app(&s, RETRY, "server-1", 1) == -1); /* an app never sends one */
	return 0;
}

int main(void)
{
	int bad = 0;
#define RUN(x)                                             \
	do                                                     \
	{                                                      \
		const int rc = (x);                                \
		(void)printf("%s %s\n", rc ? "FAIL" : "ok  ", #x); \
		bad += rc != 0;                                    \
	} while (0)
	RUN(test_tries());
	RUN(test_back());
	RUN(test_keys());
	RUN(test_connection());
	RUN(test_numbers());
	RUN(test_no_room());
	RUN(test_others());
	return bad ? 1 : 0;
}
