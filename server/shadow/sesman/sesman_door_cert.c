/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: whether an account has a shadow server's certificate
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

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sesman_door_cert.h"

/* where the shadow server keeps them (freerdp_settings_get_config_path(), shadow_cert_pair.h) */
#define DOOR_CRT ".config/freerdp/shadow/shadow.crt"
#define DOOR_KEY ".config/freerdp/shadow/shadow.key"

static bool door_file_usable(const char* home, const char* name)
{
	char path[PATH_MAX];
	const int n = snprintf(path, sizeof(path), "%s/%s", home, name);
	if ((n < 0) || ((size_t)n >= sizeof(path)))
		return false;
	/* never waits for a writer, should it be a FIFO */
	const int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct stat st = { 0 };
	char byte = 0;
	const bool good = (fstat(fd, &st) == 0) && S_ISREG(st.st_mode) && (read(fd, &byte, 1) == 1);
	close(fd);
	return good;
}

bool sesman_door_cert_usable(const char* home)
{
	return home && (home[0] == '/') && door_file_usable(home, DOOR_CRT) &&
	       door_file_usable(home, DOOR_KEY);
}

bool sesman_door_cert_possible(const char* home)
{
	if (!home || (home[0] != '/'))
		return false;
	char path[PATH_MAX];
	const int n = snprintf(path, sizeof(path), "%s/%s", home, DOOR_CRT);
	if ((n < 0) || ((size_t)n >= sizeof(path)))
		return true;
	struct stat st = { 0 };
	if (lstat(path, &st) == 0)
		return true;
	return (errno != ENOENT) && (errno != ENOTDIR);
}
