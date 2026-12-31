/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP's UDP through the session manager: the shadow server's side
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

#include <unistd.h>

#include <winpr/assert.h>
#include <winpr/collections.h>
#include <freerdp/log.h>

#include "../../libfreerdp/core/udplistener.h"
#include "../../libfreerdp/core/listener_quic.h"
#include "sesman/sesman_udp.h"
#include "shadow_door.h"
#include "shadow_sesman_udp.h"

#define TAG SERVER_TAG("shadow.udp")

/* The session manager writes the preamble right after it connects, before the client's
 * Connection Request it already holds; a session manager without UDP sends that request at
 * once. So the wait is short and ends at the first byte either way. */
#define PREAMBLE_WAIT_MS 2000

BOOL shadow_sesman_udp_accept(const rdpShadowServer* server, int sockfd, int* ctl,
                              BOOL* controlOnly)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(ctl);
	WINPR_ASSERT(controlOnly);
	int rc = sesman_udp_read_preamble(sockfd, PREAMBLE_WAIT_MS, ctl);
	const BOOL waits = server->door && !shadow_door_is_open(server->door);
	if (((rc == 2) && waits) || ((rc == 3) && !waits))
	{
		/* 3 is for a server without a desktop, 2 for one that has it */
		(void)close(*ctl);
		*ctl = -1;
		rc = -1;
	}
	*controlOnly = (rc >= 2);
	if (rc < 0)
	{
		WLog_WARN(TAG, "a broken session manager preamble: connection dropped");
		return FALSE;
	}
	if (rc == 1)
		WLog_DBG(TAG, "the session manager relays this connection's UDP");
	else if (rc == 3)
		WLog_DBG(TAG, "the session manager is at the door");
	else if (rc == 2)
		WLog_INFO(TAG, "the session manager pre-started this server (--prestart-file): it claims "
		               "QUIC now, before any client, and closes this control-only connection");
	return TRUE;
}

/* Upstream's relay design (libfreerdp/core/udplistener.h): one end of a datagram socket pair
 * to the flow, the other end with the cookie hash to the process that owns the port. The
 * session manager claims the hash for this connection before the client can send its SYN,
 * since the tunnel is offered to the client only after this returns. */
WINPR_ATTR_NODISCARD
static BOOL shadow_sesman_udp_offer(void* custom, rdpUdpFlow* flow, const BYTE cookieHash[32])
{
	rdpShadowClient* client = custom;
	WINPR_ASSERT(client);
	WINPR_ASSERT(flow);
	if (client->sesmanUdpCtl < 0)
		return FALSE;

	int pair[2] = { -1, -1 };
	if (!freerdp_udp_socket_pair(pair))
	{
		WLog_WARN(TAG, "no socket pair for the UDP relay: the session stays on TCP");
		return FALSE;
	}
	if (!freerdp_udp_flow_set_socket(flow, pair[0]))
	{
		(void)close(pair[0]);
		(void)close(pair[1]);
		return FALSE;
	}
	/* the flow owns pair[0] now, and the peer frees the flow if this fails */
	const bool relayed =
	    sesman_udp_offer(client->sesmanUdpCtl, cookieHash, pair[1], SESMAN_UDP_ANSWER_MS);
	(void)close(pair[1]);
	if (!relayed)
	{
		WLog_INFO(TAG, "the session manager did not take the UDP relay: the session stays on TCP");
		return FALSE;
	}
	WLog_INFO(TAG, "UDP relayed by the session manager");
	return TRUE;
}

void shadow_sesman_udp_check_quic(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	if (!server->quicSesman || !server->quicOpen)
		return;
	if (freerdp_listener_drop_closed_quic_relays(server->listener) == 0)
		return;
	server->quicOpen = FALSE;
	WLog_INFO(TAG, "QUIC: the session manager that relayed it ended: not served until this server "
	               "claims it again, with the next connection");
}

