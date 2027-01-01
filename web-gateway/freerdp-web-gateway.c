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
#include <fcntl.h>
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
/* Three kinds of places, so that nobody takes those of another kind.
 * Silent ones: more than the 256 idle connections one browser keeps. */
#ifndef GW_SILENT_PLACES
#define GW_SILENT_PLACES 320
#endif
/* ms a silent one keeps its place at least. A person's browser has spoken by then, unless it asks
 * them first. */
#ifndef GW_SILENT_KEEP
#define GW_SILENT_KEEP 3000
#endif
#define ASKING_PLACES 64 /* in their request, or fetching a refusal */
#define PAGE_PLACES 64   /* let in */
#define LINKS (GW_SILENT_PLACES + ASKING_PLACES + PAGE_PLACES + 1) /* and one at the door */
#define ACCEPT_ROUND 16   /* so many new ones, then those who are in have their turn */
#define ACCEPT_PAUSE 1000 /* ms, when the system has no more sockets for us */
#define LOG_SOME 5        /* lines a second */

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

static struct
{
	uint64_t since; /* this second */
	unsigned said;
	unsigned left; /* not said */
} some;

/* @return when it has to be called again, 0: needn't be */
static uint64_t log_rest(uint64_t now, bool last)
{
	if ((now - some.since >= 1000) || last)
	{
		if (some.left > 0)
			gw_log("and %u more lines like these", some.left);
		some.since = now;
		some.said = 0;
		some.left = 0;
	}
	return some.left > 0 ? some.since + 1000 : 0;
}

void gw_log_some(uint64_t now, const char* format, ...)
{
	char line[512];
	va_list args;
	(void)log_rest(now, false);
	if (some.said == LOG_SOME)
	{
		some.left++;
		return;
	}
	some.said++;
	va_start(args, format);
	(void)vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	gw_log("%s", line);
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
	    "  --help              this text\n\n"
	    "Started by a systemd socket unit it takes the sockets from there, and no --listen.\n");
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

/* The server itself can't be the door to it: a page let in would only come in again */
static bool is_server(const program* p, const struct sockaddr_storage* at)
{
	const struct sockaddr_in* four = (const struct sockaddr_in*)at;
	return (at->ss_family == AF_INET) && (four->sin_port == p->cfg.server.sin_port) &&
	       (four->sin_addr.s_addr == p->cfg.server.sin_addr.s_addr);
}

/* a socket that listens already. @return false: not on this computer's own addresses alone */
static bool listener_take(program* p, int s)
{
	struct sockaddr_storage at = { 0 };
	socklen_t len = sizeof(at);
	int listens = 0;
	socklen_t size = sizeof(listens);
	char host[INET6_ADDRSTRLEN] = { 0 };
	const struct sockaddr_in* four = (const struct sockaddr_in*)&at;
	const struct sockaddr_in6* six = (const struct sockaddr_in6*)&at;
	if ((p->listening == LISTENERS) || (getsockname(s, (struct sockaddr*)&at, &len) != 0) ||
	    (getsockopt(s, SOL_SOCKET, SO_ACCEPTCONN, &listens, &size) != 0) || !listens ||
	    is_server(p, &at))
		return false;
	const bool is4 = (at.ss_family == AF_INET) && ((ntohl(four->sin_addr.s_addr) >> 24) == 127);
	const bool is6 = (at.ss_family == AF_INET6) && IN6_IS_ADDR_LOOPBACK(&six->sin6_addr);
	if (!is4 && !is6)
		return false;
	(void)inet_ntop(at.ss_family, is4 ? (const void*)&four->sin_addr : &six->sin6_addr, host,
	                sizeof(host));
	p->listeners[p->listening++] = s;
	gw_log(is4 ? "listening on %s:%u" : "listening on [%s]:%u", host,
	       ntohs(is4 ? four->sin_port : six->sin6_port));
	return true;
}

