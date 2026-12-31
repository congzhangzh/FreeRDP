/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Network Transport Layer
 *
 * Copyright 2011 Vic Lee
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

#ifndef FREERDP_LIB_CORE_TRANSPORT_H
#define FREERDP_LIB_CORE_TRANSPORT_H

typedef enum
{
	TRANSPORT_LAYER_TCP,
	TRANSPORT_LAYER_TLS,
	TRANSPORT_LAYER_NAMEDPIPE,
	TRANSPORT_LAYER_TSG,
	TRANSPORT_LAYER_TSG_TLS,
	TRANSPORT_LAYER_CLOSED
} TRANSPORT_LAYER;

#include "tcp.h"
#include "nla.h"
#include "rdstls.h"

#include "gateway/tsg.h"

#include <winpr/sspi.h>
#include <winpr/wlog.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/stream.h>
#include <winpr/collections.h>

#include <freerdp/api.h>

#include <time.h>
#include <freerdp/types.h>
#include <freerdp/settings.h>
#include <freerdp/transport_io.h>

#include "state.h"

typedef state_run_t (*TransportRecv)(rdpTransport* transport, wStream* stream, void* extra);

WINPR_ATTR_MALLOC(Stream_Release, 1)
WINPR_ATTR_NODISCARD
FREERDP_LOCAL wStream* transport_send_stream_init(rdpTransport* transport, size_t size);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_connect(rdpTransport* transport, const char* hostname, UINT16 port,
                                     DWORD timeout);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_connect_childsession(rdpTransport* transport);

/** Say why the connection ended, in one line for people ("QUIC: nothing heard from the server
 * for 30 s"); the first reason after a connect stays. */
FREERDP_LOCAL void transport_set_end_reason(rdpTransport* transport, const char* why);
/** Say who ended the connection: the other side closed it, or (FALSE) the line broke; the first
 * word after a connect stays, see freerdp_is_closed_by_server() */
FREERDP_LOCAL void transport_set_closed(rdpTransport* transport, BOOL closed);

/**! \brief Attach a socket to the transport layer
 *
 * The ownership of the socket provided by \b sockfd is taken if and only if the function is
 * successful. In such a case the caller must no longer close or otherwise use the socket. If the
 * function fails it is up to the caller to close the socket.
 *
 * The implementation can be overridden by
 * transport_set_io_callbacks(rdpTransportIo::TransportAttach)
 *
 * \param transport The transport instance to attach the socket to
 * \param sockfd The socket to attach to the transport
 *
 * \return \b TRUE in case of success, \b FALSE otherwise.
 */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_attach(rdpTransport* transport, int sockfd);

/**! \brief Attach a transport layer
 *
 * The ownership of the transport layer provided by \b layer is taken if and only if the function is
 * successful. In such a case the caller must no longer free or otherwise use the layer. If the
 * function fails it is up to the caller to free the layer.
 *
 * The implementation can be overridden by
 * transport_set_io_callbacks(rdpTransportIo::AttachLayer)
 *
 * \param transport The transport instance to attach the socket to
 * \param layer The layer to attach to the transport
 *
 * \return \b TRUE in case of success, \b FALSE otherwise.
 */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_attach_layer(rdpTransport* transport, rdpTransportLayer* layer);

typedef struct rdp_quic_conn rdpQuicConn;

/**
 * \brief Attach a server-side QUIC connection (stream 0) to the transport (WITH_QUIC only)
 *
 * The transport takes over the caller's reference. QUIC's TLS handshake stands for RDP's outer
 * TLS: transport_accept_tls() then only keeps our certificate's public key for NLA.
 *
 * \since version 3.35.0
 */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_attach_quic(rdpTransport* transport, rdpQuicConn* conn);

/** The peer's signs of life, see freerdp_get_life() */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_get_life(rdpTransport* transport, UINT64* received, UINT64* acked,
                                      BOOL* waiting);

/** see freerdp_is_address_gone() */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_is_address_gone(rdpTransport* transport);

/** see freerdp_drop_unsent() */
FREERDP_LOCAL void transport_drop_unsent(rdpTransport* transport);

/** Sends something the peer has to answer, see freerdp_ask_for_life() */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_ask_for_life(rdpTransport* transport);

/** server: the attached QUIC connection's send side (quic_conn_get_tx); FALSE without one */
WINPR_ATTR_NODISCARD
/* rdpMetrics::Transport names a multitransport tunnel beside the main connection: "TCP + RDP-UDP
 * (UDP host:port)". The same call with another tunnel text renames it, nullptr names the main
 * connection alone again. */
FREERDP_LOCAL void transport_set_tunnel_name(rdpTransport* transport, const char* tunnel);

/* client: the transport mode the user named (FreeRDP_TransportMode) cannot be kept: the words go
 * to the log and to rdpMetrics::TransportRefusal, the connection's error is
 * FREERDP_ERROR_CONNECT_TRANSPORT_FAILED (unless one is set), and the caller ends the connection.
 * Never a quiet change of transport. */
WINPR_ATTR_FORMAT_ARG(2, 3)
FREERDP_LOCAL void transport_refuse(rdpTransport* transport, WINPR_FORMAT_ARG const char* fmt, ...);

FREERDP_LOCAL BOOL transport_get_quic_tx(rdpTransport* transport, UINT64* total, UINT64* unacked);

/** server: quic_conn_give_tickets(), nothing if the transport isn't QUIC */
FREERDP_LOCAL void transport_quic_give_tickets(rdpTransport* transport);

/** client: quic_conn_logged_on(), nothing if the transport isn't QUIC */
FREERDP_LOCAL void transport_quic_logged_on(rdpTransport* transport);

