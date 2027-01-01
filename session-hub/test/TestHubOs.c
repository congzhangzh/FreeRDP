/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: test of what differs between the systems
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
#define _GNU_SOURCE
#endif

#include <stdlib.h>
#include <string.h>

#include "../hub_os.h"
#include "TestHubOs.h"

#define MS 1000000ULL

#define CHECK(x)                                                                            \
	do                                                                                      \
	{                                                                                       \
		if (!(x))                                                                           \
		{                                                                                   \
			(void)fprintf(stderr, "%s:%d: %s (errno %d)\n", __FILE__, __LINE__, #x, errno); \
			return -1;                                                                      \
		}                                                                                   \
	} while (0)

static int wait_one(int s, short events, uint64_t ns)
{
	const uint64_t end = hub_os_now() + ns;
	do
	{
		struct pollfd one = { .fd = s, .events = events };
		const uint64_t now = hub_os_now();
		if (hub_os_wait(&one, 1, now < end ? end - now : 0) > 0)
			return 1;
	} while (hub_os_now() < end);
	return 0;
}

/* somebody calls the door: 1 taken, 0 refused, or no answer at all */
static int call(int door, int open, int* here, int* there)
{
	struct sockaddr_storage at = { 0 };
	socklen_t len = sizeof(at);
	*here = *there = -1;
	if (getsockname(door, (struct sockaddr*)&at, &len) != 0)
		return -1;
	*here = hub_socket(AF_INET, SOCK_STREAM);
	const int rc = hub_connect(*here, (const struct sockaddr*)&at, len);
	if ((rc != 0) && (errno != EINPROGRESS))
		return 0;
	if ((open || HUB_DOOR_ASKED_CLOSED) && wait_one(door, POLLIN, 2000 * MS))
		*there = hub_door_accept(door, open);
	if (!wait_one(*here, POLLOUT, 300 * MS) || (hub_result(*here) != 0))
		return 0;
	uint8_t byte = 0;
	if ((*there < 0) && wait_one(*here, POLLIN, 300 * MS) && (hub_receive(*here, &byte, 1) <= 0))
	{
		(void)printf("the closed door let somebody in and dropped them\n");
		return 0;
	}
	return 1;
}

static void hang_up(int* here, int* there)
{
	if (*here >= 0)
		hub_close(*here);
	if (*there >= 0)
		hub_close(*there);
	*here = *there = -1;
}

/* may another program have our port? */
static int stolen(int door)
{
	struct sockaddr_storage at = { 0 };
	socklen_t len = sizeof(at);
	(void)getsockname(door, (struct sockaddr*)&at, &len);
	const int s = hub_socket(AF_INET, SOCK_STREAM);
	const int many = hub_port_many(s);
	const int got = (many == 0) && (bind(s, (const struct sockaddr*)&at, len) == 0);
	hub_close(s);
	return got;
}

static int test_door(void)
{
	struct sockaddr_in at = { .sin_family = AF_INET };
	struct sockaddr_storage now = { 0 };
	socklen_t len = sizeof(now);
	int here = -1;
	int there = -1;
	int old[2] = { -1, -1 };
	at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	/* a named port, as the program has one: Linux lets go of one it has chosen itself */
	const int any = hub_socket(AF_INET, SOCK_DGRAM);
	CHECK(bind(any, (const struct sockaddr*)&at, sizeof(at)) == 0);
	CHECK(getsockname(any, (struct sockaddr*)&now, &len) == 0);
	hub_close(any);
	int door = hub_door_new((const struct sockaddr*)&now, len);
	CHECK(door >= 0);
	const uint16_t port = ((struct sockaddr_in*)&now)->sin_port;
	CHECK(call(door, 0, &here, &there) == 0);
	hang_up(&here, &there);
	CHECK(!stolen(door));
	for (int x = 0; x < 3; x++)
	{
		CHECK(hub_door_set(&door, 1) == 0);
		CHECK(!stolen(door));
		CHECK(call(door, 1, &here, &there) == 1);
		CHECK((here >= 0) && (there >= 0));
		/* one from before lives on, whatever the door does */
		if (x == 0)
		{
			old[0] = here;
			old[1] = there;
			here = there = -1;
		}
		hang_up(&here, &there);
		CHECK(hub_door_set(&door, 0) == 0);
		len = sizeof(now);
		CHECK(getsockname(door, (struct sockaddr*)&now, &len) == 0);
		CHECK(((struct sockaddr_in*)&now)->sin_port == port);
		CHECK(call(door, 0, &here, &there) == 0);
		hang_up(&here, &there);
		CHECK(!stolen(door));
	}
	uint8_t byte = 0;
	CHECK(hub_receive(old[1], &byte, 1) == -1);
	CHECK((errno == EAGAIN) || (errno == EWOULDBLOCK));
	CHECK(hub_send(old[0], (const uint8_t*)"x", 1) == 1);
	CHECK(wait_one(old[1], POLLIN, 1000 * MS));
	CHECK((hub_peek(old[1], &byte, 1) == 1) && (byte == 'x'));
	CHECK((hub_receive(old[1], &byte, 1) == 1) && (byte == 'x'));
	/* a break arrives as one */
	hub_close_breaks(old[0]);
	hub_close(old[0]);
	CHECK(wait_one(old[1], POLLIN, 1000 * MS));
	CHECK((hub_receive(old[1], &byte, 1) == -1) && (errno == ECONNRESET));
	/* and writing to it is an error, not the end of the program */
	CHECK(hub_send(old[1], (const uint8_t*)"x", 1) == -1);
	hub_close(old[1]);
	/* the next helper gets the port at once, though a connection may still hang there */
	hub_close(door);
	door = hub_door_new((const struct sockaddr*)&now, len);
	CHECK(door >= 0);
	hub_close(door);
	return 0;
}

static int test_wait(void)
{
	const int s = hub_socket(AF_INET, SOCK_DGRAM);
	CHECK(s >= 0);
	const uint64_t before = hub_os_now();
	CHECK(!wait_one(s, POLLIN, 60 * MS));
	const uint64_t took = hub_os_now() - before;
	CHECK((took >= 60 * MS) && (took < 1000 * MS));
	hub_close(s);
	return 0;
}

/* a socket for both, as a device's road is one */
static int test_both(void)
{
	struct sockaddr_storage at = { 0 };
	struct sockaddr_storage from;
	socklen_t len = sizeof(at);
	uint8_t data[8] = { 0 };
	const int s = hub_socket(AF_INET6, SOCK_DGRAM);
	if (s < 0)
		return 0; /* no IPv6 here */
	const int four = hub_socket(AF_INET, SOCK_DGRAM);
	at.ss_family = AF_INET6;
	hub_whole_packets(s, AF_INET6);
	CHECK(hub_set(s, IPPROTO_IPV6, IPV6_V6ONLY, 0) == 0);
	CHECK(bind(s, (const struct sockaddr*)&at, sizeof(struct sockaddr_in6)) == 0);
	CHECK(getsockname(s, (struct sockaddr*)&at, &len) == 0);
	struct sockaddr_in to = { .sin_family = AF_INET,
		                      .sin_port = ((struct sockaddr_in6*)&at)->sin6_port };
	to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	CHECK(hub_send_to(four, (const uint8_t*)"hello", 5, (const struct sockaddr*)&to, sizeof(to)) ==
	      5);
	CHECK(wait_one(s, POLLIN, 1000 * MS));
	CHECK((hub_receive_from(s, data, sizeof(data), &from, &len) == 5) &&
	      (from.ss_family == AF_INET6));
	CHECK(hub_send_to(s, data, 5, (const struct sockaddr*)&from, len) == 5);
	CHECK(wait_one(four, POLLIN, 1000 * MS));
	CHECK(hub_receive_from(four, data, sizeof(data), &from, &len) == 5);
	/* a packet to nobody is lost, and the socket goes on */
	hub_close(four);
	CHECK(hub_send_to(s, data, 5, (const struct sockaddr*)&to, sizeof(to)) <= 5);
	hub_close(s);
	return 0;
}

/* an address of this computer that an answer to 127.0.0.1 doesn't leave from by itself */
static int other_address(const char* named, struct in_addr* out)
{
#if defined(_WIN32)
	/* Windows takes calls to 127.0.0.2, but nothing leaves from an address that no adapter has:
	 * whoever starts the test gives one to an adapter and names it here */
	return named && (inet_pton(AF_INET, named, out) == 1) ? 0 : -1;
#else
	(void)named;
	struct sockaddr_in at = { .sin_family = AF_INET };
	socklen_t len = sizeof(at);
	int s = hub_socket(AF_INET, SOCK_DGRAM);
	at.sin_addr.s_addr = htonl(INADDR_LOOPBACK + 1);
	int rc = bind(s, (const struct sockaddr*)&at, sizeof(at));
	if (rc != 0)
	{
		/* macOS has only the one: then that of its network. Nothing is sent */
		hub_close(s);
		s = hub_socket(AF_INET, SOCK_DGRAM);
		at.sin_port = htons(9);
		at.sin_addr.s_addr = htonl(0xc0000201U);
		rc = connect(s, (const struct sockaddr*)&at, sizeof(at));
		if (rc == 0)
			rc = getsockname(s, (struct sockaddr*)&at, &len);
	}
	hub_close(s);
	*out = at.sin_addr;
	return rc == 0 ? 0 : -1;
#endif
}

/* a hub's socket: it knows which address a packet came to, and answers from that one */
static int place_one(int family, const struct sockaddr* to, socklen_t toLen, uint16_t port, int s)
{
	struct sockaddr_storage called = { 0 };
	struct sockaddr_storage from;
	socklen_t len = 0;
	uint8_t data[8] = { 0 };
	hubOwnPlace own = { .family = -1 };
	const size_t size = family == AF_INET ? sizeof(struct in_addr) : sizeof(struct in6_addr);
	const int c = hub_socket(family, SOCK_DGRAM);
	memcpy(&called, to, toLen);
	void* in = family == AF_INET ? (void*)&((struct sockaddr_in*)&called)->sin_addr
	                             : (void*)&((struct sockaddr_in6*)&called)->sin6_addr;
	if (family == AF_INET)
		((struct sockaddr_in*)&called)->sin_port = port;
	else
		((struct sockaddr_in6*)&called)->sin6_port = port;
	/* the caller is on 127.0.0.1 or ::1: the system alone would answer from there */
	struct sockaddr_in four = { .sin_family = AF_INET };
	struct sockaddr_in6 six = { .sin6_family = AF_INET6, .sin6_addr = in6addr_loopback };
	four.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	CHECK(bind(c, family == AF_INET ? (const struct sockaddr*)&four : (const struct sockaddr*)&six,
	           toLen) == 0);
	CHECK(hub_send_to(c, (const uint8_t*)"hello", 5, (const struct sockaddr*)&called, toLen) == 5);
	CHECK(wait_one(s, POLLIN, 1000 * MS));
	CHECK(hub_place_receive(s, data, sizeof(data), &from, &len, &own) == 5);
	CHECK(own.family != 0);
#if defined(_WIN32)
	WSASetLastError(0);
#endif
	hub_place_send(s, data, 5, (const struct sockaddr*)&from, len, &own);
#if defined(_WIN32)
	if (WSAGetLastError() != 0)
		(void)fprintf(stderr, "the answer was not sent: Windows says %d\n", WSAGetLastError());
#endif
	CHECK(wait_one(c, POLLIN, 1000 * MS));
	CHECK(hub_receive_from(c, data, sizeof(data), &from, &len) == 5);
	const void* answered = family == AF_INET ? (void*)&((struct sockaddr_in*)&from)->sin_addr
	                                         : (void*)&((struct sockaddr_in6*)&from)->sin6_addr;
	const void* told = own.family == AF_INET6 && family == AF_INET ? (void*)&own.six.s6_addr[12]
	                   : family == AF_INET                         ? (void*)&own.four
	                                                               : (void*)&own.six;
	CHECK(memcmp(told, in, size) == 0);
	CHECK(memcmp(answered, in, size) == 0);
	/* one that is too long is cut, and the next is whole */
	CHECK(hub_send_to(c, (const uint8_t*)"longer than that", 16, (const struct sockaddr*)&called,
	                  toLen) == 16);
	CHECK(hub_send_to(c, (const uint8_t*)"next", 4, (const struct sockaddr*)&called, toLen) == 4);
	CHECK(wait_one(s, POLLIN, 1000 * MS));
	CHECK(hub_place_receive(s, data, sizeof(data), &from, &len, &own) == (ssize_t)sizeof(data));
	CHECK(wait_one(s, POLLIN, 1000 * MS));
	CHECK(hub_place_receive(s, data, sizeof(data), &from, &len, &own) == 4);
	CHECK((hub_place_receive(s, data, sizeof(data), &from, &len, &own) == -1) &&
	      ((errno == EAGAIN) || (errno == EWOULDBLOCK)));
	hub_close(c);
	return 0;
}

static int test_place(const char* named)
{
	struct sockaddr_in four = { .sin_family = AF_INET };
	const struct sockaddr_in6 six = { .sin6_family = AF_INET6, .sin6_addr = in6addr_loopback };
	const int other = other_address(named, &four.sin_addr) == 0;
	if (!other)
		(void)printf("no second address here: not tested\n");
	for (int x = 0; x < 2; x++)
	{
		struct sockaddr_storage at = { 0 };
		socklen_t len = x ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in);
		at.ss_family = x ? AF_INET6 : AF_INET;
		const int s = hub_socket(at.ss_family, SOCK_DGRAM);
		if (x && (s < 0))
			return 0; /* no IPv6 here */
		if (x)
			CHECK(hub_set(s, IPPROTO_IPV6, IPV6_V6ONLY, 0) == 0);
		CHECK(hub_place_ask(s, at.ss_family) == 0);
		CHECK(hub_port_take(s, (const struct sockaddr*)&at, len) == 0);
		CHECK(getsockname(s, (struct sockaddr*)&at, &len) == 0);
		const uint16_t port =
		    x ? ((struct sockaddr_in6*)&at)->sin6_port : ((struct sockaddr_in*)&at)->sin_port;
		if (other)
			CHECK(place_one(AF_INET, (const struct sockaddr*)&four, sizeof(four), port, s) == 0);
		if (x)
			CHECK(place_one(AF_INET6, (const struct sockaddr*)&six, sizeof(six), port, s) == 0);
		/* nobody else gets the port, not even by asking to share it */
		const int sharing = hub_socket(at.ss_family, SOCK_DGRAM);
		CHECK(hub_port_many(sharing) == 0);
		CHECK(bind(sharing, (const struct sockaddr*)&at, len) != 0);
		hub_close(sharing);
		hub_close(s);
	}
	return 0;
}

