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

#ifndef FREERDP_SESSION_HUB_PIPE_H
#define FREERDP_SESSION_HUB_PIPE_H

#include <stddef.h>
#include <stdint.h>

/* QUIC may have to send a byte again until the other side has it: ngtcp2 keeps pointers into this
 * memory, so a piece never moves and is given back only when it was acknowledged. Nothing here
 * limits the size: the one who fills it is stopped by QUIC's flow control or asks what waits. */

typedef struct hubPiece
{
	struct hubPiece* next;
	uint64_t end; /* where it ends in the stream */
	size_t len;
	uint8_t data[];
} hubPiece;

typedef struct
{
	const uint8_t* base;
	size_t len;
} hubBytes;

typedef struct
{
	int used;
	int64_t id;
	hubPiece* first; /* the first one not yet acknowledged */
	hubPiece* last;
	hubPiece* next; /* the first one not yet handed over whole */
	uint64_t end;
	uint64_t sent;
	int fin;     /* nothing comes after this */
	int finSent; /* and that was said */
	int dead;    /* its user has let go of it: only the memory is still needed */
	int blocked; /* the other side takes no more now */
	uint8_t head[16]; /* a browser's: what stands before its bytes */
	size_t headLen;
	int begun; /* and that was read */
} hubPipe;

int hub_pipe_push(hubPipe* pipe, const uint8_t* data, size_t len);

/** Bytes that were not handed over yet. */
size_t hub_pipe_waits(const hubPipe* pipe);

/** Something to hand over: bytes, or the word that no more come. */
int hub_pipe_ready(const hubPipe* pipe);

/** The next bytes, in at most max parts. @return the number of parts; *all says if nothing comes
 * after them */
size_t hub_pipe_next(const hubPipe* pipe, hubBytes* parts, size_t max, int* all);

void hub_pipe_sent(hubPipe* pipe, size_t len);
void hub_pipe_acked(hubPipe* pipe, uint64_t upTo);
void hub_pipe_clear(hubPipe* pipe);

#endif /* FREERDP_SESSION_HUB_PIPE_H */
