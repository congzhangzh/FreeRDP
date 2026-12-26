/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: copy a connection's bytes between the client and its shadow server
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

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "sesman_life.h"
#include "sesman_peer.h"
#include "sesman_relay.h"

/* Copies the bytes both ways and never blocks on one side. A blocking write could wait for
 * the shadow server while the shadow server's client thread waited to write to us (it reads its
 * socket only between its writes): neither went on again, the client's leaving went unseen, and
 * the shadow server kept that client with its encoders and sound buffers, and waited for it in
 * every capture round. A side that takes nothing for RELAY_STALL_MS ends the connection.
 *
 * The shadow server is watched too, by its process (it is no child of ours, see sesman_peer.h):
 * one that exited ends the connection once what it sent is passed on (RELAY_DRAIN_MS at most:
 * a process it started may hold its socket), and one that crashed and is writing its core dump
 * ends it at once, since it sends nothing more and its socket stays open until the dump is
 * done (up to 5 min). The client sees the connection end now and reconnects.
 *
 * A server that ends its side has said why just before (see relay_finish). */
#define RELAY_BUF (256u * 1024u)
#define RELAY_STALL_MS 30000u
#define RELAY_DRAIN_MS 1000u
#define RELAY_FINISH_MS 1000u /* as long as the shadow server itself waits for a client */
#define PEER_CHECK_MS 250u    /* how often the shadow server's process is looked at */

/* one connection per process */
static SesmanRelayLog logmsg;

typedef struct
{
	uint8_t data[RELAY_BUF];
	size_t start;
	size_t end;
	uint64_t since; /* when the oldest waiting bytes came or last moved, 0 when none wait */
} RelayBuffer;

typedef struct
{
	int fd; /* our end of the pair, -1 without one or once it was answered */
	uid_t uid;
	bool given;
} RelayLife;

static uint64_t now_ms(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000u) + ((uint64_t)ts.tv_nsec / 1000000u);
}

static bool set_nonblocking(int fd)
{
	const int flags = fcntl(fd, F_GETFL);
	return (flags >= 0) && (fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0);
}

static bool again(void)
{
	return (errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR);
}

/* a pidfd: readable once the process has exited (Linux 5.3); -1 without one */
static int pidfd_of(pid_t pid)
{
#if defined(SYS_pidfd_open)
	if (pid > 0)
		return (int)syscall(SYS_pidfd_open, pid, 0);
#else
	(void)pid;
#endif
	return -1;
}

/* why a connection ended: which side, and the socket's error (a TCP limit says ETIMEDOUT, a client
 * that closed none) */
static void relay_ended(const char* side, const char* what, int fd, int err)
{
	socklen_t len = sizeof(err);
	if (err == 0)
		(void)getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
	logmsg("the %s ended the connection (%s: %s)", side, what, err ? strerror(err) : "closed");
}

static void buffer_sent(RelayBuffer* buf, size_t n, uint64_t now)
{
	buf->start += n;
	buf->since = now;
	if (buf->start == buf->end)
	{
		buf->start = 0;
		buf->end = 0;
		buf->since = 0;
	}
	else if (buf->end == RELAY_BUF)
	{
		memmove(buf->data, buf->data + buf->start, buf->end - buf->start);
		buf->end -= buf->start;
		buf->start = 0;
	}
}

/* The shadow server ended its side: its last bytes say why, and the client must be able to read
 * them. Closing its connection now would lose them: a client that writes before it reads gets an
 * error and reads no more, and on a real network the reset a close sends overtakes what is still on
 * its way. So the client gets all the server sent (rest, then what its socket still holds), then
 * only the end of the stream, and what it still sends is dropped until it closes, all within
 * RELAY_FINISH_MS. The server doesn't wait for that, its connection ends as soon as it is read. */
