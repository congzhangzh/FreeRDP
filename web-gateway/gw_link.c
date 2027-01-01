/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: one page and its connection to the desktop server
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
#include <errno.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "gw_link.h"

static bool later(void)
{
	return (errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR);
}

/* A browser that went away without a word (a closed laptop) is noticed: after 5 s of silence the
 * system asks every 2 s, and gives up when nothing was confirmed for the time of a stall. */
static void page_options(int fd)
{
	const int on = 1;
	const int idle = 5;
	const int interval = 2;
	const unsigned unconfirmed = GW_STALL_TIME;
	(void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
	(void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
	(void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
	(void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
	(void)setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &unconfirmed, sizeof(unconfirmed));
}

gwLink* gw_link_new(int page, const struct sockaddr_storage* peer, uint64_t now)
{
	gwLink* l = calloc(1, sizeof(*l));
	if (!l)
	{
		(void)close(page);
		return NULL;
	}
	char host[INET6_ADDRSTRLEN] = { 0 };
	const struct sockaddr_in* four = (const struct sockaddr_in*)peer;
	const struct sockaddr_in6* six = (const struct sockaddr_in6*)peer;
	const bool is4 = peer->ss_family == AF_INET;
	(void)inet_ntop(peer->ss_family, is4 ? (const void*)&four->sin_addr : &six->sin6_addr, host,
	                sizeof(host));
	(void)snprintf(l->name, sizeof(l->name), is4 ? "%s:%u" : "[%s]:%u", host,
	               ntohs(is4 ? four->sin_port : six->sin6_port));
	l->page = page;
	l->server = -1;
	l->since = now;
	l->deadline = now + GW_SILENT_TIME;
	page_options(page);
	return l;
}

void gw_link_free(gwLink* l)
{
	(void)close(l->page);
	if (l->server >= 0)
		(void)close(l->server);
	free(l);
}

static bool up_waits(const gwLink* l)
{
	return l->upAt < l->upEnd;
}

static bool down_waits(const gwLink* l)
{
	return l->downAt < l->downEnd;
}

/* we have something of our own to say to the page, between two frames */
static bool word_waits(const gwLink* l)
{
	return !l->lastSent && (l->frames.pinged || (l->code != 0));
}

void gw_link_wait(const gwLink* l, struct pollfd* page, struct pollfd* server)
{
	int fromPage = POLLIN;
	int toPage = 0;
	int fromServer = 0;
	int toServer = 0;
	if (l->stage == GW_IS_CALLING)
	{
		fromPage = 0;
		toServer = POLLOUT;
	}
	else if (l->stage == GW_IS_OPEN)
	{
		if (l->pageEnded || (l->pageTalks && up_waits(l)))
			fromPage = 0;
		if (down_waits(l) || word_waits(l))
			toPage = POLLOUT;
		/* only what relay() would read now, after a goodbye too: else poll() returns at once, and
		 * again */
		if (!l->serverEnded && !down_waits(l))
			fromServer = POLLIN;
		if (up_waits(l))
			toServer = POLLOUT;
	}
	/* poll() always tells of a connection that is gone: one we want nothing from stays out, or
	 * we would turn in circles */
	*page = (struct pollfd){ (fromPage | toPage) ? l->page : -1, (short)(fromPage | toPage), 0 };
	*server = (struct pollfd){ (fromServer | toServer) ? l->server : -1,
		                       (short)(fromServer | toServer), 0 };
}

uint64_t gw_link_deadline(const gwLink* l)
{
	uint64_t at = l->deadline;
	if (up_waits(l) && ((at == 0) || (l->upTime + GW_STALL_TIME < at)))
		at = l->upTime + GW_STALL_TIME;
	if (down_waits(l) && ((at == 0) || (l->downTime + GW_STALL_TIME < at)))
		at = l->downTime + GW_STALL_TIME;
	return at;
}

static void down_fill(gwLink* l, size_t at, size_t end, uint64_t now)
{
	l->downAt = at;
	l->downEnd = end;
	l->downTime = now;
}

/* The answer, then we wait a moment for the page to hang up: closing at once could throw away the
 * answer on its way. */
static bool refuse(gwLink* l, int status, const char* why, uint64_t now)
{
	gw_log_some(now, "%s: refused (%d), page \"%s\": %s", l->name, status, l->request.origin, why);
	if (l->server >= 0)
		(void)close(l->server);
	l->server = -1;
	l->serverEnded = true;
	l->serverShut = true;
	l->lastSent = true;
	l->refused = true;
	l->asked = now;
	l->stage = GW_IS_OPEN;
	l->deadline = now + GW_REFUSED_TIME;
	down_fill(l, 0, gw_request_answer(&l->request, status, (char*)l->down, sizeof(l->down)), now);
	return true;
}

static bool server_call(gwLink* l, const gwConfig* cfg, uint64_t now)
{
	/* who is in stays in */
	if (cfg->full)
		return refuse(l, 503, "no place for one more page", now);
	l->server = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (l->server < 0)
		return refuse(l, 503, "no socket for the server", now);
#if defined(IP_BIND_ADDRESS_NO_PORT)
	/* The port is chosen by connect(), which may take one again that a call just ended has left
	 * behind: bind() may not, and many short calls would use them all up */
	const int on = 1;
	(void)setsockopt(l->server, IPPROTO_IP, IP_BIND_ADDRESS_NO_PORT, &on, sizeof(on));
#endif
	/* Never without it: in the server's log it tells our callers from others. It is no lock: behind
	 * the session manager every caller counts as one from this computer, whatever its address, and
	 * only the shadow server's /sec:tls keeps RDP's old security, then without encryption, away. */
	if (bind(l->server, (const struct sockaddr*)&cfg->from, sizeof(cfg->from)) != 0)
		return refuse(l, 503, "our own address towards the server can't be had", now);
	if ((connect(l->server, (const struct sockaddr*)&cfg->server, sizeof(cfg->server)) != 0) &&
	    (errno != EINPROGRESS))
		return refuse(l, 503, "the server can't be reached", now);
	l->stage = GW_IS_CALLING;
	l->deadline = now + GW_CONNECT_TIME;
	return true;
}

static bool server_answers(gwLink* l, uint64_t now)
{
	const int on = 1;
	int error = 0;
	char byte = 0;
	struct sockaddr_in own = { 0 };
	socklen_t len = sizeof(error);
	if ((getsockopt(l->server, SOL_SOCKET, SO_ERROR, &error, &len) != 0) || (error != 0))
		return refuse(l, 503, "the server can't be reached", now);
	/* the page has no answer yet, so it can't have begun to speak: as strict as in the request */
	const ssize_t early = recv(l->page, &byte, 1, MSG_PEEK);
	if (early > 0)
		return refuse(l, 400, "more bytes before the answer", now);
	if ((early == 0) || !later())
	{
		gw_log_some(now, "%s: page \"%s\" left before the answer", l->name, l->request.origin);
		return false;
	}
	(void)setsockopt(l->server, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
	len = sizeof(own);
	(void)getsockname(l->server, (struct sockaddr*)&own, &len);
	gw_log("%s: page \"%s\" is let in, for the server it is port %u", l->name, l->request.origin,
	       ntohs(own.sin_port));
	l->stage = GW_IS_OPEN;
	l->pageTalks = true;
	l->deadline = 0;
	down_fill(l, 0, gw_request_answer(&l->request, 101, (char*)l->down, sizeof(l->down)), now);
	return true;
}

static bool request_read(gwLink* l, const gwConfig* cfg, uint64_t now)
{
	const ssize_t got = recv(l->page, l->up, sizeof(l->up), 0);
	if ((got < 0) && later())
		return true;
	if (got <= 0)
	{
		if (l->stage == GW_IS_ASKING)
			gw_log_some(now, "%s: left in the middle of its request", l->name);
		return false;
	}
	if (l->stage == GW_IS_SILENT)
	{
		l->asked = now;
		l->deadline = now + GW_REQUEST_TIME;
	}
	l->stage = GW_IS_ASKING;
	const int status = gw_request_add(&l->request, (const char*)l->up, (size_t)got, cfg->origins);
	if (status == 0)
		return true;
	return status == 101 ? server_call(l, cfg, now) : refuse(l, status, l->request.why, now);
}

/* the end has begun, for this reason if it is the first one */
static void end_begins(gwLink* l, const char* why, uint64_t now)
{
	if (!l->why)
		l->why = why;
	if (l->deadline == 0)
		l->deadline = now + GW_END_TIME;
}

static void up_send(gwLink* l, uint64_t now)
{
	if (!up_waits(l))
		return;
	const ssize_t sent = send(l->server, &l->up[l->upAt], l->upEnd - l->upAt, MSG_NOSIGNAL);
	if (sent > 0)
	{
		l->upAt += (size_t)sent;
		l->upBytes += (size_t)sent;
		l->upTime = now;
	}
	else if (!later())
	{
		/* it takes no more, but what it said last may still be there to read */
		l->upAt = l->upEnd;
		l->serverShut = true;
	}
}

static void page_read(gwLink* l, uint64_t now)
{
	if (l->pageEnded || (l->pageTalks && up_waits(l)))
		return;
	uint8_t nowhere[4096];
	const bool talks = l->pageTalks;
	const ssize_t got =
	    recv(l->page, talks ? l->up : nowhere, talks ? sizeof(l->up) : sizeof(nowhere), 0);
	if ((got < 0) && later())
		return;
	if (got <= 0)
	{
		l->pageEnded = true;
		l->pageTalks = false;
		end_begins(l, "the page left", now);
		return;
	}
	if (!talks)
		return;
	const size_t kept = gw_frames_read(&l->frames, l->up, (size_t)got);
	l->upAt = 0;
	l->upEnd = l->serverShut ? 0 : kept;
	l->upTime = now;
	if (l->frames.end != 0)
	{
		l->pageTalks = false;
		if (l->code == 0)
			l->code = l->frames.end;
		end_begins(l, l->frames.why, now);
	}
}

static void down_send(gwLink* l, uint64_t now)
{
	if (!down_waits(l))
		return;
	const ssize_t sent = send(l->page, &l->down[l->downAt], l->downEnd - l->downAt, MSG_NOSIGNAL);
	if (sent > 0)
	{
		l->downAt += (size_t)sent;
		l->downTime = now;
	}
	else if (!later())
	{
		l->downAt = l->downEnd;
		l->lastSent = true;
		l->pageShut = true;
		end_begins(l, "the page left", now);
	}
}

/* one whole frame: "len" bytes stand in "down" already, behind the room for the head */
static void down_frame(gwLink* l, gwKind kind, size_t len, uint64_t now)
{
	uint8_t head[GW_HEAD_MAX];
	const size_t size = gw_frame_head(head, kind, len);
	memcpy(&l->down[GW_HEAD_MAX - size], head, size);
	down_fill(l, GW_HEAD_MAX - size, GW_HEAD_MAX + len, now);
}

/* "down" is empty: what comes next? */
static void down_next(gwLink* l, uint64_t now)
{
	uint8_t* data = &l->down[GW_HEAD_MAX];
	if (word_waits(l) && l->frames.pinged)
	{
		l->frames.pinged = false;
		memcpy(data, l->frames.ping, l->frames.pingLen);
		down_frame(l, GW_PONG, l->frames.pingLen, now);
		return;
	}
	if (word_waits(l))
	{
		const size_t len = l->code == GW_END_NO_CODE ? 0 : 2;
		data[0] = (uint8_t)(l->code >> 8);
		data[1] = (uint8_t)l->code;
		l->lastSent = true;
		down_frame(l, GW_CLOSE, len, now);
		return;
	}
	if (l->serverEnded)
		return;
	const ssize_t got = recv(l->server, data, GW_DATA_MAX, 0);
	if ((got < 0) && later())
		return;
	if (got <= 0)
	{
		l->serverEnded = true;
		if (l->code == 0)
			l->code = got == 0 ? GW_END_NORMAL : GW_END_BROKEN;
		end_begins(l, got == 0 ? "the server closed" : "the server broke off", now);
	}
	else if (!l->lastSent) /* else the page has said or heard goodbye, and it goes nowhere */
	{
		l->downBytes += (size_t)got;
		down_frame(l, GW_BINARY, (size_t)got, now);
	}
}

static bool relay(gwLink* l, uint64_t now)
{
	up_send(l, now);
	page_read(l, now);
	up_send(l, now);
	if (!l->pageTalks && !up_waits(l) && !l->serverShut)
	{
		(void)shutdown(l->server, SHUT_WR);
		l->serverShut = true;
	}

	down_send(l, now);
	/* a pong, a close and some data at most; what is left over wakes us again */
	for (int x = 0; (x < 3) && !down_waits(l); x++)
	{
		down_next(l, now);
		down_send(l, now);
	}
	if (l->lastSent && !down_waits(l) && !l->pageShut)
	{
		(void)shutdown(l->page, SHUT_WR);
		l->pageShut = true;
	}
	return !(l->pageEnded && l->pageShut && l->serverEnded && l->serverShut);
}

static void log_end(const gwLink* l, const char* late, uint64_t now)
{
	gw_log("%s: ended after %llu s, %llu bytes to the server, %llu to the page: %s%s", l->name,
	       (unsigned long long)((now - l->since) / 1000), (unsigned long long)l->upBytes,
	       (unsigned long long)l->downBytes, l->why ? l->why : "one side took nothing any more",
	       late);
}

bool gw_link_go(gwLink* l, const gwConfig* cfg, uint64_t now)
{
	const uint64_t deadline = gw_link_deadline(l);
	const bool late = (deadline != 0) && (now >= deadline);
	switch (l->stage)
	{
		case GW_IS_SILENT:
			if (late)
				gw_log_some(now, "%s: said nothing for %d s", l->name, GW_SILENT_TIME / 1000);
			return !late && request_read(l, cfg, now);
		case GW_IS_ASKING:
			if (late)
				gw_log_some(now, "%s: no whole request in %d s", l->name, GW_REQUEST_TIME / 1000);
			return !late && request_read(l, cfg, now);
		case GW_IS_CALLING:
			return late ? refuse(l, 503, "the server doesn't answer", now) : server_answers(l, now);
		default:
			break;
	}
	if (!late && relay(l, now))
		return true;
	if (!l->refused)
		log_end(l, late && l->why ? ", and the other side did not in time" : "", now);
	return false;
}

bool gw_link_stop(gwLink* l, const gwConfig* cfg, uint64_t now)
{
	if (l->stage != GW_IS_OPEN)
		return false;
	if (l->code == 0)
		l->code = GW_END_AWAY;
	end_begins(l, "the gateway stops", now);
	if (l->deadline > now + GW_STOP_TIME)
		l->deadline = now + GW_STOP_TIME;
	return gw_link_go(l, cfg, now);
}
