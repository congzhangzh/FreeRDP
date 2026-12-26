/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: how many new connections one device may make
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

#include <string.h>

#include "hub_limit.h"

static const hubStore* hub_store(const hubLimit* limit, const char* key, uint64_t now)
{
	const hubStore* unused = NULL;
	for (size_t x = 0; x < HUB_LIMIT_KEYS; x++)
	{
		const hubStore* s = &limit->stores[x];
		if ((s->key[0] != '\0') && (strcmp(s->key, key) == 0))
			return s;
		if (!unused && (s->until <= now))
			unused = s;
	}
	return unused;
}

uint64_t hub_limit_wait(const hubLimit* limit, const char* key, uint64_t now)
{
	const hubStore* s = hub_store(limit, key, now);
	if (!s)
		return HUB_TRY_TIME; /* more keys than the list can hold are waiting: nobody is let by */
	const uint64_t used = s->until > now ? s->until - now : 0;
	const uint64_t most = (HUB_TRIES - 1) * HUB_TRY_TIME;
	return used > most ? used - most : 0;
}

void hub_limit_count(hubLimit* limit, const char* key, uint64_t now)
{
	const hubStore* found = hub_store(limit, key, now);
	if (!found)
		return;
	hubStore* s = &limit->stores[found - limit->stores];
	if (strcmp(s->key, key) != 0)
	{
		memset(s, 0, sizeof(*s));
		memcpy(s->key, key, strnlen(key, sizeof(s->key) - 1));
	}
	s->until = (s->until > now ? s->until : now) + HUB_TRY_TIME;
}

void hub_limit_back(hubLimit* limit, const char* key)
{
	for (size_t x = 0; x < HUB_LIMIT_KEYS; x++)
	{
		hubStore* s = &limit->stores[x];
		if ((s->key[0] != '\0') && (strcmp(s->key, key) == 0))
			s->until = s->until > HUB_TRY_TIME ? s->until - HUB_TRY_TIME : 0;
	}
}

/* QUIC's number of variable length (RFC 9000, 16). @return its size, or 0: cut off */
static size_t hub_number(const uint8_t* data, size_t len, uint64_t* value)
{
	const size_t size = len > 0 ? (size_t)1 << (data[0] >> 6) : 0;
	if ((size == 0) || (size > len))
		return 0;
	*value = data[0] & 0x3f;
	for (size_t x = 1; x < size; x++)
		*value = (*value << 8) | data[x];
	return size;
}

typedef enum
{
	HEAD_SHORT, /* the session itself, and nothing can stand behind it */
	HEAD_OTHER, /* not QUIC: RDP's own UDP */
	HEAD_LONG,
	HEAD_BAD
} hubHeadKind;

enum
{
	TYPE_FIRST,
	TYPE_EARLY,
	TYPE_HANDSHAKE,
	TYPE_RETRY
};

/* a packet of QUIC's beginning (RFC 9000, 17.2) */
typedef struct
{
	int type;
	const uint8_t* to; /* the receiver's number */
	size_t toLen;
	const uint8_t* from;
	size_t fromLen;
	size_t size; /* of the whole packet */
} hubHead;

static hubHeadKind hub_head(hubHead* h, const uint8_t* data, size_t len)
{
	static const uint8_t version1[] = { 0x00, 0x00, 0x00, 0x01 };
	static const uint8_t version2[] = { 0x6b, 0x33, 0x43, 0xcf };
	if ((len == 0) || !(data[0] & 0x80))
		return HEAD_SHORT;
	/* Version 2 has other types, and we don't speak it: but a server's QUIC library may */
	if ((len < 5) || (memcmp(&data[1], version2, sizeof(version2)) == 0))
		return HEAD_BAD;
	if (memcmp(&data[1], version1, sizeof(version1)) != 0)
		return HEAD_OTHER;

	*h = (hubHead){ .type = (data[0] >> 4) & 3 };
	size_t at = 5;
	if ((at >= len) || (data[at] > HUB_CID_MAX) || (len - at - 1 < data[at]))
		return HEAD_BAD;
	h->toLen = data[at];
	h->to = &data[at + 1];
	at += 1 + h->toLen;
	if ((at >= len) || (data[at] > HUB_CID_MAX) || (len - at - 1 < data[at]))
		return HEAD_BAD;
	h->fromLen = data[at];
	h->from = &data[at + 1];
	at += 1 + h->fromLen;
	if (h->type == TYPE_RETRY) /* the rest of it is one piece */
	{
		h->size = len;
		return HEAD_LONG;
	}
	uint64_t size = 0;
	if (h->type == TYPE_FIRST)
	{
		const size_t n = hub_number(&data[at], len - at, &size);
		if ((n == 0) || (size > len - at - n))
			return HEAD_BAD;
		at += n + (size_t)size;
	}
	const size_t n = hub_number(&data[at], len - at, &size);
	if ((n == 0) || (size > len - at - n))
		return HEAD_BAD;
	h->size = at + n + (size_t)size;
	return HEAD_LONG;
}

static int hub_given(const hubSeen* seen, const uint8_t* cid, size_t len)
{
	return (len > 0) && (seen->len == len) && (memcmp(seen->cid, cid, len) == 0);
}

void hub_seen_server(hubSeen* seen, const uint8_t* data, size_t len)
{
	hubHead h;
	if ((hub_head(&h, data, len) != HEAD_LONG) || (h.fromLen == 0) ||
	    ((h.type != TYPE_FIRST) && (h.type != TYPE_HANDSHAKE)) ||
	    hub_given(seen, h.from, h.fromLen))
		return;
	/* The one before is over, and its number void: an app could name it as its own for its next
	 * connection. */
	memset(seen, 0, sizeof(*seen));
	memcpy(seen->cid, h.from, h.fromLen);
	seen->len = (uint8_t)h.fromLen;
}

int hub_seen_packet(hubSeen* seen, const uint8_t* data, size_t len, int room)
{
	int fresh = 0;
	/* Several packets may share a datagram, the handshake's behind another one (RFC 9000, 12.2).
	 * What can't be read to its end doesn't pass: the server would throw it away too. */
	for (int x = 0; len > 0; x++)
	{
		hubHead h;
		const hubHeadKind kind = hub_head(&h, data, len);
		if (kind == HEAD_SHORT)
			break;
		if ((kind == HEAD_OTHER) && (x == 0))
			return 0; /* it belongs to a session that has logged in */
		if ((kind != HEAD_LONG) || (h.type == TYPE_RETRY))
			return -1;
		const int given = hub_given(seen, h.to, h.toLen);
		if ((h.type == TYPE_HANDSHAKE) && !given)
			return -1;
		if (!room && !(given && seen->counted))
			return -1;
		if ((h.type == TYPE_HANDSHAKE) && !seen->counted)
			fresh = 1;
		data += h.size;
		len -= h.size;
	}
	if (fresh)
		seen->counted = 1;
	return fresh;
}
