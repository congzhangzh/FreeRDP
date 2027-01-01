/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: what differs between the systems: Linux and macOS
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
#define _GNU_SOURCE /* ppoll, accept4 */
#endif
#define __APPLE_USE_RFC_3542 /* IPV6_RECVPKTINFO */

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif

#include "hub_os.h"

int hub_os_start(void)
{
#if defined(__linux__)
	/* the pacing asks for waits far under a millisecond */
	(void)prctl(PR_SET_TIMERSLACK, 1000UL, 0, 0, 0);
#endif
	return setvbuf(stdout, NULL, _IOLBF, 0);
}

uint64_t hub_os_now(void)
{
	struct timespec ts;
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

int hub_os_utc(time_t at, struct tm* out)
{
	return gmtime_r(&at, out) ? 0 : -1;
}

void hub_os_on_stop(void (*handler)(int sig))
{
	struct sigaction act = { 0 };
	act.sa_handler = handler;
	(void)sigaction(SIGTERM, &act, NULL);
	(void)sigaction(SIGINT, &act, NULL);
}

#if !defined(__linux__)
/* what Linux says in one call */
static int socket_ready(int s)
{
	const int one = 1;
	if (s < 0)
		return -1;
	const int flags = fcntl(s, F_GETFL);
	if ((flags < 0) || (fcntl(s, F_SETFL, flags | O_NONBLOCK) != 0) ||
	    (fcntl(s, F_SETFD, FD_CLOEXEC) != 0) ||
	    (setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) != 0))
	{
		(void)close(s);
		return -1;
	}
	return s;
}
#endif

int hub_socket(int family, int type)
{
#if defined(__linux__)
	return socket(family, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
#else
	return socket_ready(socket(family, type, 0));
#endif
}

int hub_accept(int listener, struct sockaddr_storage* from, socklen_t* fromLen)
{
#if defined(__linux__)
	return accept4(listener, (struct sockaddr*)from, fromLen, SOCK_NONBLOCK | SOCK_CLOEXEC);
#else
	return socket_ready(accept(listener, (struct sockaddr*)from, fromLen));
#endif
}

void hub_close(int s)
{
	(void)close(s);
}

int hub_set(int s, int level, int name, int value)
{
	return setsockopt(s, level, name, &value, sizeof(value));
}

int hub_connect(int s, const struct sockaddr* to, socklen_t toLen)
{
	return connect(s, to, toLen);
}

int hub_result(int s)
{
	int error = 0;
	socklen_t len = sizeof(error);
	return getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &len) == 0 ? error : errno;
}

ssize_t hub_send(int s, const uint8_t* data, size_t len)
{
#if defined(__linux__)
	return send(s, data, len, MSG_NOSIGNAL);
#else
	return send(s, data, len, 0); /* SO_NOSIGPIPE */
#endif
}

ssize_t hub_send_to(int s, const uint8_t* data, size_t len, const struct sockaddr* to,
                    socklen_t toLen)
{
	return sendto(s, data, len, 0, to, toLen);
}

ssize_t hub_receive(int s, uint8_t* data, size_t size)
{
	return recv(s, data, size, 0);
}

ssize_t hub_peek(int s, uint8_t* data, size_t size)
{
	return recv(s, data, size, MSG_PEEK);
}

ssize_t hub_receive_from(int s, uint8_t* data, size_t size, struct sockaddr_storage* from,
                         socklen_t* fromLen)
{
	*fromLen = sizeof(*from);
	return recvfrom(s, data, size, 0, (struct sockaddr*)from, fromLen);
}

void hub_shut_send(int s)
{
	(void)shutdown(s, SHUT_WR);
}

void hub_close_breaks(int s)
{
	const struct linger now = { .l_onoff = 1, .l_linger = 0 };
	(void)setsockopt(s, SOL_SOCKET, SO_LINGER, &now, sizeof(now));
}

