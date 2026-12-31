/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The session manager's UDP relay: what sesman and the shadow server say to each other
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_UDP_H
#define FREERDP_SERVER_SHADOW_SESMAN_UDP_H

/* RDP's UDP through the session manager ([MS-RDPEMT] reliable tunnel).
 *
 * A client sends its UDP to the address and port of its TCP connection, which the session
 * manager (root) owns, while the connection is served by the user's own shadow server behind a
 * Unix socket. So the session manager keeps FreeRDP's UDP listener on that address and port, and
 * relays each tunnel's datagrams to the shadow server that serves it (upstream's relay design,
 * libfreerdp/core/udplistener.h).
 *
 * The control path has no name in the file system. Before it forks the child that serves a
 * connection, the session manager makes a socket pair (the "control socket", SOCK_SEQPACKET).
 * The child hands its end to the shadow server as the first thing on the connection, a
 * preamble with that one descriptor, and closes its own copy. So a shadow server can reach
 * only the control socket of the connection it serves, and nobody else can reach any.
 *
 * On it the shadow server sends one offer per connection: the 32-byte cookie hash of its
 * tunnel and one end of a datagram socket pair, which the session manager links to its listener
 * (freerdp_udp_listener_add_relay()) and answers with one byte. The shadow server runs as the
 * user, so the session manager trusts nothing in it: exactly 32 bytes and exactly one
 * descriptor, or that control socket is closed; one relay per control socket; and the first
 * relay or flow to claim a cookie hash owns it (the shadow server claims its own before it
 * offers the tunnel to its client).
 *
 * RDP over QUIC shares the port (libfreerdp/core/udpother.h): the session manager's listener
 * hands every datagram that is no RDP-UDP to the shadow server that claimed QUIC, through one
 * more socket pair. A shadow server claims it once, on the control socket of the first
 * connection it serves: the 4 bytes "QUIC" and one end of the pair, answered with one byte like
 * an offer. The first claim holds it while its socket stays open (the shadow server's life);
 * another is refused until then, as only one shadow server could bind a QUIC port before.
 *
 * The answer to a claim may carry a key after that byte (sesman_key.h), for the user the kernel
 * says the claim came from: the shadow server makes its connections' stateless reset tokens from
 * it. Either side may be older: a shadow server that reads one byte loses the rest of the message
 * and serves as before, and one that gets one byte sends no resets.
 *
 * A claim comes before the client's login, so it takes the port from nobody. When only a server
 * that waits without a desktop has it (sesman_door.h), the refusal is 2 bytes, 0 and 1: the shadow
 * server says there when that client has logged in, the 4 bytes "USER", which are not answered. The
 * session manager then asks the waiting server to go, and has the shadow server claim QUIC again
 * with a control-only connection. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/** The preamble's first byte: an RDP connection starts with a TPKT header, 0x03. */
#define SESMAN_UDP_MAGIC 0xFE
/** 0xFE "SMUDP" 0x00 and the version */
#define SESMAN_UDP_PREAMBLE_LEN 8
#define SESMAN_UDP_VERSION 1
/** The version byte of a control-only preamble: the session manager pre-starts a user's shadow
 *  server (--prestart-file) so that it claims QUIC before any client comes; no RDP follows, the
 *  shadow server claims and closes the connection. A shadow server that knows only version 1
 *  refuses it as broken, and nothing else changes. */
#define SESMAN_UDP_VERSION_CONTROL_ONLY 2
/** The version byte for a server that waits without a desktop (sesman_door.h): control-only too,
 *  but it keeps the control socket, on which it asks for the desktop later. */
