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
 * Who is in the circle stands in the register (hub_register.h): `invite` makes a code, `join` hands
 * it in, `remove` and `leave` take a device out. A code or a list is asked for with the first word
 * of a line, which then takes no place and disturbs no session. A computer keeps one line, an app a
 * few, one for each desktop. Every sender port of the app is a flow in it (the app asks from a new
 * port when it comes back); the hub gives each flow a number of its own on the computer's line, and
 * there it gets a socket of its own, so the desktop server tells them apart as it always does.
 *
 * TCP beside it, because our session manager starts a desktop only for a TCP connection: each
 * connection ends at the helper on either side and is a pipe of the line in between, sealed from
 * helper to helper (hub_seal.h). The hub joins two pipes and can't read them.
 *
 * The line itself is UDP. Where a network lets none through, the same line runs inside a TCP
 * connection to the hub's port of the same number (hub_stream.h).
 *
 * Can the two devices reach each other, their helpers open a line of the same kind without the hub
 * (hub_direct.h), and the sessions go there. That is decided before the app hears "ready"; the hub
 * introduces the two, and when it stops the direct line stays. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#if !defined(_WIN32)
#include <netdb.h>
#endif
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <openssl/rand.h>

#include "hub_direct.h"
#include "hub_limit.h"
#include "hub_line.h"
#include "hub_places.h"
#include "hub_known.h"
#include "hub_os.h"
#include "hub_register.h"
#include "hub_web.h"
#include "hub_seal.h"
#include "hub_stream.h"

#define MS 1000000ULL
#define SEC (1000 * MS)
#define LINES 64
#define FLOWS 256      /* at the hub */
#define DEVICE_FLOWS 8 /* of one app, and at a computer */
#define PAIRS 256      /* pipes joined at the hub */
#define DIRECTS 16     /* direct lines of a computer; at most APP_LINES of one device */
#define NAMED 16
#define TCP_CHUNK 16384
/* A helper stops reading its TCP connection while this much waits for the line: more would only
 * make every picture and key older. */
#define TCP_WAIT (64 * 1024)
#define TCP_SETUP (10 * SEC)
#define FLOW_IDLE (60 * SEC)
#define AGAIN (2 * SEC)
#define AGAIN_REFUSED (30 * SEC)
#define AGAIN_FULL (10 * SEC)
#define SERVER_ASK (2 * SEC) /* how often an absent desktop server is asked for */
/* A line that lives speaks every 3 s (HUB_KEEP_ALIVE): one that is silent longer than this may
 * give its place to a new one. Never one that is in use: its device would come back and throw out
 * the next. */
#define SILENT (15 * SEC)
/* Nobody is reached over a line that is silent for so long, though it may come back: sooner than an
 * app gives its session up and asks whether the server is there (10 s) */
#define QUIET (7 * SEC)
#define APP_LINES 4 /* of one app: a desktop each */
#define GUESTS 4    /* lines at a time whose key is not on the list: they may only hand in a code */
#define GUEST_TIME (5 * SEC)
#define ONCE_TIME (10 * SEC)
#define TCP_AFTER SEC /* the hub gave no answer over UDP for so long: TCP is tried beside it */
#define FIT_TIME (3 * SEC)
#define OFFER_TIME (2 * SEC) /* for the two offers: an older helper there doesn't answer them */
/* A direct line that lived shorter than this is not tried again for a while: the hub's way is
 * there, and somebody waits for a desktop. */
#define DIRECT_SHORT (60 * SEC)
#define DIRECT_AGAIN (600 * SEC)
#define BATCH 64

_Static_assert(HUB_WAITING < LINES, "places must stay for the devices on the list");

typedef struct
{
	hubLine* line;
	hubStream* stream;            /* its TCP connection, or NULL: it is on UDP */
	struct sockaddr_storage from; /* when it came */
	hubOwnPlace place;
	int words; /* before its hello: the first is answered, a second ends it */
	int hello; /* it said who it is, and it is true */
	hubDevice dev;
	char want[HUB_FINGERPRINT];   /* the computer an app asked for: it may come (back) later */
	int target;                   /* index of that computer's line, or -1 */
	int told;                     /* the app knows that computer as ready */
	int closed;                   /* a computer's: its desktop server is not there */
	uint64_t waits;               /* an app's: it knows that it has to wait until then */
	int where;                    /* it asked where it is seen */
	struct sockaddr_storage said; /* and heard this */
	uint64_t since;
	uint64_t heard;
} member;

/* a TCP connection to the hub that has not sent a line's first packet yet */
typedef struct
{
	hubStream* stream;
	struct sockaddr_storage from;
	uint64_t since;
} newcomer;

/* a device's line that is not up yet */
typedef struct
{
	hubLine* line;
	hubStream* stream; /* NULL: over UDP */
} attempt;

typedef struct
{
	int used;
	int app; /* index of the app's line */
	uint32_t appFlow;
	int computer;
	uint64_t last;
	hubSeen seen;
} hubFlow;

typedef struct
{
	int used;
	struct sockaddr_storage peer; /* the app's port */
	socklen_t peerLen;
	uint32_t number;
	int sock;   /* a computer's: the one to the desktop server */
	int direct; /* a computer's: it comes over this direct line (1...), or 0: from the hub */
	hubSeen seen;
	uint64_t last;
} deviceFlow;

/* a line to another device without the hub, or one that is tried */
typedef struct
{
	hubDirect* way;
	int open; /* sessions may use it */
	char key[HUB_FINGERPRINT];
	char label[HUB_LABEL_MAX];
	uint64_t since;
	uint64_t waits; /* the other side knows that it has to wait until then */
} deviceDirect;

typedef struct
{
	int used;
	int app; /* index of the app's line */
	int64_t appPipe;
	int computer;
	int64_t computerPipe;
} hubPair;

/* one TCP connection at a device */
typedef struct
{
	struct program* p;
	int used;
	hubLine* line; /* the pipe's */
	int64_t pipe;  /* -1: over, only the last bytes still go to the socket */
	int sock;      /* -1: a computer's, before the caller has shown its key */
	int asks;      /* an app's own: only to see the computer's key */
	int offers;    /* the two helpers' own: where each can be reached */
	int direct;    /* a computer's: the direct line (1...) that this offer has made */
	int silent;    /* an app's that has not sent a byte yet: only asking whether we are there */
	int connecting;
	int taken; /* a computer's: the desktop server took it, so a password can follow */
	int counted;
	int greeted;
	hubSeal* seal;
	uint8_t* out; /* for the socket; at most pipeWindow: more the sender may not send */
	size_t outLen;
	size_t outSize;
	size_t owed; /* bytes of the pipe for which no new room was given yet */
	int endIn;   /* nothing more comes from the line */
	int endOut;  /* nothing more comes from the socket */
	int shut;
	uint64_t since;
} deviceTcp;

typedef struct program
{
	int role; /* HUB_NONE: the hub */
	const char* folder;
	int numbers;
	uint64_t queueLimit;
	size_t pipeWindow;
	int road;   /* the UDP socket to the other side of the line */
	int listen; /* the hub's TCP port; a device's only while a direct line is tried */
	struct sockaddr_storage local;
	socklen_t localLen;
	hubTls* tls;

	/* the hub */
	uint8_t secret[32];
	hubDevices devices;
	uint64_t seen[3]; /* the file the list was read from */
	uint64_t look;    /* when to look at it again */
	member members[LINES];
	newcomer fresh[HUB_WAITING];
	hubPair pairs[PAIRS];
	int more;                 /* a line got room while another was served: serve them again */
	int news;                 /* a computer came, went, or its desktop server did */
	hubLimit limit;           /* new connections of each device */
	hubFlow flows[FLOWS + 1]; /* the index is the number on the computer's line; 0 is not used */

	/* a device */
	char hub[HUB_FINGERPRINT];
	const char* ours;  /* how the user starts our hub commands: they are printed ready to paste */
	hubOwnPlace place; /* of the packet that is being read */
	const char* hubHost;
	const char* hubPort;
	struct sockaddr_storage hubAddr;
	socklen_t hubAddrLen;
	attempt tries[2]; /* over UDP and over TCP: the first that comes up is the line */
	uint64_t tried;
	int tcpTried;
	hubLine* line;
	hubStream* stream; /* its TCP connection, or NULL: it is on UDP */
	uint64_t again;
	uint64_t opened;
	int welcome;
	int otherHub;
	int removed;
	int full;
	int wasIn; /* the hub has let this helper in before */
	int unfit;
	const char* target; /* the computer an app wants, as the user named it: ID or name */
	char id[HUB_ID];    /* what the hub said it is: from then on it is asked for by this */
	char name[HUB_NAME_MAX + 1];
	char state[8];    /* the answer to `find` */
	const char* once; /* one word for the hub, one answer, and out */
	int result;
	char key[HUB_FINGERPRINT]; /* this device's own */
	int inside;                /* the app's socket */
	struct sockaddr_storage server;
	socklen_t serverLen;
	deviceFlow mine[DEVICE_FLOWS];
	char from[FLOWS + 1][HUB_FINGERPRINT]; /* a computer's: which device each flow comes from */
	char named[NAMED][HUB_FINGERPRINT];    /* whose address stands in the log, the last ones */
	char label[NAMED][HUB_LABEL_MAX];
	size_t nameds;
	uint32_t next;
	int parent; /* readable: the program that started this one is gone */
	int door;   /* where the app's TCP connections arrive */
	int doorOpen;
	int doorFailed; /* and that was said */
	int hubReady;   /* the hub says that the computer can be reached */
	int ready;      /* and it has shown its key: before that nothing of the app goes out */
	int proved;     /* it has, on this line */
	int decided;    /* and how its sessions go: over a direct line, or through the hub */
	enum
	{
		OFFER_NONE,
		OFFER_RUNS,
		OFFER_OVER
	} offer;           /* the talk about a direct line */
	uint64_t noDirect; /* not before then */
	hubDirectTls* directTls;
	deviceDirect directs[DIRECTS];   /* an app has only the first */
	hubOffer mineOffer;              /* an app's, while it waits for the other */
	struct sockaddr_storage knownAs; /* a computer's: named by its user */
	uint16_t ownPort;                /* the same, for UDP and TCP; 0: the system chooses */
	int ownTcp;                      /* holds the TCP port of the direct lines, and listens never */
	uint16_t tcpPort;
	int tcpSeen; /* the TCP line to the hub comes from that port: so seenAt is where it is seen */
	struct sockaddr_storage seenAt; /* where the hub sees this device's line */
	int asked;                      /* the hub, for that */
	int shut;                       /* over a direct line: the desktop server is not there */
	int proven;   /* it has, since this helper started: an app may be using our port */
	int otherKey; /* it showed another one */
	int asking;   /* the user is asked whether `shown` is the right one */
	char shown[HUB_FINGERPRINT];
	uint64_t keyAgain; /* when to ask it again, if no answer came */
	uint64_t waits;    /* too many new connections: the next one then */
	uint64_t heard;    /* the hub */
	int serverThere;   /* a computer's desktop server: 1 yes, 0 not known, -1 no */
	int serverSaid;    /* what the hub was told last */
	int serverAsk;     /* the connection that asks it, or -1 */
	uint64_t serverAsked;
	hubSealTls* seal;          /* the hub's: for the words of browsers */
	wtCertChain web;           /* the certificates for browsers */
	const wtCert* webNow;      /* the one they are shown; NULL: the door is closed */
	uint64_t webLook;          /* when to renew them */
	char pages[HUB_PAGES_MAX]; /* whose browsers may ask */
	deviceTcp tcp[HUB_PIPES];
	size_t pileMax;
	char known[HUB_FINGERPRINT]; /* the computer's key as seen the first time */
} program;

static volatile sig_atomic_t stop = 0;

/* --window: a program with a window started this one, and nobody reads a terminal. What it must
 * understand stands on stdout in lines of its own that begin with "! ":
 *
 *   ! joined <ID> <name> <this device's key>
 *   ! computer <ID> <name> <on|off|closed>
 *   ! key <ID> <name> <key> <the ID this name led to before>     a question, see window_answer()
 *   ! ready <direct|hub>
 *   ! why <word>     the last one, when it did not work
 *
 * - is no name, and no ID. No other line begins like that: say() begins with the time, and a name
 * has neither spaces nor line ends (hub_name_ok()). */
#define WINDOW "! "
static int windowed = 0;
static const char* endWhy = NULL;

static void on_stop(int sig)
{
	(void)sig;
	stop = 1;
}

static uint64_t hub_now(void)
{
	return hub_os_now();
}

__attribute__((format(printf, 1, 2))) static void say(const char* format, ...)
{
	char when[32] = "";
	struct timespec ts;
	struct tm tm;
	(void)timespec_get(&ts, TIME_UTC);
	if (hub_os_utc(ts.tv_sec, &tm) == 0)
		(void)strftime(when, sizeof(when), "%H:%M:%S", &tm);
	(void)printf("%s.%03ldZ ", when, ts.tv_nsec / 1000000);
	va_list ap;
	va_start(ap, format);
	(void)vprintf(format, ap);
	va_end(ap);
	(void)printf("\n");
}

/* for a line of text, valid until the end of the block */
#define LABEL(d) hub_label((d)->id, (d)->name, (char[HUB_LABEL_MAX]){ 0 })

static const char* or_none(const char* name)
{
	return name[0] ? name : "-";
}

/* @param state the hub's word: only the three we know go on */
static void window_computer(const char* id, const char* name, const char* state)
{
	const char* known = strcmp(state, "on") == 0       ? "on"
	                    : strcmp(state, "closed") == 0 ? "closed"
	                                                   : "off";
	(void)printf(WINDOW "computer %s %s %s\n", id, or_none(name), known);
}

static const char* window_join_why(hubJoin answer)
{
	switch (answer)
	{
		case HUB_CODE_UNKNOWN:
			return "code";
		case HUB_CODE_USED:
			return "used";
		case HUB_CODE_OLD:
			return "old";
		case HUB_CODE_KIND:
			return "kind";
		default:
			return "failed";
	}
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

/* Where the hub is now. A name is asked again for each new line, the address of a hub at home
 * changes; the road stays IPv4 or IPv6 as it began. Asking takes time, so never while a line is up.
 * @return 0, or -1: the name leads nowhere, the last address stays */
static int hub_address(program* p)
{
	const struct addrinfo hints = { .ai_family = p->hubAddr.ss_family,
		                            .ai_socktype = SOCK_DGRAM,
		                            .ai_flags = AI_NUMERICSERV };
	struct addrinfo* found = NULL;
	if (getaddrinfo(p->hubHost, p->hubPort, &hints, &found) != 0)
		return -1;
	memset(&p->hubAddr, 0, sizeof(p->hubAddr));
	memcpy(&p->hubAddr, found->ai_addr, found->ai_addrlen);
	hub_address_plain(&p->hubAddr);
	p->hubAddrLen = hub_address_len(&p->hubAddr);
	freeaddrinfo(found);
	return 0;
}

static int udp_socket(int family)
{
	const int s = hub_socket(family, SOCK_DGRAM);
	if (s < 0)
		return -1;
	const int size = 2 * 1024 * 1024;
	(void)hub_set(s, SOL_SOCKET, SO_RCVBUF, size);
	(void)hub_set(s, SOL_SOCKET, SO_SNDBUF, size);
	return s;
}

/* ------------------------------------------------------------------------------------------ */
/* the hub                                                                                    */
/* ------------------------------------------------------------------------------------------ */

/* An unknown key may open a line only while there are codes to hand in, and only a few at a time.
 */
static int may_hub(void* user, const char* fingerprint)
{
	const program* p = user;
	int guests = 0;
	if (hub_devices_key(&p->devices, fingerprint))
		return 1;
	for (int x = 0; x < LINES; x++)
	{
		const member* m = &p->members[x];
		guests += m->line && hub_line_open(m->line) && !m->hello;
	}
	return (guests < GUESTS) && hub_invited(p->folder, time(NULL));
}

static int may_device(void* user, const char* fingerprint)
{
	program* p = user;
	if (strcmp(p->hub, fingerprint) == 0)
		return 1;
	if (!p->otherHub)
		(void)fprintf(stderr, "STOP: the hub there has another key than the one this device was "
		                      "invited to. Nothing was sent. Ask the hub's owner.\n");
	p->otherHub = 1;
	stop |= p->once != NULL;
	return 0;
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
	    "%llu room %llu pipes-out %llu pipes-in %llu pile-max %llu",
	    m->hello ? LABEL(&m->dev) : "?", (unsigned long long)n.sent, (unsigned long long)n.received,
	    (unsigned long long)n.dropped, (unsigned long long)n.tooBig, (unsigned long long)n.byWindow,
	    (unsigned long long)n.byPacing,
	    (unsigned long long)(n.sent > 0 ? n.waited / n.sent / 1000 : 0),
	    (unsigned long long)n.waitedMax / 1000, (unsigned long long)n.window,
	    (unsigned long long)n.inFlight, (unsigned long long)n.rtt / 1000,
	    (unsigned long long)n.room, (unsigned long long)n.pipeOut, (unsigned long long)n.pipeIn,
	    (unsigned long long)n.pileMax);
}

/* ends what belongs to this line; the other side of each pair is told */
static void hub_pairs_end(program* p, int member)
{
	for (int x = 0; x < PAIRS; x++)
	{
		hubPair* pair = &p->pairs[x];
		if (!pair->used || ((pair->app != member) && (pair->computer != member)))
			continue;
		if ((pair->app != member) && (pair->appPipe >= 0))
			hub_line_pipe_end(p->members[pair->app].line, pair->appPipe, HUB_PIPE_BROKEN);
		if ((pair->computer != member) && (pair->computerPipe >= 0))
			hub_line_pipe_end(p->members[pair->computer].line, pair->computerPipe, HUB_PIPE_BROKEN);
		pair->used = 0;
	}
	p->more = 1;
}

static void hub_why(const member* m)
{
	const char* why = hub_line_web_why(m->line);
	if (why)
		say("a browser was refused: %s", why);
}

