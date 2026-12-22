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

#ifndef FREERDP_LIB_CORE_QUIC_CID_H
#define FREERDP_LIB_CORE_QUIC_CID_H

/* The connection IDs a server issues, and the stateless reset (RFC 9000 10.3).
 *
 * A client whose server is gone (it ended, or the session manager that relayed its datagrams did)
 * goes on sending to a connection nobody has, and hears nothing until its idle timeout, 30 s. A
 * stateless reset tells it at once: 16 bytes, the token, that only the one who issued the
 * connection ID can compute, and that the client got with the ID, encrypted. The token is made
 * from the ID and a key that outlives the server's process, so the next server of the same user
 * can answer for the ID.
 *
 * What keeps it from being used against anybody:
 * - it is sent for an ID no living connection has, never for one that has (its token would let
 *   whoever reads it end that connection): so a server forgets an ID only when it is retired;
 * - only to packets that can be for an ID of ours: 18 bytes, the first QUIC_SCID_FIRST;
 * - it is shorter than its cause, so two ends never answer each other for ever, and nobody gets
 *   more bytes than they sent; QUIC_RESETS_PER_SECOND in all, one per second to an address. */

#include <winpr/wtypes.h>
#include <winpr/winsock.h>

#include <ngtcp2/ngtcp2.h>

#include <freerdp/api.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define QUIC_SCID_LEN 18     /* our connection IDs */
#define QUIC_SCID_FIRST 0x2a /* the first byte of every ID a server issues */

/** the IDs of one connection that are not retired: ngtcp2 keeps at most 8 in use, and the retired
 *  ones for a few round trips more */
#define QUIC_CIDS_MAX 32

	typedef struct
	{
		ngtcp2_cid cids[QUIC_CIDS_MAX];
		size_t count;
	} quicCids;

	/** @return FALSE when there is no room: no ID is forgotten for it, the connection must end */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_cids_add(quicCids* ids, const ngtcp2_cid* cid);

	FREERDP_LOCAL void quic_cids_remove(quicCids* ids, const ngtcp2_cid* cid);

	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_cids_has(const quicCids* ids, const uint8_t* data, size_t length);

#define QUIC_RESET_KEY_LEN 32
#define QUIC_RESET_MAX 41 /* the longest reset; the shortest is 21 (RFC 9000 10.3) */
#define QUIC_RESETS_PER_SECOND 20

	/** the resets sent last, for the limits */
	typedef struct
	{
		struct
		{
			struct sockaddr_storage to;
			UINT64 at;
			BOOL used;
		} sent[QUIC_RESETS_PER_SECOND];
		size_t next; /* the oldest */
	} quicResetLimit;

	/** @brief The stateless reset for a packet whose connection ID no living connection has: the
	 * caller must have looked.
	 * @param now in ms, a clock that never goes back
	 * @return its length in out, always less than length; 0 for silence: the packet has no short
	 * header or no ID of ours, it is too short, or a limit is reached */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL size_t quic_reset_answer(quicResetLimit* limit,
	                                       const uint8_t key[QUIC_RESET_KEY_LEN],
	                                       const struct sockaddr* from, UINT64 now,
	                                       const uint8_t* packet, size_t length,
	                                       uint8_t out[QUIC_RESET_MAX]);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_CORE_QUIC_CID_H */