void hub_whole_packets(int s, int family)
{
#if defined(__linux__)
	/* an IPv6 socket on :: carries IPv4 too */
	(void)hub_set(s, IPPROTO_IP, IP_MTU_DISCOVER, IP_PMTUDISC_PROBE);
	if (family == AF_INET6)
		(void)hub_set(s, IPPROTO_IPV6, IPV6_MTU_DISCOVER, IPV6_PMTUDISC_PROBE);
#else
	if (family == AF_INET6)
		(void)hub_set(s, IPPROTO_IPV6, IPV6_DONTFRAG, 1);
	else
		(void)hub_set(s, IPPROTO_IP, IP_DONTFRAG, 1);
#endif
}

int hub_port_again(int s, int again)
{
	return hub_set(s, SOL_SOCKET, SO_REUSEADDR, again);
}

#if defined(__APPLE__)
/* macOS gives the port away for :: while another program has it for IPv4: that one is asked for
 * first, or that program would get our IPv4 devices */
static int free_for_ipv4(int s, in_port_t port)
{
	const struct sockaddr_in every = { .sin_family = AF_INET, .sin_port = port };
	int kind = 0;
	socklen_t size = sizeof(kind);
	if (getsockopt(s, SOL_SOCKET, SO_TYPE, &kind, &size) != 0)
		return -1;
	const int other = socket(AF_INET, kind, 0);
	if (other < 0)
		return -1;
	int rc = kind == SOCK_STREAM ? hub_port_again(other, 1) : 0;
	if (rc == 0)
		rc = bind(other, (const struct sockaddr*)&every, sizeof(every));
	const int error = errno;
	(void)close(other);
	errno = error;
	return rc;
}
#endif

int hub_port_take(int s, const struct sockaddr* at, socklen_t len)
{
#if defined(__APPLE__)
	const struct sockaddr_in6* six = (const struct sockaddr_in6*)at;
	if ((at->sa_family == AF_INET6) && IN6_IS_ADDR_UNSPECIFIED(&six->sin6_addr) &&
	    (free_for_ipv4(s, six->sin6_port) != 0))
		return -1;
#endif
	return bind(s, at, len); /* whoever wants to share it has to be let in by us */
}

int hub_port_many(int s)
{
	return hub_port_again(s, 1) == 0 ? hub_set(s, SOL_SOCKET, SO_REUSEPORT, 1) : -1;
}

int hub_os_wait(struct pollfd* fds, nfds_t count, uint64_t ns)
{
#if defined(__linux__)
	const struct timespec ts = { .tv_sec = (time_t)(ns / 1000000000ULL),
		                         .tv_nsec = (long)(ns % 1000000000ULL) };
	return ppoll(fds, count, &ts, NULL);
#else
	const uint64_t ms = (ns + 999999ULL) / 1000000ULL;
	return poll(fds, count, ms > 60000 ? 60000 : (int)ms);
#endif
}

/* ---- the packet's own address ---- */

int hub_place_ask(int s, int family)
{
	return family == AF_INET ? hub_set(s, IPPROTO_IP, IP_PKTINFO, 1)
	                         : hub_set(s, IPPROTO_IPV6, IPV6_RECVPKTINFO, 1);
}

ssize_t hub_place_receive(int s, uint8_t* data, size_t size, struct sockaddr_storage* from,
                          socklen_t* fromLen, hubOwnPlace* own)
{
	_Alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(struct in6_pktinfo))];
	struct iovec part = { .iov_base = data, .iov_len = size };
	struct msghdr m = { .msg_name = from,
		                .msg_namelen = sizeof(*from),
		                .msg_iov = &part,
		                .msg_iovlen = 1,
		                .msg_control = control,
		                .msg_controllen = sizeof(control) };
	const ssize_t n = recvmsg(s, &m, 0);
	if (n < 0)
		return n;
	*fromLen = m.msg_namelen;
	own->family = 0;
	for (struct cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
	{
		if ((c->cmsg_level == IPPROTO_IP) && (c->cmsg_type == IP_PKTINFO))
		{
			struct in_pktinfo at;
			memcpy(&at, CMSG_DATA(c), sizeof(at));
			*own = (hubOwnPlace){ .family = AF_INET, .four = at.ipi_spec_dst };
			if (own->four.s_addr == 0)
				own->four = at.ipi_addr;
		}
		else if ((c->cmsg_level == IPPROTO_IPV6) && (c->cmsg_type == IPV6_PKTINFO))
		{
			struct in6_pktinfo at;
			memcpy(&at, CMSG_DATA(c), sizeof(at));
			*own = (hubOwnPlace){ .family = AF_INET6, .six = at.ipi6_addr };
			if (IN6_IS_ADDR_LINKLOCAL(&at.ipi6_addr))
				own->network = (unsigned)at.ipi6_ifindex;
		}
	}
	return n;
}

