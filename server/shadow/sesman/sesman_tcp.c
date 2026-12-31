/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The session manager's TCP congestion control for the clients' connections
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

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string.h>
#include <sys/socket.h>

#include "sesman_tcp.h"

bool sesman_tcp_cc_valid(const char* name)
{
	return name && ((strcmp(name, "bbr") == 0) || (strcmp(name, "cubic") == 0) ||
	                (strcmp(name, "system") == 0));
}

bool sesman_tcp_cc_set(int fd, const char* want, char* got, size_t size)
{
	if (!got || (size == 0))
		return false;
	got[0] = '\0';
	if (want && (strcmp(want, "system") != 0))
	{
		/* a controller the kernel has not (no module, or not allowed): the socket keeps its own */
		(void)setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, want, (socklen_t)strlen(want));
	}
	socklen_t len = (socklen_t)(size - 1);
	if (getsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, got, &len) != 0)
	{
		got[0] = '\0';
		return false;
	}
	got[(len < size) ? len : size - 1] = '\0';
	return true;
}

bool sesman_tcp_nodelay(int fd)
{
	const int on = 1;
	int domain = AF_UNSPEC;
	socklen_t len = sizeof(domain);
	if ((getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &domain, &len) != 0) ||
	    ((domain != AF_INET) && (domain != AF_INET6)))
		return false;
	return setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on)) == 0;
}
