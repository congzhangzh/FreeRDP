/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The users whose shadow servers the session manager starts before any client (--prestart-file)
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
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "sesman_prestart.h"

static bool name_char(char c)
{
	return ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9')) ||
	       (c == '.') || (c == '_') || (c == '-');
}

static void add_line(const char* line, size_t len, SesmanPrestartUsers* users)
{
	while ((len > 0) && ((line[0] == ' ') || (line[0] == '\t')))
	{
		line++;
		len--;
	}
	while ((len > 0) &&
	       ((line[len - 1] == ' ') || (line[len - 1] == '\t') || (line[len - 1] == '\r')))
		len--;
	if ((len == 0) || (line[0] == '#'))
		return;
	bool ok = (len <= SESMAN_PRESTART_NAME_MAX) && (line[0] != '-');
	for (size_t x = 0; ok && (x < len); x++)
		ok = name_char(line[x]);
	if (!ok || (users->count >= SESMAN_PRESTART_USERS_MAX))
	{
		users->skipped++;
		return;
	}
	for (size_t x = 0; x < users->count; x++)
	{
		if ((strlen(users->name[x]) == len) && (memcmp(users->name[x], line, len) == 0))
			return; /* once */
	}
	memcpy(users->name[users->count], line, len);
	users->name[users->count][len] = '\0';
	users->count++;
}

void sesman_prestart_parse(const char* text, size_t len, SesmanPrestartUsers* users)
{
	memset(users, 0, sizeof(*users));
	size_t start = 0;
	for (size_t x = 0; x <= len; x++)
	{
		if ((x == len) || (text[x] == '\n') || (text[x] == '\0'))
		{
			add_line(&text[start], x - start, users);
			start = x + 1;
			if ((x < len) && (text[x] == '\0'))
				break;
		}
	}
}

bool sesman_prestart_read(const char* path, SesmanPrestartUsers* users)
{
	memset(users, 0, sizeof(*users));
	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno == ENOENT;
	char text[SESMAN_PRESTART_FILE_MAX];
	size_t have = 0;
	while (have < sizeof(text))
	{
		const ssize_t rc = read(fd, &text[have], sizeof(text) - have);
		if (rc < 0)
		{
			if (errno == EINTR)
				continue;
			(void)close(fd);
			return false;
		}
		if (rc == 0)
			break;
		have += (size_t)rc;
	}
	(void)close(fd);
	sesman_prestart_parse(text, have, users);
	return true;
}