#define SESMAN_UDP_VERSION_DOOR 3
#define SESMAN_UDP_HASH_LEN 32
/** the key in the answer to a QUIC claim */
#define SESMAN_UDP_KEY_LEN 32
/** A QUIC claim's message, without its terminating zero */
#define SESMAN_UDP_QUIC_CLAIM "QUIC"
#define SESMAN_UDP_QUIC_CLAIM_LEN 4
/** The word after a login, without its terminating zero */
#define SESMAN_UDP_LOGGED_IN "USER"
#define SESMAN_UDP_LOGGED_IN_LEN 4
/** How long the shadow server waits for the session manager to answer an offer */
#define SESMAN_UDP_ANSWER_MS 2000

	/** The child of the session manager, to the shadow server: the preamble with the control
	 *  socket's descriptor, before anything else on the connection. */
	bool sesman_udp_send_preamble(int stream, int ctl);

	/** The same, control-only (SESMAN_UDP_VERSION_CONTROL_ONLY): nothing follows it. */
	bool sesman_udp_send_control_preamble(int stream, int ctl);

	/** The same for a server that waits without a desktop (SESMAN_UDP_VERSION_DOOR). */
	bool sesman_udp_send_door_preamble(int stream, int ctl);

	/** The shadow server, on a connection it just accepted on its Unix socket: whether it starts
	 *  with a preamble, waiting at most timeoutMs for its first byte. Reads the preamble and
	 *  nothing more.
	 *  @return 1 and *ctl when there is one, 2 and *ctl for a control-only one (nothing follows:
	 *  claim QUIC and close), 3 and *ctl for one that is kept (claim QUIC, wait for a login, ask
	 *  for the desktop there), 0 when the connection starts with something else
	 *  (RDP from a session manager without UDP, left unread) or with nothing in time, -1 when
	 *  the preamble is broken (the connection must be dropped) */
	int sesman_udp_read_preamble(int stream, int timeoutMs, int* ctl);

	/** The shadow server: offers the tunnel's cookie hash and the relay's end of a datagram
	 *  socket pair, and waits at most timeoutMs for the answer. fd stays the caller's.
	 *  @return true when the session manager relays the tunnel */
	bool sesman_udp_offer(int ctl, const uint8_t hash[SESMAN_UDP_HASH_LEN], int fd, int timeoutMs);

	/** The shadow server: claims QUIC on the session manager's port with the relay's end of a
	 *  datagram socket pair, and waits at most timeoutMs for the answer. fd stays the caller's.
	 *  @param keyed true when the session manager gave a key for the resets (an older one does
	 *  not); the caller wipes key after use
	 *  @param tell true when it was refused and the session manager wants to hear of the login
	 *  (sesman_udp_logged_in)
	 *  @return true when the session manager relays QUIC to it */
	bool sesman_udp_claim_quic(int ctl, int fd, int timeoutMs, uint8_t key[SESMAN_UDP_KEY_LEN],
	                           bool* keyed, bool* tell);

	/** The shadow server, after a good login, when the answer to its claim asked for it. Does not
	 *  wait. */
	bool sesman_udp_logged_in(int ctl);

	/** The session manager, on its end of a new control socket: asks the kernel to name the
	 *  sender of each message (sesman_udp_read_offer's uid). */
	bool sesman_udp_name_senders(int ctl);

	/** The session manager: reads one offer from a control socket that is readable.
	 *  @return 1 with the hash and *fd (close-on-exec, the caller's now); 2 with *fd for a QUIC
	 *  claim (hash untouched); 3 without a descriptor when a waiting server asks for the desktop
	 *  (sesman_door_ask); 4 without one after a login (sesman_udp_logged_in); 0 when the other
	 *  end closed; -1 when the message was none of that, nor a 32-byte hash nor "QUIC" with one
	 *  message socket (any descriptor that came with it is closed already)
	 *  @param uid may be NULL; the user whose process sent it, from the kernel, or -1 when it did
	 *  not say (sesman_udp_name_senders) */
	int sesman_udp_read_offer(int ctl, uint8_t hash[SESMAN_UDP_HASH_LEN], int* fd, int64_t* uid);

	/** The session manager's one-byte answer to an offer. */
	bool sesman_udp_answer(int ctl, bool relayed);

	/** The session manager's no to a QUIC claim that wants to hear of the login. */
	bool sesman_udp_answer_tell(int ctl);

	/** The session manager's yes to a QUIC claim, with the user's key. */
	bool sesman_udp_answer_key(int ctl, const uint8_t key[SESMAN_UDP_KEY_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_UDP_H */
