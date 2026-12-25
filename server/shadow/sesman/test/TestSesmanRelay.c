/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: unit test of the end of a relayed connection
 *
 * Copyright 2026 Cong Zhang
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
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../sesman_relay.h"

/* What the shadow server says last (why it ends) must reach the client, whatever the client does in
 * that moment: every case runs the real relay in a process of its own, as the session manager does,
 * between a TCP connection (the client) and a unix socket (the shadow server). */
#define ROUNDS 20
#define LAST "the reason"

typedef struct
{
	int client; /* the client's end */
	int server; /* the shadow server's end, -1 when it is a process of its own */
	pid_t relay;
} Line;

static bool expect(bool ok, const char* what)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok;
}

static void quiet(const char* fmt, ...)
{
	(void)fmt;
}

static uint64_t now_ms(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000u) + ((uint64_t)ts.tv_nsec / 1000000u);
}

static void sleep_ms(unsigned ms)
{
	usleep(ms * 1000u);
}

/* small: the client's connection holds little, so that the relay has to keep the rest */
static bool line_open(Line* line, int shadow, pid_t peer, bool small)
{
	const int bytes = 4096;
	struct sockaddr_in a = { 0 };
	socklen_t alen = sizeof(a);
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	const int lfd = socket(AF_INET, SOCK_STREAM, 0);
	line->client = socket(AF_INET, SOCK_STREAM, 0);
	if ((lfd < 0) || (line->client < 0))
		return false;
	if (small)
	{
		(void)setsockopt(line->client, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
		(void)setsockopt(lfd, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes));
	}
	if ((bind(lfd, (struct sockaddr*)&a, sizeof(a)) != 0) || (listen(lfd, 1) != 0) ||
	    (getsockname(lfd, (struct sockaddr*)&a, &alen) != 0) ||
	    (connect(line->client, (struct sockaddr*)&a, sizeof(a)) != 0))
		return false;
	const int accepted = accept(lfd, NULL, NULL);
	close(lfd);
	if (accepted < 0)
		return false;

	line->relay = fork();
	if (line->relay == 0)
	{
		close(line->client);
		if (line->server >= 0)
			close(line->server);
		sesman_relay(accepted, shadow, peer, quiet);
		_exit(0); /* closes both, as the session manager's process does */
	}
	close(accepted);
	close(shadow);
	return line->relay > 0;
}

/* a line whose shadow server is this process */
static bool line_pair(Line* line, bool small)
{
	int sv[2] = { -1, -1 };
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
		return false;
	line->server = sv[0];
	return line_open(line, sv[1], getpid(), small);
}

/* ms until the relay's process has ended, at most limit */
static uint64_t relay_ends(const Line* line, uint64_t limit)
{
	const uint64_t start = now_ms();
	while (waitpid(line->relay, NULL, WNOHANG) == 0)
	{
		if (now_ms() - start >= limit)
		{
			(void)kill(line->relay, SIGKILL);
			(void)waitpid(line->relay, NULL, 0);
			return limit;
		}
		sleep_ms(1);
	}
	return now_ms() - start;
}

/* ms until fd is at its end, at most limit */
static uint64_t at_end(int fd, uint64_t limit)
{
	const uint64_t start = now_ms();
	while (now_ms() - start < limit)
	{
		char drop[256];
		struct pollfd p = { .fd = fd, .events = POLLIN };
		if ((poll(&p, 1, 10) > 0) && (read(fd, drop, sizeof(drop)) <= 0))
			return now_ms() - start;
	}
	return limit;
}

/* An app that has something to say before it reads: it takes a failed write for a cut line and
 * reads no more. */
static bool writes_then_reads(int fd, const char* want)
{
	char got[64] = { 0 };
	size_t have = 0;
	for (int x = 0; x < 4; x++)
	{
		if (write(fd, "ack", 3) != 3)
			return false;
		sleep_ms(2);
	}
	while (have < sizeof(got) - 1)
	{
		const ssize_t n = read(fd, got + have, sizeof(got) - 1 - have);
		if (n <= 0)
			break;
		have += (size_t)n;
	}
	return strcmp(got, want) == 0;
}

static bool test_client_writes_first(void)
{
	int lost = 0;
	uint64_t server = 0;
	uint64_t relay = 0;
	for (int x = 0; x < ROUNDS; x++)
	{
		Line line = { -1, -1, -1 };
		if (!expect(line_pair(&line, false), "a relayed connection"))
			return false;
		const size_t len = strlen(LAST);
		if (!expect(write(line.server, LAST, len) == (ssize_t)len, "the server's last bytes"))
			return false;
		(void)shutdown(line.server, SHUT_WR);
		const uint64_t waited = at_end(line.server, 3000);
		close(line.server);
		sleep_ms(5);
		if (!writes_then_reads(line.client, LAST))
			lost++;
		close(line.client);
		const uint64_t ended = relay_ends(&line, 3000);
		server = (waited > server) ? waited : server;
		relay = (ended > relay) ? ended : relay;
	}
	(void)fprintf(stderr,
	              "a client that writes before it reads: the last bytes lost in %d of %d; the "
	              "server waited %u ms at most, the relay ended %u ms after the client\n",
	              lost, ROUNDS, (unsigned)server, (unsigned)relay);
	bool ok = expect(lost == 0, "the last bytes reach a client that writes before it reads");
	ok &= expect(server < 500, "the server doesn't wait for the client");
	ok &= expect(relay < 500, "the relay ends with the client");
	return ok;
}

