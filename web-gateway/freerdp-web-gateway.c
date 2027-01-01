/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: the desktop server for a page without a direct way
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

/* A page can open a WebSocket but no TCP connection, and our desktop server speaks no WebSocket.
 * This stands between the two, on the same computer:
 *
 *   page ==WebSocket==> (ssh -L, or the same computer) ==> gateway --TCP--> desktop server
 *
 * It takes the WebSocket off and looks at nothing inside: there the page speaks RDP with its own
 * TLS and its own login, so no password is seen here. What it does decide is which page may come
 * in, by its origin: every page a browser on this computer shows can reach 127.0.0.1.
 *
 * One process, one thread. It reads and writes no file; what it has to say goes to stderr. */

#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <openssl/crypto.h>

#include "gw_link.h"

#define LISTENERS 8
#define LINKS 64          /* connections in all */
#define SILENT 16         /* of them, those that have not said a byte */
#define ACCEPT_PAUSE 1000 /* ms, when the system has no more sockets for us */

typedef struct
{
	gwConfig cfg;
	int listeners[LISTENERS];
	size_t listening;
	gwLink* links[LINKS];
	uint64_t acceptAt; /* not before */
} program;

static volatile sig_atomic_t stopped = 0;

static void on_stop(int number)
{
	(void)number;
	stopped = 1;
}

void gw_log(const char* format, ...)
{
	char line[512];
	va_list args;
	va_start(args, format);
	(void)vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	(void)fprintf(stderr, "%s\n", line);
}

static uint64_t now_ms(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000U) + ((uint64_t)ts.tv_nsec / 1000000U);
}

static void usage(FILE* to)
{
	(void)fprintf(
	    to,
	    "usage: freerdp-web-gateway --origins LIST [options]\n"
	    "Lets web pages reach the desktop server of this computer over a WebSocket.\n\n"
	    "  --origins LIST      the pages that may come in, as https://host[:port], with commas\n"
	    "                      between them; an empty list lets nobody in\n"
	    "  --listen ADDR:PORT  where pages come in, this computer's own addresses only; may be\n"
	    "                      given more than once (127.0.0.1:3390 and [::1]:3390)\n"
	    "  --server ADDR:PORT  the desktop server, 127.x.y.z (127.0.0.1:3388)\n"
	    "  --from ADDR         the address it is called from, 127.x.y.z but not 127.0.0.1\n"
	    "                      (127.33.90.1)\n"
	    "  --help              this text\n");
}

/* "127.0.0.1:3390" or "[::1]:3390". @return its size, or 0: wrong, or not this computer's own */
static socklen_t address_read(const char* text, struct sockaddr_storage* out)
{
	char host[INET6_ADDRSTRLEN] = { 0 };
	const char* colon = strrchr(text, ':');
	const bool six = text[0] == '[';
	if (!colon || (strspn(colon + 1, "0123456789") != strlen(colon + 1)) || (colon[1] == '\0') ||
	    (strlen(colon + 1) > 5) || (strtoul(colon + 1, NULL, 10) > 65535))
		return 0;
	const in_port_t port = htons((uint16_t)strtoul(colon + 1, NULL, 10));
	const size_t len = (size_t)(colon - text);
	if ((len < 3) || (len - (six ? 2 : 0) >= sizeof(host)) || (six && (colon[-1] != ']')))
		return 0;
	memcpy(host, text + (six ? 1 : 0), len - (six ? 2 : 0));

	memset(out, 0, sizeof(*out));
	if (six)
	{
		struct sockaddr_in6* a = (struct sockaddr_in6*)out;
		a->sin6_family = AF_INET6;
		a->sin6_port = port;
		return (inet_pton(AF_INET6, host, &a->sin6_addr) == 1) &&
		               IN6_IS_ADDR_LOOPBACK(&a->sin6_addr)
		           ? sizeof(*a)
		           : 0;
	}
	struct sockaddr_in* a = (struct sockaddr_in*)out;
	a->sin_family = AF_INET;
	a->sin_port = port;
	return (inet_pton(AF_INET, host, &a->sin_addr) == 1) &&
	               ((ntohl(a->sin_addr.s_addr) >> 24) == 127)
	           ? sizeof(*a)
	           : 0;
}

