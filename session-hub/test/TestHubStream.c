/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: test of the packets in a TCP connection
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

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../hub_stream.h"

#define CHECK(x)                                                          \
	do                                                                    \
	{                                                                     \
		if (!(x))                                                         \
		{                                                                 \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
			return -1;                                                    \
		}                                                                 \
	} while (0)

static int pair(int s[2])
{
	return socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, s);
}

/* packets of all sizes arrive whole and in order, however the connection cuts them */
static int test_whole(void)
{
	int s[2];
	uint8_t packet[HUB_STREAM_PACKET];
	size_t len = 0;
	CHECK(pair(s) == 0);
	hubStream* a = hub_stream_new(s[0], 0);
	hubStream* b = hub_stream_new(s[1], 0);
	CHECK(a && b);
	CHECK(hub_stream_events(a) == POLLIN);
	for (size_t x = 1; x <= HUB_STREAM_PACKET; x += 7)
	{
		memset(packet, (int)(x & 0xff), x);
		CHECK(hub_stream_send(a, packet, x) == 0);
	}
	for (size_t x = 1; x <= HUB_STREAM_PACKET; x += 7)
	{
		const uint8_t* got = NULL;
		while (!(got = hub_stream_next(b, &len)))
		{
			CHECK(len == 0);
			CHECK(hub_stream_flush(a) == 0);
			CHECK(hub_stream_fill(b) == 1);
		}
		CHECK((len == x) && (got[0] == (x & 0xff)) && (got[x - 1] == (x & 0xff)));
	}
	CHECK(!hub_stream_next(b, &len) && (len == 0));
	CHECK(hub_stream_fill(b) == 0);
	CHECK(a->dropped == 0);

	/* a length and a packet that come byte by byte */
	const uint8_t slow[] = { 0, 3, 'a', 'b', 'c' };
	for (size_t x = 0; x < sizeof(slow); x++)
	{
		CHECK(!hub_stream_next(b, &len) && (len == 0));
		CHECK(send(a->sock, &slow[x], 1, 0) == 1);
		CHECK(hub_stream_fill(b) == 1);
	}
	const uint8_t* got = hub_stream_next(b, &len);
	CHECK(got && (len == 3) && (memcmp(got, "abc", 3) == 0));

	hub_stream_free(a);
	CHECK(hub_stream_fill(b) == -1);
	hub_stream_free(b);
	return 0;
}

/* somebody who speaks something else is noticed at the first two bytes */
static int test_other(void)
{
	static const char* const words[] = { "GET / HTTP/1.1\r\n", "SSH-2.0-x\r\n" };
	static const uint8_t tls[] = { 0x16, 0x03, 0x01, 0x02, 0x00 };
	uint8_t packet[HUB_STREAM_PACKET + 1] = { 0 };
	for (size_t x = 0; x < 4; x++)
	{
		int s[2];
		size_t len = 0;
		const uint8_t empty[] = { 0, 0 };
		const void* say = x < 2 ? (const void*)words[x] : x == 2 ? tls : empty;
		const size_t size = x < 2 ? strlen(words[x]) : x == 2 ? sizeof(tls) : sizeof(empty);
		CHECK(pair(s) == 0);
		hubStream* b = hub_stream_new(s[1], 0);
		CHECK(b && (send(s[0], say, size, 0) == (ssize_t)size));
		CHECK(hub_stream_fill(b) == 1);
		CHECK(!hub_stream_next(b, &len) && (len != 0));
		CHECK(hub_stream_send(b, packet, sizeof(packet)) == -1);
		CHECK(hub_stream_send(b, packet, 0) == -1);
		hub_stream_free(b);
		(void)close(s[0]);
	}
	return 0;
}

/* a slow connection: what waits is bounded, whole packets are thrown away, the rest arrives */
static int test_pile(void)
{
	int s[2];
	uint8_t packet[1000];
	size_t len = 0;
	unsigned sent = 0;
	unsigned came = 0;
	CHECK(pair(s) == 0);
	hubStream* a = hub_stream_new(s[0], 0);
	hubStream* b = hub_stream_new(s[1], 0);
	CHECK(a && b);
	for (; (sent < 100000) && (a->dropped == 0); sent++)
	{
		memset(packet, (int)(sent & 0xff), sizeof(packet));
		CHECK(hub_stream_send(a, packet, sizeof(packet)) == 0);
	}
	CHECK((a->dropped == 1) && (a->outLen <= HUB_STREAM_PILE));
	CHECK(hub_stream_events(a) == (POLLIN | POLLOUT));
	while (came < sent - 1)
	{
		const uint8_t* got = hub_stream_next(b, &len);
		if (got)
		{
			CHECK((len == sizeof(packet)) && (got[0] == (came & 0xff)) &&
			      (got[len - 1] == (came & 0xff)));
			came++;
			continue;
		}
		CHECK((len == 0) && (hub_stream_flush(a) == 0) && (hub_stream_fill(b) == 1));
	}
	CHECK(a->outLen == 0);
	hub_stream_free(a);
	hub_stream_free(b);
	return 0;
}

int main(void)
{
	const int rc = test_whole() | test_other() | test_pile();
	if (rc == 0)
		(void)printf("ok\n");
	return rc == 0 ? 0 : 1;
}