/* a port that another program has for IPv4 is not ours for every address */
static int test_port(void)
{
	const int kinds[] = { SOCK_STREAM, SOCK_DGRAM };
	for (size_t x = 0; x < 2; x++)
	{
		const int s = hub_socket(AF_INET6, kinds[x]);
		const int theirs = hub_socket(AF_INET, kinds[x]);
		if (s < 0) /* a computer without IPv6 */
		{
			hub_close(theirs);
			return 0;
		}
		struct sockaddr_in four = { .sin_family = AF_INET };
		socklen_t len = sizeof(four);
		CHECK(theirs >= 0);
		CHECK(bind(theirs, (const struct sockaddr*)&four, len) == 0);
		CHECK((kinds[x] != SOCK_STREAM) || (listen(theirs, 1) == 0));
		CHECK(getsockname(theirs, (struct sockaddr*)&four, &len) == 0);
		const struct sockaddr_in6 every = { .sin6_family = AF_INET6, .sin6_port = four.sin_port };
		CHECK(hub_set(s, IPPROTO_IPV6, IPV6_V6ONLY, 0) == 0);
		CHECK((kinds[x] != SOCK_STREAM) || (hub_port_again(s, 1) == 0));
		CHECK(hub_port_take(s, (const struct sockaddr*)&every, sizeof(every)) != 0);
		hub_close(theirs);
		CHECK(hub_port_take(s, (const struct sockaddr*)&every, sizeof(every)) == 0);
		hub_close(s);
	}
	return 0;
}

