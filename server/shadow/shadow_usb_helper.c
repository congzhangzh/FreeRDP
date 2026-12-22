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

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "shadow_usb_helper.h"

/* the number in <vhci>/usb<bus>/<name>, 0 without one */
static int hub_number(const char* vhci, int bus, const char* name)
{
	char path[400];
	(void)snprintf(path, sizeof(path), "%s/usb%d/%s", vhci, bus, name);
	FILE* f = fopen(path, "re");
	if (!f)
		return 0;
	int value = 0;
	if (fscanf(f, "%d", &value) != 1)
		value = 0;
	(void)fclose(f);
	return value;
}

/* the root hub's port behind a port of the status file, and its folder: false without one */
static bool hub_port(const char* vhci, int port, char* path, size_t size)
{
	DIR* d = opendir(vhci);
	if (!d)
		return false;
	bool found = false;
	const struct dirent* e = NULL;
	while (!found && (e = readdir(d)))
	{
		int bus = 0;
		char rest = '\0';
		if ((sscanf(e->d_name, "usb%d%c", &bus, &rest) != 1) || (bus <= 0))
			continue;
		/* two root hubs with as many ports each: the status file counts the high-speed ones
		 * from 0 and goes on with the super-speed ones; the hub counts its own from 1 */
		const int ports = hub_number(vhci, bus, "maxchild");
		const int first = (hub_number(vhci, bus, "speed") >= 5000) ? ports : 0;
		found = (port >= first) && (port < first + ports);
		if (found)
			(void)snprintf(path, size, "%s/usb%d/%d-%d", vhci, bus, bus, port - first + 1);
	}
	(void)closedir(d);
	return found;
}

bool shadow_usb_port_known(const char* vhci, int port)
{
	char path[400];
	return hub_port(vhci, port, path, sizeof(path));
}

bool shadow_usb_port_left(const char* vhci, int port)
{
	char path[400];
	return hub_port(vhci, port, path, sizeof(path)) && (access(path, F_OK) == 0);
}

/* the hexadecimal id in <folder>/<name>, -1 without one */
static long device_id(const char* folder, const char* name)
{
	char path[420];
	(void)snprintf(path, sizeof(path), "%s/%s", folder, name);
	FILE* f = fopen(path, "re");
	if (!f)
		return -1;
	unsigned value = 0;
	const bool ok = fscanf(f, "%4x", &value) == 1;
	(void)fclose(f);
	return ok ? (long)value : -1;
}

bool shadow_usb_device_left(const char* vhci, uint16_t vid, uint16_t pid)
{
	char path[400];
	(void)snprintf(path, sizeof(path), "%s/status", vhci);
	FILE* f = fopen(path, "re");
	if (!f)
		return false;
	bool left = false;
	char line[256];
	while (!left && fgets(line, sizeof(line), f))
	{
		int port = 0;
		int state = 0;
		/* "hs  0000 004 000 00000000 000000 0-0": 004 is VDEV_ST_NULL, no connection */
		if ((sscanf(line, "%*s %d %d", &port, &state) != 2) || (state != 4) ||
		    !hub_port(vhci, port, path, sizeof(path)))
			continue;
		left = (device_id(path, "idVendor") == vid) && (device_id(path, "idProduct") == pid);
	}
	(void)fclose(f);
	return left;
}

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
