/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: tests of what one connection waits for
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

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../gw_link.h"

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

void gw_log(const char* format, ...)
{
	(void)format;
}

void gw_log_some(uint64_t now, const char* format, ...)
{
	(void)now;
	(void)format;
}

static const gwConfig cfg = { .origins = "" };

/* fills a socket until it takes nothing more, and keeps what didn't fit */
static void fill(int fd)
{
	static const uint8_t data[4096];
	size_t len = sizeof(data);
	while (len > 0)
	{
		if (send(fd, data, len, MSG_DONTWAIT | MSG_NOSIGNAL) < 0)
			len /= 2;
	}
}

/* @return how many times in a row poll() says "now" although nothing can be done */
static int circles(gwLink* l)
{
	int times = 0;
	for (; times < 100; times++)
	{
		struct pollfd fds[2];
		gw_link_wait(l, &fds[0], &fds[1]);
		if (poll(fds, 2, 20) == 0)
			break;
		if (!gw_link_go(l, &cfg, 1000))
			break;
	}
	return times;
}

/* One side takes nothing, so what the other one says has to wait: in the middle of the session, and
 * when the goodbye is what got stuck. Nobody may turn in circles meanwhile. */
static int test_stuck(void)
{
	for (int last = 0; last < 2; last++)
	{
		int page[2];
		int server[2];
		const struct sockaddr_storage peer = { .ss_family = AF_INET };
		CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, page) == 0);
		CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, server) == 0);
		gwLink* l = gw_link_new(page[0], &peer, 1000);
		CHECK(l);
		l->server = server[0];
		l->stage = GW_IS_OPEN;
		l->pageTalks = !last;
		l->lastSent = last;
		l->deadline = 100000;
		fill(page[0]);
		memcpy(l->down, "\x88\x02\x03\xe8", 4);
		l->downEnd = 4;
		l->downTime = 1000;
		CHECK(send(server[1], "more", 4, 0) == 4);
		const int times = circles(l);
		if (times > 2)
			(void)printf("     %s: %d times in circles\n", last ? "a goodbye" : "data", times);
		CHECK(times <= 2);
		gw_link_free(l);
		(void)close(page[1]);
		(void)close(server[1]);
	}
	return 0;
}

int main(void)
{
	const int rc = test_stuck();
	(void)printf("%s one side takes nothing: no circles\n", rc == 0 ? "ok  " : "FAIL");
	return rc;
}
