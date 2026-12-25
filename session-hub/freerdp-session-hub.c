/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: the program: the hub, and the helper on a device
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

/* The app and the desktop server stay as they are and speak only to the helper beside them:
 *
 *   app -> helper (127.0.0.1) ==line==> hub <==line== helper -> desktop server
 *
 * Part 1: keys and the list of devices come from files, one name per computer. Each device keeps
 * one line. Every sender port of the app is a flow in it (the app asks from a new port when it
 * comes back); the hub gives each flow a number of its own on the computer's line, and there it
 * gets a socket of its own, so the desktop server tells them apart as it always does. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* ppoll */
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

#include <openssl/rand.h>

#include "hub_line.h"

#define MS 1000000ULL
#define SEC (1000 * MS)
#define LINES 64
#define FLOWS 256      /* at the hub */
#define DEVICE_FLOWS 8 /* of one app, and at a computer */
#define DEVICES 256
#define FLOW_IDLE (60 * SEC)
#define NAME_MAX_LEN 32
#define AGAIN (2 * SEC)
#define FIT_TIME (3 * SEC)
#define BATCH 64

enum
{
	KIND_NONE,
	KIND_APP,
	KIND_COMPUTER
};

typedef struct
{
	char fingerprint[HUB_FINGERPRINT];
	int kind;
	char name[NAME_MAX_LEN + 1];
} device;

typedef struct
{
	hubLine* line;
	const device* dev;
	int hello;          /* it said who it is, and it is true */
	const device* want; /* the computer an app asked for: it may come (back) later */
	int target;         /* index of that computer's line, or -1 */
	uint64_t since;
} member;

typedef struct
{
	int used;
	int app; /* index of the app's line */
	uint32_t appFlow;
	int computer;
	uint64_t last;
} hubFlow;

typedef struct
{
	int used;
	struct sockaddr_storage peer; /* the app's port */
	socklen_t peerLen;
	uint32_t number;
	int sock; /* a computer's: the one to the desktop server */
	uint64_t last;
} deviceFlow;

typedef struct
{
	int role; /* KIND_NONE: the hub */
	int numbers;
	uint64_t queueLimit;
	int road; /* the UDP socket to the other side of the line */
	struct sockaddr_storage local;
	socklen_t localLen;
	hubTls* tls;

	/* the hub */
	uint8_t secret[32];
	device list[DEVICES];
	size_t devices;
	member members[LINES];
	hubFlow flows[FLOWS + 1]; /* the index is the number on the computer's line; 0 is not used */

	/* a device */
	char hub[HUB_FINGERPRINT];
	struct sockaddr_storage hubAddr;
	socklen_t hubAddrLen;
	hubLine* line;
	uint64_t again;
	uint64_t opened;
	int welcome;
	int unfit;
	const char* target;
	int inside; /* the app's socket */
	struct sockaddr_storage server;
	socklen_t serverLen;
	deviceFlow mine[DEVICE_FLOWS];
	uint32_t next;
} program;

static volatile sig_atomic_t stop = 0;

static void on_stop(int sig)
{
	(void)sig;
	stop = 1;
}

static uint64_t hub_now(void)
{
	struct timespec ts;
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * SEC + (uint64_t)ts.tv_nsec;
}

__attribute__((format(printf, 1, 2))) static void say(const char* format, ...)
{
	char when[32] = "";
	struct timespec ts;
	struct tm tm;
	(void)clock_gettime(CLOCK_REALTIME, &ts);
	if (gmtime_r(&ts.tv_sec, &tm))
		(void)strftime(when, sizeof(when), "%H:%M:%S", &tm);
	(void)printf("%s.%03ldZ ", when, ts.tv_nsec / 1000000);
	va_list ap;
	va_start(ap, format);
	(void)vprintf(format, ap);
	va_end(ap);
	(void)printf("\n");
}

static int name_ok(const char* name)
{
	const size_t n = strlen(name);
	return (n > 0) && (n <= NAME_MAX_LEN) &&
	       (strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == n);
}

