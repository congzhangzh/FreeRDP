/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * USB from clients through the session manager: the requests a shadow server sends it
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
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "shadow_usb_helper.h"

int shadow_usb_helper_connect(const char* path)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (!path || (strlen(path) >= sizeof(addr.sun_path)))
	{
		errno = ENAMETOOLONG;
		return -1;
	}
	strcpy(addr.sun_path, path);
	const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0)
	{
		const int err = errno;
		close(fd);
		errno = err;
		return -1;
	}
	return fd;
}

bool shadow_usb_helper_send(int conn, const char* line, int fd)
{
	if (!line)
		return false;
	struct iovec iov = { .iov_base = (void*)line, .iov_len = strlen(line) };
	union
	{
		struct cmsghdr align;
		char buf[CMSG_SPACE(sizeof(int))];
	} control = { 0 };
	struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1 };
	if (fd >= 0)
	{
		msg.msg_control = control.buf;
		msg.msg_controllen = sizeof(control.buf);
		struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &fd, sizeof(int));
	}
	ssize_t n = 0;
	do
	{
		n = sendmsg(conn, &msg, MSG_NOSIGNAL);
	} while ((n < 0) && (errno == EINTR));
	return n == (ssize_t)iov.iov_len;
}

bool shadow_usb_helper_recv(int conn, char* line, size_t size, int* fd)
{
	if (fd)
		*fd = -1;
	if (!line || (size < 2))
		return false;
	line[0] = '\0';
	struct iovec iov = { .iov_base = line, .iov_len = size - 1 };
	union
	{
		struct cmsghdr align;
		char buf[CMSG_SPACE(sizeof(int))];
	} control = { 0 };
	struct msghdr msg = { .msg_iov = &iov,
		                  .msg_iovlen = 1,
		                  .msg_control = control.buf,
		                  .msg_controllen = sizeof(control.buf) };
	ssize_t n = 0;
	do
	{
		n = recvmsg(conn, &msg, MSG_CMSG_CLOEXEC);
	} while ((n < 0) && (errno == EINTR));
	if (n <= 0)
		return false;

	int got = -1;
	for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
	{
		if ((c->cmsg_level == SOL_SOCKET) && (c->cmsg_type == SCM_RIGHTS) &&
		    (c->cmsg_len == CMSG_LEN(sizeof(int))))
			memcpy(&got, CMSG_DATA(c), sizeof(int));
	}
	/* a line cut short, or fds that did not fit: nothing of it is used */
	if (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC))
	{
		if (got >= 0)
			close(got);
		return false;
	}
	line[n] = '\0';
	if (fd)
		*fd = got;
	else if (got >= 0)
		close(got);
	return true;
}

bool shadow_usb_helper_request(int conn, const char* line, int fd, char* answer, size_t size)
{
	if (!answer || (size == 0))
		return false;
	answer[0] = '\0';
	if (!shadow_usb_helper_send(conn, line, fd))
		return false;
	int extra = -1;
	if (!shadow_usb_helper_recv(conn, answer, size, &extra))
		return false;
	if (extra >= 0)
		close(extra);
	return strncmp(answer, "OK", 2) == 0;
}