/* @return 0, or errno */
static int listen_at(program* p, const char* text)
{
	struct sockaddr_storage at = { 0 };
	const int on = 1;
	const socklen_t len = address_read(text, &at);
	const int s = socket(at.ss_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (s < 0)
		return errno;
	(void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	if (at.ss_family == AF_INET6)
		(void)setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof(on));
	int error = 0;
	if ((bind(s, (const struct sockaddr*)&at, len) != 0) || (listen(s, SOMAXCONN) != 0))
		error = errno;
	else if (!listener_take(p, s))
		error = EADDRNOTAVAIL;
	if (error != 0)
		(void)close(s);
	return error;
}

/* The sockets a systemd socket unit holds for us, from 3 on (sd_listen_fds(3)): with them the port
 * is never free for somebody else while we restart.
 * @return how many, 0: we were started in another way; -1: one of them isn't right */
static int listen_systemd(program* p)
{
	const char* pid = getenv("LISTEN_PID");
	const char* fds = getenv("LISTEN_FDS");
	if (!pid || !fds || (strtol(pid, NULL, 10) != (long)getpid()))
		return 0;
	const long count = strtol(fds, NULL, 10);
	for (int s = 3; s < 3 + count; s++)
	{
		const int flags = fcntl(s, F_GETFL);
		if ((flags < 0) || (fcntl(s, F_SETFL, flags | O_NONBLOCK) != 0) ||
		    (fcntl(s, F_SETFD, FD_CLOEXEC) != 0) || !listener_take(p, s))
		{
			gw_log("socket %d from systemd: it has to listen on 127.x.y.z or [::1], not on the "
			       "server's own address; %d at most",
			       s, LISTENERS);
			return -1;
		}
	}
	return (int)p->listening;
}

typedef enum
{
	SILENT,
	ASKING,
	PAGES
} kind;

static kind link_kind(const gwLink* l)
{
	if (l->stage == GW_IS_SILENT)
		return SILENT;
	return ((l->stage == GW_IS_ASKING) || l->refused) ? ASKING : PAGES;
}

/* @return how many there are of this kind; *oldest: the place of the oldest one */
static size_t links_count(const program* p, kind which, size_t* oldest)
{
	size_t count = 0;
	for (size_t x = 0; x < LINKS; x++)
	{
		const gwLink* l = p->links[x];
		if (!l || (link_kind(l) != which))
			continue;
		const gwLink* old = count > 0 ? p->links[*oldest] : NULL;
		if (!old || (which == ASKING ? l->asked < old->asked : l->since < old->since))
			*oldest = x;
		count++;
	}
	return count;
}

static void link_over(program* p, size_t x)
{
	gw_link_free(p->links[x]);
	p->links[x] = NULL;
	p->acceptAt = 0; /* there are sockets again */
}

/* @return false: it is over */
static bool link_go(program* p, size_t x, uint64_t now)
{
	size_t oldest = 0;
	if (link_kind(p->links[x]) != PAGES)
		p->cfg.full = links_count(p, PAGES, &oldest) >= PAGE_PLACES;
	if (gw_link_go(p->links[x], &p->cfg, now))
		return true;
	link_over(p, x);
	return false;
}

/* Of those that aren't let in, the oldest goes when there are too many of its kind: a person's
 * browser speaks soon, and in one piece; who only holds a place doesn't. */
static void links_trim(program* p, uint64_t now)
{
	size_t x = 0;
	while (links_count(p, SILENT, &x) > GW_SILENT_PLACES)
	{
		gw_log_some(now, "%s: silent for the longest time of %d", p->links[x]->name,
		            GW_SILENT_PLACES);
		link_over(p, x);
	}
	while (links_count(p, ASKING, &x) > ASKING_PLACES)
	{
		gw_log_some(now, "%s: in its request for the longest time of %d", p->links[x]->name,
		            ASKING_PLACES);
		link_over(p, x);
	}
}

/* When all silent places are taken, and by young ones only, the door stays shut until the oldest
 * of them has had its time. Who stands there isn't sent away: the system keeps the connection, and
 * what it says meanwhile. Without this, somebody who comes back as soon as they are pushed out
 * would push out everybody else within milliseconds.
 * @return when it opens */
static uint64_t door_opens(const program* p)
{
	size_t x = 0;
	if (links_count(p, SILENT, &x) < GW_SILENT_PLACES)
		return p->acceptAt;
	const uint64_t at = p->links[x]->since + GW_SILENT_KEEP;
	return at > p->acceptAt ? at : p->acceptAt;
}

static void link_take(program* p, int page, const struct sockaddr_storage* peer, uint64_t now)
{
	size_t x = 0;
	while ((x < LINKS) && p->links[x])
		x++;
	if (x == LINKS) /* can't be: there is a place more than all kinds together may have */
	{
		(void)close(page);
		return;
	}
	p->links[x] = gw_link_new(page, peer, now);
	/* who speaks at once costs no silent one its place */
	if (p->links[x] && link_go(p, x, now))
		links_trim(p, now);
}

static void links_accept(program* p, int listener, uint64_t now)
{
	for (int x = 0; (x < ACCEPT_ROUND) && (now >= door_opens(p)); x++)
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
			gw_log_some(now, "nobody can come in for a moment: %s", strerror(errno));
			p->acceptAt = now + ACCEPT_PAUSE;
		}
		return;
	}
}