static int same_address(const struct sockaddr_storage* a, const struct sockaddr_storage* b)
{
	if (a->ss_family != b->ss_family)
		return 0;
	if (a->ss_family == AF_INET)
	{
		const struct sockaddr_in* x = (const struct sockaddr_in*)a;
		const struct sockaddr_in* y = (const struct sockaddr_in*)b;
		return (x->sin_port == y->sin_port) && (x->sin_addr.s_addr == y->sin_addr.s_addr);
	}
	const struct sockaddr_in6* x = (const struct sockaddr_in6*)a;
	const struct sockaddr_in6* y = (const struct sockaddr_in6*)b;
	return (x->sin6_port == y->sin6_port) &&
	       (memcmp(&x->sin6_addr, &y->sin6_addr, sizeof(x->sin6_addr)) == 0);
}

/* numeric addresses only: part 1 asks no name server */
static int address(const char* host, const char* port, struct sockaddr_storage* out, socklen_t* len)
{
	const struct addrinfo hints = { .ai_family = AF_UNSPEC,
		                            .ai_socktype = SOCK_DGRAM,
		                            .ai_flags = AI_NUMERICHOST | AI_NUMERICSERV };
	struct addrinfo* found = NULL;
	if (getaddrinfo(host, port, &hints, &found) != 0)
		return -1;
	memcpy(out, found->ai_addr, found->ai_addrlen);
	*len = found->ai_addrlen;
	freeaddrinfo(found);
	return 0;
}