BOOL shadow_sesman_udp_claim_quic(rdpShadowServer* server, int ctl)
{
	WINPR_ASSERT(server);
	if (!server->quicSesman || (ctl < 0) ||
	    !freerdp_settings_get_bool(server->settings, FreeRDP_QuicTransport))
		return FALSE;

	/* First the connections of the relay that ended go, all of them, then QUIC is claimed again:
	 * from that claim on this server answers a packet of an unknown connection with a stateless
	 * reset, and until it the session manager may, for a server that is gone. The token in it is
	 * the connection's end, so neither may ever be sent for a connection that is alive. Whoever
	 * lets connections live on over a restart of the session manager must first take those answers
	 * away, there and here (libfreerdp/core/quic_cid.h). */
	shadow_sesman_udp_check_quic(server);
	if (server->quicOpen)
		return FALSE;

	int pair[2] = { -1, -1 };
	if (!freerdp_udp_socket_pair(pair))
	{
		WLog_WARN(TAG, "no socket pair for QUIC through the session manager");
		return FALSE;
	}
	uint8_t key[SESMAN_UDP_KEY_LEN] = WINPR_C_ARRAY_INIT;
	bool keyed = false;
	bool tell = false;
	const bool claimed =
	    sesman_udp_claim_quic(ctl, pair[1], SESMAN_UDP_ANSWER_MS, key, &keyed, &tell);
	(void)close(pair[1]);
	if (!claimed)
	{
		(void)close(pair[0]);
		WLog_INFO(TAG,
		          "the session manager did not give this server QUIC (another user's server "
		          "serves it): TCP and RDP-UDP only, tried again %s",
		          tell ? "after the login" : "with the next connection");
		return tell;
	}
	/* before the first client: at the door each proves its address, and only a few are taken */
	freerdp_listener_door_quic(server->listener,
	                           server->door && !shadow_door_is_open(server->door));
	/* closing pair[0] ends the relay in the session manager, so another server may claim it */
	const BOOL opened = freerdp_listener_open_quic_relay(server->listener, pair[0],
	                                                     server->settings, keyed ? key : nullptr);
	(void)SecureZeroMemory(key, sizeof(key));
	if (!opened)
	{
		(void)close(pair[0]);
		WLog_WARN(TAG, "QUIC through the session manager could not start");
		return FALSE;
	}
	server->quicOpen = TRUE;
	WLog_INFO(TAG, "QUIC: serving it through the session manager's UDP port");
	return FALSE;
}

void shadow_sesman_udp_logged_in(const rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	if (client->sesmanTellLogin && !sesman_udp_logged_in(client->sesmanUdpCtl))
		WLog_WARN(TAG, "could not tell the session manager of the login: QUIC comes later");
}

BOOL shadow_sesman_udp_has_clients(const rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	return (ArrayList_Count(server->clients) > 0) ||
	       (freerdp_listener_count_quic(server->listener) > 0);
}

void shadow_sesman_udp_hold_quic(rdpShadowServer* server, BOOL hold)
{
	WINPR_ASSERT(server);
	if (server->quicSesman && server->listener)
		freerdp_listener_hold_quic(server->listener, hold);
}

BOOL shadow_sesman_udp_hooks(freerdp_peer* peer, rdpShadowClient* client,
                             psPeerUdpWriteUnblocked writeUnblocked)
{
	WINPR_ASSERT(peer);
	WINPR_ASSERT(client);
	if (client->sesmanUdpCtl < 0)
	{
		FreeRDP_UdpPeerCallbacks callbacks = WINPR_C_ARRAY_INIT;
		callbacks.size = sizeof(callbacks);
		callbacks.WriteUnblocked = writeUnblocked;
		return freerdp_peer_set_udp_callbacks(peer, &callbacks, client);
	}
	const rdpUdpPeerHooks hooks = { .WriteUnblocked = writeUnblocked,
		                            .OfferTunnel = shadow_sesman_udp_offer };
	return freerdp_peer_set_udp_hooks(peer, &hooks, client);
}
