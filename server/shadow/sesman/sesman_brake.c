/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: a brake for shadow servers that end at their start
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

#define _GNU_SOURCE

#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "sesman_brake.h"

uint64_t sesman_brake_now(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000u) + ((uint64_t)ts.tv_nsec / 1000000u);
}

unsigned sesman_brake_delay(unsigned failed)
{
	if (failed == 0)
		return 0;
	return (failed > 4) ? 10000u : (1000u << (failed - 1));
}

void sesman_brake_open(SesmanBrake* brake, const char* dir, uid_t uid)
{
	*brake = (SesmanBrake){ .fd = -1, .opened = sesman_brake_now() };

	/* the user's number, never the name a client sent */
	char path[PATH_MAX];
	const int n = snprintf(path, sizeof(path), "%s/start-%ju", dir, (uintmax_t)uid);
	if ((n < 0) || ((size_t)n >= sizeof(path)))
		return;
	const int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
	if (fd < 0)
		return;
	struct stat st = { 0 };
	if ((fstat(fd, &st) < 0) || !S_ISREG(st.st_mode) || (st.st_uid != geteuid()))
	{
		close(fd);
		return;
	}
	brake->fd = fd;
}

static void read_file(SesmanBrake* brake)
{
	char text[64] = { 0 };
	brake->failed = 0;
	brake->last = 0;
	if (pread(brake->fd, text, sizeof(text) - 1, 0) <= 0)
		return;
	unsigned failed = 0;
	uint64_t last = 0;
	/* a time to come is none of ours */
	if ((sscanf(text, "%u %" SCNu64, &failed, &last) == 2) && (last <= sesman_brake_now()))
	{
		brake->failed = failed;
		brake->last = last;
	}
}

SesmanBrakeState sesman_brake_state(SesmanBrake* brake)
{
	if (brake->fd < 0)
		return SESMAN_BRAKE_GO;
	if (!brake->locked)
	{
		brake->locked = flock(brake->fd, LOCK_EX | LOCK_NB) == 0;
		/* the start this connection waited for: its answer is this one's too, and it is not kept
		 * for the lock */
		read_file(brake);
		if ((brake->failed > 0) && (brake->last > brake->opened))
			return SESMAN_BRAKE_FAILED;
		if (!brake->locked)
			return SESMAN_BRAKE_WAIT;
	}
	return (sesman_brake_now() - brake->last < sesman_brake_delay(brake->failed))
	           ? SESMAN_BRAKE_WAIT
	           : SESMAN_BRAKE_GO;
}

void sesman_brake_result(SesmanBrake* brake, bool good)
{
	if (!brake->locked || (good && (brake->failed == 0)))
		return;
	brake->failed = good ? 0 : ((brake->failed < 1000) ? brake->failed + 1 : brake->failed);
	brake->last = sesman_brake_now();

	/* one write of one length: whoever reads without the lock sees the old or the new one. A file
	 * that can't be written is no brake */
	char text[64];
	const int n = snprintf(text, sizeof(text), "%4u %20" PRIu64 "\n", brake->failed, brake->last);
	if (pwrite(brake->fd, text, (size_t)n, 0) != n)
		(void)!ftruncate(brake->fd, 0);
}

void sesman_brake_close(SesmanBrake* brake)
{
	if (brake->fd >= 0)
		close(brake->fd); /* and its lock */
	brake->fd = -1;
	brake->locked = false;
}
