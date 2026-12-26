/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: who gets the line of the client behind the relay, and what stays open
 *
 * Copyright 2026 Cong Zhang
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
#define _GNU_SOURCE /* struct ucred */
#endif

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../sesman_fd.h"
#include "../sesman_life.h"
#include "../sesman_relay.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "line %d: failed: %s\n", __LINE__, #cond); \
			return false;                                                    \
		}                                                                    \
	} while (0)

#define REQUEST "\x03\x00\x00\x0b\x06\xe0 first"
#define REQUEST_LEN 12

static void quiet(const char* fmt, ...)
{
	(void)fmt;
}

static int open_files(void)
{
	int count = 0;
	DIR* dir = opendir("/proc/self/fd");
	while (dir && readdir(dir))
		count++;
	if (dir)
		(void)closedir(dir);
	return count;
}

/* the other end is closed, within a second */
static bool ended(int fd)
{
	struct pollfd p = { .fd = fd, .events = 0 };
	return (poll(&p, 1, 1000) == 1) && (p.revents & POLLHUP);
}

static bool still_open(int fd)
{
	struct pollfd p = { .fd = fd, .events = 0 };
	return poll(&p, 1, 50) == 0;
}

/* a client's TCP connection: ends[0] is the client, ends[1] the session manager's socket */
static bool tcp_pair(int ends[2])
{
	struct sockaddr_in a = { 0 };
	socklen_t len = sizeof(a);
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	const int lfd = socket(AF_INET, SOCK_STREAM, 0);
	ends[0] = socket(AF_INET, SOCK_STREAM, 0);
	const bool ok = (lfd >= 0) && (ends[0] >= 0) &&
	                (bind(lfd, (struct sockaddr*)&a, sizeof(a)) == 0) && (listen(lfd, 1) == 0) &&
	                (getsockname(lfd, (struct sockaddr*)&a, &len) == 0) &&
	                (connect(ends[0], (struct sockaddr*)&a, sizeof(a)) == 0) &&
	                ((ends[1] = accept(lfd, NULL, NULL)) >= 0);
	if (lfd >= 0)
		(void)close(lfd);
	return ok;
}

static bool request_read(int fd)
{
	char got[64] = { 0 };
	return (read(fd, got, sizeof(got)) == REQUEST_LEN) && (memcmp(got, REQUEST, REQUEST_LEN) == 0);
}

/* A shadow server that knows nothing of the pair takes the bytes with read(): the same bytes, and
 * the kernel closes what came beside them, also when it reads them in pieces. */
static bool old_server(void)
{
	const int before = open_files();
	for (int pieces = 0; pieces < 2; pieces++)
	{
		int s[2];
		int life = -1;
		CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
		CHECK(sesman_life_offer(s[0], (const uint8_t*)REQUEST, REQUEST_LEN, &life));
		CHECK(life >= 0);
		CHECK(fcntl(life, F_GETFD) & FD_CLOEXEC);
		CHECK(still_open(life));
		if (pieces == 0)
			CHECK(request_read(s[1]));
		else
		{
			char got[REQUEST_LEN];
			CHECK(read(s[1], got, 4) == 4);
			CHECK(read(s[1], got + 4, 8) == 8);
			CHECK(memcmp(got, REQUEST, REQUEST_LEN) == 0);
		}
		CHECK(ended(life));
		CHECK(sesman_life_answer(life, -1, getuid()) == SESMAN_LIFE_CLOSED);
		(void)close(life);
		(void)close(s[0]);
		(void)close(s[1]);
	}
	CHECK(open_files() == before);
	return true;
}

/* An older relay sends the bytes alone: nothing to take, nothing lost. */
static bool old_relay(void)
{
	const int before = open_files();
	int s[2];
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
	CHECK(sesman_life_take(s[1], 10) == -1); /* nothing came yet */
	CHECK(write(s[0], REQUEST, REQUEST_LEN) == REQUEST_LEN);
	CHECK(sesman_life_take(s[1], 1000) == -1);
	CHECK(request_read(s[1]));

	/* something else beside the bytes is not the pair */
	int other[2];
	CHECK(pipe(other) == 0);
	CHECK(sesman_fd_send(s[0], REQUEST, REQUEST_LEN, other[0]));
	CHECK(sesman_life_take(s[1], 1000) == -1);
	CHECK(request_read(s[1]));
	(void)close(other[0]);
	(void)close(other[1]);

	(void)close(s[0]);
	CHECK(sesman_life_take(s[1], 1000) == -1); /* the end */
	(void)close(s[1]);
	CHECK(open_files() == before);
	return true;
}

