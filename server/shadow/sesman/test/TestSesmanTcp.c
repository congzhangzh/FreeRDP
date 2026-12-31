/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The session manager's TCP congestion control (sesman_tcp.c)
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
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../sesman_tcp.h"

static bool expect(bool ok, const char* what)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok;
}

/* a connected TCP socket on 127.0.0.1, its listener and peer closed by the caller */
static int tcp_pair(int* lfd, int* cfd)
{
	struct sockaddr_in a = { 0 };
	socklen_t alen = sizeof(a);
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	*lfd = socket(AF_INET, SOCK_STREAM, 0);
	*cfd = socket(AF_INET, SOCK_STREAM, 0);
	if ((*lfd < 0) || (*cfd < 0) || (bind(*lfd, (struct sockaddr*)&a, sizeof(a)) != 0) ||
	    (listen(*lfd, 1) != 0) || (getsockname(*lfd, (struct sockaddr*)&a, &alen) != 0) ||
	    (connect(*cfd, (struct sockaddr*)&a, sizeof(a)) != 0))
		return -1;
	return accept(*lfd, NULL, NULL);
}

int TestSesmanTcp(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	bool ok = true;

	ok &= expect(sesman_tcp_cc_valid("bbr"), "valid bbr");
	ok &= expect(sesman_tcp_cc_valid("cubic"), "valid cubic");
	ok &= expect(sesman_tcp_cc_valid("system"), "valid system");
	ok &= expect(!sesman_tcp_cc_valid("reno"), "reno is not offered");
	ok &= expect(!sesman_tcp_cc_valid("BBR"), "names are lower case");
	ok &= expect(!sesman_tcp_cc_valid(""), "empty");
	ok &= expect(!sesman_tcp_cc_valid(NULL), "NULL");

	int lfd = -1;
	int cfd = -1;
	const int fd = tcp_pair(&lfd, &cfd);
	if (!expect(fd >= 0, "a TCP connection on 127.0.0.1"))
		return -1;

	char first[16] = { 0 };
	char got[16] = { 0 };
	/* system: the socket keeps what it has */
	ok &= expect(sesman_tcp_cc_set(fd, "system", first, sizeof(first)) && (first[0] != '\0'),
	             "system: reads the socket's");
	printf("system: %s\n", first);

	/* cubic: always in the kernel, and allowed to everyone */
	ok &= expect(sesman_tcp_cc_set(fd, "cubic", got, sizeof(got)) && (strcmp(got, "cubic") == 0),
	             "cubic");
	printf("cubic: %s\n", got);

	/* bbr: when the kernel has it (and, unprivileged as this test runs, allows it); else the
	 * socket keeps cubic from above and that is no error */
	ok &= expect(sesman_tcp_cc_set(fd, "bbr", got, sizeof(got)) &&
	                 ((strcmp(got, "bbr") == 0) || (strcmp(got, "cubic") == 0)),
	             "bbr, or the socket's own");
	printf("bbr: %s\n", got);

	/* a controller no kernel has: the silent fallback, the socket keeps the one it had */
	char before[16] = { 0 };
	ok &= expect(sesman_tcp_cc_set(fd, "system", before, sizeof(before)), "before");
	ok &= expect(sesman_tcp_cc_set(fd, "nonesuch", got, sizeof(got)) && (strcmp(got, before) == 0),
	             "an unknown controller: the socket keeps its own");
	printf("nonesuch: %s (kept)\n", got);

	/* a too small buffer is refused, not overrun */
	ok &= expect(!sesman_tcp_cc_set(fd, "system", got, 0), "size 0");

	/* small messages go out at once; the kernel's own choice is to hold them back */
	int on = -1;
	socklen_t len = sizeof(on);
	ok &= expect((getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, &len) == 0) && (on == 0),
	             "held back before");
	ok &= expect(sesman_tcp_nodelay(fd), "no delay on TCP");
	ok &= expect((getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, &len) == 0) && (on != 0),
	             "at once after");

	/* --socket: a local socket has no such delay, and is no error */
	int local[2] = { -1, -1 };
	ok &= expect(socketpair(AF_UNIX, SOCK_STREAM, 0, local) == 0, "a local socket");
	ok &= expect(!sesman_tcp_nodelay(local[0]), "not on a local socket");
	ok &= expect((write(local[0], "x", 1) == 1) && (read(local[1], got, 1) == 1),
	             "the local socket still works");
	close(local[0]);
	close(local[1]);

	close(fd);
	close(cfd);
	close(lfd);
	return ok ? 0 : -1;
}