/* The server's process is gone at once: that must not cut the client's time short */
static bool test_server_exits(void)
{
	struct sockaddr_un a = { 0 };
	socklen_t alen = sizeof(a.sun_family);
	a.sun_family = AF_UNIX;
	int name[2] = { -1, -1 };
	if (!expect(pipe(name) == 0, "a pipe"))
		return false;
	const pid_t server = fork();
	if (server == 0)
	{
		const int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
		if ((bind(lfd, (struct sockaddr*)&a, alen) != 0) || (listen(lfd, 1) != 0))
			_exit(1);
		alen = sizeof(a);
		if ((getsockname(lfd, (struct sockaddr*)&a, &alen) != 0) ||
		    (write(name[1], &alen, sizeof(alen)) != sizeof(alen)) ||
		    (write(name[1], &a, sizeof(a)) != sizeof(a)))
			_exit(1);
		const int fd = accept(lfd, NULL, NULL);
		sleep_ms(50); /* the relay runs and watches this process */
		_exit(write(fd, LAST, strlen(LAST)) > 0 ? 0 : 1);
	}
	bool ok = expect((read(name[0], &alen, sizeof(alen)) == sizeof(alen)) &&
	                     (read(name[0], &a, sizeof(a)) == sizeof(a)),
	                 "the server's address");
	close(name[0]);
	close(name[1]);
	const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	Line line = { -1, -1, -1 };
	ok = ok && expect(connect(fd, (struct sockaddr*)&a, alen) == 0, "the server's socket");
	ok = ok && expect(line_open(&line, fd, server, false), "a relayed connection");
	if (!ok)
		return false;
	int status = 0;
	(void)waitpid(server, &status, 0);
	ok &= expect(WIFEXITED(status) && (WEXITSTATUS(status) == 0), "the server's last bytes");
	sleep_ms(400);
	ok &= expect(writes_then_reads(line.client, LAST),
	             "the last bytes of a server that exited reach a client that writes first");
	close(line.client);
	ok &= expect(relay_ends(&line, 3000) < 500, "the relay ends with the client");
	return ok;
}

/* The client reads nothing for a moment while the server sends all it can and closes: the relay
 * keeps some of it, its full buffer too, and the server's socket the rest. */
static bool test_client_reads_late(size_t most, const char* what)
{
	static uint8_t block[1000];
	Line line = { -1, -1, -1 };
	if (!expect(line_pair(&line, true), "a relayed connection"))
		return false;
	(void)fcntl(line.server, F_SETFL, fcntl(line.server, F_GETFL) | O_NONBLOCK);
	size_t sent = 0;
	for (int full = 0; (full < 5) && (sent < most);)
	{
		for (size_t x = 0; x < sizeof(block); x++)
			block[x] = (uint8_t)((sent + x) % 251u);
		const ssize_t n = write(line.server, block, sizeof(block));
		if (n > 0)
		{
			sent += (size_t)n;
			full = 0;
		}
		else
		{
			full++;
			sleep_ms(20);
		}
	}
	close(line.server);
	sleep_ms(200);

	size_t got = 0;
	bool same = true;
	for (;;)
	{
		const ssize_t n = read(line.client, block, sizeof(block));
		if (n <= 0)
			break;
		for (ssize_t x = 0; x < n; x++)
			same &= block[x] == (uint8_t)((got + (size_t)x) % 251u);
		got += (size_t)n;
	}
	close(line.client);
	(void)fprintf(stderr, "%s: the server sent %zu bytes, the client got %zu\n", what, sent, got);
	bool ok = expect((got == sent) && same, what);
	ok &= expect(relay_ends(&line, 3000) < 500, "the relay ends with the client");
	return ok;
}

static bool test_client_ends_first(void)
{
	Line line = { -1, -1, -1 };
	if (!expect(line_pair(&line, false), "a relayed connection"))
		return false;
	sleep_ms(20);
	close(line.client);
	bool ok = expect(at_end(line.server, 3000) < 500, "the server sees a client's end at once");
	ok &= expect(relay_ends(&line, 3000) < 500, "the relay ends with a client that ends first");
	close(line.server);
	return ok;
}

/* a client that is there, but neither reads nor closes, holds the relay about a second */
static bool test_client_hangs(void)
{
	Line line = { -1, -1, -1 };
	if (!expect(line_pair(&line, false), "a relayed connection"))
		return false;
	close(line.server);
	const uint64_t ms = relay_ends(&line, 5000);
	(void)fprintf(stderr, "a client that hangs: the relay ended after %u ms\n", (unsigned)ms);
	close(line.client);
	return expect(ms < 3000, "a client that hangs doesn't hold the relay");
}

int TestSesmanRelay(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	(void)signal(SIGPIPE, SIG_IGN);

	bool ok = true;
	ok &= test_client_writes_first();
	ok &= test_server_exits();
	ok &= test_client_reads_late(200000,
	                             "what the relay still keeps reaches a client that reads late");
	ok &= test_client_reads_late(SIZE_MAX, "all of a server that sent more than the relay keeps");
	ok &= test_client_ends_first();
	ok &= test_client_hangs();
	return ok ? 0 : -1;
}
