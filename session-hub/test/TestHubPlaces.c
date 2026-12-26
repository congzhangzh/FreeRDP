/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: tests of who may wait at the door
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

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>

#include "../hub_places.h"

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

typedef struct
{
	struct sockaddr_storage s;
} host;

static host at(const char* text, unsigned short port)
{
	host h = { 0 };
	struct sockaddr_in* v4 = (struct sockaddr_in*)&h.s;
	struct sockaddr_in6* v6 = (struct sockaddr_in6*)&h.s;
	if (inet_pton(AF_INET, text, &v4->sin_addr) == 1)
	{
		v4->sin_family = AF_INET;
		v4->sin_port = htons(port);
	}
	else if (inet_pton(AF_INET6, text, &v6->sin6_addr) == 1)
	{
		v6->sin6_family = AF_INET6;
		v6->sin6_port = htons(port);
	}
	return h;
}

static int same(const char* a, const char* b)
{
	const host x = at(a, 1);
	const host y = at(b, 2);
	return hub_same_host((const struct sockaddr*)&x.s, (const struct sockaddr*)&y.s);
}

static int test_same(void)
{
	CHECK(same("192.0.2.1", "192.0.2.1")); /* whatever the port */
	CHECK(!same("192.0.2.1", "192.0.2.2"));
	CHECK(same("2001:db8:0:1::1", "2001:db8:0:1:ffff::2"));
	CHECK(!same("2001:db8:0:1::1", "2001:db8:0:2::1"));
	CHECK(same("::ffff:192.0.2.1", "::ffff:192.0.2.1"));
	CHECK(!same("::ffff:192.0.2.1", "::ffff:192.0.2.2"));
	CHECK(!same("::ffff:192.0.2.1", "::1"));
	CHECK(!same("192.0.2.1", "::ffff:192.0.2.1"));
	return 0;
}

static void add(hubWaiting* w, size_t count, const char* line, int listed, const char* from)
{
	const host x = at(line, 1);
	const host y = at(from, 2);
	for (size_t n = 0; n < count; n++)
		hub_waiting_add(w, (const struct sockaddr*)&x.s, listed, (const struct sockaddr*)&y.s);
}

/* the last place of one address is given, the next is not; another address still gets one */
static int test_one(void)
{
	hubWaiting w = { 0 };
	CHECK(hub_waiting_room(&w));
	add(&w, HUB_WAITING_ONE - 1, "192.0.2.1", 0, "192.0.2.1");
	CHECK(hub_waiting_room(&w));
	add(&w, 1, "192.0.2.1", 0, "192.0.2.1");
	CHECK(!hub_waiting_room(&w));

	w = (hubWaiting){ 0 };
	add(&w, HUB_WAITING_ONE, "192.0.2.1", 0, "192.0.2.2");
	CHECK(hub_waiting_room(&w));

	/* a key on the list doesn't change what one address may hold */
	w = (hubWaiting){ 0 };
	add(&w, HUB_WAITING_ONE, "192.0.2.1", 1, "192.0.2.1");
	CHECK(!hub_waiting_room(&w));
	return 0;
}

/* all strangers together have an end too, and devices on the list don't count for it */
static int test_all(void)
{
	hubWaiting w = { 0 };
	add(&w, HUB_WAITING - 1, "192.0.2.1", 0, "192.0.2.2");
	add(&w, HUB_WAITING, "192.0.2.3", 1, "192.0.2.2");
	CHECK(hub_waiting_room(&w));
	add(&w, 1, "192.0.2.1", 0, "192.0.2.2");
	CHECK(!hub_waiting_room(&w));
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
	RUN(test_same());
	RUN(test_one());
	RUN(test_all());
	return bad ? 1 : 0;
}
