/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC on UDP (our own transport, not part of MS-RDP*)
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

#ifndef FREERDP_LIB_CORE_QUIC_H
#define FREERDP_LIB_CORE_QUIC_H

/* One QUIC connection (RFC 9000, TLS 1.3 inside, ALPN "rdp-quic/1") on UDP, by default on the
 * connection's own port (FreeRDP_QuicPort 0): RDP-UDP and QUIC share it (udpother.h).
 *
 * Batch 1: the whole RDP connection rides ONE bidirectional stream, the client's first (id 0),
 * byte for byte as on TCP: X.224, the login, MCS, everything. QUIC's TLS replaces RDP's outer TLS:
 * neither side runs a second TLS handshake, and the certificate the QUIC handshake carried is what
 * NLA binds to (transport.c adopts it through freerdp_tls_adopt_certificate()).
 *
 * The library is ngtcp2 with its OpenSSL backend (crypto_ossl, OpenSSL 3.5+; upstream marks that
 * backend experimental). ngtcp2 does no I/O and is not thread safe: one I/O thread per engine (a
 * client connection, or a server listener with all its connections) owns the UDP socket and every
 * ngtcp2 call. The RDP side only touches the stream's buffers, under the connection's lock, and
 * wakes the I/O thread with an event. */

#include <winpr/wtypes.h>
#include <winpr/synch.h>

#include <openssl/x509.h>

#include <freerdp/api.h>
#include <freerdp/settings.h>
#include <freerdp/transport_io.h>

#define QUIC_ALPN_NAME "rdp-quic/1"

/* whom a server's listener takes, flags; 0: every client */
#define QUIC_GATE_HOLD 1 /* nobody new: refused at once */
#define QUIC_GATE_DOOR 2 /* after a Retry only, and at most QUIC_DOOR_CONNS of them */
#define QUIC_DOOR_CONNS 16

typedef struct rdp_quic_conn rdpQuicConn;
typedef struct rdp_quic_listener rdpQuicListener;