/** server: freerdp_peer_quic_linger() (listener_quic.h), -1 if the transport isn't QUIC */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL int transport_quic_linger(rdpTransport* transport, UINT32 ms, size_t* dropped);

/** server: TRUE when the transport is a QUIC connection a session manager relayed */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_quic_is_relayed(rdpTransport* transport);

/** server: the QUIC connection closes with "connect over TCP" (QUIC_RDP_ERROR_USE_TCP) */
FREERDP_LOCAL void transport_quic_close_use_tcp(rdpTransport* transport);

/** client: TRUE when the server closed the QUIC connection with QUIC_RDP_ERROR_USE_TCP */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_quic_closed_use_tcp(rdpTransport* transport);

/** client: the next transport_connect() takes TCP, named for the client's notice */
FREERDP_LOCAL void transport_quic_use_tcp(rdpTransport* transport);

/* client: TRUE if the QUIC connection closed because the server sent nothing back after RDP's
 * first request (the way after the handshake is broken): the same request goes over TCP */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_quic_no_answer(rdpTransport* transport);

FREERDP_LOCAL BOOL transport_disconnect(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_connect_rdp(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_connect_tls(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_connect_nla(rdpTransport* transport, BOOL earlyUserAuth);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_connect_rdstls(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_connect_aad(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_accept_rdp(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_accept_tls(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_accept_nla(rdpTransport* transport, BOOL ext);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_accept_rdstls(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL int transport_read_pdu(rdpTransport* transport, wStream* s);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL int transport_write(rdpTransport* transport, wStream* s);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_get_public_key(rdpTransport* transport, const BYTE** data,
                                            DWORD* length);

/** The address of the server when the main connection runs directly over TCP. */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_get_peer_address(rdpTransport* transport,
                                              struct sockaddr_storage* address, size_t* length);

/** Local address of the main connection; only available for direct TCP. */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_get_local_address(rdpTransport* transport,
                                               struct sockaddr_storage* address, size_t* length);

#if defined(WITH_FREERDP_DEPRECATED)
FREERDP_LOCAL void transport_get_fds(rdpTransport* transport, void** rfds, int* rcount);
#endif

WINPR_ATTR_NODISCARD
FREERDP_LOCAL int transport_check_fds(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL DWORD transport_get_event_handles(rdpTransport* transport, HANDLE* events,
                                                DWORD nCount);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL HANDLE transport_get_front_bio(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_set_blocking_mode(rdpTransport* transport, BOOL blocking);

FREERDP_LOCAL void transport_set_gateway_enabled(rdpTransport* transport, BOOL GatewayEnabled);
FREERDP_LOCAL void transport_set_nla_mode(rdpTransport* transport, BOOL NlaMode);
FREERDP_LOCAL void transport_set_rdstls_mode(rdpTransport* transport, BOOL RdstlsMode);
FREERDP_LOCAL void transport_set_aad_mode(rdpTransport* transport, BOOL AadMode);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_is_write_blocked(rdpTransport* transport);

FREERDP_LOCAL int transport_drain_output_buffer(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_io_callback_set_event(rdpTransport* transport, BOOL set);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL const rdpTransportIo* transport_get_io_callbacks(const rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_set_io_callbacks(rdpTransport* transport,
                                              const rdpTransportIo* io_callbacks);

FREERDP_LOCAL BOOL transport_set_nla(rdpTransport* transport, rdpNla* nla);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL rdpNla* transport_get_nla(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_set_tls(rdpTransport* transport, rdpTls* tls);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL rdpTls* transport_get_tls(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_set_tsg(rdpTransport* transport, rdpTsg* tsg);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL rdpTsg* transport_get_tsg(rdpTransport* transport);

WINPR_ATTR_MALLOC(Stream_Release, 1)
WINPR_ATTR_NODISCARD
FREERDP_LOCAL wStream* transport_take_from_pool(rdpTransport* transport, size_t size);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL UINT64 transport_get_bytes_sent(rdpTransport* transport, BOOL resetCount);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_have_more_bytes_to_read(rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL TRANSPORT_LAYER transport_get_layer(rdpTransport* transport);

FREERDP_LOCAL BOOL transport_set_layer(rdpTransport* transport, TRANSPORT_LAYER layer);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_get_blocking(const rdpTransport* transport);

FREERDP_LOCAL BOOL transport_set_blocking(rdpTransport* transport, BOOL blocking);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_set_connected_event(rdpTransport* transport);

/** Client: a write failed, and what the server sent before it closed is still to be read:
 * transport_check_fds() does it */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_has_last_words(const rdpTransport* transport);
/** ... and that is being read now: only the end's reason and another server count */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_reads_last_words(const rdpTransport* transport);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL transport_set_recv_callbacks(rdpTransport* transport, TransportRecv recv,
                                                void* extra);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL int transport_tcp_connect(rdpTransport* transport, const char* hostname, int port,
                                        DWORD timeout);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL rdpTransportLayer*
transport_connect_layer(rdpTransport* transport, const char* hostname, int port, DWORD timeout);

FREERDP_LOCAL void transport_free(rdpTransport* transport);

WINPR_ATTR_MALLOC(transport_free, 1)
WINPR_ATTR_NODISCARD
FREERDP_LOCAL rdpTransport* transport_new(rdpContext* context);

FREERDP_LOCAL void transport_set_early_user_auth_mode(rdpTransport* transport, BOOL EUAMode);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL const BIO_METHOD* BIO_s_transport_layer(void);

#endif /* FREERDP_LIB_CORE_TRANSPORT_H */
