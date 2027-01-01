/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: a descriptor beside the bytes on a Unix socket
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
#define _GNU_SOURCE /* MSG_CMSG_CLOEXEC, struct ucred */
#endif

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "sesman_fd.h"

/* Room for two descriptors: a sender that attaches more than one is caught (exactly one is
 * taken), and the kernel says MSG_CTRUNC for anything beyond; and for the sender's credentials,
 * which come first when they were asked for. */
typedef union
{
	struct cmsghdr align;
	char buf[CMSG_SPACE(2 * sizeof(int)) + CMSG_SPACE(sizeof(struct ucred))];
} FdControl;

bool sesman_fd_send(int sock, const void* data, size_t len, int fd)
{
	FdControl control;
	memset(&control, 0, sizeof(control));
	struct iovec iov = { .iov_base = (void*)data, .iov_len = len };
	struct msghdr msg = { .msg_iov = &iov,
		                  .msg_iovlen = 1,
		                  .msg_control = control.buf,
		                  .msg_controllen = CMSG_SPACE(sizeof(int)) };
	struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type = SCM_RIGHTS;
	cmsg->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));

	ssize_t rc = 0;
	do
		rc = sendmsg(sock, &msg, MSG_NOSIGNAL);
	while ((rc < 0) && (errno == EINTR));
	return rc == (ssize_t)len;
}

ssize_t sesman_fd_receive(int sock, void* data, size_t len, int msgFlags, int* fd, size_t* fds,
                          int* flags, int64_t* uid)
{
	FdControl control;
	memset(&control, 0, sizeof(control));
	struct iovec iov = { .iov_base = data, .iov_len = len };
	struct msghdr msg = { .msg_iov = &iov,
		                  .msg_iovlen = 1,
		                  .msg_control = control.buf,
		                  .msg_controllen = sizeof(control.buf) };
	*fd = -1;
	*fds = 0;
	if (uid)
		*uid = -1;
	ssize_t rc = 0;
	do
		rc = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC | msgFlags);
	while ((rc < 0) && (errno == EINTR));
	if (rc < 0)
		return rc;
	*flags = msg.msg_flags;
	for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg))
	{
		if ((cmsg->cmsg_level == SOL_SOCKET) && (cmsg->cmsg_type == SCM_CREDENTIALS) && uid &&
		    (cmsg->cmsg_len == CMSG_LEN(sizeof(struct ucred))))
		{
			struct ucred sender;
			memcpy(&sender, CMSG_DATA(cmsg), sizeof(sender));
			/* no process: it was sent before the credentials were asked for, or comes from
			 * another pid namespace, where the user's number means nothing here either */
			if (sender.pid > 0)
				*uid = (int64_t)sender.uid;
			continue;
		}
		if ((cmsg->cmsg_level != SOL_SOCKET) || (cmsg->cmsg_type != SCM_RIGHTS))
			continue;
		const size_t count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		for (size_t x = 0; x < count; x++)
		{
			int one = -1;
			memcpy(&one, CMSG_DATA(cmsg) + x * sizeof(int), sizeof(int));
			if (*fd < 0)
				*fd = one;
			else
				(void)close(one);
			(*fds)++;
		}
	}
	return rc;
}

bool sesman_fd_readable(int fd, int timeoutMs)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };
	int rc = 0;
	do
		rc = poll(&p, 1, timeoutMs);
	while ((rc < 0) && (errno == EINTR));
	return (rc == 1) && (p.revents & (POLLIN | POLLHUP));
}

static int64_t now_ms(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((int64_t)ts.tv_sec * 1000) + (ts.tv_nsec / 1000000);
}

bool sesman_fd_read_full(int sock, void* data, size_t len, int* leftMs)
{
	const int64_t end = now_ms() + *leftMs;
	size_t got = 0;
	while (got < len)
	{
		const int64_t left = end - now_ms();
		*leftMs = (left > 0) ? (int)left : 0;
		if (*leftMs == 0)
			return false;
		struct pollfd p = { .fd = sock, .events = POLLIN };
		const int rc = poll(&p, 1, *leftMs);
		if ((rc < 0) && (errno != EINTR))
			return false;
		if (rc <= 0)
			continue;
		const ssize_t n = recv(sock, (uint8_t*)data + got, len - got, MSG_DONTWAIT);
		if (n > 0)
			got += (size_t)n;
		else if ((n == 0) || ((errno != EINTR) && (errno != EAGAIN) && (errno != EWOULDBLOCK)))
			return false;
	}
	const int64_t left = end - now_ms();
	*leftMs = (left > 0) ? (int)left : 0;
	return true;
}
