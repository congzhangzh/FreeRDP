/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: a user's processes, and what a command says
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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sesman_brake.h"
#include "sesman_process.h"

/* "NSpid:", the process's number in each PID namespace from the one of this /proc down to its own:
 * a second number, and it runs in a container. Its desktop is not one of this computer's. */
static bool in_container(const char* numbers)
{
	unsigned here = 0;
	unsigned inside = 0;
	return sscanf(numbers, "%u %u", &here, &inside) == 2;
}

bool sesman_process_is(const char* proc, pid_t pid, uid_t uid, const char* name)
{
	if (pid <= 0)
		return false;
	char path[300];
	(void)snprintf(path, sizeof(path), "%s/%d/status", proc ? proc : "/proc", (int)pid);
	FILE* f = fopen(path, "re");
	if (!f)
		return false;
	char wanted[64];
	(void)snprintf(wanted, sizeof(wanted), "Name:\t%s\n", name);
	char line[256];
	bool program = false;
	bool mine = false;
	bool over = false;
	bool container = false; /* a kernel without PID namespaces has no such line */
	while (fgets(line, sizeof(line), f))
	{
		unsigned real = 0;
		char state = 0;
		if (strcmp(line, wanted) == 0)
			program = true;
		else if (sscanf(line, "State:\t%c", &state) == 1)
			over = (state == 'Z') || (state == 'X');
		else if (sscanf(line, "Uid:\t%u", &real) == 1)
			mine = (real == uid);
		else if (strncmp(line, "NSpid:", 6) == 0)
		{
			container = in_container(line + 6);
			break;
		}
	}
	(void)fclose(f);
	return program && mine && !over && !container;
}

pid_t sesman_process_find(const char* proc, uid_t uid, const char* name)
{
	DIR* dir = opendir(proc ? proc : "/proc");
	if (!dir)
		return 0;
	pid_t found = 0;
	for (struct dirent* e = readdir(dir); e && (found == 0); e = readdir(dir))
	{
		if (!isdigit((unsigned char)e->d_name[0]))
			continue;
		const pid_t pid = (pid_t)strtol(e->d_name, NULL, 10);
		if (sesman_process_is(proc, pid, uid, name))
			found = pid;
	}
	(void)closedir(dir);
	return found;
}

bool sesman_process_output(char* const argv[], int ms, char* text, size_t size)
{
	text[0] = '\0';
	int fds[2];
	if (pipe2(fds, O_CLOEXEC) < 0)
		return false;
	const pid_t pid = fork();
	if (pid < 0)
	{
		close(fds[0]);
		close(fds[1]);
		return false;
	}
	if (pid == 0)
	{
		const int none = open("/dev/null", O_RDWR | O_CLOEXEC);
		if ((dup2(fds[1], STDOUT_FILENO) < 0) || (none < 0) || (dup2(none, STDERR_FILENO) < 0))
			_exit(127);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(fds[1]);

	const uint64_t end = sesman_brake_now() + (uint64_t)ms;
	size_t length = 0;
	bool all = false;
	while (!all)
	{
		const uint64_t now = sesman_brake_now();
		if (now >= end)
			break;
		struct pollfd p = { .fd = fds[0], .events = POLLIN };
		if (poll(&p, 1, (int)(end - now)) <= 0)
			continue;
		char more[256];
		const ssize_t n = read(fds[0], more, sizeof(more));
		if ((n < 0) && (errno == EINTR))
			continue;
		if (n <= 0)
			all = true;
		else
		{
			/* what does not fit is dropped */
			const size_t room = size - 1 - length;
			const size_t take = ((size_t)n < room) ? (size_t)n : room;
			memcpy(text + length, more, take);
			length += take;
			text[length] = '\0';
		}
	}
	close(fds[0]);
	if (!all)
		(void)kill(pid, SIGKILL);
	while ((waitpid(pid, NULL, 0) < 0) && (errno == EINTR))
		;
	return all;
}