void hub_place_send(int s, const uint8_t* data, size_t len, const struct sockaddr* to,
                    socklen_t toLen, const hubOwnPlace* own)
{
	_Alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(struct in6_pktinfo))] = { 0 };
	struct iovec part = { .iov_base = (void*)data, .iov_len = len };
	struct msghdr m = {
		.msg_name = (void*)to, .msg_namelen = toLen, .msg_iov = &part, .msg_iovlen = 1
	};
	if (own->family != 0)
	{
		int four = own->family == AF_INET;
		struct in_pktinfo v4 = { .ipi_spec_dst = own->four };
#if defined(__APPLE__)
		/* an IPv4 address on an IPv6 socket is told as IPv6, and asked for as IPv4 */
		if (!four && IN6_IS_ADDR_V4MAPPED(&own->six))
		{
			four = 1;
			memcpy(&v4.ipi_spec_dst, &own->six.s6_addr[12], sizeof(v4.ipi_spec_dst));
		}
#endif
		const struct in6_pktinfo v6 = { .ipi6_addr = own->six, .ipi6_ifindex = own->network };
		const size_t size = four ? sizeof(v4) : sizeof(v6);
		m.msg_control = control;
		m.msg_controllen = CMSG_SPACE(size);
		struct cmsghdr* c = CMSG_FIRSTHDR(&m);
		c->cmsg_level = four ? IPPROTO_IP : IPPROTO_IPV6;
		c->cmsg_type = four ? IP_PKTINFO : IPV6_PKTINFO;
		c->cmsg_len = CMSG_LEN(size);
		memcpy(CMSG_DATA(c), four ? (const void*)&v4 : (const void*)&v6, size);
	}
	(void)sendmsg(s, &m, 0);
}

/* ---- the door ---- */

/* May another socket have the port as well? Yes only for the moment in which ours needs that, or
 * another program here could get the app's password. */
static int door_shared(int s, int shared)
{
#if defined(__linux__)
	return hub_port_again(s, shared);
#else
	return hub_set(s, SOL_SOCKET, SO_REUSEPORT, shared);
#endif
}

int hub_door_new(const struct sockaddr* at, socklen_t len)
{
	const int s = hub_socket(at->sa_family, SOCK_STREAM);
	if (s < 0)
		return -1;
	if ((hub_port_again(s, 1) == 0) && (bind(s, at, len) == 0) && (hub_port_again(s, 0) == 0))
		return s;
	const int error = errno;
	(void)close(s);
	errno = error;
	return -1;
}

#if !defined(__linux__)
/* A socket that listens can't stop doing that here. A new one takes its place, before it goes. */
static int door_change(int* door)
{
	struct sockaddr_storage at = { 0 };
	socklen_t len = sizeof(at);
	if ((getsockname(*door, (struct sockaddr*)&at, &len) != 0) || (door_shared(*door, 1) != 0))
		return -1;
	const int s = hub_socket(at.ss_family, SOCK_STREAM);
	if ((s < 0) || (door_shared(s, 1) != 0) || (bind(s, (struct sockaddr*)&at, len) != 0) ||
	    (door_shared(s, 0) != 0))
	{
		const int error = errno;
		if (s >= 0)
			(void)close(s);
		(void)door_shared(*door, 0);
		errno = error;
		return -1;
	}
	(void)close(*door);
	*door = s;
	return 0;
}
#endif

