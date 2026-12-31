/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC: a client's tickets for its next connections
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

#ifndef FREERDP_LIB_CORE_QUICTICKET_H
#define FREERDP_LIB_CORE_QUICTICKET_H

/* One UDP port, several users: a session manager must know from a client's first QUIC packet whose
 * server it is for, before anything of RDP is there. The packet says it with a ticket and with
 * nothing else: it can be read on the way, and nothing about the user travels before the client has
 * verified the server.
 *
 * - what: a mark and 16 random bytes. They hold nothing, not even sealed; only the session manager
 *   that made them knows for whom (server/shadow/sesman/sesman_ticket.h).
 * - from where: the server gives tickets after the login, in the encrypted connection (QUIC's
 *   NEW_TOKEN, RFC 9000 8.1.3 and 19.7). The client keeps them per server address, port and user
 *   name, in a file of its own beside its known certificates, QUICTICKET_KEEP at most.
 * - to where: the token of the client's first Initial packet (RFC 9000 17.2.2). One ticket is for
 *   one connection: it leaves the file before it is sent, so two connections of one client have
 *   nothing in common that somebody on the way could see.
 * - what it is worth: a way, never a login. The server's Retry, its certificate and the login are
 *   as without it. An unknown, old or used ticket counts as none. A server that knows no tickets
 *   takes it for no token (it doesn't begin as a Retry's token does), a client that knows none
 *   leaves them. */

#include <freerdp/api.h>
#include <freerdp/settings.h>
#include <winpr/wtypes.h>

#include "udpother.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define QUICTICKET_LEN 17
/** the first byte. Not 0xB7, 0xB6 or 0x36: ngtcp2's own tokens begin with those */
#define QUICTICKET_MARK 0x54
#define QUICTICKET_KEEP 4 /* per server and user in the client; the oldest go first */
#define QUICTICKET_DAYS 30

	static inline BOOL quicticket_is(const BYTE* token, size_t length)
	{
		return token && (length == QUICTICKET_LEN) && (token[0] == QUICTICKET_MARK);
	}

	/** The ticket in a client's first datagram, nullptr: none. */
	static inline const BYTE* quicticket_find(const BYTE* data, size_t length)
	{
		if (!udpother_is_quic_initial(data, length))
			return nullptr;
		/* the two IDs, each after its length (at most 20, RFC 9000 17.2), then the token's length:
		 * a ticket's fits in one byte (16) */
		size_t at = 5;
		for (int x = 0; x < 2; x++)
		{
			if (data[at] > 20)
				return nullptr;
			at += 1u + data[at];
		}
		if ((data[at] != QUICTICKET_LEN) || !quicticket_is(&data[at + 1], QUICTICKET_LEN))
			return nullptr;
		return &data[at + 1];
	}

	/** The file of the tickets for host:port and the settings' user; nullptr without a user or a
	 *  configuration folder. The caller frees it. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL char* quicticket_path(const rdpSettings* settings, const char* host, UINT16 port);

	/** Keeps a ticket that came at now (seconds since 1970), readable by this user alone. */
	FREERDP_LOCAL BOOL quicticket_add(const char* path, const BYTE ticket[QUICTICKET_LEN],
	                                  UINT64 now);

	/** Takes the newest ticket out of the file. FALSE: there is none, or it could not be taken out
	 *  (it must not be sent twice). */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quicticket_take(const char* path, BYTE ticket[QUICTICKET_LEN], UINT64 now);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_CORE_QUICTICKET_H */