static void hub_drop(program* p, int x, const char* why)
{
	member* m = &p->members[x];
	if (!m->line)
		return;
	hub_why(m);
	if (m->hello)
	{
		say("%s: %s", LABEL(&m->dev), why);
		hub_numbers(m);
	}
	hub_flow_end(p, x);
	hub_pairs_end(p, x);
	hub_stream_free(m->stream);
	for (int y = 0; y < LINES; y++)
	{
		if (p->members[y].target == x)
			p->members[y].target = -1;
	}
	if (m->dev.kind == HUB_COMPUTER)
		p->news = 1;
	hub_line_free(m->line);
	memset(m, 0, sizeof(*m));
	m->target = -1;
}

static void hub_target(const program* p, member* m)
{
	m->target = -1;
	for (int y = 0; m->want[0] && (y < LINES); y++)
	{
		if (p->members[y].hello && (strcmp(p->members[y].dev.fingerprint, m->want) == 0))
			m->target = y;
	}
}

static const char* hub_reached(const program* p, member* m)
{
	const member* computer = m->target >= 0 ? &p->members[m->target] : NULL;
	m->told = computer && !computer->closed && (hub_now() - computer->heard < QUIET);
	return m->told ? "ready" : "off";
}

/* tells the apps when their computer can be reached, and when it can't any more */
static void hub_tell(program* p)
{
	p->news = 0;
	for (int x = 0; x < LINES; x++)
	{
		member* m = &p->members[x];
		if (!m->hello || !m->want[0])
			continue;
		const int before = m->told;
		if (m->target < 0)
			hub_target(p, m);
		const char* word = hub_reached(p, m);
		if (m->told != before)
			(void)hub_line_text(m->line, word);
	}
}

/* that computer's line, or NULL */
static const member* hub_line_of(const program* p, const hubDevice* dev)
{
	for (int x = 0; x < LINES; x++)
	{
		if (p->members[x].hello && (strcmp(p->members[x].dev.fingerprint, dev->fingerprint) == 0))
			return &p->members[x];
	}
	return NULL;
}

static void hub_list(const program* p, hubLine* line)
{
	for (size_t x = 0; x < p->devices.count; x++)
	{
		const hubDevice* dev = &p->devices.list[x];
		char text[HUB_TEXT_MAX];
		if (dev->kind != HUB_COMPUTER)
			continue;
		(void)snprintf(text, sizeof(text), "computer %s %s %s", dev->id, or_none(dev->name),
		               hub_line_of(p, dev) ? "on" : "off");
		(void)hub_line_text(line, text);
	}
	(void)hub_line_text(line, "end");
}

/* only a computer is found: an app's ID is as unknown as one that nobody has */
static const hubDevice* hub_computer(const program* p, const char* text)
{
	const hubDevice* dev = hub_devices_find(&p->devices, text);
	return dev && (dev->kind == HUB_COMPUTER) ? dev : NULL;
}

static void hub_find(const program* p, hubLine* line, const char* what)
{
	const hubDevice* dev = hub_computer(p, what);
	char text[HUB_TEXT_MAX] = "unknown";
	if (dev)
	{
		const member* m = hub_line_of(p, dev);
		const int on = m && (hub_now() - m->heard < QUIET);
		(void)snprintf(text, sizeof(text), "computer %s %s %s", dev->id, or_none(dev->name),
		               !on         ? "off"
		               : m->closed ? "closed"
		                           : "on");
	}
	(void)hub_line_text(line, text);
	if (dev)
		(void)hub_line_text(line, "end");
}

static void hub_joins(program* p, hubLine* line, const char* text)
{
	hubDevice dev = { 0 };
	char kind[16];
	char origin[8];
	char secret[HUB_SECRET_MAX] = "";
	char answer[HUB_TEXT_MAX];
	hubJoin rc = HUB_CODE_UNKNOWN;
	(void)snprintf(dev.fingerprint, sizeof(dev.fingerprint), "%s", hub_line_fingerprint(line));
	if (sscanf(text, "join 1 %15s %32s %7s %32s", kind, dev.name, origin, secret) == 4)
	{
		if (strcmp(dev.name, "-") == 0)
			dev.name[0] = '\0';
		dev.kind = hub_kind(kind);
		dev.browser = hub_line_web(line);
		if (dev.kind != HUB_NONE)
			rc = hub_join(p->folder, &dev, strcmp(origin, "host") == 0, secret, time(NULL));
	}
	OPENSSL_cleanse(secret, sizeof(secret));
	if ((rc == HUB_JOINED) || (rc == HUB_JOINED_BARE))
	{
		(void)snprintf(answer, sizeof(answer), "join %d %s %s", (int)rc, dev.id, or_none(dev.name));
		say("%s has joined (%s)", LABEL(&dev), hub_device_word(&dev));
		p->look = 0;
	}
	else
	{
		(void)snprintf(answer, sizeof(answer), "join %d", (int)rc);
		say("a device wanted to join: %s", hub_join_words(rc));
	}
	(void)hub_line_text(line, answer);
}

/* a device wants another name, or none */
static void hub_names(program* p, hubLine* line, const hubDevice* dev, const char* text)
{
	hubDevice now = *dev;
	char answer[HUB_TEXT_MAX];
	const char* name = strcmp(text, "-") == 0 ? "" : text;
	const hubJoin rc = hub_rename(p->folder, dev->fingerprint, name);
	if (rc == HUB_JOINED)
	{
		(void)snprintf(now.name, sizeof(now.name), "%s", name);
		(void)snprintf(answer, sizeof(answer), "name %d %s %s", (int)rc, now.id, or_none(now.name));
		say("%s is now %s", LABEL(dev), LABEL(&now));
		p->look = 0;
	}
	else
		(void)snprintf(answer, sizeof(answer), "name %d", (int)rc);
	(void)hub_line_text(line, answer);
}

/* A device wants to know how the others see it: only the hub can tell. Said again when it changes.
 */
static void hub_where(member* m)
{
	char at[INET6_ADDRSTRLEN + 8];
	char text[HUB_TEXT_MAX];
	struct sockaddr_storage now;
	hub_line_remote(m->line, &now);
	hub_address_plain(&now);
	if (hub_address_same(&now, &m->said) || (hub_address_write(&now, at, sizeof(at)) != 0))
		return;
	m->said = now;
	(void)snprintf(text, sizeof(text), "you %s %s", m->stream ? "tcp" : "udp", at);
	(void)hub_line_text(m->line, text);
}

/* A device that was taken out must not go on over a direct line: the computers are told. */
static void hub_removed(program* p, const char* fingerprint, hubLine* only)
{
	char text[HUB_TEXT_MAX];
	(void)snprintf(text, sizeof(text), "removed %s", fingerprint);
	for (int x = 0; x < LINES; x++)
	{
		const member* m = &p->members[x];
		if (m->hello && m->where && (m->dev.kind == HUB_COMPUTER) && (!only || (m->line == only)))
			(void)hub_line_text(m->line, text);
	}
}

/* The door for browsers: open from an `invite web` on, closed when none is on the list. */
static void hub_door(program* p, uint64_t now)
{
	const time_t today = time(NULL);
	const wtCert* cert = NULL;
	char pages[HUB_PAGES_MAX] = "";
	if (hub_browsers(p->folder, &p->devices, today))
	{
		if (!p->webNow || (now >= p->webLook))
		{
			p->webLook = now + 3600 * SEC;
			p->webNow = NULL; /* it is one of the chain, which is read again */
			(void)hub_web_certs(p->folder, today, &p->web);
		}
		cert = wtcerts_current(&p->web, today);
		hub_web_pages(p->folder, pages);
	}
	const int was = p->pages[0] != '\0';
	if (!cert)
		pages[0] = '\0';
	if ((cert == p->webNow) && (strcmp(pages, p->pages) == 0))
		return;
	p->webNow = cert;
	(void)snprintf(p->pages, sizeof(p->pages), "%s", pages);
	hub_tls_web(p->tls, cert ? cert->cert : NULL, cert ? cert->key : NULL, pages, p->seal);
	if (cert)
		say("browsers may come from %s", pages);
	else if (was)
		say("no browser is on the list: closed for browsers");
}

/* A browser takes the hub's certificate by its hash only: at each visit it gets the year's. */
static void hub_hashes(const program* p, hubLine* line)
{
	char text[16 + 2 * sizeof(p->web.c[0].hash)];
	for (size_t x = 0; x < p->web.n; x++)
	{
		int n = snprintf(text, sizeof(text), "cert ");
		for (size_t y = 0; y < sizeof(p->web.c[x].hash); y++)
			n += snprintf(&text[n], sizeof(text) - (size_t)n, "%02x", p->web.c[x].hash[y]);
		(void)hub_line_text(line, text);
	}
}

/* Reads the list again when `join`, `remove` or a person has changed it; who is off it goes. */
static void hub_look(program* p, uint64_t now)
{
	char name[512];
	uint64_t st[3];
	hubDevices devices;
	p->look = now + SEC;
	(void)snprintf(name, sizeof(name), "%s/devices", p->folder);
	hub_stamp(name, st);
	if (memcmp(st, p->seen, sizeof(st)) == 0)
		return;
	memcpy(p->seen, st, sizeof(st));
	if (hub_devices_read(p->folder, &devices) != 0)
	{
		say("%s: a line in it is not 'fingerprint kind ID name': the list stays as it was", name);
		return;
	}
	for (size_t x = 0; x < p->devices.count; x++)
	{
		if (!hub_devices_key(&devices, p->devices.list[x].fingerprint))
			hub_removed(p, p->devices.list[x].fingerprint, NULL);
	}
	p->devices = devices;
	for (int x = 0; x < LINES; x++)
	{
		member* m = &p->members[x];
		if (!m->hello)
			continue;
		const hubDevice* dev = hub_devices_key(&p->devices, m->dev.fingerprint);
		if (dev && (dev->kind == m->dev.kind))
		{
			m->dev = *dev;
			continue;
		}
		(void)hub_line_text(m->line, "removed");
		(void)hub_line_service(m->line, now);
		hub_line_close(m->line, now);
		hub_drop(p, x, "is not on the list any more");
	}
}

/* the first word of a line */
static void hub_first(program* p, int x, const char* text)
{
	member* m = &p->members[x];
	const hubDevice* dev = hub_devices_key(&p->devices, hub_line_fingerprint(m->line));
	int lines = 0;
	int oldest = -1;
	if (strncmp(text, "join ", 5) == 0)
	{
		hub_joins(p, m->line, text);
		return;
	}
	if (!dev)
	{
		(void)hub_line_text(m->line, "removed");
		return;
	}
	if ((dev->kind == HUB_APP) && (strcmp(text, "list") == 0))
	{
		if (hub_line_web(m->line))
			hub_hashes(p, m->line);
		hub_list(p, m->line);
		return;
	}
	if ((dev->kind == HUB_APP) && (strncmp(text, "find ", 5) == 0))
	{
		hub_find(p, m->line, &text[5]);
		return;
	}
	if (strncmp(text, "name ", 5) == 0)
	{
		hub_names(p, m->line, dev, &text[5]);
		return;
	}
	if (strcmp(text, "leave") == 0)
	{
		(void)hub_line_text(m->line, hub_remove(p->folder, dev->id) == 0 ? "left" : "refused");
		p->look = 0;
		return;
	}
	if (strcmp(text, dev->kind == HUB_APP ? "hello 1 app" : "hello 1 computer") != 0)
	{
		say("a device asked for what its key may not do: refused");
		(void)hub_line_text(m->line, "refused");
		return;
	}
	/* an app has a line for each desktop, a computer has one */
	for (int y = 0; y < LINES; y++)
	{
		if ((y == x) || !p->members[y].hello ||
		    (strcmp(p->members[y].dev.fingerprint, dev->fingerprint) != 0))
			continue;
		lines++;
		if ((oldest < 0) || (p->members[y].heard < p->members[oldest].heard))
			oldest = y;
	}
	if (lines >= (dev->kind == HUB_APP ? APP_LINES : 1))
	{
		const uint64_t now = hub_now();
		if (now - p->members[oldest].heard < SILENT)
		{
			say("%s: all its lines are in use, one more is refused", LABEL(dev));
			(void)hub_line_text(m->line, "full");
			return;
		}
		hub_line_close(p->members[oldest].line, now);
		hub_drop(p, oldest, "silent, a new line took its place");
	}
	m->dev = *dev;
	m->hello = 1;
	if (dev->kind == HUB_COMPUTER)
		p->news = 1;
	say("%s, %s, is here%s", LABEL(dev), hub_kind_word(dev->kind),
	    hub_line_web(m->line) ? ", in a browser"
	    : m->stream           ? ", over TCP"
	                          : "");
	(void)hub_line_text(m->line, "welcome");
}

static void hub_text(program* p, int x, const char* text)
{
	member* m = &p->members[x];
	if (!m->hello)
	{
		/* here the line is still in use: service() ends it */
		if (m->words++ == 0)
			hub_first(p, x, text);
		return;
	}
	const int closed = strcmp(text, "closed") == 0;
	if ((m->dev.kind == HUB_COMPUTER) && (closed || (strcmp(text, "open") == 0)))
	{
		if (m->closed != closed)
			p->news = 1;
		m->closed = closed;
		return;
	}
	if (strcmp(text, "where") == 0)
	{
		m->where = 1;
		hub_where(m);
		return;
	}
	/* a computer with a direct line to that device: does it still belong to the circle? */
	if ((m->dev.kind == HUB_COMPUTER) && (strncmp(text, "still ", 6) == 0))
	{
		const hubDevice* dev = hub_devices_key(&p->devices, &text[6]);
		if ((strlen(&text[6]) == HUB_FINGERPRINT - 1) && (!dev || (dev->kind != HUB_APP)))
			hub_removed(p, &text[6], m->line);
		return;
	}
	if ((m->dev.kind != HUB_APP) || (strncmp(text, "connect ", 8) != 0))
	{
		(void)hub_line_text(m->line, "refused");
		return;
	}
	const hubDevice* computer = hub_computer(p, &text[8]);
	(void)snprintf(m->want, sizeof(m->want), "%s", computer ? computer->fingerprint : "");
	hub_target(p, m);
	const char* reached = hub_reached(p, m);
	const char* answer = computer ? reached : "unknown";
	say("%s asks for a computer: %s", LABEL(&m->dev), answer);
	if (computer)
	{
		/* first which one it is: the app may stop there */
		char found[HUB_TEXT_MAX];
		(void)snprintf(found, sizeof(found), "found %s %s", computer->id, or_none(computer->name));
		(void)hub_line_text(m->line, found);
	}
	(void)hub_line_text(m->line, answer);
}

/* How long a device has to wait for its next new connection; 0: it may come.
 * @param waits until when it was told to */
static uint64_t tries_wait(const hubLimit* limit, const char* key, uint64_t waits, uint64_t now)
{
	const uint64_t wait = hub_limit_wait(limit, key, now);
	return waits > now + wait ? waits - now : wait;
}

/* No more new connections for now: its helper hears it once for each wait. An app that lost its
 * session asks over QUIC whether the server is there, and that is a connection too. With one try
 * left its question would take it and the login after it be refused, again and again: so the wait
 * is over when there are two. */
static void tries_over(hubLine* line, const char* label, uint64_t* waits, uint64_t wait,
                       uint64_t now)
{
	char text[32];
	if (now < *waits)
		return;
	wait += HUB_TRY_TIME;
	const unsigned long long seconds = (wait + SEC - 1) / SEC;
	*waits = now + wait;
	say("%s made too many new connections: the next one in %llu s", label, seconds);
	(void)snprintf(text, sizeof(text), "wait %llu", seconds);
	(void)hub_line_text(line, text);
}

static uint64_t hub_waits(const program* p, const member* m, uint64_t now)
{
	return tries_wait(&p->limit, m->dev.fingerprint, m->waits, now);
}

static void hub_wait(program* p, int x, uint64_t wait, uint64_t now)
{
	member* m = &p->members[x];
	tries_over(m->line, LABEL(&m->dev), &m->waits, wait, now);
}

/* may this packet go to the computer? A new connection in it is counted */
static int hub_may_pass(program* p, int x, hubSeen* seen, const uint8_t* data, size_t len,
                        uint64_t now)
{
	const uint64_t wait = hub_waits(p, &p->members[x], now);
	const int rc = hub_seen_packet(seen, data, len, wait == 0);
	if (rc > 0)
		hub_limit_count(&p->limit, p->members[x].dev.fingerprint, now);
	else if ((rc < 0) && (wait > 0))
		hub_wait(p, x, wait, now);
	return rc >= 0;
}

/* The computer's helper hears which device a flow comes from (0: a pipe) before anything of it: it
 * gives each device an address of its own at the desktop server. Words go before packets. */
static int hub_from(const program* p, int computer, int flow, const hubDevice* dev)
{
	char text[HUB_TEXT_MAX];
	(void)snprintf(text, sizeof(text), "from %d %s %s %s", flow, dev->fingerprint, dev->id,
	               or_none(dev->name));
	return hub_line_text(p->members[computer].line, text);
}

static void hub_packet(program* p, int x, uint32_t flow, const uint8_t* data, size_t len)
{
	const uint64_t now = hub_now();
	member* m = &p->members[x];
	if (!m->hello)
		return;
	if (m->dev.kind == HUB_COMPUTER)
	{
		if ((flow == 0) || (flow > FLOWS))
			return;
		hubFlow* f = &p->flows[flow];
		if (!f->used || (f->computer != x)) /* only what an app of its own asked for */
			return;
		f->last = now;
		hub_seen_server(&f->seen, data, len);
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
			if (!hub_may_pass(p, x, &f->seen, data, len, now))
				return;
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
		/* the one unused for the longest time: should a word be late, no other device's packet goes
		 * out under the last one's address */
		if (!f->used && (!free_ || (f->last < p->flows[free_].last)))
			free_ = y;
	}
	/* one app keeps a few places, however often it asks: a new one takes its own oldest */
	const int y = count >= DEVICE_FLOWS ? oldest : free_;
	hubSeen seen = { 0 };
	if (!y || !hub_may_pass(p, x, &seen, data, len, now) ||
	    (hub_from(p, m->target, y, &m->dev) != 0))
		return;
	p->flows[y] = (hubFlow){
		.used = 1, .app = x, .appFlow = flow, .computer = m->target, .last = now, .seen = seen
	};
	(void)hub_line_packet(p->members[m->target].line, (uint32_t)y, data, len, now);
}