static void relay_finish(int client, int shadow, RelayBuffer* rest)
{
	const uint64_t deadline = now_ms() + RELAY_FINISH_MS;
	bool all = false;  /* nothing more to read from the server */
	bool told = false; /* the client has the end of the stream */

	for (;;)
	{
		while (!all && (rest->end < RELAY_BUF))
		{
			const ssize_t n = read(shadow, rest->data + rest->end, RELAY_BUF - rest->end);
			if (n > 0)
				rest->end += (size_t)n;
			else if ((n == 0) || (errno != EINTR))
			{
				all = true;
				(void)shutdown(shadow, SHUT_RDWR);
			}
		}

		const bool waiting = rest->end > rest->start;
		if (all && !waiting && !told)
		{
			if (shutdown(client, SHUT_WR) < 0)
				return; /* it is gone */
			told = true;
		}

		const uint64_t now = now_ms();
		if (now >= deadline)
		{
			logmsg("the client is still there %u ms after the shadow server's end: closed",
			       RELAY_FINISH_MS);
			return;
		}

		struct pollfd p = { .fd = client, .events = POLLIN };
		if (waiting)
			p.events |= POLLOUT;
		const int rc = poll(&p, 1, (int)(deadline - now));
		if ((rc < 0) && (errno != EINTR))
			return;
		if (rc <= 0)
			continue;

		if (p.revents & POLLIN)
		{
			uint8_t dropped[4096];
			const ssize_t n = read(client, dropped, sizeof(dropped));
			if ((n == 0) || ((n < 0) && !again()))
				return;
		}
		else if (p.revents & (POLLHUP | POLLERR | POLLNVAL))
			return;

		if (p.revents & POLLOUT)
		{
			const ssize_t n = write(client, rest->data + rest->start, rest->end - rest->start);
			if ((n < 0) && !again())
				return;
			if (n > 0)
				buffer_sent(rest, (size_t)n, now);
		}
	}
}

/* the shadow server's end is told to the client, a client's end ends the server's side at once */
static void relay_side_ended(int x, const int fds[2], RelayBuffer in[2])
{
	if (x == 1)
		relay_finish(fds[0], fds[1], &in[1]);
}

/* The shadow server asks for the client's socket, or lets go of the pair without: once, and it
 * needs no other try. Whether it was given. */
static bool relay_life_answer(RelayLife* life, int client)
{
	const SesmanLifeAnswer answer = sesman_life_answer(life->fd, client, life->uid);
	(void)close(life->fd);
	life->fd = -1;
	if (answer == SESMAN_LIFE_CLOSED)
		logmsg("the shadow server did not ask for the client's line");
	else if (answer == SESMAN_LIFE_REFUSED)
		logmsg("the shadow server did not get the client's line: not its question, or no TCP");
	return answer == SESMAN_LIFE_GIVEN;
}

/* a: the client, b: the shadow server, its process peer (watched when watch; pidfd -1 without
 * one) */
