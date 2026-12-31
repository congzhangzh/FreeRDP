/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: tickets that say whose server a QUIC client wants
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

#include <pthread.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include "sesman_key.h"
#include "sesman_ticket.h"

#define TICKET_LIFE (QUICTICKET_DAYS * 24ull * 3600ull)

/* an entry, as the file has it: the time (8 bytes, big endian; 0: free), the user (4), the hash */
#define ENTRY_USER 8
#define ENTRY_HASH 12
#define ENTRY_LEN (ENTRY_HASH + SHA256_DIGEST_LENGTH)

static uint8_t g_tickets[SESMAN_TICKET_MAX][ENTRY_LEN];
static bool g_changed;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t ticket_number(const uint8_t* data, size_t length)
{
	uint64_t number = 0;
	for (size_t x = 0; x < length; x++)
		number = (number << 8) | data[x];
	return number;
}

static void ticket_put_number(uint8_t* data, size_t length, uint64_t number)
{
	for (size_t x = 0; x < length; x++)
		data[x] = (uint8_t)(number >> (8 * (length - 1 - x)));
}

static uint64_t ticket_time(const uint8_t* entry)
{
	return ticket_number(entry, ENTRY_USER);
}

static bool ticket_is_good(const uint8_t* entry, uint64_t now)
{
	const uint64_t when = ticket_time(entry);
	/* too old, or from a clock that was far ahead */
	const uint64_t age = (now > when) ? now - when : when - now;
	return (when != 0) && (age <= TICKET_LIFE);
}

/* where a new one goes: in the place of the user's oldest when they have enough, else a free one,
 * else that of the oldest of all */
static uint8_t* ticket_place(uid_t uid, uint64_t now)
{
	uint8_t* own = NULL;
	uint8_t* any = g_tickets[0];
	size_t count = 0;
	for (size_t x = 0; x < SESMAN_TICKET_MAX; x++)
	{
		uint8_t* entry = g_tickets[x];
		if (!ticket_is_good(entry, now))
			memset(entry, 0, ENTRY_LEN);
		if (ticket_time(entry) < ticket_time(any))
			any = entry;
		if ((ticket_time(entry) == 0) ||
		    (ticket_number(&entry[ENTRY_USER], ENTRY_HASH - ENTRY_USER) != (uint32_t)uid))
			continue;
		count++;
		if (!own || (ticket_time(entry) < ticket_time(own)))
			own = entry;
	}
	return (count >= SESMAN_TICKET_PER_USER) ? own : any;
}

bool sesman_ticket_new(uid_t uid, uint8_t ticket[QUICTICKET_LEN], uint64_t now)
{
	uint8_t hash[SHA256_DIGEST_LENGTH];
	ticket[0] = QUICTICKET_MARK;
	if ((RAND_bytes(&ticket[1], QUICTICKET_LEN - 1) != 1) || !SHA256(ticket, QUICTICKET_LEN, hash))
		return false;
	pthread_mutex_lock(&g_lock);
	uint8_t* entry = ticket_place(uid, now);
	ticket_put_number(entry, ENTRY_USER, now);
	ticket_put_number(&entry[ENTRY_USER], ENTRY_HASH - ENTRY_USER, (uint32_t)uid);
	memcpy(&entry[ENTRY_HASH], hash, sizeof(hash));
	g_changed = true;
	pthread_mutex_unlock(&g_lock);
	return true;
}

int64_t sesman_ticket_use(const uint8_t ticket[QUICTICKET_LEN], uint64_t now)
{
	uint8_t hash[SHA256_DIGEST_LENGTH];
	uint8_t* found = NULL;
	int64_t uid = -1;
	if (!SHA256(ticket, QUICTICKET_LEN, hash))
		return -1;
	pthread_mutex_lock(&g_lock);
	/* all of them, each in the same time: how long it takes says nothing of a hash */
	for (size_t x = 0; x < SESMAN_TICKET_MAX; x++)
	{
		if (CRYPTO_memcmp(&g_tickets[x][ENTRY_HASH], hash, sizeof(hash)) == 0)
			found = g_tickets[x];
	}
	if (found)
	{
		if (ticket_is_good(found, now))
			uid = (int64_t)ticket_number(&found[ENTRY_USER], ENTRY_HASH - ENTRY_USER);
		memset(found, 0, ENTRY_LEN);
		g_changed = true;
	}
	pthread_mutex_unlock(&g_lock);
	return uid;
}

void sesman_ticket_init(uint64_t now)
{
	pthread_mutex_lock(&g_lock);
	if (!sesman_key_load_file(SESMAN_TICKET_FILE, g_tickets[0], sizeof(g_tickets)))
		memset(g_tickets, 0, sizeof(g_tickets));
	for (size_t x = 0; x < SESMAN_TICKET_MAX; x++)
	{
		if (!ticket_is_good(g_tickets[x], now))
			memset(g_tickets[x], 0, ENTRY_LEN);
	}
	g_changed = false;
	pthread_mutex_unlock(&g_lock);
}

void sesman_ticket_save(void)
{
	static uint8_t copy[sizeof(g_tickets)];
	pthread_mutex_lock(&g_lock);
	const bool changed = g_changed;
	g_changed = false;
	if (changed)
		memcpy(copy, g_tickets, sizeof(copy));
	pthread_mutex_unlock(&g_lock);
	/* a file that cannot be written must not go on holding those that were used */
	if (changed && !sesman_key_save_file(SESMAN_TICKET_FILE, copy, sizeof(copy)))
		sesman_key_remove_file(SESMAN_TICKET_FILE);
}
