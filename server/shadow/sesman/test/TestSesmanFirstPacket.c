/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * One time limit for a client's whole first packet (sesman_fd_read_full)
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

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "../sesman_fd.h"

static int failures = 0;

static void check(const char* what, bool ok)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

static long now_ms(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* one byte every 100 ms, 30 of them or until the reader is gone */
static void* drip(void* arg)
{
	const int fd = *(const int*)arg;
	for (uint8_t x = 0; x < 30; x++)
	{
		const struct timespec pause = { .tv_nsec = 100000000L };
		(void)nanosleep(&pause, NULL);
		if (send(fd, &x, 1, MSG_NOSIGNAL) != 1)
			break;
	}
	return NULL;
}

int TestSesmanFirstPacket(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int fds[2] = { -1, -1 };
	uint8_t buf[30] = { 0 };

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
		return -1;
	int left = 5000;
	check("two parts", send(fds[1], "abcdefgh", 8, 0) == 8);
	check("the first part", sesman_fd_read_full(fds[0], buf, 4, &left));
	check("the second part", sesman_fd_read_full(fds[0], buf + 4, 4, &left));
	check("the bytes", memcmp(buf, "abcdefgh", 8) == 0);
	check("time is left", (left > 0) && (left <= 5000));

	/* somebody who sends slowly: each byte is in time, the packet is not */
	pthread_t thread;
	if (pthread_create(&thread, NULL, drip, &fds[1]) != 0)
		return -1;
	left = 1000;
	const long start = now_ms();
	check("its header is in time", sesman_fd_read_full(fds[0], buf, 4, &left));
	/* four times 100 ms, the wait for its last byte too */
	check("the header used up some of the time", left < 650);
	check("the rest is not", !sesman_fd_read_full(fds[0], buf + 4, 26, &left));
	const long took = now_ms() - start;
	check("one limit for both parts", (took >= 990) && (took < 1900));
	check("nothing is left", left == 0);
	check("nor for another part", !sesman_fd_read_full(fds[0], buf, 1, &left));
	(void)close(fds[0]);
	(void)pthread_join(thread, NULL);
	(void)close(fds[1]);

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
		return -1;
	(void)close(fds[1]);
	left = 5000;
	check("the other side closed", !sesman_fd_read_full(fds[0], buf, 1, &left));
	check("that takes no time", left > 4000);
	(void)close(fds[0]);
	return (failures == 0) ? 0 : -1;
}