static void relay_loop(int a, int b, pid_t peer, bool watch, int pidfd, RelayLife* life)
{
	/* in[x] holds what fds[x] sent, for fds[1 - x]; one connection per process */
	static RelayBuffer in[2];
	static const char* const names[2] = { "client", "shadow server" };
	const int fds[2] = { a, b };
	uint64_t checked = now_ms();
	uint64_t exited = 0; /* when the server's process ended, 0 while it runs */

	for (;;)
	{
		struct pollfd p[4] = { { .fd = a },
			                   { .fd = b },
			                   { .fd = pidfd, .events = POLLIN },
			                   { .fd = life->fd, .events = POLLIN } };
		for (int x = 0; x < 2; x++)
		{
			if (in[x].end < RELAY_BUF)
				p[x].events |= POLLIN;
			if (in[1 - x].end > in[1 - x].start)
				p[x].events |= POLLOUT;
		}

		const int rc = poll(p, 4, (int)PEER_CHECK_MS);
		if ((rc < 0) && (errno != EINTR))
			return;

		if ((rc > 0) && (life->fd >= 0) && (p[3].revents != 0))
			life->given = relay_life_answer(life, a);

		const uint64_t now = now_ms();
		if (watch && (exited == 0) &&
		    (((pidfd >= 0) && (p[2].revents & POLLIN)) || (now - checked >= PEER_CHECK_MS)))
		{
			checked = now;
			const SesmanPeerState state = ((pidfd >= 0) && (p[2].revents & POLLIN))
			                                  ? SESMAN_PEER_GONE
			                                  : sesman_peer_state(NULL, peer);
			if (state == SESMAN_PEER_DUMPING)
			{
				logmsg("the shadow server (pid %d) crashed and is writing a core dump: closed",
				       (int)peer);
				return;
			}
			if (state == SESMAN_PEER_GONE)
			{
				exited = now;
				pidfd = -1; /* readable for good now: closed by relay() */
			}
		}
		if ((exited != 0) && (now - exited >= RELAY_DRAIN_MS))
		{
			logmsg("the shadow server (pid %d) exited, its socket still open: closed", (int)peer);
			return;
		}
		for (int x = 0; (rc > 0) && (x < 2); x++)
		{
			if (p[x].revents & POLLNVAL)
				return;
			/* RDP has no half-close: a side that is gone ends both, once nothing is left to
			 * read from it */
			if ((p[x].revents & (POLLHUP | POLLERR)) && !(p[x].revents & POLLIN))
			{
				relay_ended(names[x], "gone", fds[x], 0);
				relay_side_ended(x, fds, in);
				return;
			}

			if (p[x].revents & POLLIN)
			{
				RelayBuffer* buf = &in[x];
				const ssize_t n = read(fds[x], buf->data + buf->end, RELAY_BUF - buf->end);
				if ((n == 0) || ((n < 0) && !again()))
				{
					relay_ended(names[x], "read", fds[x], (n < 0) ? errno : 0);
					relay_side_ended(x, fds, in);
					return;
				}
				if (n > 0)
				{
					if (buf->end == buf->start)
						buf->since = now;
					buf->end += (size_t)n;
				}
			}

			if (p[x].revents & POLLOUT)
			{
				RelayBuffer* buf = &in[1 - x];
				const ssize_t n = write(fds[x], buf->data + buf->start, buf->end - buf->start);
				if ((n < 0) && !again())
				{
					relay_ended(names[x], "write", fds[x], errno);
					relay_side_ended(x, fds, in);
					return;
				}
				if (n > 0)
					buffer_sent(buf, (size_t)n, now);
			}
		}

		for (int x = 0; x < 2; x++)
		{
			if ((in[x].since != 0) && (now - in[x].since >= RELAY_STALL_MS))
			{
				logmsg("the %s took nothing for %u s: closed", names[1 - x],
				       RELAY_STALL_MS / 1000u);
				return;
			}
		}
	}
}

void sesman_relay_life(int client, int shadow, pid_t peer, int fd, uid_t uid, SesmanRelayLog log)
{
	RelayLife life = { .fd = fd, .uid = uid, .given = false };

	logmsg = log;
	if (set_nonblocking(client) && set_nonblocking(shadow))
	{
		/* nobody to watch: a server in a PID namespace we cannot see, a /proc that hides it */
		const bool watch = (peer > 0) && (sesman_peer_state(NULL, peer) != SESMAN_PEER_GONE);
		const int pidfd = watch ? pidfd_of(peer) : -1;
		relay_loop(client, shadow, peer, watch, pidfd, &life);
		if (pidfd >= 0)
			close(pidfd);
	}
	if (life.fd >= 0)
		close(life.fd);
	/* the shadow server holds the client's socket too (one that writes its core dump, for
	 * minutes): the caller's close() alone would not end the connection */
	if (life.given)
		(void)shutdown(client, SHUT_RDWR);
}

void sesman_relay(int client, int shadow, pid_t peer, SesmanRelayLog log)
{
	sesman_relay_life(client, shadow, peer, -1, 0, log);
}
