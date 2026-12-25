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

#include <stdlib.h>
#include <string.h>

#include "hub_queue.h"

void hub_queue_init(hubQueue* q, uint64_t limit)
{
	memset(q, 0, sizeof(*q));
	q->limit = limit;
}

void hub_queue_pop(hubQueue* q)
{
	if (q->count == 0)
		return;
	hubPacket* p = &q->slot[q->head];
	free(p->data);
	p->data = NULL;
	q->head = (q->head + 1) % HUB_QUEUE_SLOTS;
	q->count--;
}

void hub_queue_clear(hubQueue* q)
{
	while (q->count > 0)
		hub_queue_pop(q);
}

int hub_queue_push(hubQueue* q, uint32_t flow, const uint8_t* data, size_t len, uint64_t now)
{
	uint8_t* copy = malloc(len > 0 ? len : 1);
	if (!copy)
		return -1;
	memcpy(copy, data, len);
	if (q->count == HUB_QUEUE_SLOTS)
	{
		hub_queue_pop(q);
		q->dropped++;
	}
	hubPacket* p = &q->slot[(q->head + q->count) % HUB_QUEUE_SLOTS];
	p->data = copy;
	p->len = len;
	p->flow = flow;
	p->since = now;
	q->count++;
	return 0;
}

const hubPacket* hub_queue_peek(hubQueue* q, uint64_t now)
{
	while (q->count > 0)
	{
		const hubPacket* p = &q->slot[q->head];
		if ((now <= p->since) || (now - p->since <= q->limit))
			return p;
		hub_queue_pop(q);
		q->dropped++;
	}
	return NULL;
}
