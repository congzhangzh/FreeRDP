/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC through the UDP listener of another process (the session manager's)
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

#ifndef FREERDP_LIB_CORE_LISTENER_QUIC_H
#define FREERDP_LIB_CORE_LISTENER_QUIC_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/listener.h>
#include <freerdp/peer.h>
#include <freerdp/settings.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** @brief Like OpenQuic, but the datagrams come through fd, the relay end of a UDP listener
	 * that owns the port (udpother.h, freerdp_udp_listener_set_other()); accepted connections
	 * reach PeerAccepted like the others. Call it on the thread that runs the listener. The
	 * listener owns fd on success. resetKey: quic_listener_new_relay().
	 * @return FALSE without WITH_QUIC or when the engine cannot start; the caller keeps fd */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL freerdp_listener_open_quic_relay(freerdp_listener* instance, int fd,
	                                                    const rdpSettings* settings,
	                                                    const BYTE* resetKey);

	/** @brief Frees the QUIC listeners of freerdp_listener_open_quic_relay() whose relay closed
	 * (the process that owns the port ended), with the connections they still hold: nothing reaches
	 * those any more. Call it on the thread that runs the listener.
	 * @return how many were freed */
	FREERDP_LOCAL size_t freerdp_listener_drop_closed_quic_relays(freerdp_listener* instance);

	/** @brief While held, a new QUIC client is refused (CONNECTION_REFUSED) and goes to TCP at
	 * once; the connections there are go on. Also for the listeners opened later. Any thread. */
	FREERDP_LOCAL void freerdp_listener_hold_quic(freerdp_listener* instance, BOOL hold);

	/** @brief A server that waits for a login without a desktop: a new QUIC client first proves its
	 * address (a Retry, RFC 9000 8.1.2) and only QUIC_DOOR_CONNS connections are taken, the next is
	 * refused at once. Also for the listeners opened later: set it before those. Any thread. */
	FREERDP_LOCAL void freerdp_listener_door_quic(freerdp_listener* instance, BOOL door);

	/** @brief A client's login was checked and is good: over QUIC, through a session manager, it
	 * gets tickets for its next connections (quicticket.h). Any thread.
	 * Exported for the servers of this source tree, no public header names it. */
	FREERDP_API void freerdp_peer_quic_give_tickets(freerdp_peer* client);

	/** @brief The QUIC connections there are, those included that no peer was made for yet (their
	 * handshake goes on, or their user still looks at the certificate). Call it on the thread that
	 * runs the listener. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL size_t freerdp_listener_count_quic(freerdp_listener* instance);

	/** @brief A QUIC client was sent the last thing it is told: our side of its stream ends, what
	 * it still sends is dropped until it has closed, for ms at most (dropped: how many bytes).
	 * Nothing can be written after it. Call it on the peer's own thread.
	 * Exported for the servers of this source tree, no public header names it.
	 * @return 1 if the client closed, 0 if ms were over, -1 if it is no QUIC client */
	WINPR_ATTR_NODISCARD
	FREERDP_API int freerdp_peer_quic_linger(freerdp_peer* client, UINT32 ms, size_t* dropped);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_CORE_LISTENER_QUIC_H */