/* @return 0, or errno */
static int listen_at(program* p, const char* text)
{
	struct sockaddr_storage at = { 0 };
	const int on = 1;
	socklen_t len = address_read(text, &at);
	const int s = socket(at.ss_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (s < 0)
		return errno;
	(void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	if (at.ss_family == AF_INET6)
		(void)setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof(on));
	if ((bind(s, (const struct sockaddr*)&at, len) != 0) || (listen(s, LINKS) != 0) ||
	    (getsockname(s, (struct sockaddr*)&at, &len) != 0))
	{
		const int error = errno;
		(void)close(s);
		return error;
	}
	p->listeners[p->listening++] = s;
	const in_port_t port = at.ss_family == AF_INET6 ? ((struct sockaddr_in6*)&at)->sin6_port
	                                                : ((struct sockaddr_in*)&at)->sin_port;
	gw_log("listening on %.*s:%u", (int)(strrchr(text, ':') - text), text, ntohs(port));
	return 0;
}

static size_t links_silent(const program* p)
{
	size_t count = 0;
	for (size_t x = 0; x < LINKS; x++)
		count += (p->links[x] && (p->links[x]->stage == GW_IS_SILENT)) ? 1 : 0;
	return count;
}

static void link_over(program* p, size_t x)
{
	gw_link_free(p->links[x]);
	p->links[x] = NULL;
	p->acceptAt = 0; /* there are sockets again */
}

/* One connection, taken in or closed again: whoever waits in front of the door would only wait
 * longer there. The newest is the one that has to go. If the oldest had to, a page that opens one
 * silent connection after the other would push out the person who is just reading the browser's
 * question; so it can only keep new ones out, and that for GW_SILENT_TIME at most. */
static void link_take(program* p, int page, const struct sockaddr_storage* peer, uint64_t now)
{
	size_t x = 0;
	while ((x < LINKS) && p->links[x])
		x++;
	if (x == LINKS)
	{
		gw_log("%d connections already: one more is refused", LINKS);
		(void)close(page);
		return;
	}
	p->links[x] = gw_link_new(page, peer, now);
	if (!p->links[x])
		return;
	/* who speaks at once is not silent, however many others are */
	if (!gw_link_go(p->links[x], &p->cfg, now))
		link_over(p, x);
	else if (links_silent(p) > SILENT)
	{
		gw_log("%s: %d silent connections already: one more is refused", p->links[x]->name, SILENT);
		link_over(p, x);
	}
}

static void links_accept(program* p, int listener, uint64_t now)
{
	/* not for ever: those who are in want their turn */
	for (int x = 0; x < SILENT; x++)
	{
		struct sockaddr_storage peer = { 0 };
		socklen_t len = sizeof(peer);
		const int page =
		    accept4(listener, (struct sockaddr*)&peer, &len, SOCK_NONBLOCK | SOCK_CLOEXEC);
		if (page >= 0)
		{
			link_take(p, page, &peer, now);
			continue;
		}
		if ((errno == EINTR) || (errno == ECONNABORTED))
			continue;
		if ((errno != EAGAIN) && (errno != EWOULDBLOCK))
		{
			/* No socket left (EMFILE) or worse: the connection stays at the door, and poll()
			 * would name it again and again. So nobody looks there for a while. */
			gw_log("nobody can come in for a moment: %s", strerror(errno));
			p->acceptAt = now + ACCEPT_PAUSE;
		}
		return;
	}
}

static int wait_ms(const program* p, bool doorsShut, uint64_t now)
{
	uint64_t at = doorsShut ? p->acceptAt : UINT64_MAX;
	for (size_t x = 0; x < LINKS; x++)
	{
		const uint64_t deadline = p->links[x] ? gw_link_deadline(p->links[x]) : 0;
		if ((deadline != 0) && (deadline < at))
			at = deadline;
	}
	if (at == UINT64_MAX)
		return -1;
	return at > now ? (int)(at - now) : 0; /* the longest is a minute */
}

/* whom poll() is asked about: only sockets there are, since it takes no longer list than we may
 * have files open */
typedef struct
{
	struct pollfd fds[LISTENERS + 2 * LINKS];
	size_t count;
} waiting;

/* @return its place in the list */
static size_t waiting_add(waiting* w, struct pollfd fd)
{
	w->fds[w->count] = fd;
	if (fd.fd >= 0)
		return w->count++;
	return SIZE_MAX;
}

static bool waiting_named(const waiting* w, size_t place)
{
	return (place != SIZE_MAX) && (w->fds[place].revents != 0);
}

/* @return the exit code */
static int serve(program* p, const sigset_t* whileWaiting)
{
	bool stopping = false;
	size_t left = 0;
	do
	{
		waiting w = { 0 };
		size_t doors[LISTENERS];
		size_t pages[LINKS];
		size_t servers[LINKS];
		uint64_t now = now_ms();
		const bool doorsShut = !stopping && (now < p->acceptAt);
		for (size_t x = 0; x < p->listening; x++)
			doors[x] = waiting_add(
			    &w, (struct pollfd){ stopping || doorsShut ? -1 : p->listeners[x], POLLIN, 0 });
		for (size_t x = 0; x < LINKS; x++)
		{
			struct pollfd page = { -1, 0, 0 };
			struct pollfd server = { -1, 0, 0 };
			if (p->links[x])
				gw_link_wait(p->links[x], &page, &server);
			pages[x] = waiting_add(&w, page);
			servers[x] = waiting_add(&w, server);
		}

		const int wait = wait_ms(p, doorsShut, now);
		const struct timespec ts = { wait / 1000, (wait % 1000) * 1000000L };
		/* a signal comes in only here, so none is missed between a look at it and the wait */
		if ((ppoll(w.fds, w.count, wait < 0 ? NULL : &ts, whileWaiting) < 0) && (errno != EINTR))
		{
			gw_log("poll: %s", strerror(errno));
			return 1;
		}
		now = now_ms();
		left = 0;
		for (size_t x = 0; x < LINKS; x++)
		{
			gwLink* l = p->links[x];
			if (!l)
				continue;
			const uint64_t deadline = gw_link_deadline(l);
			bool goes = true;
			if (stopped && !stopping)
				goes = gw_link_stop(l, &p->cfg, now);
			else if (waiting_named(&w, pages[x]) || waiting_named(&w, servers[x]) ||
			         ((deadline != 0) && (now >= deadline)))
				goes = gw_link_go(l, &p->cfg, now);
			if (!goes)
				link_over(p, x);
			else
				left++;
		}
		if (stopped && !stopping)
		{
			gw_log("stopping");
			stopping = true;
			for (size_t x = 0; x < p->listening; x++)
				(void)close(p->listeners[x]);
		}
		for (size_t x = 0; !stopping && (x < p->listening); x++)
		{
			if (waiting_named(&w, doors[x]))
				links_accept(p, p->listeners[x], now);
		}
	} while (!stopping || (left > 0));
	return 0;
}

int main(int argc, char* argv[])
{
	static const struct option options[] = {
		{ "origins", required_argument, NULL, 'o' }, { "listen", required_argument, NULL, 'l' },
		{ "server", required_argument, NULL, 's' },  { "from", required_argument, NULL, 'f' },
		{ "help", no_argument, NULL, 'h' },          { NULL, 0, NULL, 0 }
	};
	static program p;
	struct sockaddr_storage at = { 0 };
	const char* listen[LISTENERS] = { "127.0.0.1:3390", "[::1]:3390" };
	size_t listens = 0;

	p.cfg.origins = "";
	(void)address_read("127.0.0.1:3388", &at);
	memcpy(&p.cfg.server, &at, sizeof(p.cfg.server));
	p.cfg.from.sin_family = AF_INET;
	p.cfg.from.sin_addr.s_addr = htonl(0x7f215a01);

	for (int c = 0; (c = getopt_long(argc, argv, "h", options, NULL)) != -1;)
	{
		switch (c)
		{
			case 'o':
				if (gw_origins_wrong(optarg))
				{
					gw_log("--origins: not as a browser writes an origin (https://host, small "
					       "letters, no path; http only for localhost), from here on: %s",
					       gw_origins_wrong(optarg));
					return 2;
				}
				p.cfg.origins = optarg;
				break;
			case 'l':
				if ((listens == LISTENERS) || (address_read(optarg, &at) == 0))
				{
					gw_log("--listen %s: only 127.x.y.z:port and [::1]:port, %d at most", optarg,
					       LISTENERS);
					return 2;
				}
				listen[listens++] = optarg;
				break;
			case 's':
				if ((address_read(optarg, &at) != sizeof(struct sockaddr_in)) ||
				    (((struct sockaddr_in*)&at)->sin_port == 0))
				{
					gw_log("--server %s: only 127.x.y.z:port", optarg);
					return 2;
				}
				memcpy(&p.cfg.server, &at, sizeof(p.cfg.server));
				break;
			case 'f':
				if ((inet_pton(AF_INET, optarg, &p.cfg.from.sin_addr) != 1) ||
				    ((ntohl(p.cfg.from.sin_addr.s_addr) >> 24) != 127) ||
				    (ntohl(p.cfg.from.sin_addr.s_addr) == INADDR_LOOPBACK))
				{
					gw_log("--from %s: only 127.x.y.z, and not 127.0.0.1, which the server trusts "
					       "more than others",
					       optarg);
					return 2;
				}
				break;
			case 'h':
				usage(stdout);
				return 0;
			default:
				usage(stderr);
				return 2;
		}
	}
	if (optind < argc)
	{
		usage(stderr);
		return 2;
	}

	/* OpenSSL would read its settings from a file: a hash needs none */
	(void)OPENSSL_init_crypto(OPENSSL_INIT_NO_LOAD_CONFIG, NULL);

	sigset_t stop;
	sigset_t whileWaiting;
	struct sigaction act = { .sa_handler = on_stop };
	(void)sigemptyset(&stop);
	(void)sigaddset(&stop, SIGTERM);
	(void)sigaddset(&stop, SIGINT);
	(void)sigprocmask(SIG_BLOCK, &stop, &whileWaiting);
	(void)sigdelset(&whileWaiting, SIGTERM);
	(void)sigdelset(&whileWaiting, SIGINT);
	(void)sigaction(SIGTERM, &act, NULL);
	(void)sigaction(SIGINT, &act, NULL);
	(void)signal(SIGPIPE, SIG_IGN);

	const bool usual = listens == 0;
	for (size_t x = 0; x < (usual ? 2 : listens); x++)
	{
		const int error = listen_at(&p, listen[x]);
		/* a computer without IPv6 is fine, as long as nobody asked for it */
		if ((error == 0) ||
		    (usual && (x == 1) && ((error == EAFNOSUPPORT) || (error == EADDRNOTAVAIL))))
			continue;
		gw_log("can't listen on %s: %s", listen[x], strerror(error));
		return 1;
	}
	if (p.cfg.origins[0] == '\0')
		gw_log("no page is allowed (--origins): everybody will be refused");
	return serve(&p, &whileWaiting);
}
