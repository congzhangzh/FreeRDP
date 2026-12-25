/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: packets that wait for the line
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

#ifndef FREERDP_SESSION_HUB_QUEUE_H
#define FREERDP_SESSION_HUB_QUEUE_H

#include <stddef.h>
#include <stdint.h>

/* A short queue in front of the line's congestion control. It must not grow: the session inside
 * measures the time spent here as a longer road. A packet that waited too long is thrown away,
 * the oldest first, never the newest; the session's own QUIC sends its content again. */

#define HUB_QUEUE_SLOTS 2048

typedef struct
{
	uint8_t* data;
	size_t len;
	uint32_t flow;
	uint64_t since; /* ns */
} hubPacket;

typedef struct
{
	hubPacket slot[HUB_QUEUE_SLOTS];
	size_t head;
	size_t count;
	uint64_t limit; /* ns a packet may wait */
	uint64_t dropped;
} hubQueue;

void hub_queue_init(hubQueue* q, uint64_t limit);
void hub_queue_clear(hubQueue* q);

/** Takes a copy. A full queue throws away its oldest packet. @return 0, or -1 without memory */
int hub_queue_push(hubQueue* q, uint32_t flow, const uint8_t* data, size_t len, uint64_t now);

/** Throws away what waited longer than the limit. @return the oldest packet left, or NULL */
const hubPacket* hub_queue_peek(hubQueue* q, uint64_t now);

void hub_queue_pop(hubQueue* q);

#endif /* FREERDP_SESSION_HUB_QUEUE_H */