/* what the relay gives for this message of the shadow server */
static bool answers(const void* word, size_t len, int fd, uid_t uid, bool tcp,
                    SesmanLifeAnswer wanted)
{
	const int before = open_files();
	int s[2];
	int client[2] = { -1, -1 };
	int life = -1;
	bool over = false;
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
	if (tcp)
		CHECK(tcp_pair(client));
	else
		CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, client) == 0);
	CHECK(sesman_life_offer(s[0], (const uint8_t*)REQUEST, REQUEST_LEN, &life));
	const int pair = sesman_life_take(s[1], 1000);
	CHECK(pair >= 0);
	CHECK(fcntl(pair, F_GETFD) & FD_CLOEXEC);
	CHECK(request_read(s[1])); /* the look took nothing */
	CHECK(still_open(life));   /* and what the kernel closed was not ours */

	CHECK((sesman_life_receive(pair, &over) == -1) && !over); /* nobody asked */
	if (!word)
		CHECK(sesman_life_ask(pair));
	else if (fd >= 0)
		CHECK(sesman_fd_send(pair, word, len, fd));
	else
		CHECK(send(pair, word, len, MSG_NOSIGNAL) == (ssize_t)len);
	CHECK(sesman_life_answer(life, client[1], uid) == wanted);
	(void)close(life);

	const int got = sesman_life_receive(pair, &over);
	CHECK(over);
	CHECK((got >= 0) == (wanted == SESMAN_LIFE_GIVEN));
	if (got >= 0)
	{
		/* it is the client's connection */
		struct tcp_info info = { 0 };
		struct sockaddr_in a = { 0 };
		struct sockaddr_in b = { 0 };
		socklen_t len = sizeof(info);
		CHECK(fcntl(got, F_GETFD) & FD_CLOEXEC);
		CHECK(getsockopt(got, IPPROTO_TCP, TCP_INFO, &info, &len) == 0);
		len = sizeof(a);
		CHECK(getpeername(got, (struct sockaddr*)&a, &len) == 0);
		len = sizeof(b);
		CHECK(getsockname(client[0], (struct sockaddr*)&b, &len) == 0);
		CHECK(a.sin_port == b.sin_port);
		(void)close(got);
	}
	(void)close(pair);
	(void)close(client[0]);
	(void)close(client[1]);
	(void)close(s[0]);
	(void)close(s[1]);
	CHECK(open_files() == before);
	return true;
}

/* A connection through a relay process of its own, whose shadow server is this process. */
typedef struct
{
	int client;
	int server;
	int pair;
	int line; /* the client's socket, when asked for */
	pid_t relay;
} Connection;

static bool connection_open(Connection* c, bool ask)
{
	int s[2];
	int client[2];
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
	CHECK(tcp_pair(client));
	c->relay = fork();
	CHECK(c->relay >= 0);
	if (c->relay == 0)
	{
		int life = -1;
		(void)close(client[0]);
		(void)close(s[1]);
		if (sesman_life_offer(s[0], (const uint8_t*)REQUEST, REQUEST_LEN, &life))
			sesman_relay_life(client[1], s[0], getppid(), life, getuid(), quiet);
		_exit(0);
	}
	(void)close(client[1]);
	(void)close(s[0]);
	c->client = client[0];
	c->server = s[1];
	c->line = -1;
	c->pair = sesman_life_take(c->server, 5000);
	CHECK(c->pair >= 0);
	CHECK(request_read(c->server));
	if (!ask)
		return true;

	bool over = false;
	CHECK(sesman_life_ask(c->pair));
	CHECK(sesman_fd_readable(c->pair, 5000));
	c->line = sesman_life_receive(c->pair, &over);
	CHECK(over && (c->line >= 0));
	return true;
}

static void connection_close(Connection* c)
{
	int* const fds[] = { &c->client, &c->server, &c->pair, &c->line };
	for (size_t x = 0; x < sizeof(fds) / sizeof(fds[0]); x++)
	{
		if (*fds[x] >= 0)
			(void)close(*fds[x]);
		*fds[x] = -1;
	}
	if (c->relay > 0)
		(void)waitpid(c->relay, NULL, 0);
	c->relay = 0;
}

/* everything the other side sent until its end, within 5 s; -1 without an end */
static ssize_t read_to_end(int fd, char* text, size_t size)
{
	size_t have = 0;
	while (sesman_fd_readable(fd, 5000))
	{
		const ssize_t n = read(fd, text + have, size - have);
		if (n <= 0)
			return (n == 0) ? (ssize_t)have : -1;
		have += (size_t)n;
	}
	return -1;
}

