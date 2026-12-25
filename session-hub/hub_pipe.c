/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: what waits in front of one stream of the line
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

#include <stdlib.h>
#include <string.h>

#include "hub_pipe.h"

int hub_pipe_push(hubPipe* pipe, const uint8_t* data, size_t len)
{
	if (len == 0)
		return 0;
	hubPiece* piece = malloc(sizeof(hubPiece) + len);
	if (!piece)
		return -1;
	memcpy(piece->data, data, len);
	piece->len = len;
	piece->next = NULL;
	pipe->end += len;
	piece->end = pipe->end;
	if (pipe->last)
		pipe->last->next = piece;
	else
		pipe->first = piece;
	pipe->last = piece;
	if (!pipe->next)
		pipe->next = piece;
	return 0;
}

size_t hub_pipe_waits(const hubPipe* pipe)
{
	return (size_t)(pipe->end - pipe->sent);
}

int hub_pipe_ready(const hubPipe* pipe)
{
	return !pipe->dead && ((pipe->sent < pipe->end) || (pipe->fin && !pipe->finSent));
}

size_t hub_pipe_next(const hubPipe* pipe, hubBytes* parts, size_t max, int* all)
{
	size_t n = 0;
	uint64_t at = pipe->sent;
	for (const hubPiece* piece = pipe->next; piece && (n < max); piece = piece->next)
	{
		parts[n].len = (size_t)(piece->end - at);
		parts[n].base = &piece->data[piece->len - parts[n].len];
		at = piece->end;
		n++;
	}
	*all = at == pipe->end;
	return n;
}

void hub_pipe_sent(hubPipe* pipe, size_t len)
{
	pipe->sent += len;
	while (pipe->next && (pipe->next->end <= pipe->sent))
		pipe->next = pipe->next->next;
}

void hub_pipe_acked(hubPipe* pipe, uint64_t upTo)
{
	while (pipe->first && (pipe->first != pipe->next) && (pipe->first->end <= upTo))
	{
		hubPiece* piece = pipe->first;
		pipe->first = piece->next;
		if (!pipe->first)
			pipe->last = NULL;
		free(piece);
	}
}

void hub_pipe_clear(hubPipe* pipe)
{
	while (pipe->first)
	{
		hubPiece* piece = pipe->first;
		pipe->first = piece->next;
		free(piece);
	}
	memset(pipe, 0, sizeof(*pipe));
}