/* @param at when to wake up at the latest, for another reason; 0: none */
static int wait_ms(const program* p, uint64_t at, uint64_t now)
{
	for (size_t x = 0; x < LINKS; x++)
	{
		const uint64_t deadline = p->links[x] ? gw_link_deadline(p->links[x]) : 0;
		if ((deadline != 0) && ((at == 0) || (deadline < at)))
			at = deadline;
	}
	if (at == 0)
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
		const uint64_t opens = stopping ? 0 : door_opens(p);
		const bool doorsShut = now < opens;
		uint64_t wake = log_rest(now, false);
		if (doorsShut && ((wake == 0) || (opens < wake)))
			wake = opens;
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

		const int wait = wait_ms(p, wake, now);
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
			if (stopped && !stopping)
			{
				if (!gw_link_stop(l, &p->cfg, now))
					link_over(p, x);
			}
			else if (waiting_named(&w, pages[x]) || waiting_named(&w, servers[x]) ||
			         ((deadline != 0) && (now >= deadline)))
				(void)link_go(p, x, now);
			left += p->links[x] ? 1 : 0;
		}
		links_trim(p, now);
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
	(void)log_rest(now_ms(), true);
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

	(void)address_read("127.0.0.1:3388", &at);
	memcpy(&p.cfg.server, &at, sizeof(p.cfg.server));
	p.cfg.from.sin_family = AF_INET;
	p.cfg.from.sin_addr.s_addr = htonl(0x7f215a01);

	for (int c = 0; (c = getopt_long(argc, argv, "h", options, NULL)) != -1;)
	{
		switch (c)
		{
			case 'o':
				/* two lists: which one would be meant? */
				if (p.cfg.origins)
				{
					gw_log("--origins may come only once: one list, with commas");
					return 2;
				}
				if (gw_origins_wrong(optarg))
				{
					gw_log("--origins: not as a browser writes an origin (https://host, small "
					       "letters, no path, no :443; http only for localhost), from here on: %s",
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
					gw_log("--from %s: only 127.x.y.z, and not 127.0.0.1, which is everybody's",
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

	const int given = listen_systemd(&p);
	if ((given < 0) || ((given > 0) && (listens > 0)))
	{
		if (given > 0)
			gw_log("sockets from systemd, and --listen too: one of them only");
		return 2;
	}
	const size_t wanted = listens == 0 ? 2 : listens;
	for (size_t x = 0; (given == 0) && (x < wanted); x++)
	{
		(void)address_read(listen[x], &at);
		if (is_server(&p, &at))
		{
			gw_log("--listen %s is the server's own address", listen[x]);
			return 2;
		}
		const int error = listen_at(&p, listen[x]);
		if (error != 0)
			gw_log("can't listen on %s: %s", listen[x], strerror(error));
	}
	/* one of two is enough: somebody who took the other one can't shut this one too */
	if (p.listening == 0)
		return 1;
	if ((given == 0) && (p.listening < wanted))
		gw_log("going on with %zu of %zu addresses", p.listening, wanted);
	if (!p.cfg.origins)
		p.cfg.origins = "";
	if (p.cfg.origins[0] == '\0')
		gw_log("no page is allowed (--origins): everybody will be refused");
	return serve(&p, &whileWaiting);
}
