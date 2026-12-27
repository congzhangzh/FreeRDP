/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: its small files: one change at a time, and never half a file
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
#define _GNU_SOURCE
#endif

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "hub_file.h"

int hub_file(char* out, size_t size, const char* folder, const char* name)
{
	const int len = snprintf(out, size, "%s/%s", folder, name);
	return (len > 0) && ((size_t)len < size) ? 0 : -1;
}

int hub_lock(const char* folder)
{
	char name[512];
	if (hub_file(name, sizeof(name), folder, "lock") != 0)
		return -1;
	const int fd = open(name, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if ((fd >= 0) && (flock(fd, LOCK_EX) != 0))
	{
		(void)close(fd);
		return -1;
	}
	return fd;
}

FILE* hub_write_begin(const char* folder, const char* what, char* name, size_t size)
{
	if (hub_file(name, size, folder, what) != 0)
		return NULL;
	(void)unlink(name);
	const int fd = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	FILE* f = fd >= 0 ? fdopen(fd, "w") : NULL;
	if (!f && (fd >= 0))
		(void)close(fd);
	return f;
}

int hub_write_end(FILE* f, const char* from, const char* folder, const char* what)
{
	char to[512];
	int bad = (fflush(f) != 0) || ferror(f) || (fsync(fileno(f)) != 0);
	bad |= fclose(f) != 0;
	if (bad || (hub_file(to, sizeof(to), folder, what) != 0) || (rename(from, to) != 0))
	{
		(void)unlink(from);
		return -1;
	}
	return 0;
}