int hub_door_set(int* door, int open)
{
#if defined(__linux__)
	/* shared from just before listen() until shutdown(): a port that listens is safe */
	const int rc = door_shared(*door, open) != 0 ? -1
	               : open                        ? listen(*door, 8)
	                                             : shutdown(*door, SHUT_RDWR);
	if (rc != 0)
	{
		const int error = errno;
		(void)door_shared(*door, 0);
		errno = error;
	}
	return rc;
#else
	return open ? listen(*door, 8) : door_change(door);
#endif
}

int hub_door_accept(int door, int open)
{
	struct sockaddr_storage from;
	socklen_t fromLen = sizeof(from);
	const int s = open ? hub_accept(door, &from, &fromLen) : -1;
	if (s >= 0)
		(void)door_shared(s, 1); /* or the door could not open again while this one lives */
	return s;
}

/* ---- the user and the program that started this one ---- */

int hub_keyboard(void)
{
	return isatty(STDIN_FILENO);
}

int hub_keyboard_wait(void)
{
	return STDIN_FILENO;
}

char* hub_keyboard_line(char* line, int size)
{
	return fgets(line, size, stdin);
}

int hub_answer_wait(void)
{
	return STDIN_FILENO;
}

int hub_answer_read(char* text, size_t size)
{
	static char all[HUB_ANSWER_MAX];
	static size_t len = 0;
	static int bad = 0;
	char more[HUB_ANSWER_MAX];
	const ssize_t n = read(STDIN_FILENO, more, sizeof(more));
	if ((n < 0) && ((errno == EINTR) || (errno == EAGAIN)))
		return 0;
	if (n > 0)
	{
		bad |= len + (size_t)n > sizeof(all);
		if (!bad)
			memcpy(&all[len], more, (size_t)n);
		len += bad ? 0 : (size_t)n;
		return 0;
	}
	hub_answer_take(text, size, all, (n < 0) || bad ? 0 : len);
	return 1;
}

int hub_parent_wait(const char* pipe)
{
	char* end = NULL;
	struct stat what;
	const long fd = strtol(pipe, &end, 10);
	if ((end == pipe) || (*end != '\0') || (fd <= STDERR_FILENO) || (fd > 65535) ||
	    (fstat((int)fd, &what) != 0) || !S_ISFIFO(what.st_mode))
		return -1;
	(void)fcntl((int)fd, F_SETFD, FD_CLOEXEC);
	return (int)fd;
}

/* ---- files ---- */

FILE* hub_open(const char* name, const char* mode)
{
#if defined(__linux__)
	return fopen(name, mode[0] == 'r' ? "re" : "we");
#else
	return fopen(name, mode); /* this program starts no other one */
#endif
}

int hub_open_new(const char* name, int othersRead)
{
	return open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
	            othersRead ? 0644 : 0600);
}

int hub_open_lock(const char* name)
{
	const int fd = open(name, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if ((fd >= 0) && (flock(fd, LOCK_EX) != 0))
	{
		(void)close(fd);
		return -1;
	}
	return fd;
}

int hub_sync(FILE* f)
{
	return fsync(fileno(f));
}

int hub_replace(const char* from, const char* to)
{
	return rename(from, to);
}

int hub_folder(const char* name)
{
	return mkdir(name, 0700);
}

void hub_stamp(const char* name, uint64_t stamp[3])
{
	struct stat st;
	memset(stamp, 0, 3 * sizeof(stamp[0]));
	if (stat(name, &st) != 0)
		return;
#if defined(__APPLE__)
	const struct timespec at = st.st_mtimespec;
#else
	const struct timespec at = st.st_mtim;
#endif
	stamp[0] = (uint64_t)st.st_ino;
	stamp[1] = (uint64_t)st.st_size;
	stamp[2] = (uint64_t)at.tv_sec * 1000000000ULL + (uint64_t)at.tv_nsec;
}