static hubPair* hub_pair(program* p, int x, int64_t pipe)
{
	for (int y = 0; y < PAIRS; y++)
	{
		hubPair* pair = &p->pairs[y];
		if (pair->used && (((pair->app == x) && (pair->appPipe == pipe)) ||
		                   ((pair->computer == x) && (pair->computerPipe == pipe))))
			return pair;
	}
	return NULL;
}

static void hub_pipe(program* p, int x, int64_t pipe, const uint8_t* data, size_t len, int end)
{
	member* m = &p->members[x];
	hubPair* pair = hub_pair(p, x, pipe);
	if (!pair)
	{
		/* only an app asks, and only for the computer it named */
		if (m->hello && (m->dev.kind == HUB_APP) && (m->target < 0))
			hub_target(p, m);
		const uint64_t now = hub_now();
		const uint64_t wait = hub_waits(p, m, now);
		if (m->hello && (m->dev.kind == HUB_APP) && (m->target >= 0) && (wait > 0))
		{
			hub_wait(p, x, wait, now);
			hub_line_pipe_end(m->line, pipe, HUB_PIPE_BROKEN);
			return;
		}
		for (int y = 0; m->hello && (m->dev.kind == HUB_APP) && (m->target >= 0) && (y < PAIRS);
		     y++)
		{
			if (p->pairs[y].used)
				continue;
			const int64_t other = hub_line_pipe_open(p->members[m->target].line);
			if (other < 0)
				break;
			pair = &p->pairs[y];
			*pair = (hubPair){
				.used = 1, .app = x, .appPipe = pipe, .computer = m->target, .computerPipe = other
			};
			/* counted at once, so that many together can't slip through; hub_pipe_gone() gives it
			 * back when the desktop server did not take it */
			hub_limit_count(&p->limit, m->dev.fingerprint, now);
			(void)hub_from(p, m->target, 0, &m->dev); /* for the log: the seal shows the key */
			break;
		}
		if (!pair)
		{
			hub_line_pipe_end(m->line, pipe, HUB_PIPE_BROKEN);
			return;
		}
	}
	const int fromApp = pair->app == x;
	hubLine* other = p->members[fromApp ? pair->computer : pair->app].line;
	const int64_t otherPipe = fromApp ? pair->computerPipe : pair->appPipe;
	if (hub_line_pipe_write(other, otherPipe, data, len, end) != 0)
	{
		hub_line_pipe_end(other, otherPipe, HUB_PIPE_BROKEN);
		hub_line_pipe_end(m->line, pipe, HUB_PIPE_BROKEN);
		pair->used = 0;
	}
	p->more = 1;
}

/* what left on one side makes room on the other: so a slow reader slows its own sender down and
 * nothing piles up here */
static void hub_pipe_sent(program* p, int x, int64_t pipe, size_t len)
{
	const hubPair* pair = hub_pair(p, x, pipe);
	if (!pair)
		return;
	if (pair->app == x)
		hub_line_pipe_took(p->members[pair->computer].line, pair->computerPipe, len);
	else
		hub_line_pipe_took(p->members[pair->app].line, pair->appPipe, len);
	p->more = 1;
}

static void hub_pipe_gone(program* p, int x, int64_t pipe, int broken)
{
	hubPair* pair = hub_pair(p, x, pipe);
	if (!pair)
		return;
	const int isApp = pair->app == x;
	/* The computer's helper is believed: it is its own computer that this protects. */
	if (!isApp && (broken == HUB_PIPE_UNTAKEN))
		hub_limit_back(&p->limit, p->members[pair->app].dev.fingerprint);
	if (isApp)
		pair->appPipe = -1;
	else
		pair->computerPipe = -1;
	const int64_t otherPipe = isApp ? pair->computerPipe : pair->appPipe;
	if (broken && (otherPipe >= 0))
		hub_line_pipe_end(p->members[isApp ? pair->computer : pair->app].line, otherPipe,
		                  HUB_PIPE_BROKEN);
	if (broken || (otherPipe < 0))
		pair->used = 0;
	p->more = 1;
}

/* ------------------------------------------------------------------------------------------ */
/* a device                                                                                   */
/* ------------------------------------------------------------------------------------------ */

/* an app's sessions go over a direct line */
static int direct_open(const program* p)
{
	return (p->role == HUB_APP) && p->directs[0].open;
}

static void direct_end(program* p, size_t x, const char* why, uint64_t now);

/* the hub took that device off its list: over a direct line it ends here */
static void direct_removed(program* p, const char* key)
{
	for (size_t x = 0; x < DIRECTS; x++)
	{
		if (p->directs[x].way && (strcmp(p->directs[x].key, key) == 0))
			direct_end(p, x, "is not on the hub's list any more", hub_now());
	}
}