/* The bytes go both ways as before, and the shadow server's end reaches the client with its last
 * bytes, although the shadow server still holds a descriptor of the client's socket. */
static bool server_ends(void)
{
	Connection c;
	char got[64] = { 0 };
	CHECK(connection_open(&c, true));
	CHECK(write(c.client, "to the server", 13) == 13);
	CHECK(sesman_fd_readable(c.server, 5000));
	CHECK((read(c.server, got, sizeof(got)) == 13) && (memcmp(got, "to the server", 13) == 0));
	CHECK(write(c.server, "the last word", 13) == 13);
	(void)close(c.server);
	c.server = -1;
	(void)memset(got, 0, sizeof(got));
	CHECK(read_to_end(c.client, got, sizeof(got)) == 13);
	CHECK(memcmp(got, "the last word", 13) == 0);
	CHECK(c.line >= 0);
	connection_close(&c);
	return true;
}

/* The relay ends the client's connection itself: its own close() doesn't while the shadow server
 * still holds the client's socket. */
static bool relay_ends(void)
{
	Connection c;
	char got[64];
	CHECK(connection_open(&c, true));
	CHECK(shutdown(c.client, SHUT_WR) == 0);
	CHECK(read_to_end(c.server, got, sizeof(got)) == 0);
	CHECK(c.line >= 0);
	CHECK(read_to_end(c.client, got, sizeof(got)) == 0);
	connection_close(&c);
	return true;
}

/* The client leaves: the shadow server sees its own connection end. A relay that is killed can't
 * shut anything down, but the shadow server sees that too, and lets go of the client's socket. */
static bool client_or_relay_ends(void)
{
	Connection c;
	char got[64];
	CHECK(connection_open(&c, true));
	(void)close(c.client);
	c.client = -1;
	CHECK(read_to_end(c.server, got, sizeof(got)) == 0);
	connection_close(&c);

	CHECK(connection_open(&c, true));
	CHECK(kill(c.relay, SIGKILL) == 0);
	CHECK(read_to_end(c.server, got, sizeof(got)) == 0);
	(void)close(c.line);
	c.line = -1;
	CHECK(read_to_end(c.client, got, sizeof(got)) == 0);
	connection_close(&c);
	return true;
}

/* 50 clients that never log in, half of them leave by themselves: nothing stays open, and the
 * client's socket was given to nobody */
static bool never_logged_in(void)
{
	const int before = open_files();
	for (int x = 0; x < 50; x++)
	{
		Connection c;
		char got[64];
		bool over = false;
		CHECK(connection_open(&c, false));
		if (x % 2)
		{
			(void)close(c.client);
			c.client = -1;
			CHECK(read_to_end(c.server, got, sizeof(got)) == 0);
		}
		else
		{
			(void)close(c.server);
			c.server = -1;
			CHECK(read_to_end(c.client, got, sizeof(got)) == 0);
			(void)close(c.client);
			c.client = -1;
		}
		CHECK(ended(c.pair));
		CHECK((sesman_life_receive(c.pair, &over) == -1) && over);
		connection_close(&c);
	}
	CHECK(open_files() == before);
	return true;
}

int TestSesmanLife(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	const uid_t me = getuid();
	bool ok = true;

	ok = old_server() && ok;
	ok = old_relay() && ok;
	ok = answers(NULL, 0, -1, me, true, SESMAN_LIFE_GIVEN) && ok;
	ok = answers(NULL, 0, -1, me + 1, true, SESMAN_LIFE_REFUSED) && ok;
	ok = answers(NULL, 0, -1, me, false, SESMAN_LIFE_REFUSED) && ok;
	ok = answers("LIVE", 4, -1, me, true, SESMAN_LIFE_REFUSED) && ok;
	ok = answers("LIF", 3, -1, me, true, SESMAN_LIFE_REFUSED) && ok;
	ok = answers("LIFE!", 5, -1, me, true, SESMAN_LIFE_REFUSED) && ok;
	ok = answers("LIFELIFE", 8, -1, me, true, SESMAN_LIFE_REFUSED) && ok;
	ok = answers("LIFE", 4, STDERR_FILENO, me, true, SESMAN_LIFE_REFUSED) && ok;
	ok = server_ends() && ok;
	ok = relay_ends() && ok;
	ok = client_or_relay_ends() && ok;
	ok = never_logged_in() && ok;
	return ok ? 0 : -1;
}