static int test_while(void)
{
	char name[32];
	int own = -1;
	CHECK(hub_parent_wait("") < 0);
	CHECK(hub_parent_wait("1") < 0);
	CHECK(hub_parent_wait("x") < 0);
	CHECK(test_parent(name, sizeof(name), &own) == 0);
	const int s = hub_parent_wait(name);
	CHECK(s >= 0);
	CHECK(!wait_one(s, POLLIN, 50 * MS));
	test_parent_end(own);
	CHECK(wait_one(s, POLLIN, 1000 * MS));
	return 0;
}

/* the answer of a program with a window: all it wrote, and not before it has closed its end */
static int test_answer(void)
{
	char text[HUB_ANSWER_MAX] = "before";
	char small[4] = "x";
	int ends[2];
	CHECK(test_ends(ends) == 0);
	CHECK(dup2(ends[0], 0) == 0);
	CHECK(close(ends[0]) == 0);
	const int s = hub_answer_wait();
	CHECK(s >= 0);
	CHECK(!wait_one(s, POLLIN, 50 * MS));
	for (int x = 0; x < 2; x++)
	{
		CHECK(write(ends[1], "yes abc\n", 8) == 8);
		if (wait_one(s, POLLIN, 50 * MS))
			CHECK(hub_answer_read(text, sizeof(text)) == 0);
	}
	CHECK(strcmp(text, "before") == 0);
	CHECK(close(ends[1]) == 0);
	CHECK(wait_one(s, POLLIN, 1000 * MS));
	CHECK(hub_answer_read(text, sizeof(text)) == 1);
	CHECK(strcmp(text, "yes abc\nyes abc\n") == 0);

	hub_answer_take(small, sizeof(small), "yes\n", 4);
	CHECK(small[0] == '\0');
	hub_answer_take(text, sizeof(text), "yes\0no", 6);
	CHECK(text[0] == '\0');
	return 0;
}