static void device_flow_end(deviceFlow* f)
{
	if (f->used && (f->sock >= 0))
		hub_close(f->sock);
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

/* An address made of the calling device's key: the desktop server can as a rule tell devices apart,
 * over TCP, QUIC and UDP alike. Two may share one, and somebody could make keys until one fits: a
 * limit or a removal must go by the whole key. Never 127.0.0.1: for that caller the server switches
 * the old encryption off.
 * macOS has no address but 127.0.0.1 until somebody adds it: there are eight, 127.77.0.1 to .8,
 * which whoever starts this helper adds. Without them nobody gets in. */
static struct in_addr own_address(const char* fingerprint)
{
	unsigned number = 0;
	struct in_addr own = { 0 };
	(void)sscanf(fingerprint, "%4x", &number);
#if defined(__APPLE__)
	own.s_addr = htonl(0x7f4d0001U + number % 8);
#else
	own.s_addr = htonl(0x7f4d0000U | (number & 0xff00U) | (1 + (number & 0xffU) % 254));
#endif
	return own;
}

/* only for a desktop server on this computer: to another one these addresses lead nowhere */
static int own_address_take(const program* p, int s, const char* fingerprint)
{
	const struct sockaddr_in* to = (const struct sockaddr_in*)&p->server;
	if ((to->sin_family != AF_INET) || ((ntohl(to->sin_addr.s_addr) >> 24) != 127))
		return 0;
	const struct sockaddr_in from = { .sin_family = AF_INET, .sin_addr = own_address(fingerprint) };
	if (bind(s, (const struct sockaddr*)&from, sizeof(from)) == 0)
		return 0;
	const int why = errno;
	char address[INET_ADDRSTRLEN] = "";
	say("a device was not let in: this computer has no address %s for it (%s)",
	    inet_ntop(AF_INET, &from.sin_addr, address, sizeof(address)), strerror(why));
	errno = why;
	return -1;
}

/* "from <flow> <key> <ID> <name>": a computer's helper hears who is coming. Over TCP the seal shows
 * the key itself; for packets it is the hub's word, as it is for who may come at all. */
static void device_from(program* p, const char* text)
{
	unsigned flow = 0;
	hubDevice dev = { 0 };
	char id[16];
	if ((sscanf(text, "from %u %64s %15s %32s", &flow, dev.fingerprint, id, dev.name) != 4) ||
	    (flow > FLOWS) || (strlen(dev.fingerprint) != HUB_FINGERPRINT - 1) ||
	    (hub_id_read(id, dev.id) != 0))
		return;
	if (strcmp(dev.name, "-") == 0)
		dev.name[0] = '\0';
	for (size_t x = 0; (flow > 0) && (x < DEVICE_FLOWS); x++)
	{
		deviceFlow* f = &p->mine[x];
		if (f->used && !f->direct && (f->number == flow) &&
		    (strcmp(p->from[flow], dev.fingerprint) != 0))
			device_flow_end(f);
	}
	if (flow > 0)
		memcpy(p->from[flow], dev.fingerprint, sizeof(p->from[flow]));
	for (size_t x = 0; x < NAMED; x++)
	{
		if (strcmp(p->named[x], dev.fingerprint) == 0)
			return;
	}
	const size_t at = p->nameds++ % NAMED;
	memcpy(p->named[at], dev.fingerprint, sizeof(dev.fingerprint));
	(void)hub_label(dev.id, dev.name, p->label[at]);
	char address[INET_ADDRSTRLEN] = "";
	const struct sockaddr_in* to = (const struct sockaddr_in*)&p->server;
	const struct in_addr own = own_address(dev.fingerprint);
	if ((to->sin_family == AF_INET) && ((ntohl(to->sin_addr.s_addr) >> 24) == 127))
		say("%s: its address at the desktop server is %s", LABEL(&dev),
		    inet_ntop(AF_INET, &own, address, sizeof(address)));
}

/* "482913007 office" or "482913007 -". @return 0, or -1: it isn't that */
static int device_named(program* p, const char* id, const char* name)
{
	(void)snprintf(p->name, sizeof(p->name), "%s", strcmp(name, "-") == 0 ? "" : name);
	if ((hub_id_read(id, p->id) == 0) && (!p->name[0] || hub_name_ok(p->name)))
		return 0;
	p->id[0] = '\0';
	return -1;
}

/* Whoever asks for an ID or a name gets that one, or nothing: a hub that answers with another
 * computer must not lead there, not even to one whose key is known. Does the right name lead to
 * another ID than last time, name_moved() says it.
 * @param first the first answer: from then on it is asked for by ID, and a computer may get another
 * name while an app is connected
 * @return nonzero: another one, that was said, and nothing leads to it */
static int another(program* p, int first)
{
	char id[HUB_ID];
	char asked[HUB_NAME_MAX + 3] = "";
	if (!p->target)
		return 0;
	const int byId = hub_id_read(p->target, id) == 0;
	if (byId)
	{
		if (strcmp(id, p->id) == 0)
			return 0;
		(void)snprintf(asked, sizeof(asked), "%.3s %.3s %.3s", id, &id[3], &id[6]);
	}
	else
	{
		if (!first || (strcasecmp(p->target, p->name) == 0))
			return 0;
		(void)snprintf(asked, sizeof(asked), "'%.32s'", p->target);
	}
	(void)fprintf(stderr,
	              "STOP: you asked for %s, and the hub answered with another computer, %s. Nothing "
	              "was sent. Ask whoever runs the hub.\n",
	              asked, hub_label(p->id, byId ? "" : p->name, (char[HUB_LABEL_MAX]){ 0 }));
	p->id[0] = '\0';
	endWhy = "other";
	return 1;
}

/* no such computer: said to the user the way they asked */
static void unknown_words(const program* p, const char* what)
{
	char id[HUB_ID];
	endWhy = "unknown";
	if (hub_id_read(what, id) == 0)
		(void)fprintf(stderr,
		              "This hub knows no computer with the ID %.3s %.3s %.3s. Check the digits, or "
		              "look at the list: %s list\n",
		              id, &id[3], &id[6], p->ours);
	else
		(void)fprintf(stderr,
		              "This hub knows no computer called '%s'. To see its computers: %s list\n",
		              what, p->ours);
}

/* A name that led to another ID the last time is said before anything goes there: the app itself
 * would only ask its ordinary first question.
 * @return 0: as last time, or never used; 1: another one, and that was said; -1: can't be read */
static int name_moved(const program* p)
{
	char id[HUB_ID];
	char last[HUB_ID];
	if (hub_id_read(p->target, id) == 0)
		return 0;
	if (hub_known_name(p->folder, p->target, last) != 0)
	{
		(void)fprintf(stderr, "%s/names: can't be read\n", p->folder);
		return -1;
	}
	if (!last[0] || (strcmp(last, p->id) == 0))
		return 0;
	(void)fprintf(stderr,
	              "%s is another computer than last time: %.3s %.3s %.3s before, %.3s %.3s %.3s "
	              "now. If you didn't set it up again, ask whoever runs the hub.\n",
	              p->target, last, &last[3], &last[6], p->id, &p->id[3], &p->id[6]);
	return 1;
}

/* what a name leads to is remembered; an ID needs no memory */
static void name_keep(const program* p)
{
	char id[HUB_ID];
	if ((hub_id_read(p->target, id) != 0) && (hub_known_name_set(p->folder, p->target, p->id) != 0))
		(void)fprintf(stderr,
		              "%s/names can't be written: if '%s' is another computer the next time, "
		              "nobody will tell you.\n",
		              p->folder, p->target);
}

/* the answer to a command of one word */
static void once_text(program* p, const char* text)
{
	char id[16] = "";
	char name[HUB_NAME_MAX + 1] = "";
	int rc = HUB_FAILED;
	const int found = strncmp(p->once, "find ", 5) == 0;
	const int joins = strncmp(p->once, "join ", 5) == 0;
	if (sscanf(text, "computer %15s %32s %7s", id, name, p->state) == 3)
	{
		const int named = device_named(p, id, name) == 0;
		if (named && found && another(p, 1))
			stop = 1;
		else if (named && !found && windowed)
			window_computer(p->id, p->name, p->state);
		else if (named && !found)
			(void)printf("%.3s %.3s %.3s  %-32s %s\n", p->id, &p->id[3], &p->id[6], name, p->state);
		return;
	}
	if (sscanf(text, joins ? "join %d %15s %32s" : "name %d %15s %32s", &rc, id, name) >= 1)
	{
		const int in = (rc == HUB_JOINED) || (rc == HUB_JOINED_BARE);
		p->result = in && (device_named(p, id, name) == 0) ? 0 : 1;
		if (p->result != 0)
			endWhy = window_join_why((hubJoin)rc);
		if ((p->result == 0) && joins && windowed)
			(void)printf(WINDOW "joined %s %s %s\n", p->id, or_none(p->name), p->key);
		else if ((p->result == 0) && joins)
			(void)printf("joined as %s\nkey %s\n", LABEL(p), p->key);
		else if (p->result == 0)
			(void)printf("this device is now %s\n", LABEL(p));
		else if (!joins && (rc == HUB_NAME_TAKEN))
			(void)fprintf(stderr, "Another device of this hub has this name already.\n");
		else
			(void)fprintf(stderr, "%s\n", hub_join_words((hubJoin)rc));
		if (rc == HUB_JOINED_BARE)
			(void)printf("%s\n", hub_join_words(HUB_JOINED_BARE));
		if ((p->result == 0) && joins && !windowed)
			(void)printf("%s: %s name <new name>\n",
			             p->name[0] ? "The others see this name. Another one" : "To give it a name",
			             p->ours);
	}
	else if (found && (strcmp(text, "unknown") == 0))
		unknown_words(p, p->target);
	else if ((strcmp(text, "left") == 0) || ((strcmp(text, "end") == 0) && (!found || p->id[0])))
		p->result = 0;
	else
		(void)fprintf(stderr, "The hub refused this.\n");
	stop = 1;
}

/* The hub says which computer it is, before it says whether it is there. Only an app that goes on
 * from here has an ID, and nothing is sent to a computer without one. */
static void device_found(program* p, const char* id, const char* name)
{
	char before[HUB_ID];
	memcpy(before, p->id, sizeof(before));
	int rc = device_named(p, id, name);
	if ((rc != 0) || (before[0] && (strcmp(before, p->id) != 0)))
	{
		(void)fprintf(stderr, "STOP: the hub names another computer than the one asked for.\n");
		endWhy = "other";
		rc = -1;
	}
	else if (another(p, !before[0]))
		rc = -1;
	else if (!before[0])
	{
		rc = name_moved(p);
		if (rc > 0)
			(void)fprintf(stderr, "Nothing was sent. To connect all the same, use its ID.\n");
		if (rc == 0)
			name_keep(p);
		if ((rc == 0) && (hub_known_key(p->folder, p->id, p->known) != 0))
		{
			(void)fprintf(stderr, "%s/known: can't be read\n", p->folder);
			rc = -1;
		}
	}
	if (rc == 0)
		return;
	p->id[0] = '\0';
	p->result = 1;
	stop = 1;
}

static void device_waits(program* p, unsigned wait)
{
	wait = wait < 1 ? 1 : wait > 3600 ? 3600 : wait;
	p->waits = hub_now() + wait * SEC;
	say("Too many new connections from this device in a short time. Wait %u second%s, then "
	    "connect again. Open desktops stay open.",
	    wait, wait == 1 ? "" : "s");
}

/* the hub's answer to "where" */
static void device_seen(program* p, const char* text)
{
	char kind[4] = "";
	char host[INET6_ADDRSTRLEN] = "";
	char port[6] = "";
	if (sscanf(text, "you %3s %45s %5s", kind, host, port) == 3)
		(void)hub_address_read(host, port, &p->seenAt);
	p->asked = 0;
}

static void device_welcome(program* p)
{
	p->welcome = p->wasIn = 1;
	say("the hub knows this device");
	/* an older hub refuses this, before it says anything else */
	p->asked = 1;
	(void)hub_line_text(p->line, "where");
	if (p->serverThere < 0)
		(void)hub_line_text(p->line, "closed");
	for (size_t x = 0; (p->role == HUB_COMPUTER) && (x < DIRECTS); x++)
	{
		/* it may have been taken out while the hub was away */
		char still[HUB_TEXT_MAX];
		if (!p->directs[x].way)
			continue;
		(void)snprintf(still, sizeof(still), "still %s", p->directs[x].key);
		(void)hub_line_text(p->line, still);
	}
	if (p->role == HUB_APP)
	{
		char ask[HUB_TEXT_MAX];
		char typed[HUB_ID];
		(void)snprintf(ask, sizeof(ask), "connect %s",
		               p->id[0]                             ? p->id
		               : hub_id_read(p->target, typed) == 0 ? typed
		                                                    : p->target);
		(void)hub_line_text(p->line, ask);
	}
}

static void device_text(program* p, const char* text)
{
	unsigned wait = 0;
	char id[16];
	char name[HUB_NAME_MAX + 1];
	/* service() ends the line: here it is still in use */
	p->removed = strcmp(text, "removed") == 0;
	p->full = strcmp(text, "full") == 0;
	if (p->removed || p->full)
		return;
	/* it is over, and why was said: "ready" after that would start the app all the same */
	if (stop)
		return;
	if (p->once)
	{
		once_text(p, text);
		return;
	}
	const int refused = strcmp(text, "refused") == 0;
	if (strncmp(text, "you ", 4) == 0)
		device_seen(p, text);
	else if (refused && p->asked)
		p->asked = 0;
	else if (strcmp(text, "welcome") == 0)
		device_welcome(p);
	else if ((p->role == HUB_APP) && (sscanf(text, "found %15s %32s", id, name) == 2))
		device_found(p, id, name);
	else if ((p->role == HUB_COMPUTER) && (strncmp(text, "from ", 5) == 0))
		device_from(p, text);
	else if ((p->role == HUB_COMPUTER) && (strncmp(text, "removed ", 8) == 0))
		direct_removed(p, &text[8]);
	else if (sscanf(text, "wait %u", &wait) == 1)
		device_waits(p, wait);
	else
	{
		p->hubReady = p->id[0] && (strcmp(text, "ready") == 0);
		if (!p->hubReady)
		{
			/* else that is said when the way is decided: device_ready() */
			p->ready = 0;
			say("the hub says: %s", text);
			if (!direct_open(p)) /* it is asked for anew when the computer is back */
				p->decided = p->offer = 0;
		}
		if (strcmp(text, "unknown") == 0)
			unknown_words(p, p->id[0] ? p->id : p->target);
	}
}

/* the other device's words on a direct line */
static void direct_text(program* p, const char* text)
{
	unsigned wait = 0;
	if (p->role != HUB_APP)
		return;
	if (sscanf(text, "wait %u", &wait) == 1)
		device_waits(p, wait);
	else if ((strcmp(text, "closed") == 0) || (strcmp(text, "open") == 0))
		p->shut = text[0] == 'c';
}

/* everybody hears whether the desktop server is there: the hub, and who has a direct line */
static void server_tell(program* p, const char* text)
{
	if (p->line && p->welcome)
		(void)hub_line_text(p->line, text);
	for (size_t x = 0; x < DIRECTS; x++)
	{
		if (p->directs[x].open)
			(void)hub_line_text(hub_direct_line(p->directs[x].way), text);
	}
}

/* Somebody could not reach the desktop server: is it there at all? One that has UDP closed is, so
 * TCP is asked, and not more often than SERVER_ASK. */
static void server_doubt(program* p)
{
	if (p->serverThere > 0)
		p->serverThere = 0;
}

static void server_is(program* p, int there)
{
	if (p->serverAsk >= 0)
		hub_close(p->serverAsk);
	p->serverAsk = -1;
	if (p->serverThere == there)
		return;
	const int before = p->serverSaid;
	p->serverThere = p->serverSaid = there;
	if (before == there)
		return;
	say("the desktop server %s", there > 0 ? "is there" : "doesn't answer: the apps are told");
	server_tell(p, there > 0 ? "open" : "closed");
}

/* A connection without a byte, as the app itself asks */
static void server_ask(program* p, uint64_t now)
{
	if (p->serverAsk >= 0)
	{
		if (now - p->serverAsked >= SERVER_ASK)
			server_is(p, -1);
		return;
	}
	if ((p->serverThere > 0) || ((p->serverAsked > 0) && (now - p->serverAsked < SERVER_ASK)))
		return;
	p->serverAsked = now;
	p->serverAsk = hub_socket(p->server.ss_family, SOCK_STREAM);
	if (p->serverAsk < 0)
		return;
	if (hub_connect(p->serverAsk, (const struct sockaddr*)&p->server, p->serverLen) == 0)
		server_is(p, 1);
	else if (errno != EINPROGRESS)
		server_is(p, -1);
}

static void server_answers(program* p)
{
	server_is(p, hub_result(p->serverAsk) == 0 ? 1 : -1);
}

/* May this packet go to the desktop server? What comes through the hub is counted there, and here
 * too: a device must not get twice as many tries because it knows two ways. */
static int device_may_pass(program* p, int direct, const char* key, hubSeen* seen,
                           const uint8_t* data, size_t len, uint64_t now)
{
	deviceDirect* d = direct > 0 ? &p->directs[direct - 1] : NULL;
	const uint64_t wait = d ? tries_wait(&p->limit, key, d->waits, now) : 0;
	const int rc = hub_seen_packet(seen, data, len, wait == 0);
	if (rc > 0)
		hub_limit_count(&p->limit, key, now);
	else if ((rc < 0) && (wait > 0))
		tries_over(hub_direct_line(d->way), d->label, &d->waits, wait, now);
	return (rc >= 0) || !d;
}

/* direct: the direct line it came over (1...), or 0: from the hub */
static void device_packet(program* p, int direct, uint32_t number, const uint8_t* data, size_t len)
{
	const uint64_t now = hub_now();
	deviceFlow* f = NULL;
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
	{
		if (p->mine[x].used && (p->mine[x].number == number) &&
		    ((p->role == HUB_APP) || (p->mine[x].direct == direct)))
			f = &p->mine[x];
	}
	if (p->role == HUB_APP)
	{
		if (!f)
			return;
		f->last = now;
		(void)hub_send_to(p->inside, data, len, (const struct sockaddr*)&f->peer, f->peerLen);
		return;
	}
	/* from the hub nothing goes out before it has said whose it is */
	if (!direct && ((number > FLOWS) || !p->from[number][0]))
		return;
	const char* key = direct ? p->directs[direct - 1].key : p->from[number];
	hubSeen fresh = { 0 };
	if (!device_may_pass(p, direct, key, f ? &f->seen : &fresh, data, len, now))
		return;
	if (!f)
	{
		/* always to the one desktop server named at the start, whatever is asked for, and from the
		 * device's own address */
		const int s = udp_socket(p->server.ss_family);
		if (s < 0)
			return;
		if ((own_address_take(p, s, key) != 0) ||
		    (hub_connect(s, (const struct sockaddr*)&p->server, p->serverLen) != 0))
		{
			hub_close(s);
			return;
		}
		f = device_place(p);
		f->used = 1;
		f->number = number;
		f->direct = direct;
		f->seen = fresh;
		f->sock = s;
	}
	f->last = now;
	(void)hub_send(f->sock, data, len);
}

/* the line that takes what the app sends now, or NULL */
static hubLine* app_line(const program* p)
{
	if (direct_open(p))
		return hub_direct_line(p->directs[0].way);
	return p->line && p->welcome && p->id[0] && p->proved && p->decided ? p->line : NULL;
}

static void device_from_app(program* p, const struct sockaddr_storage* from, socklen_t fromLen,
                            const uint8_t* data, size_t len, uint64_t now)
{
	deviceFlow* f = NULL;
	hubLine* line = app_line(p);
	if (!line)
		return;
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
	{
		if (p->mine[x].used && hub_address_same(&p->mine[x].peer, from))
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
	(void)hub_line_packet(line, f->number, data, len, now);
}

/* ---- its TCP connections ---- */

static void tcp_free(deviceTcp* t)
{
	if (t->sock >= 0)
		hub_close(t->sock);
	hub_seal_free(t->seal);
	if (t->out)
		OPENSSL_cleanse(t->out, t->outSize);
	free(t->out);
	memset(t, 0, sizeof(*t));
	t->sock = -1;
	t->pipe = -1;
}

static void tcp_break(deviceTcp* t)
{
	const int untaken = (t->p->role == HUB_COMPUTER) && !t->taken;
	if (t->pipe >= 0)
		hub_line_pipe_end(t->line, t->pipe, untaken ? HUB_PIPE_UNTAKEN : HUB_PIPE_BROKEN);
	if (untaken && t->counted)
		hub_limit_back(&t->p->limit, hub_seal_fingerprint(t->seal));
	if (t->offers && (t->p->offer == OFFER_RUNS) && !t->p->directs[0].way)
		t->p->offer = OFFER_OVER; /* an app's: no answer, so it goes through the hub */
	if (t->sock >= 0)
	{
		hub_close_breaks(t->sock); /* a break is told as a break, not as a proper end */
	}
	tcp_free(t);
}

/* bytes from the line to the socket. New room for the sender only for what the socket took. */
static void tcp_flush(deviceTcp* t)
{
	size_t done = 0;
	while (!t->connecting && (t->sock >= 0) && (done < t->outLen))
	{
		const ssize_t n = hub_send(t->sock, &t->out[done], t->outLen - done);
		if (n > 0)
			done += (size_t)n;
		else if ((errno == EAGAIN) || (errno == EWOULDBLOCK))
			break;
		else if (errno != EINTR)
		{
			tcp_break(t);
			return;
		}
	}
	if (done > 0)
	{
		memmove(t->out, &t->out[done], t->outLen - done);
		t->outLen -= done;
	}
	if ((t->owed > t->outLen) && (t->pipe >= 0))
	{
		hub_line_pipe_took(t->line, t->pipe, t->owed - t->outLen);
		t->owed = t->outLen;
	}
	if (t->connecting || (t->sock < 0) || (t->outLen > 0) || !t->endIn)
		return;
	if (!t->shut)
	{
		t->shut = 1;
		hub_shut_send(t->sock);
	}
	if (t->endOut && (t->pipe < 0))
		tcp_free(t);
}

static void tcp_sealed(void* user, const uint8_t* data, size_t len)
{
	const deviceTcp* t = user;
	if (t->pipe >= 0)
		(void)hub_line_pipe_write(t->line, t->pipe, data, len, 0);
}

static void tcp_plain(void* user, const uint8_t* data, size_t len)
{
	deviceTcp* t = user;
	if (t->outLen + len > t->outSize)
	{
		const size_t size = 2 * (t->outLen + len);
		uint8_t* out = malloc(size);
		if (!out)
		{
			t->endIn = -1; /* read by the caller: broken */
			return;
		}
		if (t->out)
		{
			memcpy(out, t->out, t->outLen);
			OPENSSL_cleanse(t->out, t->outSize);
			free(t->out);
		}
		t->out = out;
		t->outSize = size;
	}
	memcpy(&t->out[t->outLen], data, len);
	t->outLen += len;
	if (t->outLen > t->p->pileMax)
		t->p->pileMax = t->outLen;
}

static int tcp_seal(deviceTcp* t)
{
	const hubSealCalls calls = { .user = t, .sealed = tcp_sealed, .plain = tcp_plain };
	t->seal = t->asks     ? hub_seal_ask(t->p->seal, &calls)
	          : t->offers ? hub_seal_way(t->p->seal, &calls)
	                      : hub_seal_new(t->p->seal, &calls);
	return t->seal ? 0 : -1;
}

typedef enum
{
	TCP_SESSION,
	TCP_ASKS,  /* only for the computer's key */
	TCP_OFFERS /* only the helpers' talk about a direct line */
} tcpKind;

/* pipe: -1: an app's that has not sent anything yet */
static deviceTcp* tcp_new(program* p, int sock, hubLine* line, int64_t pipe, tcpKind kind)
{
	for (size_t x = 0; x < HUB_PIPES; x++)
	{
		deviceTcp* t = &p->tcp[x];
		if (t->used)
			continue;
		*t = (deviceTcp){ .p = p,
			              .used = 1,
			              .line = line,
			              .pipe = pipe,
			              .sock = sock,
			              .asks = kind == TCP_ASKS,
			              .offers = kind == TCP_OFFERS,
			              .since = hub_now() };
		t->silent = pipe < 0;
		if (t->silent || (tcp_seal(t) == 0))
			return t;
		tcp_free(t);
		break;
	}
	return NULL;
}

static int tcp_socket(int family)
{
	const int s = hub_socket(family, SOCK_STREAM);
	if (s >= 0)
		(void)hub_set(s, IPPROTO_TCP, TCP_NODELAY, 1);
	return s;
}

static int tcp_connect(deviceTcp* t)
{
	const struct sockaddr_in* to = (const struct sockaddr_in*)&t->p->server;
	const int s = tcp_socket(to->sin_family);
	if (s < 0)
		return -1;
	t->sock = s;
	if (own_address_take(t->p, s, hub_seal_fingerprint(t->seal)) != 0)
		return -1;
	if (hub_connect(s, (const struct sockaddr*)to, t->p->serverLen) == 0)
	{
		t->taken = 1;
		return 0;
	}
	t->connecting = errno == EINPROGRESS;
	return t->connecting ? 0 : -1;
}

/* the app's side: is it the computer it was the first time? */
static int may_computer(void* user, const char* fingerprint)
{
	program* p = user;
	if ((p->known[0] == '\0') || (strcmp(p->known, fingerprint) == 0))
		return 1;
	p->otherKey = 1;
	say("STOP: %s shows another key than the first time. Nothing was sent. If it was set up anew, "
	    "take its line out of %s/known; if not, somebody stands between you and it.",
	    LABEL(p), p->folder);
	return 0;
}

/* the computer's side: the hub decides who is in the circle; the key says who it is */
static int may_caller(void* user, const char* fingerprint)
{
	(void)user;
	return fingerprint[0] != '\0';
}

static void key_refused(program* p, const char* why)
{
	(void)fprintf(stderr, "%s\n", why);
	endWhy = "no";
	p->asking = 0;
	p->result = 1;
	stop = 1;
}

/* The question for a program with a window. Does the same name belong to another ID than before,
 * the question says that too. */
static void window_ask(program* p)
{
	char before[HUB_ID] = "";
	if (p->name[0] && (hub_known_name(p->folder, p->name, before) != 0))
	{
		(void)fprintf(stderr, "%s/names: can't be read\n", p->folder);
		key_refused(p, "So nobody can tell whether this name led to another computer before. "
		               "Nothing was sent to it.");
		endWhy = "failed";
		return;
	}
	if (strcmp(before, p->id) == 0)
		before[0] = '\0';
	(void)printf(WINDOW "key %s %s %s %s\n", p->id, or_none(p->name), p->shown, or_none(before));
	p->asking = 1;
}

/* A yes is "yes", a space, the key it was asked about, a line end, and the pipe closed behind it.
 * Anything else is a no: other words, another key, more words, nothing. */
static int window_answer(const program* p, const char* answer)
{
	char yes[HUB_FINGERPRINT + 8];
	(void)snprintf(yes, sizeof(yes), "yes %s\n", p->shown);
	return p->shown[0] && (strcmp(answer, yes) == 0);
}

/* The computer has shown its key, before anything of the app went out. A key that nobody here knows
 * yet is the user's to judge; with nobody at a keyboard it is a no. */
static void key_shown(program* p, const char* key)
{
	if (p->known[0])
	{
		p->proved = p->proven = 1;
		return;
	}
	memcpy(p->shown, key, sizeof(p->shown));
	say("first connection to %s: the user is asked about its key", LABEL(p));
	if (windowed)
	{
		window_ask(p);
		return;
	}
	(void)fprintf(stderr,
	              "First connection to %s. Its key is\n%s\nIs this the key that 'hub join' printed "
	              "on that computer? If not, somebody stands between you and it. [y/N] ",
	              LABEL(p), key);
	if (hub_keyboard())
		p->asking = 1;
	else
		key_refused(p,
		            "\nNobody is at a keyboard to answer, so it is a no. Nothing was sent to it. "
		            "Run this in a terminal.");
}

static void key_answer(program* p)
{
	char answer[HUB_ANSWER_MAX] = "";
	int yes = 0;
	if (windowed)
	{
		if (!hub_answer_read(answer, sizeof(answer)))
			return;
		yes = window_answer(p, answer);
	}
	else
	{
		if (!hub_keyboard_line(answer, 16))
			(void)fprintf(stderr, "\n");
		yes = (strcasecmp(answer, "y\n") == 0) || (strcasecmp(answer, "yes\n") == 0);
	}
	p->asking = 0;
	if (!yes)
	{
		key_refused(p, "Not connected. Nothing was sent to it.");
		return;
	}
	memcpy(p->known, p->shown, sizeof(p->known));
	if (hub_known_key_add(p->folder, p->id, p->known) == 0)
		(void)fprintf(stderr, "This key is remembered, and another one refused.\n");
	else
		(void)fprintf(stderr,
		              "This key is NOT remembered: %s/known can't be written. You will be asked "
		              "again the next time.\n",
		              p->folder);
	if (windowed && p->name[0] && (hub_known_name_set(p->folder, p->name, p->id) != 0))
		(void)fprintf(stderr, "%s/names can't be written\n", p->folder);
	(void)fprintf(stderr, "The app's window may now ask about a certificate. That is the desktop "
	                      "server's own: its thumbprint is not this key.\n");
	p->keyAgain = 0; /* the computer shows it once more, now as a known one */
}

/* Before the app may send anything, over TCP, QUIC or UDP: has the computer the key we know? */
static void key_ask(program* p, uint64_t now)
{
	if (p->otherKey)
	{
		p->otherKey = 0;
		p->keyAgain = now + AGAIN_REFUSED;
		/* Later the helper stays: it holds the port that a running app sends its password to. */
		if (!p->proven)
		{
			endWhy = "key";
			p->result = 1;
			stop = 1;
			return;
		}
	}
	if (!p->hubReady || p->proved || p->asking || (now < p->keyAgain) || (now < p->waits))
		return;
	for (size_t x = 0; x < HUB_PIPES; x++)
	{
		if (p->tcp[x].used && p->tcp[x].asks && !p->tcp[x].greeted)
			return;
	}
	p->keyAgain = now + AGAIN;
	const int64_t pipe = hub_line_pipe_open(p->line);
	if ((pipe >= 0) && !tcp_new(p, -1, p->line, pipe, TCP_ASKS))
		hub_line_pipe_end(p->line, pipe, HUB_PIPE_BROKEN);
}

/* ---- a line without the hub ---- */

static void direct_calls_on(program* p, hubDirectCalls* calls);

static uint16_t port_of(const struct sockaddr_storage* a)
{
	return ntohs(a->ss_family == AF_INET ? ((const struct sockaddr_in*)a)->sin_port
	                                     : ((const struct sockaddr_in6*)a)->sin6_port);
}

static void port_set(struct sockaddr_storage* a, uint16_t port)
{
	if (a->ss_family == AF_INET)
		((struct sockaddr_in*)a)->sin_port = htons(port);
	else
		((struct sockaddr_in6*)a)->sin6_port = htons(port);
}

/* A TCP socket on the port of the direct lines: several share it, one that listens and one for each
 * place that is called. @param port 0: the system chooses. @return it, or -1 */
static int own_socket(int family, uint16_t port)
{
	struct sockaddr_storage at = { .ss_family = (sa_family_t)family };
	const int s = tcp_socket(family);
	if (s < 0)
		return -1;
	port_set(&at, port);
	if (family == AF_INET6)
		(void)hub_set(s, IPPROTO_IPV6, IPV6_V6ONLY, 0);
	if ((hub_port_many(s) != 0) ||
	    (bind(s, (const struct sockaddr*)&at, hub_address_len(&at)) != 0))
	{
		hub_close(s);
		return -1;
	}
	return s;
}

/* The same number as over UDP, when it is free: one port to open, if somebody wants to.
 * @param fresh another one, unless the user named it */
static void own_port_take(program* p, int fresh)
{
	struct sockaddr_storage at = { 0 };
	socklen_t len = sizeof(at);
	fresh = fresh && !p->ownPort && (p->listen < 0); /* a try goes on with the one it has told */
	if ((p->ownTcp >= 0) && !fresh)
		return;
	if (p->ownTcp >= 0)
		hub_close(p->ownTcp);
	p->tcpPort = 0;
	p->ownTcp = own_socket(p->local.ss_family, fresh ? 0 : port_of(&p->local));
	if ((p->ownTcp < 0) && !p->ownPort)
		p->ownTcp = own_socket(p->local.ss_family, 0);
	if ((p->ownTcp >= 0) && (getsockname(p->ownTcp, (struct sockaddr*)&at, &len) == 0))
		p->tcpPort = port_of(&at);
}

/* It listens only while an app that the hub has introduced is looking for a way. */
static void own_listen(program* p, int open)
{
	if (open == (p->listen >= 0))
		return;
	if (open && (HUB_APP_LISTENS || (p->role == HUB_COMPUTER)))
	{
		p->listen = p->tcpPort ? own_socket(p->local.ss_family, p->tcpPort) : -1;
		if ((p->listen >= 0) && (listen(p->listen, HUB_WAITING) == 0))
			return;
	}
	if (p->listen >= 0)
		hub_close(p->listen);
	p->listen = -1;
	for (size_t x = 0; x < HUB_WAITING; x++)
	{
		hub_stream_free(p->fresh[x].stream);
		p->fresh[x] = (newcomer){ 0 };
	}
}

static hubStream* direct_dial(void* user, const struct sockaddr_storage* to)
{
	const program* p = user;
	const int s = p->tcpPort ? own_socket(to->ss_family, p->tcpPort) : -1;
	if (s < 0)
		return NULL;
	const int rc = hub_connect(s, (const struct sockaddr*)to, hub_address_len(to));
	if ((rc != 0) && (errno != EINPROGRESS))
	{
		hub_close(s);
		return NULL;
	}
	return hub_stream_new(s, rc != 0);
}

/* Where this device can be reached: said to the other helper only, through the seal. */
static int offer_make(program* p, hubOffer* offer)
{
	own_port_take(p, 0);
	memset(offer, 0, sizeof(*offer));
	offer->tcp = p->stream != NULL;
	for (int tcp = 0; tcp < 2; tcp++)
	{
		struct sockaddr_storage open = p->seenAt;
		if (tcp && !p->tcpPort)
			break;
		/* first what somebody has made sure of: a port they opened, an address they were given */
		if (p->knownAs.ss_family != 0)
			(void)hub_offer_add(offer, &p->knownAs, tcp);
		if (p->ownPort && (open.ss_family != 0))
		{
			port_set(&open, p->ownPort);
			(void)hub_offer_add(offer, &open, tcp);
		}
		/* What the hub sees is what a router has made of our port. Of the TCP port it sees that
		 * only when our line to it comes from there; else it is a guess: most home routers keep it.
		 */
		struct sockaddr_storage seen = p->seenAt;
		if (tcp && !p->stream && (seen.ss_family != 0))
			port_set(&seen, p->tcpPort);
		if ((seen.ss_family != 0) && (tcp ? !p->stream || p->tcpSeen : !p->stream))
			(void)hub_offer_add(offer, &seen, tcp);
		hub_offer_own(offer, tcp ? p->tcpPort : port_of(&p->local), tcp);
	}
	return RAND_bytes(offer->secret, sizeof(offer->secret)) == 1 ? 0 : -1;
}

static int offer_send(deviceTcp* t, const hubOffer* offer)
{
	char text[HUB_OFFER_TEXT];
	const size_t len = hub_offer_write(offer, text, sizeof(text));
	const int rc = len > 0 ? hub_seal_write(t->seal, (const uint8_t*)text, len) : -1;
	OPENSSL_cleanse(text, sizeof(text));
	return rc;
}

/* a place for one more; @return its index, or -1: this device has enough, or all are taken */
static int direct_place(const program* p, const char* key)
{
	int found = -1;
	int same = 0;
	for (int x = 0; x < (p->role == HUB_APP ? 1 : DIRECTS); x++)
	{
		if (!p->directs[x].way)
			found = found < 0 ? x : found;
		else if (strcmp(p->directs[x].key, key) == 0)
			same++;
	}
	return same < APP_LINES ? found : -1;
}

/* The other's offer is here. @return the direct line that is tried now (1...), or 0 */
static int direct_new(program* p, const char* key, const hubOffer* mine, const hubOffer* theirs)
{
	const uint64_t now = hub_now();
	const int x = direct_place(p, key);
	hubDirectCalls calls;
	if (x < 0)
		return 0;
	direct_calls_on(p, &calls);
	deviceDirect* d = &p->directs[x];
	*d = (deviceDirect){ .since = now };
	memcpy(d->key, key, sizeof(d->key));
	(void)snprintf(d->label, sizeof(d->label), "%s", p->role == HUB_APP ? LABEL(p) : "a device");
	for (size_t y = 0; (p->role == HUB_COMPUTER) && (y < NAMED); y++)
	{
		if (strcmp(p->named[y], key) == 0)
			memcpy(d->label, p->label[y], sizeof(d->label));
	}
	d->way = hub_direct_new(p->directTls, &calls, key, mine, theirs,
	                        (const struct sockaddr*)&p->local, p->localLen, p->queueLimit, now);
	return d->way ? x + 1 : 0;
}

/* It speaks to the other helper about a direct line:
 *
 *   app: its offer    computer: its offer    app: "go"
 *
 * The app begins half a round trip after its "go", the computer when it comes: at the same moment.
 * @return 0, or -1: the talk is over */
static int offer_talk(deviceTcp* t)
{
	program* p = t->p;
	const uint64_t now = hub_now();
	const char* key = hub_seal_fingerprint(t->seal);
	char text[HUB_OFFER_TEXT];
	hubOffer mine;
	hubOffer theirs;
	if (t->outLen >= sizeof(text))
		return -1;
	if (t->outLen > 0)
		memcpy(text, t->out, t->outLen);
	text[t->outLen] = '\0';
	if (t->direct > 0)
	{
		if (strcmp(text, "go\n") == 0)
		{
			hub_direct_start(p->directs[t->direct - 1].way, now);
			t->direct = 0;
			return -1; /* all is said */
		}
		return t->outLen < 3 ? 0 : -1;
	}
	if ((t->outLen < 4) || (strcmp(&text[t->outLen - 4], "end\n") != 0))
		return 0;
	t->outLen = 0;
	if (hub_offer_read(&theirs, text) != 0)
		return -1;
	if (p->role == HUB_APP)
	{
		const int direct = direct_new(p, key, &p->mineOffer, &theirs);
		if (direct == 0)
			return -1;
		(void)hub_seal_write(t->seal, (const uint8_t*)"go\n", 3);
		hub_direct_start(p->directs[direct - 1].way, now + (now - t->since) / 2);
		return 0; /* the computer's helper ends it, so that the hub doesn't count it */
	}
	if (offer_make(p, &mine) != 0)
		return -1;
	t->direct = direct_new(p, key, &mine, &theirs);
	return (t->direct > 0) && (offer_send(t, &mine) == 0) ? 0 : -1;
}

/* An app's helper, before it says "ready": is there a way without the hub? */
static void offer_begin(program* p, uint64_t now)
{
	const int64_t pipe = now < p->noDirect ? -1 : hub_line_pipe_open(p->line);
	p->offer = OFFER_RUNS;
	if ((pipe >= 0) && tcp_new(p, -1, p->line, pipe, TCP_OFFERS))
		return;
	if (pipe >= 0)
		hub_line_pipe_end(p->line, pipe, HUB_PIPE_BROKEN);
	p->offer = OFFER_OVER;
}

static void direct_end(program* p, size_t x, const char* why, uint64_t now)
{
	deviceDirect* d = &p->directs[x];
	hubLine* line = hub_direct_line(d->way);
	const int open = d->open;
	if (open)
	{
		const member m = { .line = line };
		say("%s: %s", d->label, why);
		hub_numbers(&m);
	}
	for (size_t y = 0; y < HUB_PIPES; y++)
	{
		deviceTcp* t = &p->tcp[y];
		if (t->used && line && (t->line == line))
			tcp_break(t);
		else if (t->used && (t->direct == (int)x + 1))
			t->direct = 0;
	}
	for (size_t y = 0; (p->role == HUB_COMPUTER) && (y < DEVICE_FLOWS); y++)
	{
		if (p->mine[y].used && (p->mine[y].direct == (int)x + 1))
			device_flow_end(&p->mine[y]);
	}
	if (open && (p->role == HUB_APP))
	{
		p->ready = p->decided = p->offer = p->shut = 0; /* the way is chosen anew */
		if (now - d->since < DIRECT_SHORT)
			p->noDirect = now + DIRECT_AGAIN;
	}
	else if (p->role == HUB_APP)
		p->offer = OFFER_OVER;
	hub_direct_free(d->way, now);
	*d = (deviceDirect){ 0 };
}

/* @return when something is due next */
static uint64_t directs_service(program* p, uint64_t now, uint64_t due)
{
	int tried = 0;
	for (size_t x = 0; x < DIRECTS; x++)
	{
		deviceDirect* d = &p->directs[x];
		if (!d->way)
			continue;
		const hubDirectState state = hub_direct_service(d->way, now);
		/* the road between the two is gone, and the hub is still there */
		const int silent = d->open && (p->role == HUB_APP) && p->line && (now - p->heard < QUIET) &&
		                   (now - hub_direct_heard(d->way) > QUIET);
		if ((state == HUB_DIRECT_OVER) || silent)
		{
			direct_end(p, x, "the direct line has ended", now);
			if (p->role == HUB_APP)
				due = now;
			continue;
		}
		if ((state == HUB_DIRECT_OPEN) && !d->open)
		{
			d->open = 1;
			d->since = now;
			p->decided = 1;
			if (p->role == HUB_COMPUTER)
				say("%s: connected directly, over %s", d->label,
				    hub_direct_is_tcp(d->way) ? "TCP" : "UDP");
			if ((p->role == HUB_COMPUTER) && (p->serverThere < 0))
				(void)hub_line_text(hub_direct_line(d->way), "closed");
			due = now;
		}
		const uint64_t next = hub_direct_due(d->way);
		due = next < due ? next : due;
		tried |= !d->open;
	}
	own_listen(p, tried);
	return due;
}

/* The computer's key is known: now the way, then "ready". */
static void device_ready(program* p, uint64_t now)
{
	if (!p->hubReady || !p->proved || p->ready)
		return;
	if (!p->decided && (p->offer == OFFER_NONE))
		offer_begin(p, now);
	if (!p->decided && !p->directs[0].way && (p->offer == OFFER_OVER))
		p->decided = 1;
	if (!p->decided)
		return;
	p->ready = 1;
	if (direct_open(p))
		say("connected directly, over %s", hub_direct_is_tcp(p->directs[0].way) ? "TCP" : "UDP");
	else
		say("connected through the hub, over %s", p->stream ? "TCP" : "UDP");
	if (windowed)
		(void)printf(WINDOW "ready %s\n", direct_open(p) ? "direct" : "hub");
	say("the hub says: ready");
}

/* A connection in which a password can follow. Through the hub it is counted there as well; over a
 * direct line only here, so here is the limit. @return 0, or -1: too many */
static int tcp_count(deviceTcp* t)
{
	program* p = t->p;
	const uint64_t now = hub_now();
	const char* key = hub_seal_fingerprint(t->seal);
	for (size_t x = 0; x < DIRECTS; x++)
	{
		deviceDirect* d = &p->directs[x];
		if (!d->open || (hub_direct_line(d->way) != t->line))
			continue;
		const uint64_t wait = tries_wait(&p->limit, key, d->waits, now);
		if (strcmp(d->key, key) != 0)
			return -1;
		if (wait == 0)
			break;
		tries_over(t->line, d->label, &d->waits, wait, now);
		return -1;
	}
	hub_limit_count(&p->limit, key, now);
	t->counted = 1;
	return 0;
}

/* both have shown their keys. @return 0, or -1: not with this one */
static int tcp_greeted(deviceTcp* t)
{
	program* p = t->p;
	const char* key = hub_seal_fingerprint(t->seal);
	t->greeted = 1;
	if (p->role == HUB_COMPUTER)
	{
		t->offers = hub_seal_ways(t->seal);
		if (t->offers)
			return t->line == p->line ? 0 : -1;
		if (hub_seal_asked(t->seal)) /* it only asked for the key and has it now: it ends here */
			return -1;
		return tcp_count(t) == 0 ? tcp_connect(t) : -1;
	}
	if (t->asks)
	{
		key_shown(p, key);
		return 0; /* the computer's helper ends it, so that the hub doesn't count it */
	}
	if (strcmp(p->known, key) != 0)
		return -1;
	if (!t->offers)
		return 0;
	t->since = hub_now(); /* the answer's way is measured */
	return (offer_make(p, &p->mineOffer) == 0) ? offer_send(t, &p->mineOffer) : -1;
}

static void device_pipe(program* p, hubLine* line, int64_t pipe, const uint8_t* data, size_t len,
                        int end)
{
	deviceTcp* t = NULL;
	for (size_t x = 0; x < HUB_PIPES; x++)
	{
		if (p->tcp[x].used && (p->tcp[x].line == line) && (p->tcp[x].pipe == pipe))
			t = &p->tcp[x];
	}
	if (!t && (p->role == HUB_COMPUTER))
		t = tcp_new(p, -1, line, pipe, TCP_SESSION);
	if (!t)
	{
		hub_line_pipe_end(line, pipe, HUB_PIPE_UNTAKEN);
		return;
	}
	t->owed += len;
	const hubSealState state = len > 0 ? hub_seal_read(t->seal, data, len) : HUB_SEAL_OK;
	/* an end that the other helper has not sealed may be anybody's */
	if ((state == HUB_SEAL_BROKEN) || (t->endIn < 0) ||
	    (end && (state != HUB_SEAL_END) && !t->endIn))
	{
		tcp_break(t);
		return;
	}
	if (state == HUB_SEAL_END)
		t->endIn = 1;
	if (hub_seal_open(t->seal) && !t->greeted && (tcp_greeted(t) != 0))
	{
		tcp_break(t);
		return;
	}
	if (t->offers)
	{
		if (t->greeted && (offer_talk(t) != 0))
			tcp_break(t);
		return;
	}
	tcp_flush(t);
}

static void device_pipe_gone(program* p, const hubLine* line, int64_t pipe, int broken)
{
	for (size_t x = 0; x < HUB_PIPES; x++)
	{
		deviceTcp* t = &p->tcp[x];
		if (!t->used || (t->line != line) || (t->pipe != pipe))
			continue;
		t->pipe = -1;
		if (broken)
			tcp_break(t);
		else
			tcp_flush(t);
	}
}

static void tcp_accept(program* p)
{
	const int s = hub_door_accept(p->door, p->doorOpen);
	if (s < 0)
		return;
	(void)hub_set(s, IPPROTO_TCP, TCP_NODELAY, 1);
	if (!tcp_new(p, s, NULL, -1, TCP_SESSION))
		hub_close(s);
}

/* The app sends the first byte. One that closes without it only asked whether the server is there:
 * that stays on this computer and is no new connection. */
static void tcp_first(deviceTcp* t)
{
	program* p = t->p;
	uint8_t byte = 0;
	const ssize_t n = hub_peek(t->sock, &byte, sizeof(byte));
	if ((n < 0) && ((errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR)))
		return;
	t->line = n > 0 ? app_line(p) : NULL;
	if (t->line)
		t->pipe = hub_line_pipe_open(t->line);
	t->silent = 0;
	if ((t->pipe < 0) || (tcp_seal(t) != 0))
		tcp_break(t);
}

/* the socket has something, or takes something */
static void tcp_serve(deviceTcp* t)
{
	if (t->silent)
	{
		tcp_first(t);
		return;
	}
	if (t->connecting)
	{
		const int error = hub_result(t->sock);
		if (error != 0)
		{
			say("the desktop server doesn't answer: %s", strerror(error));
			server_doubt(t->p);
			tcp_break(t);
			return;
		}
		t->connecting = 0;
		t->taken = 1;
	}
	for (int x = 0; (x < 4) && t->greeted && !t->endOut && (t->pipe >= 0) &&
	                (hub_line_pipe_waits(t->line, t->pipe) < TCP_WAIT);
	     x++)
	{
		uint8_t data[TCP_CHUNK];
		const ssize_t n = hub_receive(t->sock, data, sizeof(data));
		if ((n < 0) && ((errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR)))
			break;
		if ((n <= 0) && (t->p->role == HUB_COMPUTER))
			server_doubt(t->p); /* the session ended, or the whole server */
		if (n == 0)
		{
			hub_seal_end(t->seal);
			(void)hub_line_pipe_write(t->line, t->pipe, NULL, 0, 1);
			t->endOut = 1;
			break;
		}
		const int rc = n > 0 ? hub_seal_write(t->seal, data, (size_t)n) : -1;
		OPENSSL_cleanse(data, n > 0 ? (size_t)n : 0);
		if (rc != 0)
		{
			tcp_break(t);
			return;
		}
	}
	tcp_flush(t);
}

/* what to wait for at this socket; 0: nothing now */
static short tcp_events(const deviceTcp* t)
{
	if (!t->used || (t->sock < 0))
		return 0;
	if (t->silent)
		return POLLIN;
	if (t->connecting)
		return POLLOUT;
	short events = t->outLen > 0 ? POLLOUT : 0;
	if (t->greeted && !t->endOut && (t->pipe >= 0) &&
	    (hub_line_pipe_waits(t->line, t->pipe) < TCP_WAIT))
		events |= POLLIN;
	return events;
}

/* An app that lost its session asks whether the server is there by connecting to it, and logs in
 * when somebody takes the connection. So this door is open only while the computer can be reached.
 * The port stays taken meanwhile, or another program here could get the app's password. */
static void door_set(program* p, int open)
{
	if ((p->door < 0) || (p->doorOpen == open))
		return;
	if (hub_door_set(&p->door, open) != 0)
	{
		if (!p->doorFailed)
			say("the app's TCP port: %s", strerror(errno));
		p->doorFailed = 1;
		return;
	}
	p->doorFailed = 0;
	p->doorOpen = open;
}

/* can the app reach the computer's desktop server now? */
static int door_may(const program* p, uint64_t now)
{
	if (now < p->waits)
		return 0;
	if (direct_open(p))
		return !p->shut && (now - hub_direct_heard(p->directs[0].way) < QUIET);
	return p->line && p->welcome && p->ready && (now - p->heard < QUIET);
}

#define NOT_KNOWN                                                                                  \
	"This hub no longer knows this device. Ask whoever runs the hub for a new code, then run: %s " \
	"join <hub> <code>"

static void attempt_end(attempt* a, uint64_t now)
{
	if (a->line)
		hub_line_close(a->line, now);
	hub_line_free(a->line);
	hub_stream_free(a->stream);
	*a = (attempt){ 0 };
}

/* The line is over, or none came up.
 * @param refused the hub did not take our key */
static void device_line_end(program* p, int refused, uint64_t now)
{
	const member m = { .line = p->line };
	if (p->line)
	{
		refused |= hub_line_refused(p->line);
		hub_numbers(&m);
	}
	refused |= p->removed;
	for (size_t x = 0; x < 2; x++)
		attempt_end(&p->tries[x], now);
	const uint64_t again = refused ? AGAIN_REFUSED : p->full ? AGAIN_FULL : AGAIN;
	if (p->once && refused)
	{
		endWhy = strncmp(p->once, "join ", 5) == 0 ? "code" : "removed";
		if (strncmp(p->once, "join ", 5) == 0)
			(void)fprintf(stderr, "The hub has no open code: ask for a new one (hub invite).\n");
		else
			(void)fprintf(stderr, NOT_KNOWN "\n", p->ours);
		stop = 1;
	}
	else if (refused)
		say(NOT_KNOWN, p->ours);
	if (p->full && (p->role == HUB_COMPUTER))
		say("this computer is connected to the hub already, by another helper with its key");
	else if (p->full)
	{
		(void)fprintf(stderr, "Four desktops are open through this hub, and that is the most in "
		                      "this version. Close one of them first.\n");
		/* one that was in already lost its line, not its place: it may wait for it */
		if (!p->wasIn)
		{
			endWhy = "full";
			p->result = 1;
			stop = 1;
		}
	}
	if (!p->once && !stop)
		say("the line has ended, a new one in %llu s", (unsigned long long)(again / SEC));
	if (p->pileMax > 0)
		say("the most that ever waited for one TCP connection here: %zu bytes", p->pileMax);
	for (size_t x = 0; x < HUB_PIPES; x++)
	{
		if (p->tcp[x].used && (p->tcp[x].line ? p->tcp[x].line == p->line : !direct_open(p)))
			tcp_break(&p->tcp[x]);
	}
	/* a device that was taken out has no way any more; else the direct lines don't need the hub */
	for (size_t x = 0; x < DIRECTS; x++)
	{
		if (p->directs[x].way && (refused || !p->directs[x].open))
			direct_end(p, x, "the direct line has ended", now);
	}
	hub_line_free(p->line);
	hub_stream_free(p->stream);
	p->line = NULL;
	p->stream = NULL;
	p->ready = p->hubReady = p->proved = p->offer = p->asked = 0;
	p->decided = direct_open(p);
	memset(&p->seenAt, 0, sizeof(p->seenAt));
	door_set(p, door_may(p, now));
	p->again = now + again;
}

/* ------------------------------------------------------------------------------------------ */
/* both                                                                                       */
/* ------------------------------------------------------------------------------------------ */

static ssize_t road_receive(program* p, uint8_t* data, size_t size, struct sockaddr_storage* from,
                            socklen_t* fromLen)
{
	if (p->role == HUB_NONE)
		return hub_place_receive(p->road, data, size, from, fromLen, &p->place);
	const ssize_t n = hub_receive_from(p->road, data, size, from, fromLen);
	if (n < 0)
		return n;
	hub_address_plain(from);
	*fromLen = hub_address_len(from);
	return n;
}

/* A device's road is one socket for IPv4 and IPv6, where this computer has both. */
static void road_send(const program* p, const struct sockaddr* to, socklen_t toLen,
                      const uint8_t* data, size_t len)
{
	struct sockaddr_in6 six = { .sin6_family = AF_INET6 };
	if ((to->sa_family == AF_INET) && (p->local.ss_family == AF_INET6))
	{
		const struct sockaddr_in* four = (const struct sockaddr_in*)to;
		six.sin6_port = four->sin_port;
		six.sin6_addr.s6_addr[10] = six.sin6_addr.s6_addr[11] = 0xff;
		memcpy(&six.sin6_addr.s6_addr[12], &four->sin_addr, sizeof(four->sin_addr));
		to = (const struct sockaddr*)&six;
		toLen = sizeof(six);
	}
	/* a packet the network doesn't take is a lost packet: QUIC deals with it */
	(void)hub_send_to(p->road, data, len, to, toLen);
}

static void on_send(void* user, hubLine* line, const struct sockaddr* to, socklen_t toLen,
                    const uint8_t* data, size_t len)
{
	program* p = user;
	const int x = p->role == HUB_NONE ? hub_index(p, line) : -1;
	hubStream* stream = x >= 0                               ? p->members[x].stream
	                    : line && (line == p->line)          ? p->stream
	                    : line && (line == p->tries[1].line) ? p->tries[1].stream
	                                                         : NULL;
	if (stream)
	{
		(void)hub_stream_send(stream, data, len); /* one that is over: said when it is read */
		return;
	}
	if (p->role != HUB_NONE)
	{
		road_send(p, to, toLen, data, len);
		return;
	}
	/* a packet the network doesn't take is a lost packet: QUIC deals with it */
	hub_place_send(p->road, data, len, to, toLen, x >= 0 ? &p->members[x].place : &p->place);
}

/* the direct line that this is (1...), or 0: the one to the hub */
static int direct_of(const program* p, const hubLine* line)
{
	for (int x = 0; x < DIRECTS; x++)
	{
		if (p->directs[x].way && (hub_direct_line(p->directs[x].way) == line))
			return x + 1;
	}
	return 0;
}

static void on_packet(void* user, hubLine* line, uint32_t flow, const uint8_t* data, size_t len)
{
	program* p = user;
	if (p->role != HUB_NONE)
		device_packet(p, direct_of(p, line), flow, data, len);
	else if (hub_index(p, line) >= 0)
		hub_packet(p, hub_index(p, line), flow, data, len);
}

static void on_text(void* user, hubLine* line, const char* text)
{
	program* p = user;
	if ((p->role != HUB_NONE) && direct_of(p, line))
		direct_text(p, text);
	else if (p->role != HUB_NONE)
		device_text(p, text);
	else if (hub_index(p, line) >= 0)
		hub_text(p, hub_index(p, line), text);
}

static void on_pipe(void* user, hubLine* line, int64_t pipe, const uint8_t* data, size_t len,
                    int end)
{
	program* p = user;
	if (p->role != HUB_NONE)
		device_pipe(p, line, pipe, data, len, end);
	else if (hub_index(p, line) >= 0)
		hub_pipe(p, hub_index(p, line), pipe, data, len, end);
}

static void on_pipe_sent(void* user, hubLine* line, int64_t pipe, size_t len)
{
	program* p = user;
	if ((p->role == HUB_NONE) && (hub_index(p, line) >= 0))
		hub_pipe_sent(p, hub_index(p, line), pipe, len);
}

static void on_pipe_gone(void* user, hubLine* line, int64_t pipe, int broken)
{
	program* p = user;
	if (p->role != HUB_NONE)
		device_pipe_gone(p, line, pipe, broken);
	else if (hub_index(p, line) >= 0)
		hub_pipe_gone(p, hub_index(p, line), pipe, broken);
}

static void direct_calls_on(program* p, hubDirectCalls* calls)
{
	*calls = (hubDirectCalls){ .line = { .user = p,
		                                 .send = on_send,
		                                 .packet = on_packet,
		                                 .text = on_text,
		                                 .pipe = on_pipe,
		                                 .pipe_sent = on_pipe_sent,
		                                 .pipe_gone = on_pipe_gone },
		                       .dial = direct_dial };
}

/* may one more line come from there? */
static int hub_room(const program* p, const struct sockaddr* from)
{
	hubWaiting waiting = { 0 };
	for (int x = 0; x < LINES; x++)
	{
		const member* m = &p->members[x];
		if (!m->line || m->hello)
			continue;
		const int listed = hub_line_open(m->line) &&
		                   hub_devices_key(&p->devices, hub_line_fingerprint(m->line)) != NULL;
		hub_waiting_add(&waiting, (const struct sockaddr*)&m->from, listed, from);
	}
	for (size_t x = 0; x < HUB_WAITING; x++)
	{
		if (p->fresh[x].stream)
			hub_waiting_add(&waiting, (const struct sockaddr*)&p->fresh[x].from, 0, from);
	}
	return hub_waiting_room(&waiting);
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
		/* a line on TCP stays there */
		if (m->stream || !hub_line_owns(m->line, data, len))
			continue;
		m->heard = now;
		m->place = p->place;
		if (hub_line_read(m->line, (const struct sockaddr*)from, fromLen, data, len, now) != 0)
			hub_drop(p, x, "gone");
		return;
	}
	if ((empty < 0) || !hub_room(p, (const struct sockaddr*)from))
		return;
	hubLine* line = hub_line_accept(
	    p->tls, calls, p->secret, sizeof(p->secret), (const struct sockaddr*)&p->local, p->localLen,
	    (const struct sockaddr*)from, fromLen, data, len, p->queueLimit, now);
	if (!line)
		return;
	p->members[empty] = (member){
		.line = line, .from = *from, .place = p->place, .target = -1, .since = now, .heard = now
	};
	if (hub_line_read(line, (const struct sockaddr*)from, fromLen, data, len, now) != 0)
		hub_drop(p, empty, "gone");
}

/* somebody at our TCP port: they have shown that their address is theirs, no more */
static void road_accept(program* p)
{
	for (int x = 0; x < BATCH; x++)
	{
		struct sockaddr_storage from = { 0 };
		socklen_t fromLen = sizeof(from);
		size_t y = 0;
		const int s = hub_accept(p->listen, &from, &fromLen);
		if (s < 0)
			return;
		while ((y < HUB_WAITING) && p->fresh[y].stream)
			y++;
		if ((y == HUB_WAITING) || !hub_room(p, (const struct sockaddr*)&from))
		{
			hub_close(s);
			continue;
		}
		(void)hub_set(s, IPPROTO_TCP, TCP_NODELAY, 1);
		p->fresh[y] =
		    (newcomer){ .stream = hub_stream_new(s, 0), .from = from, .since = hub_now() };
	}
}

/* what came in a member's TCP connection */
static void hub_member_read(program* p, int x)
{
	member* m = &p->members[x];
	const uint64_t now = hub_now();
	const int rc = hub_stream_fill(m->stream);
	const uint8_t* data = NULL;
	size_t len = 0;
	while ((data = hub_stream_next(m->stream, &len)))
	{
		m->heard = now;
		if (hub_line_read(m->line, (const struct sockaddr*)&m->from, hub_address_len(&m->from),
		                  data, len, now) == 0)
			continue;
		hub_drop(p, x, "gone");
		return;
	}
	if ((rc < 0) || (len > 0))
		hub_drop(p, x, "gone");
}

/* The first packet must open a line, or the connection ends without a word. */
static void hub_fresh_read(program* p, const hubCalls* calls, newcomer* f)
{
	const uint64_t now = hub_now();
	const int rc = hub_stream_fill(f->stream);
	size_t len = 0;
	const uint8_t* data = hub_stream_next(f->stream, &len);
	if (!data && (rc >= 0) && (len == 0))
		return;
	for (int x = 0; data && (x < LINES); x++)
	{
		member* m = &p->members[x];
		if (m->line)
			continue;
		hubLine* line = hub_line_accept(p->tls, calls, NULL, 0, (const struct sockaddr*)&p->local,
		                                p->localLen, (const struct sockaddr*)&f->from,
		                                hub_address_len(&f->from), data, len, p->queueLimit, now);
		if (!line)
			break;
		*m = (member){ .line = line,
			           .stream = f->stream,
			           .from = f->from,
			           .target = -1,
			           .since = now,
			           .heard = now };
		*f = (newcomer){ 0 };
		if (hub_line_read(line, (const struct sockaddr*)&m->from, hub_address_len(&m->from), data,
		                  len, now) != 0)
			hub_drop(p, x, "gone");
		else
			hub_member_read(p, x); /* what came with it */
		return;
	}
	hub_stream_free(f->stream);
	*f = (newcomer){ 0 };
}

/* The same at a device: the first packet must show the secret of a direct line that is tried. */
static void device_fresh_read(program* p, newcomer* f)
{
	const uint64_t now = hub_now();
	const int rc = hub_stream_fill(f->stream);
	size_t len = 0;
	const uint8_t* data = hub_stream_next(f->stream, &len);
	if (!data && (rc >= 0) && (len == 0))
		return;
	hub_address_plain(&f->from);
	for (size_t x = 0; data && (x < DIRECTS); x++)
	{
		if (p->directs[x].way &&
		    hub_direct_called(p->directs[x].way, f->stream, &f->from, data, len, now))
		{
			hub_direct_socket(p->directs[x].way, f->stream->sock, now); /* what came with it */
			*f = (newcomer){ 0 };
			return;
		}
	}
	hub_stream_free(f->stream);
	*f = (newcomer){ 0 };
}

/* what came in this device's TCP connection to the hub */
static void device_stream_read(program* p, hubLine* line, hubStream* stream)
{
	const uint64_t now = hub_now();
	const int rc = hub_stream_fill(stream);
	const uint8_t* data = NULL;
	size_t len = 0;
	int over = 0;
	while (!over && (data = hub_stream_next(stream, &len)))
	{
		p->heard = now;
		over = hub_line_read(line, (const struct sockaddr*)&p->hubAddr, p->hubAddrLen, data, len,
		                     now) != 0;
	}
	if (!over && (rc >= 0) && (len == 0))
		return;
	if (line == p->line)
		device_line_end(p, 0, now);
	else if (!over) /* else service() finds out, and why */
		attempt_end(&p->tries[1], now);
}

static void read_road(program* p, const hubCalls* calls)
{
	uint8_t data[65536];
	for (int x = 0; x < BATCH; x++)
	{
		struct sockaddr_storage from;
		socklen_t fromLen = 0;
		const ssize_t n = road_receive(p, data, sizeof(data), &from, &fromLen);
		if (n < 0)
		{
			if ((errno == EAGAIN) || (errno == EWOULDBLOCK))
				return;
			continue; /* an error for a packet sent earlier */
		}
		const uint64_t now = hub_now();
		if (p->role == HUB_NONE)
			hub_road(p, calls, &from, fromLen, data, (size_t)n, now);
		else if (hub_address_same(&from, &p->hubAddr))
		{
			hubLine* line = p->line && !p->stream ? p->line : p->tries[0].line;
			if (!line || !hub_line_owns(line, data, (size_t)n))
				continue;
			p->heard = now;
			if ((hub_line_read(line, (const struct sockaddr*)&from, fromLen, data, (size_t)n,
			                   now) != 0) &&
			    (line == p->line))
				device_line_end(p, 0, now);
		}
		else
		{
			/* anybody else gets no answer */
			size_t x = 0;
			while ((x < DIRECTS) &&
			       (!p->directs[x].way ||
			        !hub_direct_packet(p->directs[x].way, &from, data, (size_t)n, now)))
				x++;
		}
	}
}

static void read_inside(program* p, deviceFlow* f)
{
	uint8_t data[65536];
	for (int x = 0; x < BATCH; x++)
	{
		struct sockaddr_storage from;
		socklen_t fromLen = 0;
		const ssize_t n =
		    hub_receive_from(f ? f->sock : p->inside, data, sizeof(data), &from, &fromLen);
		if (n < 0)
		{
			if ((errno == EAGAIN) || (errno == EWOULDBLOCK))
				return;
			if (f && (errno == ECONNREFUSED))
				server_doubt(p);
			continue;
		}
		const uint64_t now = hub_now();
		if (!f)
			device_from_app(p, &from, fromLen, data, (size_t)n, now);
		else
		{
			hubLine* line = f->direct ? hub_direct_line(p->directs[f->direct - 1].way) : p->line;
			if (!line)
				continue;
			f->last = now;
			hub_seen_server(&f->seen, data, (size_t)n);
			(void)hub_line_packet(line, f->number, data, (size_t)n, now);
		}
	}
}

static int device_try_udp(program* p, const hubCalls* calls, uint64_t now)
{
	p->tries[0].line =
	    hub_line_connect(p->tls, calls, (const struct sockaddr*)&p->local, p->localLen,
	                     (const struct sockaddr*)&p->hubAddr, p->hubAddrLen, p->queueLimit, now);
	return p->tries[0].line ? 0 : -1;
}

static void device_try_tcp(program* p, const hubCalls* calls, uint64_t now)
{
	attempt* a = &p->tries[1];
	p->tcpTried = 1;
	int rc = -1;
	/* From the port of the direct lines: so the hub sees where a router lets the other device in
	 * (offer_make()). A new one each time: the old one may still be known to the hub's side. */
	int s = -1;
	p->tcpSeen = 0;
	if (!p->once)
	{
		own_port_take(p, p->wasIn);
		s = p->tcpPort ? own_socket(p->hubAddr.ss_family, p->tcpPort) : -1;
	}
	if (s >= 0)
	{
		rc = hub_connect(s, (const struct sockaddr*)&p->hubAddr, p->hubAddrLen);
		p->tcpSeen = (rc == 0) || (errno == EINPROGRESS);
		if (!p->tcpSeen)
			hub_close(s);
	}
	if (!p->tcpSeen)
	{
		s = tcp_socket(p->hubAddr.ss_family);
		if (s < 0)
			return;
		rc = hub_connect(s, (const struct sockaddr*)&p->hubAddr, p->hubAddrLen);
		if ((rc != 0) && (errno != EINPROGRESS))
		{
			hub_close(s);
			return;
		}
	}
	a->stream = hub_stream_new(s, rc != 0);
	if (a->stream)
		a->line = hub_line_connect(p->tls, calls, (const struct sockaddr*)&p->local, p->localLen,
		                           (const struct sockaddr*)&p->hubAddr, p->hubAddrLen,
		                           p->queueLimit, now);
	if (!a->line)
		attempt_end(a, now);
}

/* A line that came up. Its first word goes out only now: on two lines a code would be used twice.
 */
static void device_line_up(program* p, attempt* a, uint64_t now)
{
	p->line = a->line;
	p->stream = a->stream;
	*a = (attempt){ 0 };
	for (size_t x = 0; x < 2; x++)
		attempt_end(&p->tries[x], now);
	p->opened = now;
	if (p->stream && !p->once)
		say("connected to the hub over TCP: UDP gave no answer in this network");
	(void)hub_line_text(p->line, p->once              ? p->once
	                             : p->role == HUB_APP ? "hello 1 app"
	                                                  : "hello 1 computer");
}

/* No line yet. UDP first; without an answer TCP beside it, and the first that comes up stays.
 * @return when something is due next */
static uint64_t device_try(program* p, const hubCalls* calls, uint64_t now)
{
	int refused = 0;
	if (!p->tries[0].line && !p->tries[1].line)
	{
		if (now < p->again)
			return p->again;
		if (p->again > 0)
			(void)hub_address(p);
		now = hub_now();
		p->welcome = p->unfit = p->removed = p->full = p->tcpTried = 0;
		p->tried = now;
		if (device_try_udp(p, calls, now) != 0)
		{
			p->again = now + AGAIN;
			return p->again;
		}
	}
	uint64_t due = p->tcpTried ? now + SEC : p->tried + TCP_AFTER;
	for (size_t x = 0; x < 2; x++)
	{
		attempt* a = &p->tries[x];
		if (!a->line)
			continue;
		if (hub_line_service(a->line, now) != 0)
		{
			refused |= hub_line_refused(a->line);
			attempt_end(a, now);
		}
		else if (hub_line_open(a->line))
		{
			device_line_up(p, a, now);
			return now;
		}
		else if (hub_line_due(a->line) < due)
			due = hub_line_due(a->line);
	}
	if (!refused && !p->otherHub && !p->tcpTried &&
	    (!p->tries[0].line || (now - p->tried >= TCP_AFTER)))
	{
		device_try_tcp(p, calls, now);
		return now;
	}
	if (refused || (!p->tries[0].line && !p->tries[1].line))
	{
		device_line_end(p, refused, now);
		return p->again;
	}
	return due;
}

/* who came to our TCP port and doesn't say who they are must go */
static void fresh_service(program* p, uint64_t now)
{
	for (size_t x = 0; x < HUB_WAITING; x++)
	{
		newcomer* f = &p->fresh[x];
		if (f->stream && (now - f->since > GUEST_TIME))
		{
			hub_stream_free(f->stream);
			*f = (newcomer){ 0 };
		}
	}
}

/* @return when something is due next */
static uint64_t service(program* p, const hubCalls* calls)
{
	uint64_t now = hub_now();
	uint64_t due = now + SEC;
	p->more = 0;
	if (p->role == HUB_NONE)
	{
		if (now >= p->look)
		{
			hub_look(p, now);
			hub_door(p, now);
			p->news = 1; /* silence is no event */
		}
		if (p->news)
			hub_tell(p);
		for (int x = 0; x < LINES; x++)
		{
			member* m = &p->members[x];
			if (!m->line)
				continue;
			if (hub_line_service(m->line, now) != 0)
				hub_drop(p, x, "gone");
			else if (!m->hello && ((m->words > 1) || (now - m->since > GUEST_TIME)))
			{
				hub_line_close(m->line, now);
				hub_drop(p, x, "gone");
			}
			else if (hub_line_due(m->line) < due)
				due = hub_line_due(m->line);
			if (m->line)
				hub_why(m);
			if (m->line && m->where)
				hub_where(m);
		}
		fresh_service(p, now);
		for (int x = 1; x <= FLOWS; x++)
		{
			if (p->flows[x].used && (now - p->flows[x].last > FLOW_IDLE))
				p->flows[x].used = 0;
		}
		return p->more ? now : due;
	}

	if ((p->role == HUB_COMPUTER) && !p->once)
		server_ask(p, now);
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
	{
		if (p->mine[x].used && (now > p->mine[x].last) && (now - p->mine[x].last > FLOW_IDLE))
			device_flow_end(&p->mine[x]);
	}
	for (size_t x = 0; x < HUB_PIPES; x++)
	{
		const deviceTcp* t = &p->tcp[x];
		if (t->used && (!t->greeted || t->asks || t->offers) && (now > t->since) &&
		    (now - t->since > ((p->role == HUB_APP) && t->offers ? OFFER_TIME : TCP_SETUP)))
			tcp_break(&p->tcp[x]);
	}
	due = directs_service(p, now, due);
	fresh_service(p, now);
	if (!p->line)
	{
		const uint64_t next = device_try(p, calls, now);
		if (!p->line)
		{
			door_set(p, door_may(p, now));
			return next < due ? next : due;
		}
		now = hub_now();
	}
	if (p->role == HUB_APP)
	{
		key_ask(p, now);
		device_ready(p, now);
	}
	const int over = hub_line_service(p->line, now) != 0;
	if (over || p->removed || p->full)
	{
		if (!over)
			hub_line_close(p->line, now);
		device_line_end(p, 0, now);
		return p->again;
	}
	door_set(p, door_may(p, now));
	if ((p->waits > now) && (p->waits < due))
		due = p->waits;
	if (!p->unfit && (now - p->opened > FIT_TIME) && !hub_line_fits(p->line))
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

/* what a socket is, and whose */
typedef enum
{
	AT_ROAD,
	AT_INSIDE,
	AT_FLOW,
	AT_ANSWER,
	AT_PARENT,
	AT_DOOR,
	AT_ASK,
	AT_TCP,
	AT_LISTEN,
	AT_MEMBER,
	AT_FRESH,
	AT_LINE,
	AT_TRY,
	AT_DIRECT
} place;

#define PLACES (9 + DEVICE_FLOWS + HUB_PIPES + LINES + HUB_WAITING + DIRECTS * HUB_DIRECT_SOCKETS)

typedef struct
{
	struct pollfd fds[PLACES];
	place what[PLACES];
	size_t index[PLACES];
	nfds_t count;
} places;

static void wait_at(places* w, int fd, short events, place what, size_t index)
{
	if (!events || (w->count == PLACES))
		return;
	w->fds[w->count] = (struct pollfd){ .fd = fd, .events = events };
	w->what[w->count] = what;
	w->index[w->count++] = index;
}

static void wait_all(program* p, places* w)
{
	w->count = 0;
	if (p->parent >= 0)
		wait_at(w, p->parent, POLLIN, AT_PARENT, 0);
	if (p->listen >= 0)
		wait_at(w, p->listen, POLLIN, AT_LISTEN, 0);
	for (size_t x = 0; x < HUB_WAITING; x++)
	{
		const hubStream* stream = p->fresh[x].stream;
		if (stream)
			wait_at(w, stream->sock, hub_stream_events(stream), AT_FRESH, x);
	}
	if (p->role == HUB_NONE)
	{
		for (size_t x = 0; x < LINES; x++)
		{
			const hubStream* stream = p->members[x].stream;
			if (stream)
				wait_at(w, stream->sock, hub_stream_events(stream), AT_MEMBER, x);
		}
	}
	else
	{
		if (p->role == HUB_APP)
			wait_at(w, p->inside, POLLIN, AT_INSIDE, 0);
		for (size_t x = 0; (p->role == HUB_COMPUTER) && (x < DEVICE_FLOWS); x++)
		{
			if (p->mine[x].used)
				wait_at(w, p->mine[x].sock, POLLIN, AT_FLOW, x);
		}
		if (p->asking)
			wait_at(w, windowed ? hub_answer_wait() : hub_keyboard_wait(), POLLIN, AT_ANSWER, 0);
		if ((p->door >= 0) && (p->doorOpen || HUB_DOOR_ASKED_CLOSED))
			wait_at(w, p->door, POLLIN, AT_DOOR, 0);
		if (p->serverAsk >= 0)
			wait_at(w, p->serverAsk, POLLOUT, AT_ASK, 0);
		for (size_t x = 0; x < HUB_PIPES; x++)
			wait_at(w, p->tcp[x].sock, tcp_events(&p->tcp[x]), AT_TCP, x);
		if (p->stream)
			wait_at(w, p->stream->sock, hub_stream_events(p->stream), AT_LINE, 0);
		if (p->tries[1].stream)
			wait_at(w, p->tries[1].stream->sock, hub_stream_events(p->tries[1].stream), AT_TRY, 0);
		for (size_t x = 0; x < DIRECTS; x++)
		{
			struct pollfd fds[HUB_DIRECT_SOCKETS];
			const size_t count =
			    p->directs[x].way ? hub_direct_poll(p->directs[x].way, fds, HUB_DIRECT_SOCKETS) : 0;
			for (size_t y = 0; y < count; y++)
				wait_at(w, fds[y].fd, fds[y].events, AT_DIRECT, x);
		}
	}
	wait_at(w, p->road, POLLIN, AT_ROAD, 0); /* the last: what waits longer elsewhere goes first */
}

/* This socket has something. What was served before it may have ended it: then there is nothing
 * more to do here. */
static void serve(program* p, const hubCalls* calls, place what, size_t x, int sock, short events)
{
	hubStream* stream = NULL;
	switch (what)
	{
		case AT_ROAD:
			read_road(p, calls);
			return;
		case AT_INSIDE:
			read_inside(p, NULL);
			return;
		case AT_FLOW:
			if (p->mine[x].used)
				read_inside(p, &p->mine[x]);
			return;
		case AT_ANSWER:
			key_answer(p);
			return;
		case AT_PARENT:
			stop = 1;
			return;
		case AT_DOOR:
			tcp_accept(p);
			return;
		case AT_ASK:
			if (p->serverAsk >= 0)
				server_answers(p);
			return;
		case AT_TCP:
			if (p->tcp[x].used)
				tcp_serve(&p->tcp[x]);
			return;
		case AT_LISTEN:
			road_accept(p);
			return;
		case AT_DIRECT:
			if (p->directs[x].way)
				hub_direct_socket(p->directs[x].way, sock, hub_now());
			return;
		case AT_MEMBER:
			stream = p->members[x].stream;
			break;
		case AT_FRESH:
			stream = p->fresh[x].stream;
			break;
		case AT_LINE:
			stream = p->stream;
			break;
		case AT_TRY:
			stream = p->tries[1].stream;
			break;
		default:
			return;
	}
	/* an error is told by reading */
	if (!stream || ((events & POLLOUT) && (hub_stream_flush(stream) == 0) &&
	                !(events & (POLLIN | POLLHUP | POLLERR))))
		return;
	if (what == AT_MEMBER)
		hub_member_read(p, (int)x);
	else if (what == AT_FRESH && (p->role != HUB_NONE))
		device_fresh_read(p, &p->fresh[x]);
	else if (what == AT_FRESH)
		hub_fresh_read(p, calls, &p->fresh[x]);
	else
		device_stream_read(p, what == AT_LINE ? p->line : p->tries[1].line, stream);
}

static void run(program* p)
{
	const hubCalls calls = { .user = p,
		                     .send = on_send,
		                     .packet = on_packet,
		                     .text = on_text,
		                     .pipe = on_pipe,
		                     .pipe_sent = on_pipe_sent,
		                     .pipe_gone = on_pipe_gone };
	static places w;
	const uint64_t start = hub_now();
	uint64_t report = start + SEC;
	while (!stop)
	{
		const uint64_t due = service(p, &calls);
		if (stop)
			break;
		if (p->once && (hub_now() - start > ONCE_TIME))
		{
			endWhy = "silent";
			(void)fprintf(stderr,
			              "The hub at %s does not answer, over UDP or TCP. Check your network. If "
			              "others can reach the hub, ask whoever runs it.\n",
			              p->hubHost);
			break;
		}
		wait_all(p, &w);
		uint64_t now = hub_now();
		const int ready = hub_os_wait(w.fds, w.count, due > now ? due - now : 0);
		if ((ready < 0) && (errno != EINTR))
			return;
		for (nfds_t x = 0; (ready > 0) && (x < w.count); x++)
		{
			if (w.fds[x].revents)
				serve(p, &calls, w.what[x], w.index[x], w.fds[x].fd, w.fds[x].revents);
		}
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
	FILE* f = hub_open(name, "r");
	if (!f)
		return -1;
	const int ok = fgets(out, (int)size, f) != NULL;
	(void)fclose(f);
	out[strcspn(out, "\n")] = '\0';
	return ok ? 0 : -1;
}

/* the hub this device has joined */
static int hub_read(program* p, const char* folder)
{
	char file[512];
	(void)snprintf(file, sizeof(file), "%s/hub", folder);
	if (read_word(file, p->hub, sizeof(p->hub)) == 0)
		return 0;
	(void)fprintf(stderr,
	              "This device has not joined a hub yet. Ask whoever runs the hub for a code, then "
	              "run: %s join <hub> <code>\n",
	              p->ours);
	return -1;
}

/* the name this computer has already, without its domain; "-" when it is no good name here */
static void host_name(char name[HUB_NAME_MAX + 1])
{
	char host[256] = "";
	(void)gethostname(host, sizeof(host) - 1);
	host[strcspn(host, ".")] = '\0';
	if (hub_name_ok(host))
		(void)snprintf(name, HUB_NAME_MAX + 1, "%.32s", host);
	else
	{
		(void)snprintf(name, HUB_NAME_MAX + 1, "-");
		(void)fprintf(stderr, "'%s', this computer's host name, is no good name in a hub.\n", host);
	}
}

/* what: kind, the name if one was given (- for none), code. Makes the device's key if it has none.
 */
static int join_prepare(program* p, const char* folder, char* const* what, int count,
                        char word[HUB_TEXT_MAX])
{
	char key[512];
	char crt[512];
	char secret[HUB_SECRET_MAX];
	char name[HUB_NAME_MAX + 1] = "-";
	const char* code = what[count - 1];
	const int host = count == 2;
	if (hub_kind(what[0]) == HUB_NONE)
		return -1;
	if (!host && (strcmp(what[1], "-") != 0))
	{
		if (!hub_name_ok(what[1]))
		{
			(void)fprintf(stderr, "%s\n", hub_join_words(HUB_NAME_BAD));
			return -1;
		}
		(void)snprintf(name, sizeof(name), "%s", what[1]);
	}
	if (hub_code_split(code, secret, p->hub) != 0)
	{
		(void)fprintf(stderr, "This is not a whole code: paste all of it.\n");
		return -1;
	}
	if (host)
		host_name(name);
	(void)snprintf(key, sizeof(key), "%s/line.key", folder);
	(void)snprintf(crt, sizeof(crt), "%s/line.crt", folder);
	if ((hub_key_read(crt, p->key) != 0) && (hub_key_make(key, crt, p->key) != 0))
	{
		(void)fprintf(stderr, "%s: no key could be made there\n", folder);
		return -1;
	}
	(void)snprintf(word, HUB_TEXT_MAX, "join 1 %s %s %s %s", what[0], name, host ? "host" : "typed",
	               secret);
	OPENSSL_cleanse(secret, sizeof(secret));
	return 0;
}

/* `list`, `leave`, `name` and `find`: the word for the hub, or NULL: that was no good */
static const char* once_word(program* p, const char* what, const char* text,
                             char word[HUB_TEXT_MAX])
{
	char id[HUB_ID];
	const int finds = strcmp(what, "find") == 0;
	if (!text)
		return what;
	if (finds && (hub_id_read(text, id) == 0))
	{
		p->target = text;
		(void)snprintf(word, HUB_TEXT_MAX, "find %s", id);
		return word;
	}
	if (!hub_name_ok(text) && (finds || (strcmp(text, "-") != 0)))
	{
		if (finds)
			(void)fprintf(stderr, "'%s' is no ID, which has nine digits, and no name.\n", text);
		else
			(void)fprintf(stderr, "%s\n", hub_join_words(HUB_NAME_BAD));
		return NULL;
	}
	p->target = text;
	(void)snprintf(word, HUB_TEXT_MAX, "%s %s", what, text);
	return word;
}

/* The computer is there. Does the name lead to another one than last time, the user decides; with
 * nobody at a keyboard it is a no. */
static int find_done(const program* p)
{
	if (strcmp(p->state, "on") == 0)
	{
		const int moved = name_moved(p);
		if (moved < 0)
			return -1;
		if (moved > 0)
		{
			char answer[16] = "";
			(void)fprintf(stderr, "Connect all the same? [y/N] ");
			if (windowed || !hub_keyboard() || !fgets(answer, sizeof(answer), stdin))
				(void)fprintf(stderr, "\n");
			if ((strcasecmp(answer, "y\n") != 0) && (strcasecmp(answer, "yes\n") != 0))
				return -1;
		}
		name_keep(p);
	}
	else if (strcmp(p->state, "closed") == 0)
	{
		endWhy = "closed";
		(void)fprintf(stderr,
		              "%s is connected to the hub, but its desktop server does not answer. On that "
		              "computer, run: uvx rdp-kit-server doctor\n",
		              LABEL(p));
	}
	else
	{
		endWhy = "off";
		(void)fprintf(stderr, "%s is not connected to the hub. Is it switched on?\n", LABEL(p));
	}
	if (windowed)
		window_computer(p->id, p->name, p->state);
	else
		(void)printf("%s %s %s\n", p->id, or_none(p->name), p->state);
	return strcmp(p->state, "on") == 0 ? 0 : -1;
}

/* `join` and `leave` have been answered with yes: keep or forget the hub's fingerprint, and the ID
 * it gave this device */
static int once_done(const program* p, const char* folder)
{
	char file[512];
	(void)snprintf(file, sizeof(file), "%s/hub", folder);
	if (strcmp(p->once, "leave") == 0)
		return remove(file);
	if (strncmp(p->once, "join ", 5) != 0)
		return 0;
	FILE* f = hub_open(file, "w");
	if (!f)
		return -1;
	const int wrote = fprintf(f, "%s\n%s\n", p->hub, p->id) > 0;
	return (fclose(f) == 0) && wrote ? 0 : -1;
}

static int invite(const char* folder, hubKind kind)
{
	char code[HUB_CODE_MAX];
	if (hub_invite(folder, kind, time(NULL), code) != 0)
	{
		(void)fprintf(stderr, "%s: no code made: no key there, or too many codes today\n", folder);
		return 1;
	}
	(void)printf("%s\n", code);
	return 0;
}

/* One link: the page, where the hub is, today's certificate and the next one, and a code. */
static int invite_web(const char* folder, const char* at, const char* page)
{
	static wtCertChain chain;
	const time_t now = time(NULL);
	char code[HUB_CODE_MAX];
	char origin[200];
	if (hub_web_origin(page, origin, sizeof(origin)) != 0)
	{
		(void)fprintf(stderr, "%s: this is no page's address (https://...)\n", page);
		return 1;
	}
	if (hub_web_certs(folder, now, &chain) != 0)
	{
		(void)fprintf(stderr, "%s/web: no certificate for browsers can be made\n", folder);
		return 1;
	}
	if (hub_web_page_add(folder, page) != 0)
	{
		(void)fprintf(stderr, "%s/web/pages: can't be written, or it has %d pages already\n",
		              folder, HUB_PAGES);
		return 1;
	}
	if (hub_invite_browser(folder, now, code) != 0)
	{
		(void)fprintf(stderr, "%s: no code could be made\n", folder);
		return 1;
	}
	(void)printf("%s#hub=%s&hash=", page, at);
	const wtCert* c = wtcerts_current(&chain, now);
	for (const wtCert* one = c; (one < &chain.c[chain.n]) && (one <= &c[1]); one++)
	{
		if (one != c)
			(void)printf(",");
		for (size_t y = 0; y < sizeof(one->hash); y++)
			(void)printf("%02x", one->hash[y]);
	}
	(void)printf("&code=%s\n", code);
	OPENSSL_cleanse(code, sizeof(code));
	wtcerts_free(&chain);
	return 0;
}

static int removes(const char* folder, const char* what)
{
	char id[HUB_ID];
	const int rc = hub_remove(folder, what);
	if (rc < 0)
		(void)fprintf(stderr, "%s: not removed\n", folder);
	else if ((rc > 0) && (hub_id_read(what, id) == 0))
		(void)fprintf(stderr, "No device has the ID %.3s %.3s %.3s.\n", id, &id[3], &id[6]);
	else if (rc > 0)
		(void)fprintf(stderr, "No device is called '%s'.\n", what);
	return rc == 0 ? 0 : 1;
}

/* at the hub itself: everybody, apps too, or one without a name could not be found to remove it */
static int everybody(const char* folder)
{
	static hubDevices devices;
	if (hub_devices_read(folder, &devices) != 0)
	{
		(void)fprintf(stderr, "%s/devices: can't be read\n", folder);
		return 1;
	}
	for (size_t x = 0; x < devices.count; x++)
	{
		const hubDevice* d = &devices.list[x];
		(void)printf("%.3s %.3s %.3s  %-32s %s\n", d->id, &d->id[3], &d->id[6], or_none(d->name),
		             hub_device_word(d));
	}
	return 0;
}

static int usage(void)
{
	(void)fprintf(
	    stderr, "freerdp-session-hub key <folder>\n"
	            "    makes this device's key and prints its fingerprint\n"
	            "freerdp-session-hub hub <folder> <address> <port>\n"
	            "    the folder holds the hub's key and its register\n"
	            "freerdp-session-hub invite <folder> <app|computer>\n"
	            "    prints a code: it lets one device in, within 10 minutes\n"
	            "freerdp-session-hub invite <folder> web <hub address:port> <page>\n"
	            "    prints a link for one browser, good once, for ten minutes\n"
	            "freerdp-session-hub devices <folder>\n"
	            "freerdp-session-hub remove <folder> <ID or name>\n"
	            "freerdp-session-hub join <folder> <hub> <port> <app|computer> [name] <code>\n"
	            "    without a name it takes this computer's host name; - is no name\n"
	            "freerdp-session-hub name <folder> <hub> <port> <new name, or ->\n"
	            "freerdp-session-hub leave <folder> <hub> <port>\n"
	            "freerdp-session-hub list <folder> <hub> <port>\n"
	            "    which computers can be reached\n"
	            "freerdp-session-hub find <folder> <hub> <port> <ID or name>\n"
	            "    prints ID, name and on, off or closed (its desktop server doesn't answer);\n"
	            "    only on is a yes\n"
	            "freerdp-session-hub app <folder> <hub> <port> <ID or name> <local port>\n"
	            "freerdp-session-hub computer <folder> <hub> <port> <desktop server> <port>\n"
	            "    the folder holds the device's key and 'hub': the hub's fingerprint\n"
	            "In front: --queue-ms <n> (a packet waits no longer, 20), --pipe-kb <n> (what a "
	            "TCP connection sends ahead, 512), --numbers (a line a second), --ours <words> "
	            "(how the user starts these commands: 'hub') and --while <pipe> (it runs only "
	            "while somebody holds the other end of that pipe)\n"
	            "--window in front: a program with a window reads the lines that begin with '! ', "
	            "and answers the question about a key on our stdin\n"
	            "As a Windows service: --service <log file> before everything else\n"
	            "For a direct line, without the hub: --port <n> (this device's port, UDP and TCP, "
	            "when one was opened for it) and --known-as <address> <port> (where the others "
	            "reach that port, when a provider gave another one)\n");
	return 2;
}

static void port_words(const char* kind)
{
	/* Windows has no words for this one */
	(void)fprintf(stderr, "the hub's %s port: %s\n", kind,
	              errno == EADDRINUSE ? "another program has it" : strerror(errno));
}

static int program_run(int argc, char* argv[])
{
	static program p;
	char key[512];
	char crt[512];
	p.ours = "hub";
	p.queueLimit = 20 * MS;
	p.pipeWindow = HUB_PIPE_WINDOW;
	p.road = p.listen = p.ownTcp = p.inside = p.door = p.serverAsk = p.parent = -1;
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
		p.mine[x].sock = -1;
	for (size_t x = 0; x < HUB_PIPES; x++)
		p.tcp[x].sock = -1;
	for (size_t x = 0; x < LINES; x++)
		p.members[x].target = -1;
	if (hub_os_start() != 0)
		return 1;

	int a = 1;
	for (; (a < argc) && (strncmp(argv[a], "--", 2) == 0); a++)
	{
		if (strcmp(argv[a], "--numbers") == 0)
			p.numbers = 1;
		else if (strcmp(argv[a], "--window") == 0)
			windowed = 1;
		else if ((strcmp(argv[a], "--ours") == 0) && (a + 1 < argc))
			p.ours = argv[++a];
		else if ((strcmp(argv[a], "--port") == 0) && (a + 1 < argc))
		{
			char* end = NULL;
			const unsigned long port = strtoul(argv[++a], &end, 10);
			if ((port < 1) || (port > 65535) || (*end != '\0'))
				return usage();
			p.ownPort = (uint16_t)port;
		}
		else if ((strcmp(argv[a], "--known-as") == 0) && (a + 2 < argc))
		{
			if (hub_address_read(argv[a + 1], argv[a + 2], &p.knownAs) != 0)
				return usage();
			a += 2;
		}
		else if ((strcmp(argv[a], "--while") == 0) && (a + 1 < argc))
		{
			p.parent = hub_parent_wait(argv[++a]);
			if (p.parent < 0)
				return usage();
		}
		else if ((strcmp(argv[a], "--queue-ms") == 0) && (a + 1 < argc))
		{
			char* end = NULL;
			const unsigned long ms = strtoul(argv[++a], &end, 10);
			if ((ms < 1) || (ms > 1000) || (*end != '\0'))
				return usage();
			p.queueLimit = ms * MS;
		}
		else if ((strcmp(argv[a], "--pipe-kb") == 0) && (a + 1 < argc))
		{
			char* end = NULL;
			const unsigned long kb = strtoul(argv[++a], &end, 10);
			if ((kb < 64) || (kb > 16384) || (*end != '\0'))
				return usage();
			p.pipeWindow = kb * 1024;
		}
		else
			return usage();
	}
	if (argc - a < 2)
		return usage();
	const char* what = argv[a];
	const char* dir = argv[a + 1];
	p.folder = dir;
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

	if ((strcmp(what, "invite") == 0) && (argc - a == 3) && (hub_kind(argv[a + 2]) != HUB_NONE))
		return invite(dir, hub_kind(argv[a + 2]));
	if ((strcmp(what, "invite") == 0) && (argc - a == 5) && (strcmp(argv[a + 2], "web") == 0))
		return invite_web(dir, argv[a + 3], argv[a + 4]);
	if ((strcmp(what, "remove") == 0) && (argc - a == 3))
		return removes(dir, argv[a + 2]);
	if ((strcmp(what, "devices") == 0) && (argc - a == 2))
		return everybody(dir);

	char word[HUB_TEXT_MAX] = "";
	struct sockaddr_storage inside = { 0 };
	socklen_t insideLen = 0;
	if ((strcmp(what, "hub") == 0) && (argc - a == 4))
	{
		if (hub_devices_read(dir, &p.devices) != 0)
		{
			(void)fprintf(stderr, "%s/devices: a line in it is not 'fingerprint kind ID name'\n",
			              dir);
			return 1;
		}
		if (address(argv[a + 2], argv[a + 3], &p.local, &p.localLen) != 0)
			return usage();
	}
	else if (((strcmp(what, "join") == 0) && ((argc - a == 6) || (argc - a == 7))) ||
	         (((strcmp(what, "leave") == 0) || (strcmp(what, "list") == 0)) && (argc - a == 4)) ||
	         (((strcmp(what, "name") == 0) || (strcmp(what, "find") == 0)) && (argc - a == 5)))
	{
		const int joins = strcmp(what, "join") == 0;
		p.role = HUB_APP;
		p.result = 1;
		p.hubHost = argv[a + 2];
		p.hubPort = argv[a + 3];
		if (joins && (hub_kind(argv[a + 4]) == HUB_NONE))
			return usage();
		if (joins ? join_prepare(&p, dir, &argv[a + 4], argc - a - 4, word) != 0
		          : hub_read(&p, dir) != 0)
			return 1;
		p.once = joins ? word : once_word(&p, what, argc - a == 5 ? argv[a + 4] : NULL, word);
		if (!p.once)
			return 1;
	}
	else if (((strcmp(what, "app") == 0) || (strcmp(what, "computer") == 0)) && (argc - a == 6))
	{
		p.role = strcmp(what, "app") == 0 ? HUB_APP : HUB_COMPUTER;
		if (hub_read(&p, dir) != 0)
			return 1;
		p.hubHost = argv[a + 2];
		p.hubPort = argv[a + 3];
		if (p.role == HUB_APP)
		{
			p.target = argv[a + 4];
			char id[HUB_ID];
			if ((!hub_name_ok(p.target) && (hub_id_read(p.target, id) != 0)) ||
			    (address("127.0.0.1", argv[a + 5], &inside, &insideLen) != 0))
				return usage();
		}
		else if (address(argv[a + 4], argv[a + 5], &p.server, &p.serverLen) != 0)
			return usage();
		const struct sockaddr_in6* six = (const struct sockaddr_in6*)&p.server;
		if ((p.role == HUB_COMPUTER) && (six->sin6_family == AF_INET6) &&
		    IN6_IS_ADDR_LOOPBACK(&six->sin6_addr))
		{
			/* there every caller is ::1, which the desktop server takes for somebody at the
			 * computer itself; see own_address() */
			(void)fprintf(stderr, "name the desktop server as 127.0.0.1, not ::1\n");
			return 1;
		}
	}
	else
		return usage();

	if (p.hubHost && (hub_address(&p) != 0))
	{
		endWhy = "silent";
		(void)fprintf(stderr, "No address was found for the hub '%s', port %s.\n", p.hubHost,
		              p.hubPort);
		return 1;
	}
	if (RAND_bytes(p.secret, sizeof(p.secret)) != 1)
		return 1;
	p.tls =
	    hub_tls_new(p.role == HUB_NONE, key, crt, p.role == HUB_NONE ? may_hub : may_device, &p);
	if (!p.tls)
	{
		(void)fprintf(stderr, "%s, %s: no key that can be used\n", key, crt);
		return 1;
	}
	if ((p.role != HUB_NONE) && !p.once)
	{
		const int isApp = p.role == HUB_APP;
		p.seal = hub_seal_tls_new(!isApp, key, crt, isApp ? may_computer : may_caller, &p);
		p.directTls = hub_direct_tls_new(!isApp, key, crt);
		if (!p.seal || !p.directTls)
		{
			(void)fprintf(stderr, "%s, %s: no key that can be used\n", key, crt);
			return 1;
		}
	}
	if (p.role == HUB_NONE)
	{
		p.seal = hub_seal_tls_new(1, key, crt, may_hub, &p);
		if (!p.seal)
		{
			(void)fprintf(stderr, "%s, %s: no key that can be used\n", key, crt);
			return 1;
		}
		hub_seal_tls_words(p.seal);
	}
	int family = p.role == HUB_NONE ? p.local.ss_family : AF_INET6;
	p.road = udp_socket(family);
	if ((p.road < 0) && (p.role != HUB_NONE))
	{
		family = AF_INET; /* a computer without IPv6 */
		p.road = udp_socket(family);
	}
	if (p.road < 0)
		return 1;
	hub_whole_packets(p.road, family);
	if (p.role == HUB_NONE)
	{
		if (family == AF_INET6)
			(void)hub_set(p.road, IPPROTO_IPV6, IPV6_V6ONLY, 0);
		if (hub_place_ask(p.road, family) != 0)
		{
			perror("the hub");
			return 1;
		}
		if (hub_port_take(p.road, (const struct sockaddr*)&p.local, p.localLen) != 0)
		{
			port_words("UDP");
			return 1;
		}
		p.listen = tcp_socket(family);
		if (family != AF_INET)
			(void)hub_set(p.listen, IPPROTO_IPV6, IPV6_V6ONLY, 0);
		if ((p.listen < 0) || (hub_port_again(p.listen, 1) != 0) ||
		    (hub_port_take(p.listen, (const struct sockaddr*)&p.local, p.localLen) != 0) ||
		    (listen(p.listen, HUB_WAITING) != 0))
		{
			port_words("TCP");
			return 1;
		}
	}
	else
	{
		/* a port of its own; the address is the system's choice */
		if (family == AF_INET6)
			(void)hub_set(p.road, IPPROTO_IPV6, IPV6_V6ONLY, 0);
		p.local.ss_family = (sa_family_t)family;
		if (!p.once)
			port_set(&p.local, p.ownPort);
		p.localLen = family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
		if ((bind(p.road, (const struct sockaddr*)&p.local, p.localLen) != 0) ||
		    (getsockname(p.road, (struct sockaddr*)&p.local, &p.localLen) != 0))
		{
			perror("a port");
			return 1;
		}
	}
	if ((p.role == HUB_APP) && !p.once)
	{
		p.inside = udp_socket(AF_INET);
		if ((p.inside < 0) || (bind(p.inside, (const struct sockaddr*)&inside, insideLen) != 0))
		{
			endWhy = "port";
			perror("the app's port");
			return 1;
		}
		p.door = hub_door_new((const struct sockaddr*)&inside, insideLen);
		if (p.door < 0)
		{
			endWhy = "port";
			perror("the app's TCP port");
			return 1;
		}
	}
	hub_os_on_stop(on_stop);
	hub_tls_pipe_window(p.tls, p.pipeWindow);
	if (p.directTls)
		hub_direct_tls_pipe_window(p.directTls, p.pipeWindow);
	if (!p.once)
		say("%s: ready, a packet waits %llu ms at most, a TCP connection sends %zu KB ahead", what,
		    (unsigned long long)(p.queueLimit / MS), p.pipeWindow / 1024);
	run(&p);

	const uint64_t now = hub_now();
	for (size_t x = 0; x < HUB_PIPES; x++)
	{
		if (p.tcp[x].used)
			tcp_break(&p.tcp[x]);
	}
	for (size_t x = 0; x < DIRECTS; x++)
		hub_direct_free(p.directs[x].way, now);
	hub_direct_tls_free(p.directTls);
	if (p.door >= 0)
		hub_close(p.door);
	if (p.serverAsk >= 0)
		hub_close(p.serverAsk);
	hub_seal_tls_free(p.seal);
	if (p.line)
		hub_line_close(p.line, now);
	hub_line_free(p.line);
	hub_stream_free(p.stream);
	for (size_t x = 0; x < 2; x++)
		attempt_end(&p.tries[x], now);
	for (int x = 0; x < LINES; x++)
	{
		if (p.members[x].line)
			hub_line_close(p.members[x].line, now);
		hub_line_free(p.members[x].line);
		hub_stream_free(p.members[x].stream);
	}
	for (size_t x = 0; x < HUB_WAITING; x++)
		hub_stream_free(p.fresh[x].stream);
	if (p.listen >= 0)
		hub_close(p.listen);
	if (p.ownTcp >= 0)
		hub_close(p.ownTcp);
	for (size_t x = 0; x < DEVICE_FLOWS; x++)
		device_flow_end(&p.mine[x]);
	if (p.inside >= 0)
		hub_close(p.inside);
	hub_close(p.road);
	hub_tls_free(p.tls);
	OPENSSL_cleanse(p.secret, sizeof(p.secret));
	if (!p.once)
	{
		say("%s: ended", what);
		return p.result;
	}
	if ((p.result == 0) && (strncmp(p.once, "find ", 5) == 0))
		return find_done(&p) == 0 ? 0 : 1;
	const int kept = p.result == 0 ? once_done(&p, dir) : 0;
	OPENSSL_cleanse(word, sizeof(word));
	if (kept != 0)
	{
		(void)fprintf(stderr, "%s/hub: not written\n", dir);
		return 1;
	}
	return p.result;
}

int main(int argc, char* argv[])
{
#if defined(_WIN32)
	if ((argc > 2) && (strcmp(argv[1], "--service") == 0))
		return hub_os_service(argv[2], program_run, argc - 2, &argv[2]);
#endif
	const int rc = program_run(argc, argv);
	if (windowed && (rc != 0))
		(void)printf(WINDOW "why %s\n", endWhy ? endWhy : "failed");
	return rc;
}
