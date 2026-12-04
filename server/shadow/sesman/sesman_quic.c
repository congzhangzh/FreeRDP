/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The session manager's answer to QUIC before a user's shadow server holds the port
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

#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>

#include "sesman_quic.h"

bool sesman_quic_init(void)
{
	return ngtcp2_crypto_ossl_init() == 0;
}

size_t sesman_quic_answer(const uint8_t* datagram, size_t len, uint8_t* out, size_t size)
{
	if (!datagram || !out || (len < SESMAN_QUIC_INITIAL_MIN) || (size < SESMAN_QUIC_ANSWER_MAX))
		return 0;

	/* a long header (bit 7) of type Initial (bits 5-4 = 0 in QUIC v1) */
	if (((datagram[0] & 0x80) == 0) || ((datagram[0] & 0x30) != 0))
		return 0;

	ngtcp2_version_cid vc = { 0 };
	if (ngtcp2_pkt_decode_version_cid(&vc, datagram, len, 0) != 0)
		return 0; /* not QUIC, or a version other than v1 (no answer: the client times out) */
	if ((vc.version != NGTCP2_PROTO_VER_V1) || (vc.dcidlen < NGTCP2_MIN_INITIAL_DCIDLEN) ||
	    (vc.dcidlen > NGTCP2_MAX_CIDLEN) || (vc.scidlen > NGTCP2_MAX_CIDLEN))
		return 0;

	/* to the client's Source Connection ID; the keys come from its Destination Connection ID,
	 * which is also the answer's own (RFC 9001 5.2) */
	ngtcp2_cid dcid;
	ngtcp2_cid scid;
	ngtcp2_cid_init(&dcid, vc.scid, vc.scidlen);
	ngtcp2_cid_init(&scid, vc.dcid, vc.dcidlen);

	static const char reason[] = SESMAN_QUIC_REASON;
	const ngtcp2_ssize n = ngtcp2_crypto_write_connection_close(
	    out, size, vc.version, &dcid, &scid, NGTCP2_CONNECTION_REFUSED, (const uint8_t*)reason,
	    sizeof(reason) - 1);
	return (n > 0) ? (size_t)n : 0;
}