static int test_files(void)
{
	char folder[] = "TestHubOsXXXXXX";
	char a[64];
	char b[64];
	CHECK(mkdtemp(folder));
	(void)snprintf(a, sizeof(a), "%s/a", folder);
	(void)snprintf(b, sizeof(b), "%s/b", folder);
	for (int x = 0; x < 2; x++)
	{
		const int fd = hub_open_new(a, 0);
		CHECK(fd >= 0);
		CHECK(hub_open_new(a, 0) < 0);
		CHECK(write(fd, "key", 3) == 3);
		CHECK(close(fd) == 0);
		CHECK(hub_replace(a, b) == 0); /* the second time there is one */
	}
	const int lock = hub_open_lock(a);
	CHECK(lock >= 0);
	(void)close(lock);
	const int again = hub_open_lock(a);
	CHECK(again >= 0);
	(void)close(again);
	CHECK((remove(a) == 0) && (remove(b) == 0) && (rmdir(folder) == 0));
	return 0;
}

int main(int argc, char* argv[])
{
	if (hub_os_start() != 0)
		return 1;
	return (test_wait() == 0) && (test_door() == 0) && (test_both() == 0) &&
	               (test_place(argc > 1 ? argv[1] : NULL) == 0) && (test_port() == 0) &&
	               (test_while() == 0) && (test_answer() == 0) && (test_files() == 0)
	           ? 0
	           : 1;
}
