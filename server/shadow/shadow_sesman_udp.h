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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_UDP_SHADOW_H
#define FREERDP_SERVER_SHADOW_SESMAN_UDP_SHADOW_H

#include <freerdp/config.h>
#include <freerdp/server/shadow.h>
#include <freerdp/server/udp.h>

/* Built only with WITH_SHADOW_SESMAN_UDP: the session manager, FreeRDP's UDP server side and a
 * static build, since the relay API is libfreerdp's own (libfreerdp/core/udplistener.h). The
 * protocol is in sesman/sesman_udp.h. */

/** A connection the shadow server accepted on its /ipc-socket: reads the session manager's
 *  preamble when it starts with one (*ctl, the connection's control socket), else leaves it
 *  as it is (*ctl -1). *controlOnly: a pre-start (no RDP follows; claim QUIC and drop it);
 *  at a server without a desktop its door's (keep it, shadow_door.h).
 *  @return FALSE when the preamble is broken: the connection must be dropped */
WINPR_ATTR_NODISCARD
BOOL shadow_sesman_udp_accept(const rdpShadowServer* server, int sockfd, int* ctl,
                              BOOL* controlOnly);

/** /quic:sesman: once, on the first connection the session manager relays (ctl), claims QUIC on
 *  its UDP port and listens for QUIC through the relay it gets (sesman/sesman_udp.h). Refused
 *  (another user's server serves it) or failed: tried again with the next connection. Runs on
 *  the listener's thread.
 *  @return TRUE when the session manager wants to hear of the client's login
 *  (shadow_sesman_udp_logged_in()) */
BOOL shadow_sesman_udp_claim_quic(rdpShadowServer* server, int ctl);

/** The client's login was checked and is good: said to the session manager when it wants to hear of
 *  it. The client's thread. */
void shadow_sesman_udp_logged_in(const rdpShadowClient* client);

/** Whether a client is connected, over TCP or QUIC, one included that still looks at the
 *  certificate. The listener's thread, after it took the clients that had come. */
WINPR_ATTR_NODISCARD
BOOL shadow_sesman_udp_has_clients(const rdpShadowServer* server);

/** hold: a new QUIC client is refused at once and goes on over TCP, through the session manager;
 *  those that are in stay. Any thread. */
void shadow_sesman_udp_hold_quic(rdpShadowServer* server, BOOL hold);

/** /quic:sesman: the session manager that relayed QUIC ended (a restart) and this server did not:
 *  server->quicOpen is FALSE again, so QUIC is not offered and the next connection claims it.
 *  Runs on the listener's thread, whose events tell of it. */
void shadow_sesman_udp_check_quic(rdpShadowServer* server);

/** Sets the peer's UDP hooks: with a control socket, the tunnel's datagrams come through the
 *  session manager (an OfferTunnel hook); without one, writeUnblocked alone, as before.
 *  client->sesmanUdpCtl must be set. */
WINPR_ATTR_NODISCARD
BOOL shadow_sesman_udp_hooks(freerdp_peer* peer, rdpShadowClient* client,
                             psPeerUdpWriteUnblocked writeUnblocked);

#endif /* FREERDP_SERVER_SHADOW_SESMAN_UDP_SHADOW_H */
