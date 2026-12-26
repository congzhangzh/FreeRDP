/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: the shadow server sees the line of the client behind the relay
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
#define _GNU_SOURCE /* struct ucred, SOCK_CLOEXEC */
#endif

#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "sesman_fd.h"
#include "sesman_life.h"

bool sesman_life_is_tcp(int fd)
{
	int protocol = 0;
	socklen_t len = sizeof(protocol);
	return (getsockopt(fd, SOL_SOCKET, SO_PROTOCOL, &protocol, &len) == 0) &&
	       (protocol == IPPROTO_TCP);
}

static bool send_all(int stream, const uint8_t* data, size_t len)
{
	size_t done = 0;
	while (done < len)
	{
		const ssize_t n = send(stream, data + done, len - done, MSG_NOSIGNAL);
		if (n > 0)
			done += (size_t)n;
		else if ((n == 0) || (errno != EINTR))
			return false;
	}
	return true;
}

bool sesman_life_offer(int stream, const uint8_t* data, size_t len, int* life)
{
	int pair[2] = { -1, -1 };
	const int on = 1;

	*life = -1;
	if ((len == 0) || (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0))
		return send_all(stream, data, len);
	/* the kernel names the sender of a message only when it was asked to before */
	if (setsockopt(pair[0], SOL_SOCKET, SO_PASSCRED, &on, sizeof(on)) != 0)
	{
		(void)close(pair[0]);
		(void)close(pair[1]);
		return send_all(stream, data, len);
	}

	/* in one piece, as without the pair */
	const bool sent = sesman_fd_send(stream, data, len, pair[1]);
	(void)close(pair[1]);
	if (sent)
		*life = pair[0];
	else
		(void)close(pair[0]);
	return sent;
}

SesmanLifeAnswer sesman_life_answer(int life, int client, uid_t uid)
{
	/* one byte more than the word: a longer message is cut short, and MSG_TRUNC says so */
	uint8_t got[SESMAN_LIFE_WORD_LEN + 1] = { 0 };
	int fd = -1;
	size_t fds = 0;
	int flags = 0;
	int64_t sender = -1;
	const ssize_t rc =
	    sesman_fd_receive(life, got, sizeof(got), MSG_DONTWAIT, &fd, &fds, &flags, &sender);
	if (fd >= 0)
		(void)close(fd);
	if ((rc == 0) && (fds == 0))
		return SESMAN_LIFE_CLOSED;
	if ((rc != SESMAN_LIFE_WORD_LEN) ||
	    (memcmp(got, SESMAN_LIFE_WORD, SESMAN_LIFE_WORD_LEN) != 0) || (fds != 0) ||
	    (flags & (MSG_TRUNC | MSG_CTRUNC)) || (sender != (int64_t)uid) ||
	    !sesman_life_is_tcp(client))
		return SESMAN_LIFE_REFUSED;

	const uint8_t yes = 1;
	return sesman_fd_send(life, &yes, 1, client) ? SESMAN_LIFE_GIVEN : SESMAN_LIFE_REFUSED;
}

int sesman_life_take(int stream, int timeoutMs)
{
	if (!sesman_fd_readable(stream, timeoutMs))
		return -1;

	uint8_t first = 0;
	int fd = -1;
	size_t fds = 0;
	int flags = 0;
	const ssize_t rc =
	    sesman_fd_receive(stream, &first, 1, MSG_PEEK | MSG_DONTWAIT, &fd, &fds, &flags, NULL);
	int type = 0;
	socklen_t len = sizeof(type);
	if ((rc == 1) && (fds == 1) && !(flags & MSG_CTRUNC) &&
	    (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) == 0) && (type == SOCK_SEQPACKET))
		return fd;
	if (fd >= 0)
		(void)close(fd);
	return -1;
}

bool sesman_life_ask(int life)
{
	ssize_t rc = 0;
	do
		rc = send(life, SESMAN_LIFE_WORD, SESMAN_LIFE_WORD_LEN, MSG_NOSIGNAL | MSG_DONTWAIT);
	while ((rc < 0) && (errno == EINTR));
	return rc == SESMAN_LIFE_WORD_LEN;
}

int sesman_life_receive(int life, bool* over)
{
	uint8_t answer = 0;
	int fd = -1;
	size_t fds = 0;
	int flags = 0;
	const ssize_t rc = sesman_fd_receive(life, &answer, 1, MSG_DONTWAIT, &fd, &fds, &flags, NULL);
	*over = (rc >= 0) || ((errno != EAGAIN) && (errno != EWOULDBLOCK));
	if ((rc == 1) && (answer == 1) && (fds == 1) && !(flags & MSG_CTRUNC) && sesman_life_is_tcp(fd))
		return fd;
	if (fd >= 0)
		(void)close(fd);
	return -1;
}
