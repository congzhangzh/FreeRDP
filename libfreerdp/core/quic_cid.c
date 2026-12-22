/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC: the server's connection IDs and stateless resets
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

#include <freerdp/config.h>

#include <string.h>

#include <winpr/assert.h>

#include <ngtcp2/ngtcp2_crypto.h>

#include <openssl/rand.h>

#include "quic_cid.h"
#include "udpother.h"

static BOOL quic_cids_same(const ngtcp2_cid* cid, const uint8_t* data, size_t length)
{
	return (cid->datalen == length) && (memcmp(cid->data, data, length) == 0);
}

BOOL quic_cids_add(quicCids* ids, const ngtcp2_cid* cid)
{
	WINPR_ASSERT(ids);
	WINPR_ASSERT(cid);
	if (ids->count >= QUIC_CIDS_MAX)
		return FALSE;
	ids->cids[ids->count++] = *cid;
	return TRUE;
}

void quic_cids_remove(quicCids* ids, const ngtcp2_cid* cid)
{
	WINPR_ASSERT(ids);
	WINPR_ASSERT(cid);
	for (size_t x = 0; x < ids->count; x++)
	{
		if (quic_cids_same(&ids->cids[x], cid->data, cid->datalen))
		{
			ids->cids[x] = ids->cids[--ids->count];
			return;
		}
	}
}

BOOL quic_cids_has(const quicCids* ids, const uint8_t* data, size_t length)
{
	WINPR_ASSERT(ids);
	for (size_t x = 0; x < ids->count; x++)
	{
		if (quic_cids_same(&ids->cids[x], data, length))
			return TRUE;
	}
	return FALSE;
}

/* the same host: its port does not count, or one host would get a reset for each */
static BOOL quic_reset_same_host(const struct sockaddr_storage* a, const struct sockaddr* b)
{
	if (a->ss_family != b->sa_family)
		return FALSE;
	if (b->sa_family == AF_INET)
		return memcmp(&((const struct sockaddr_in*)a)->sin_addr,
		              &((const struct sockaddr_in*)b)->sin_addr, sizeof(struct in_addr)) == 0;
	return memcmp(&((const struct sockaddr_in6*)a)->sin6_addr,
	              &((const struct sockaddr_in6*)b)->sin6_addr, sizeof(struct in6_addr)) == 0;
}

/* TRUE when one more may go there now; it is counted then */
static BOOL quic_reset_allowed(quicResetLimit* limit, const struct sockaddr* to, UINT64 now)
{
	if ((to->sa_family != AF_INET) && (to->sa_family != AF_INET6))
		return FALSE;
	/* the oldest of the last QUIC_RESETS_PER_SECOND went out less than a second ago */
	if (limit->sent[limit->next].used && (now - limit->sent[limit->next].at < 1000))
		return FALSE;
	for (size_t x = 0; x < QUIC_RESETS_PER_SECOND; x++)
	{
		if (limit->sent[x].used && (now - limit->sent[x].at < 1000) &&
		    quic_reset_same_host(&limit->sent[x].to, to))
			return FALSE;
	}
	memset(&limit->sent[limit->next], 0, sizeof(limit->sent[limit->next]));
	memcpy(&limit->sent[limit->next].to, to,
	       (to->sa_family == AF_INET) ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6));
	limit->sent[limit->next].at = now;
	limit->sent[limit->next].used = TRUE;
	limit->next = (limit->next + 1) % QUIC_RESETS_PER_SECOND;
	return TRUE;
}

size_t quic_reset_answer(quicResetLimit* limit, const uint8_t key[QUIC_RESET_KEY_LEN],
                         const struct sockaddr* from, UINT64 now, const uint8_t* packet,
                         size_t length, uint8_t out[QUIC_RESET_MAX])
{
	WINPR_ASSERT(limit);
	WINPR_ASSERT(key);
	WINPR_ASSERT(from);
	WINPR_ASSERT(out);

	const size_t shortest =
	    NGTCP2_MIN_STATELESS_RESET_RANDLEN + (size_t)NGTCP2_STATELESS_RESET_TOKENLEN;
	if (!udpother_is_quic_short(packet, length) || (length <= shortest) ||
	    (packet[1] != QUIC_SCID_FIRST))
		return 0;
	if (!quic_reset_allowed(limit, from, now))
		return 0;

	const size_t size = (length - 1 < QUIC_RESET_MAX) ? length - 1 : QUIC_RESET_MAX;
	ngtcp2_cid cid;
	ngtcp2_cid_init(&cid, &packet[1], QUIC_SCID_LEN); /* the length checked: 22 bytes or more */
	ngtcp2_stateless_reset_token token = WINPR_C_ARRAY_INIT;
	uint8_t random[QUIC_RESET_MAX - NGTCP2_STATELESS_RESET_TOKENLEN];
	if ((RAND_bytes(random, sizeof(random)) != 1) ||
	    (ngtcp2_crypto_generate_stateless_reset_token(token.data, key, QUIC_RESET_KEY_LEN, &cid) !=
	     0))
		return 0;
	const ngtcp2_ssize n = ngtcp2_pkt_write_stateless_reset2(
	    out, size, &token, random, size - NGTCP2_STATELESS_RESET_TOKENLEN);
	return (n > 0) ? (size_t)n : 0;
}
