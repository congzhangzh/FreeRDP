/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: is the shadow server behind a connection still there?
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

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "sesman_peer.h"

/* the value of a "Name:\t<value>" line, nullptr without one */
static const char* field(const char* status, const char* name)
{
	const size_t len = strlen(name);
	for (const char* line = status; line && *line;)
	{
		if ((strncmp(line, name, len) == 0) && (line[len] == ':'))
		{
			const char* value = line + len + 1;
			while ((*value == ' ') || (*value == '\t'))
				value++;
			return value;
		}
		line = strchr(line, '\n');
		if (line)
			line++;
	}
	return NULL;
}

SesmanPeerState sesman_peer_parse(const char* status)
{
	if (!status || !*status)
		return SESMAN_PEER_GONE;

	/* Z (zombie), X (dead): its files are closed already */
	const char* state = field(status, "State");
	if (state && ((*state == 'Z') || (*state == 'X')))
		return SESMAN_PEER_GONE;

	const char* dumping = field(status, "CoreDumping");
	if (dumping && (*dumping == '1'))
		return SESMAN_PEER_DUMPING;
	return SESMAN_PEER_RUNNING;
}

SesmanPeerState sesman_peer_state(const char* proc, pid_t pid)
{
	if (pid <= 0)
		return SESMAN_PEER_GONE;

	char path[300];
	(void)snprintf(path, sizeof(path), "%s/%d/status", proc ? proc : "/proc", (int)pid);
	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return SESMAN_PEER_GONE;

	/* the fields asked for are in the first lines; one read is enough */
	char text[8192];
	const ssize_t n = read(fd, text, sizeof(text) - 1);
	close(fd);
	if (n <= 0)
		return SESMAN_PEER_GONE;
	text[n] = '\0';
	return sesman_peer_parse(text);
}

const char* sesman_peer_name(SesmanPeerState state)
{
	switch (state)
	{
		case SESMAN_PEER_RUNNING:
			return "running";
		case SESMAN_PEER_DUMPING:
			return "writing a core dump";
		default:
			return "gone";
	}
}