#ifdef __cplusplus
extern "C"
{
#endif

	FREERDP_LOCAL void quic_conn_unref(rdpQuicConn* conn);

	/** @brief the owner is done with a connection that no layer took over: closed as by the layer's
	 * Close (a CONNECTION_CLOSE; a client's engine, its thread and socket, stops and is freed), and
	 * the caller's reference dropped. quic_conn_unref() alone leaves a client's engine running. */
	FREERDP_LOCAL void quic_conn_close(rdpQuicConn* conn);

	/** @brief one more reference (quic_conn_unref lets go of it) */
	FREERDP_LOCAL void quic_conn_hold(rdpQuicConn* conn);

	/** @brief stream 0's send side: bytes handed to QUIC (total) and not yet acknowledged by the
	 * peer (unacked; Write() says EAGAIN at QUIC_TX_LIMIT), for the stats socket */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_get_tx(rdpQuicConn* conn, UINT64* total, UINT64* unacked);

	/** @brief the peer's signs of life: received counts its good packets, acked the bytes of
	 * stream 0 it has acknowledged; waiting: some are not yet */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_get_life(rdpQuicConn* conn, UINT64* received, UINT64* acked,
	                                      BOOL* waiting);

	/** @brief send something the peer has to answer now (a PING), instead of after
	 * QUIC_KEEP_ALIVE. Its answer counts as received in quic_conn_get_life(). */
	FREERDP_LOCAL void quic_conn_ask(rdpQuicConn* conn);

	/** @brief server: the client has logged in: it gets tickets for its next connections
	 * (quicticket.h), when a session manager relays it and knows them. Any thread. */
	FREERDP_LOCAL void quic_conn_give_tickets(rdpQuicConn* conn);

	/** @brief client: the server said that the settings' user is logged on: the tickets that came,
	 * and those that still come, are kept for them */
	FREERDP_LOCAL void quic_conn_logged_on(rdpQuicConn* conn, const rdpSettings* settings);

	/** @brief client: the address of this computer that the connection uses, for its whole life:
	 * its socket is never moved to another one
	 * @return FALSE for a server's connection */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_get_own_address(rdpQuicConn* conn, struct sockaddr_storage* own);

	/** @brief the close sends nothing of stream 0 any more and does not wait for the peer */
	FREERDP_LOCAL void quic_conn_drop_unsent(rdpQuicConn* conn);

	/** @brief server: the last bytes were written: our side of stream 0 ends after them (FIN), what
	 * the client still sends is dropped (dropped: how much), until the client has closed, for ms at
	 * most. Its acknowledgement doesn't end the wait: a browser drops what its page has not read
	 * when our CONNECTION_CLOSE comes. Call it on the thread that reads.
	 * @return TRUE if the client closed, FALSE if ms were over */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_linger(rdpQuicConn* conn, UINT32 ms, size_t* dropped);

	/** @brief server: the client is a browser over WebTransport (ALPN h3, /quic-web). Its stream
	 * carries RDP as a TCP connection would, with RDP's own TLS inside: the browser's FreeRDP does
	 * not know it runs over QUIC. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_is_webtransport(rdpQuicConn* conn);

/** Application error code of a CONNECTION_CLOSE (RDP over QUIC's own space): "this QUIC is
 *  served by another user's desktop, connect over TCP". A session manager relays a machine's
 *  QUIC port to one user's server (sesman's README); that server closes another user's
 *  connection with it right after the X.224 cookie, before any credentials. */
#define QUIC_RDP_ERROR_USE_TCP 0x52445054u /* "RDPT" */

	/** @return TRUE when a server's connection came through a session manager's relay; FALSE for a
	 * server's own port, one port with TCP included: whoever logs in there is let in as over TCP */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_is_relayed(rdpQuicConn* conn);

	/** The application error code the CONNECTION_CLOSE carries when the connection closes. */
	FREERDP_LOCAL void quic_conn_set_close_error(rdpQuicConn* conn, UINT64 code);

	/** @return the application error code the peer closed the connection with, 0 when none */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL UINT64 quic_conn_get_peer_close_error(rdpQuicConn* conn);

	/** client: TRUE if it closed because the server sent nothing back after RDP's first request
	 * (QUIC_ANSWER_TIMEOUT): the way after the handshake is broken, TCP may still work */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_got_no_answer(rdpQuicConn* conn);

	/** @brief the certificate the handshake carried: the server's on a client connection, our own
	 * on a server connection. Both are new references (X509_free, sk_X509_pop_free). */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_get_certificate(rdpQuicConn* conn, X509** cert,
	                                             STACK_OF(X509) * *chain);

	/** @brief the peer's address (the client's, on a server connection) */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_get_peer_address(rdpQuicConn* conn,
	                                              struct sockaddr_storage* address, size_t* length);

	/** @brief stream 0 as a transport layer. The layer takes over the caller's reference. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL rdpTransportLayer* quic_conn_new_layer(rdpQuicConn* conn,
	                                                     rdpTransport* transport);

	/** @brief client: resolve, QUIC handshake (ALPN rdp-quic/1, SNI = hostname unless an address),
	 * open stream 0. Blocks up to timeout ms. nullptr if nothing answered: the caller falls back to
	 * TCP; nullptr with *refused set if the congestion control was refused (a name not known, or a
	 * server that does not send with the one /quic-cc named): no TCP then. The certificate is NOT
	 * verified here: the caller does that before any RDP byte. The context's abort event ends the
	 * wait at once. context may be nullptr (tests). */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL rdpQuicConn* quic_client_connect(rdpContext* context, const char* hostname,
	                                               UINT16 port, DWORD timeout, BOOL* refused);

	/** @brief client: does QUIC answer at hostname:port? A handshake as above, closed at once.
	 * Blocks up to timeout ms, or until the event cancel is set (FALSE then). often: it is asked
	 * again and again, its results are for a debug log only. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_client_answers(const char* hostname, UINT16 port, DWORD timeout,
	                                       HANDLE cancel, BOOL often);

	FREERDP_LOCAL void quic_listener_free(rdpQuicListener* listener);

	/** @brief server: listen on UDP bind_address:port with the server certificate and key of
	 * settings (FreeRDP_RdpServerCertificate, FreeRDP_RdpServerRsaKey) */
	WINPR_ATTR_MALLOC(quic_listener_free, 1)
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL rdpQuicListener* quic_listener_new(const char* bind_address, UINT16 port,
	                                                 const rdpSettings* settings);

	/** @brief server: RDP over QUIC through a relay socket instead of a UDP socket of its own: each
	 * message on fd is a client's datagram with a header naming the client (udpother.h), from the
	 * UDP listener that owns the port (freerdp_udp_listener_set_other()). The listener owns fd on
	 * success.
	 * @param manager TRUE when that UDP listener is a session manager's, which relays every user's
	 * clients here (quic_conn_is_relayed()); FALSE for this server's own (one port with TCP)
	 * @param resetKey 32 bytes (QUIC_RESET_KEY_LEN, quic_cid.h) that this server and the one after
	 * it share, copied: a client of a server that is gone is then told so (a stateless reset)
	 * instead of waiting for its idle timeout; nullptr: it waits
	 * @param gate QUIC_GATE_*: held, a new client is refused at once (CONNECTION_REFUSED); those
	 * that are in go on. Read by the engine's thread as long as the listener is there */
	WINPR_ATTR_MALLOC(quic_listener_free, 1)
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL rdpQuicListener* quic_listener_new_relay(int fd, BOOL manager,
	                                                       const rdpSettings* settings,
	                                                       const BYTE* resetKey, LONG* gate);

	/** @brief quic_listener_new_relay(): TRUE once the relay's other end closed; the listener gets
	 * no datagrams any more, for good */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_listener_relay_closed(rdpQuicListener* listener);

	/** @brief set while a connection waits in quic_listener_accept(); may also be set with none
	 * waiting, so a caller loops accept() until it returns NULL */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL HANDLE quic_listener_get_event(rdpQuicListener* listener);

	/** @brief the next connection whose handshake is done and whose client opened stream 0, with a
	 * reference for the caller, or nullptr */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL rdpQuicConn* quic_listener_accept(rdpQuicListener* listener);

	/** @brief the congestion control this end sends with, and (client) the one the server said it
	 * sends with, nullptr if it did not say; names as logged ("BBR", "CUBIC", "Reno") */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_conn_get_congestion_control(rdpQuicConn* conn, const char** here,
	                                                    const char** peer);

	/** @brief a client that named a congestion control (named, as logged: "BBRv3", "CUBIC", "Reno")
	 * and a server that answered with answer (nullptr: an older server that does not say): TRUE and
	 * why (what the user can do) if the client must refuse the connection */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_cc_refused(const char* named, const char* answer, char* why,
	                                   size_t size);

	/** @brief tests: drop this percentage (0-100) of the datagrams the engine sends and receives */
	FREERDP_LOCAL void quic_set_test_loss(double percent);

	/** @brief tests only: how many connections the listener has, handshakes included */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL size_t quic_listener_count(rdpQuicListener* listener);

	/** @brief tests only: where in its pass the client's I/O thread stands still */
	typedef enum
	{
		QUIC_FREEZE_WAITING = 0,   /**< before it waits, once something sent is not acknowledged */
		QUIC_FREEZE_BEFORE_READ,   /**< woken up, nothing read yet */
		QUIC_FREEZE_IN_PACKET,     /**< a packet is read, its time not noted yet */
		QUIC_FREEZE_AFTER_PACKET,  /**< between two packets */
		QUIC_FREEZE_BEFORE_SERVICE /**< all packets read, timers and sending next */
	} quicTestFreeze;

	/** @brief tests only: a client's I/O thread stands still once, at that place, and finds the
	 * clocks of this process' QUIC (both ends) ms later. deviceAsleep: only the clock that counts
	 * the device's sleep has moved on */
	FREERDP_LOCAL void quic_set_test_freeze(UINT32 ms, BOOL deviceAsleep, quicTestFreeze where);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_CORE_QUIC_H */
