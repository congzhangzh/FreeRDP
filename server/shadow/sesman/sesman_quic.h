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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_QUIC_H
#define FREERDP_SERVER_SHADOW_SESMAN_QUIC_H

/* --quic: until a TCP connection has started a user's shadow server, nothing listens on the QUIC
 * port. Where no ICMP "port unreachable" comes back (a mesh VPN, a firewall that drops), a client
 * that tries QUIC first waits for its own timeout before it goes to TCP. The session manager holds
 * the port meanwhile and answers each client's first QUIC packet (an Initial) with an Initial of
 * its own carrying CONNECTION_CLOSE, CONNECTION_REFUSED (RFC 9000 10.2.3 and 20.1): the client
 * stops at once and goes to TCP, which starts the server.
 *
 * Nothing is kept per client: the Initial's keys come from the client's Destination Connection ID
 * (RFC 9001 5.2), so the answer is one datagram, written from the one received. It is smaller than
 * the 1200 bytes a client's Initial must fill, so the answer amplifies nothing. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* a client's datagram carrying an Initial is at least this long (RFC 9000 14.1) */
#define SESMAN_QUIC_INITIAL_MIN 1200u
/* room for the answer: the header, the connection IDs, the frame and the reason */
#define SESMAN_QUIC_ANSWER_MAX 256u
/* the reason in the CONNECTION_CLOSE: a client may log it */
#define SESMAN_QUIC_REASON \
	"freerdp-shadow-sesman: no QUIC server here yet, a TCP connection starts one"

	/* once, before sesman_quic_answer(): the crypto backend's ciphers */
	bool sesman_quic_init(void);

	/* The answer to one datagram: a QUIC v1 Initial from a client (in a datagram of at least
	 * SESMAN_QUIC_INITIAL_MIN bytes) gets the refusal, written to out (at least
	 * SESMAN_QUIC_ANSWER_MAX bytes); returns its length, 0 for anything else (no answer). */
	size_t sesman_quic_answer(const uint8_t* datagram, size_t len, uint8_t* out, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_QUIC_H */