static int udp_socket(int family)
{
	const int s = socket(family, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (s < 0)
		return -1;
	const int size = 2 * 1024 * 1024;
	(void)setsockopt(s, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
	(void)setsockopt(s, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
	return s;
}

/* the road must not cut packets into pieces: then a size that arrives is a size that fits */
static void whole_packets(int s, int family)
{
	const int v4 = IP_PMTUDISC_PROBE;
	const int v6 = IPV6_PMTUDISC_PROBE;
	if (family == AF_INET)
		(void)setsockopt(s, IPPROTO_IP, IP_MTU_DISCOVER, &v4, sizeof(v4));
	else
		(void)setsockopt(s, IPPROTO_IPV6, IPV6_MTU_DISCOVER, &v6, sizeof(v6));
}

/* ------------------------------------------------------------------------------------------ */
/* the hub                                                                                    */
/* ------------------------------------------------------------------------------------------ */

static const device* hub_find(const program* p, const char* fingerprint)
{
	for (size_t x = 0; x < p->devices; x++)
	{
		if (strcmp(p->list[x].fingerprint, fingerprint) == 0)
			return &p->list[x];
	}
	return NULL;
}

static int may_hub(void* user, const char* fingerprint)
{
	return hub_find(user, fingerprint) != NULL;
}

static int may_device(void* user, const char* fingerprint)
{
	return strcmp(((const program*)user)->hub, fingerprint) == 0;
}

static int hub_load(program* p, const char* name)
{
	FILE* f = fopen(name, "r");
	if (!f)
		return -1;
	char text[256];
	int bad = 0;
	while (!bad && fgets(text, sizeof(text), f))
	{
		char kind[16];
		device* d = &p->list[p->devices];
		if (text[0] == '#' || text[0] == '\n')
			continue;
		bad = (p->devices >= DEVICES) ||
		      (sscanf(text, "%64s %15s %32s", d->fingerprint, kind, d->name) != 3) ||
		      (strlen(d->fingerprint) != HUB_FINGERPRINT - 1) || !name_ok(d->name);
		if (bad)
			break;
		if (strcmp(kind, "app") == 0)
			d->kind = KIND_APP;
		else if (strcmp(kind, "computer") == 0)
			d->kind = KIND_COMPUTER;
		else
			bad = 1;
		p->devices++;
	}
	(void)fclose(f);
	return bad ? -1 : 0;
}

static int hub_index(const program* p, const hubLine* line)
{
	for (int x = 0; x < LINES; x++)
	{
		if (line && (p->members[x].line == line))
			return x;
	}
	return -1;
}

static void hub_flow_end(program* p, int member)
{
	for (int x = 1; x <= FLOWS; x++)
	{
		if (p->flows[x].used && ((p->flows[x].app == member) || (p->flows[x].computer == member)))
			p->flows[x].used = 0;
	}
}

static void hub_numbers(const member* m)
{
	hubNumbers n;
	hub_line_numbers(m->line, &n);
	say("numbers %s: sent %llu received %llu dropped %llu toobig %llu window-stops %llu "
	    "pacing-stops %llu waited-mean-us %llu waited-max-us %llu window %llu in-flight %llu "
	    "rtt-us "
	    "%llu room %llu",
	    m->dev ? m->dev->name : "?", (unsigned long long)n.sent, (unsigned long long)n.received,
	    (unsigned long long)n.dropped, (unsigned long long)n.tooBig, (unsigned long long)n.byWindow,
	    (unsigned long long)n.byPacing,
	    (unsigned long long)(n.sent > 0 ? n.waited / n.sent / 1000 : 0),
	    (unsigned long long)n.waitedMax / 1000, (unsigned long long)n.window,
	    (unsigned long long)n.inFlight, (unsigned long long)n.rtt / 1000,
	    (unsigned long long)n.room);
}

static void hub_drop(program* p, int x, const char* why)
{
	member* m = &p->members[x];
	if (!m->line)
		return;
	if (m->dev)
	{
		say("%s: %s", m->dev->name, why);
		hub_numbers(m);
	}
	hub_flow_end(p, x);
	for (int y = 0; y < LINES; y++)
	{
		if (p->members[y].target == x)
			p->members[y].target = -1;
	}
	hub_line_free(m->line);
	memset(m, 0, sizeof(*m));
	m->target = -1;
}

static void hub_target(const program* p, member* m)
{
	m->target = -1;
	for (int y = 0; m->want && (y < LINES); y++)
	{
		if (p->members[y].hello && (p->members[y].dev == m->want))
			m->target = y;
	}
}

static void hub_text(program* p, int x, const char* text)
{
	member* m = &p->members[x];
	if (!m->hello)
	{
		const device* dev = hub_find(p, hub_line_fingerprint(m->line));
		const char* want = dev && (dev->kind == KIND_APP) ? "hello 1 app" : "hello 1 computer";
		if (!dev || (strcmp(text, want) != 0))
		{
			say("a device showed a key of another kind than it says: refused");
			(void)hub_line_text(m->line, "refused");
			return;
		}
		/* a device comes back over a new line: it takes the place of the old one */
		for (int y = 0; y < LINES; y++)
		{
			if ((y != x) && p->members[y].hello && (p->members[y].dev == dev))
			{
				hub_line_close(p->members[y].line, hub_now());
				hub_drop(p, y, "a new line took this one's place");
			}
		}
		m->dev = dev;
		m->hello = 1;
		say("%s (%s) is here", dev->name, dev->kind == KIND_APP ? "app" : "computer");
		(void)hub_line_text(m->line, "welcome");
		return;
	}
	if ((m->dev->kind != KIND_APP) || (strncmp(text, "connect ", 8) != 0))
	{
		(void)hub_line_text(m->line, "refused");
		return;
	}
	const char* name = &text[8];
	m->want = NULL;
	for (size_t y = 0; y < p->devices; y++)
	{
		if ((p->list[y].kind == KIND_COMPUTER) && (strcmp(p->list[y].name, name) == 0))
			m->want = &p->list[y];
	}
	hub_target(p, m);
	const char* answer = m->target >= 0 ? "ready" : m->want ? "off" : "unknown";
	say("%s asks for a computer: %s", m->dev->name, answer);
	(void)hub_line_text(m->line, answer);
}

static void hub_packet(program* p, int x, uint32_t flow, const uint8_t* data, size_t len)
{
	const uint64_t now = hub_now();
	member* m = &p->members[x];
	if (!m->hello)
		return;
	if (m->dev->kind == KIND_COMPUTER)
	{
		if ((flow == 0) || (flow > FLOWS))
			return;
		hubFlow* f = &p->flows[flow];
		if (!f->used || (f->computer != x)) /* only what an app of its own asked for */
			return;
		f->last = now;
		(void)hub_line_packet(p->members[f->app].line, f->appFlow, data, len, now);
		return;
	}
	if (m->target < 0)
		hub_target(p, m); /* it may have come back since */
	if (m->target < 0)
		return;
	int free_ = 0;
	int count = 0;
	int oldest = 0;
	for (int y = 1; y <= FLOWS; y++)
	{
		hubFlow* f = &p->flows[y];
		if (f->used && (f->app == x) && (f->appFlow == flow) && (f->computer == m->target))
		{
			f->last = now;
			(void)hub_line_packet(p->members[f->computer].line, (uint32_t)y, data, len, now);
			return;
		}
		if (f->used && (f->app == x))
		{
			count++;
			if (!oldest || (f->last < p->flows[oldest].last))
				oldest = y;
		}
		if (!f->used && !free_)
			free_ = y;
	}
	/* one app keeps a few places, however often it asks: a new one takes its own oldest */
	const int y = count >= DEVICE_FLOWS ? oldest : free_;
	if (!y)
		return;
	p->flows[y] =
	    (hubFlow){ .used = 1, .app = x, .appFlow = flow, .computer = m->target, .last = now };
	(void)hub_line_packet(p->members[m->target].line, (uint32_t)y, data, len, now);
}

/* ------------------------------------------------------------------------------------------ */
/* a device                                                                                   */
/* ------------------------------------------------------------------------------------------ */

static void device_flow_end(deviceFlow* f)
{
	if (f->used && (f->sock >= 0))
		(void)close(f->sock);
	memset(f, 0, sizeof(*f));
	f->sock = -1;
}

static deviceFlow* device_place(program* p)
{
	deviceFlow* oldest = &p->mine[0];
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
	{
		if (!p->mine[x].used)
			return &p->mine[x];
		if (p->mine[x].last < oldest->last)
			oldest = &p->mine[x];
	}
	device_flow_end(oldest);
	return oldest;
}

static void device_text(program* p, const char* text)
{
	if (strcmp(text, "welcome") == 0)
	{
		p->welcome = 1;
		say("the hub knows this device");
		if (p->role == KIND_APP)
		{
			char ask[HUB_TEXT_MAX];
			(void)snprintf(ask, sizeof(ask), "connect %s", p->target);
			(void)hub_line_text(p->line, ask);
		}
	}
	else
		say("the hub says: %s", text);
}

static void device_packet(program* p, uint32_t number, const uint8_t* data, size_t len)
{
	const uint64_t now = hub_now();
	deviceFlow* f = NULL;
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
	{
		if (p->mine[x].used && (p->mine[x].number == number))
			f = &p->mine[x];
	}
	if (p->role == KIND_APP)
	{
		if (!f)
			return;
		f->last = now;
		(void)sendto(p->inside, data, len, 0, (const struct sockaddr*)&f->peer, f->peerLen);
		return;
	}
	if (!f)
	{
		/* always to the one desktop server named at the start, whatever the hub asks for */
		const int s = udp_socket(p->server.ss_family);
		if (s < 0)
			return;
		if (connect(s, (const struct sockaddr*)&p->server, p->serverLen) != 0)
		{
			(void)close(s);
			return;
		}
		f = device_place(p);
		f->used = 1;
		f->number = number;
		f->sock = s;
	}
	f->last = now;
	(void)send(f->sock, data, len, 0);
}

static void device_from_app(program* p, const struct sockaddr_storage* from, socklen_t fromLen,
                            const uint8_t* data, size_t len, uint64_t now)
{
	deviceFlow* f = NULL;
	if (!p->line || !p->welcome)
		return;
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
	{
		if (p->mine[x].used && same_address(&p->mine[x].peer, from))
			f = &p->mine[x];
	}
	if (!f)
	{
		f = device_place(p);
		f->used = 1;
		f->peer = *from;
		f->peerLen = fromLen;
		f->number = p->next = (p->next % 0xffff) + 1;
	}
	f->last = now;
	(void)hub_line_packet(p->line, f->number, data, len, now);
}

static void device_line_end(program* p, uint64_t now)
{
	if (!p->line)
		return;
	const member m = { .line = p->line };
	if (hub_line_open(p->line) || p->welcome)
		hub_numbers(&m);
	say("the line has ended, a new one in %llu s", (unsigned long long)(AGAIN / SEC));
	hub_line_free(p->line);
	p->line = NULL;
	p->again = now + AGAIN;
}

/* ------------------------------------------------------------------------------------------ */
/* both                                                                                       */
/* ------------------------------------------------------------------------------------------ */

static void on_send(void* user, hubLine* line, const struct sockaddr* to, socklen_t toLen,
                    const uint8_t* data, size_t len)
{
	(void)line;
	/* a packet the network doesn't take is a lost packet: QUIC deals with it */
	(void)sendto(((program*)user)->road, data, len, 0, to, toLen);
}

static void on_packet(void* user, hubLine* line, uint32_t flow, const uint8_t* data, size_t len)
{
	program* p = user;
	if (p->role != KIND_NONE)
		device_packet(p, flow, data, len);
	else if (hub_index(p, line) >= 0)
		hub_packet(p, hub_index(p, line), flow, data, len);
}

static void on_text(void* user, hubLine* line, const char* text)
{
	program* p = user;
	if (p->role != KIND_NONE)
		device_text(p, text);
	else if (hub_index(p, line) >= 0)
		hub_text(p, hub_index(p, line), text);
}

static void hub_road(program* p, const hubCalls* calls, const struct sockaddr_storage* from,
                     socklen_t fromLen, const uint8_t* data, size_t len, uint64_t now)
{
	int empty = -1;
	for (int x = 0; x < LINES; x++)
	{
		member* m = &p->members[x];
		if (!m->line)
		{
			if (empty < 0)
				empty = x;
			continue;
		}
		if (!hub_line_owns(m->line, data, len))
			continue;
		if (hub_line_read(m->line, (const struct sockaddr*)from, fromLen, data, len, now) != 0)
			hub_drop(p, x, "gone");
		return;
	}
	if (empty < 0)
		return;
	hubLine* line = hub_line_accept(
	    p->tls, calls, p->secret, sizeof(p->secret), (const struct sockaddr*)&p->local, p->localLen,
	    (const struct sockaddr*)from, fromLen, data, len, p->queueLimit, now);
	if (!line)
		return;
	p->members[empty] = (member){ .line = line, .target = -1, .since = now };
	if (hub_line_read(line, (const struct sockaddr*)from, fromLen, data, len, now) != 0)
		hub_drop(p, empty, "gone");
}

static void read_road(program* p, const hubCalls* calls)
{
	uint8_t data[65536];
	for (int x = 0; x < BATCH; x++)
	{
		struct sockaddr_storage from;
		socklen_t fromLen = sizeof(from);
		const ssize_t n =
		    recvfrom(p->road, data, sizeof(data), 0, (struct sockaddr*)&from, &fromLen);
		if (n < 0)
		{
			if ((errno == EAGAIN) || (errno == EWOULDBLOCK))
				return;
			continue; /* an error for a packet sent earlier */
		}
		const uint64_t now = hub_now();
		if (p->role == KIND_NONE)
			hub_road(p, calls, &from, fromLen, data, (size_t)n, now);
		else if (p->line && same_address(&from, &p->hubAddr) &&
		         hub_line_owns(p->line, data, (size_t)n) &&
		         (hub_line_read(p->line, (const struct sockaddr*)&from, fromLen, data, (size_t)n,
		                        now) != 0))
			device_line_end(p, now);
	}
}

static void read_inside(program* p, deviceFlow* f)
{
	uint8_t data[65536];
	for (int x = 0; x < BATCH; x++)
	{
		struct sockaddr_storage from;
		socklen_t fromLen = sizeof(from);
		const ssize_t n = recvfrom(f ? f->sock : p->inside, data, sizeof(data), 0,
		                           (struct sockaddr*)&from, &fromLen);
		if (n < 0)
		{
			if ((errno == EAGAIN) || (errno == EWOULDBLOCK))
				return;
			continue;
		}
		const uint64_t now = hub_now();
		if (!f)
			device_from_app(p, &from, fromLen, data, (size_t)n, now);
		else if (p->line)
		{
			f->last = now;
			(void)hub_line_packet(p->line, f->number, data, (size_t)n, now);
		}
	}
}

/* @return when something is due next */
static uint64_t service(program* p, const hubCalls* calls)
{
	uint64_t now = hub_now();
	uint64_t due = now + SEC;
	if (p->role == KIND_NONE)
	{
		for (int x = 0; x < LINES; x++)
		{
			member* m = &p->members[x];
			if (!m->line)
				continue;
			if (hub_line_service(m->line, now) != 0)
				hub_drop(p, x, "gone");
			else if (!m->hello && (now - m->since > 10 * SEC))
			{
				hub_line_close(m->line, now);
				hub_drop(p, x, "never said who it is");
			}
			else if (hub_line_due(m->line) < due)
				due = hub_line_due(m->line);
		}
		for (int x = 1; x <= FLOWS; x++)
		{
			if (p->flows[x].used && (now - p->flows[x].last > FLOW_IDLE))
				p->flows[x].used = 0;
		}
		return due;
	}

	for (size_t x = 0; x < DEVICE_FLOWS; x++)
	{
		if (p->mine[x].used && (now > p->mine[x].last) && (now - p->mine[x].last > FLOW_IDLE))
			device_flow_end(&p->mine[x]);
	}
	if (!p->line)
	{
		if (now < p->again)
			return p->again < due ? p->again : due;
		p->welcome = p->unfit = 0;
		p->opened = 0;
		p->line = hub_line_connect(p->tls, calls, (const struct sockaddr*)&p->local, p->localLen,
		                           (const struct sockaddr*)&p->hubAddr, p->hubAddrLen,
		                           p->queueLimit, now);
		if (!p->line)
		{
			p->again = now + AGAIN;
			return p->again;
		}
		(void)hub_line_text(p->line, p->role == KIND_APP ? "hello 1 app" : "hello 1 computer");
	}
	if (hub_line_service(p->line, now) != 0)
	{
		device_line_end(p, now);
		return p->again;
	}
	if (hub_line_open(p->line) && !p->opened)
		p->opened = now;
	if (p->opened && !p->unfit && (now - p->opened > FIT_TIME) && !hub_line_fits(p->line))
	{
		p->unfit = 1;
		hubNumbers n;
		hub_line_numbers(p->line, &n);
		say("this network carries only small packets: %llu bytes of a session fit, it needs %d. A "
		    "desktop will not come up.",
		    (unsigned long long)n.room, HUB_PACKET_MIN);
	}
	return hub_line_due(p->line) < due ? hub_line_due(p->line) : due;
}

static void run(program* p)
{
	const hubCalls calls = { .user = p, .send = on_send, .packet = on_packet, .text = on_text };
	uint64_t report = hub_now() + SEC;
	while (!stop)
	{
		const uint64_t due = service(p, &calls);
		struct pollfd fds[2 + DEVICE_FLOWS];
		deviceFlow* whose[2 + DEVICE_FLOWS] = { NULL };
		nfds_t n = 0;
		fds[n++] = (struct pollfd){ .fd = p->road, .events = POLLIN };
		if (p->role == KIND_APP)
			fds[n++] = (struct pollfd){ .fd = p->inside, .events = POLLIN };
		for (size_t x = 0; (p->role == KIND_COMPUTER) && (x < DEVICE_FLOWS); x++)
		{
			if (!p->mine[x].used)
				continue;
			whose[n] = &p->mine[x];
			fds[n++] = (struct pollfd){ .fd = p->mine[x].sock, .events = POLLIN };
		}
		uint64_t now = hub_now();
		const uint64_t wait = due > now ? due - now : 0;
		const struct timespec ts = { .tv_sec = (time_t)(wait / SEC),
			                         .tv_nsec = (long)(wait % SEC) };
		if ((ppoll(fds, n, &ts, NULL) < 0) && (errno != EINTR))
			return;
		for (nfds_t x = 1; x < n; x++)
		{
			if (fds[x].revents)
				read_inside(p, whose[x]);
		}
		if (fds[0].revents)
			read_road(p, &calls);
		now = hub_now();
		if (p->numbers && (now >= report))
		{
			report = now + SEC;
			const member m = { .line = p->line };
			if (p->line)
				hub_numbers(&m);
			for (int x = 0; x < LINES; x++)
			{
				if (p->members[x].hello)
					hub_numbers(&p->members[x]);
			}
		}
	}
}

static int read_word(const char* name, char* out, size_t size)
{
	FILE* f = fopen(name, "r");
	if (!f)
		return -1;
	const int ok = fgets(out, (int)size, f) != NULL;
	(void)fclose(f);
	out[strcspn(out, "\n")] = '\0';
	return ok ? 0 : -1;
}

static int usage(void)
{
	(void)fprintf(
	    stderr,
	    "freerdp-session-hub key <folder>\n"
	    "    makes this device's key and prints its fingerprint\n"
	    "freerdp-session-hub hub <folder> <address> <port>\n"
	    "    the folder holds the hub's key and 'devices': fingerprint, app or computer, name\n"
	    "freerdp-session-hub app <folder> <hub> <port> <computer> <local port>\n"
	    "freerdp-session-hub computer <folder> <hub> <port> <desktop server> <port>\n"
	    "    the folder holds the device's key and 'hub': the hub's fingerprint\n"
	    "In front: --queue-ms <n> (a packet waits no longer, 20) and --numbers (a line a "
	    "second)\n");
	return 2;
}

int main(int argc, char* argv[])
{
	static program p;
	char key[512];
	char crt[512];
	char file[512];
	p.queueLimit = 20 * MS;
	p.road = p.inside = -1;
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
		p.mine[x].sock = -1;
	for (size_t x = 0; x < LINES; x++)
		p.members[x].target = -1;
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	int a = 1;
	for (; (a < argc) && (strncmp(argv[a], "--", 2) == 0); a++)
	{
		if (strcmp(argv[a], "--numbers") == 0)
			p.numbers = 1;
		else if ((strcmp(argv[a], "--queue-ms") == 0) && (a + 1 < argc))
		{
			char* end = NULL;
			const unsigned long ms = strtoul(argv[++a], &end, 10);
			if ((ms < 1) || (ms > 1000) || (*end != '\0'))
				return usage();
			p.queueLimit = ms * MS;
		}
		else
			return usage();
	}
	if (argc - a < 2)
		return usage();
	const char* what = argv[a];
	const char* dir = argv[a + 1];
	(void)snprintf(key, sizeof(key), "%s/line.key", dir);
	(void)snprintf(crt, sizeof(crt), "%s/line.crt", dir);
	if ((strcmp(what, "key") == 0) && (argc - a == 2))
	{
		char fingerprint[HUB_FINGERPRINT];
		if (hub_key_make(key, crt, fingerprint) != 0)
		{
			(void)fprintf(stderr, "no key made in %s: is there one already?\n", dir);
			return 1;
		}
		(void)printf("%s\n", fingerprint);
		return 0;
	}

	struct sockaddr_storage inside = { 0 };
	socklen_t insideLen = 0;
	if ((strcmp(what, "hub") == 0) && (argc - a == 4))
	{
		(void)snprintf(file, sizeof(file), "%s/devices", dir);
		if (hub_load(&p, file) != 0)
		{
			(void)fprintf(stderr, "%s: missing, or a line in it is not 'fingerprint kind name'\n",
			              file);
			return 1;
		}
		if (address(argv[a + 2], argv[a + 3], &p.local, &p.localLen) != 0)
			return usage();
	}
	else if (((strcmp(what, "app") == 0) || (strcmp(what, "computer") == 0)) && (argc - a == 6))
	{
		p.role = strcmp(what, "app") == 0 ? KIND_APP : KIND_COMPUTER;
		(void)snprintf(file, sizeof(file), "%s/hub", dir);
		if (read_word(file, p.hub, sizeof(p.hub)) != 0)
		{
			(void)fprintf(stderr, "%s: missing: the hub's fingerprint\n", file);
			return 1;
		}
		if (address(argv[a + 2], argv[a + 3], &p.hubAddr, &p.hubAddrLen) != 0)
			return usage();
		if (p.role == KIND_APP)
		{
			p.target = argv[a + 4];
			if (!name_ok(p.target) || (address("127.0.0.1", argv[a + 5], &inside, &insideLen) != 0))
				return usage();
		}
		else if (address(argv[a + 4], argv[a + 5], &p.server, &p.serverLen) != 0)
			return usage();
	}
	else
		return usage();

	if (RAND_bytes(p.secret, sizeof(p.secret)) != 1)
		return 1;
	p.tls =
	    hub_tls_new(p.role == KIND_NONE, key, crt, p.role == KIND_NONE ? may_hub : may_device, &p);
	if (!p.tls)
	{
		(void)fprintf(stderr, "%s, %s: no key that can be used\n", key, crt);
		return 1;
	}
	const int family = p.role == KIND_NONE ? p.local.ss_family : p.hubAddr.ss_family;
	p.road = udp_socket(family);
	if (p.road < 0)
		return 1;
	whole_packets(p.road, family);
	if (p.role == KIND_NONE)
	{
		if (bind(p.road, (const struct sockaddr*)&p.local, p.localLen) != 0)
		{
			perror("the hub's port");
			return 1;
		}
	}
	else
	{
		/* a port of its own; the address is the system's choice */
		p.local.ss_family = (sa_family_t)family;
		p.localLen = family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
		if ((bind(p.road, (const struct sockaddr*)&p.local, p.localLen) != 0) ||
		    (getsockname(p.road, (struct sockaddr*)&p.local, &p.localLen) != 0))
		{
			perror("a port");
			return 1;
		}
	}
	if (p.role == KIND_APP)
	{
		p.inside = udp_socket(AF_INET);
		if ((p.inside < 0) || (bind(p.inside, (const struct sockaddr*)&inside, insideLen) != 0))
		{
			perror("the app's port");
			return 1;
		}
	}
	const struct sigaction act = { .sa_handler = on_stop };
	(void)sigaction(SIGTERM, &act, NULL);
	(void)sigaction(SIGINT, &act, NULL);
	/* the pacing asks for waits far under a millisecond */
	(void)prctl(PR_SET_TIMERSLACK, 1000UL, 0, 0, 0);
	say("%s: ready, a packet waits %llu ms at most", what, (unsigned long long)(p.queueLimit / MS));
	run(&p);

	const uint64_t now = hub_now();
	if (p.line)
		hub_line_close(p.line, now);
	hub_line_free(p.line);
	for (int x = 0; x < LINES; x++)
	{
		if (p.members[x].line)
			hub_line_close(p.members[x].line, now);
		hub_line_free(p.members[x].line);
	}
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
		device_flow_end(&p.mine[x]);
	if (p.inside >= 0)
		(void)close(p.inside);
	(void)close(p.road);
	hub_tls_free(p.tls);
	OPENSSL_cleanse(p.secret, sizeof(p.secret));
	say("%s: ended", what);
	return 0;
}
