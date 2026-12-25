/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Transmission Control Protocol (TCP)
 *
 * Copyright 2011 Vic Lee
 * Copyright 2011 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#ifndef FREERDP_LIB_CORE_TCP_H
#define FREERDP_LIB_CORE_TCP_H

#include <winpr/windows.h>

#include <freerdp/types.h>
#include <freerdp/settings.h>
#include <freerdp/freerdp.h>
#include <freerdp/api.h>
#include <freerdp/transport_io.h>

#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/stream.h>
#include <winpr/winsock.h>
#include <winpr/crypto.h>

#include <openssl/bio.h>

#include <freerdp/utils/ringbuffer.h>

#define BIO_TYPE_TSG 65
#define BIO_TYPE_SIMPLE 66
#define BIO_TYPE_BUFFERED 67
#define BIO_TYPE_NAMEDPIPE 69

#define BIO_C_SET_SOCKET 1101
#define BIO_C_GET_SOCKET 1102
#define BIO_C_GET_EVENT 1103
#define BIO_C_SET_NONBLOCK 1104
#define BIO_C_READ_BLOCKED 1105
#define BIO_C_WRITE_BLOCKED 1106
#define BIO_C_WAIT_READ 1107
#define BIO_C_WAIT_WRITE 1108
#define BIO_C_SET_HANDLE 1109
#define BIO_C_SET_REPLYING 1110
#define BIO_C_GET_TCP_LAYER_SOCKET 1111 /* int*: of a freerdp_tcp_connect_layer() */
/* int*: how reading from such a layer ended, 0: the other side closed it. Returns 1 once it has.
 * The errno after a BIO_read() may be another's: TLS answers a reset with an alert, that fails too
 */
#define BIO_C_GET_READ_END 1112

WINPR_ATTR_NODISCARD
static inline long BIO_set_socket(BIO* b, SOCKET s, long c)
{
	return BIO_ctrl(b, BIO_C_SET_SOCKET, c, (void*)(intptr_t)s);
}

static inline long BIO_get_socket(BIO* b, SOCKET* c)
{
	return BIO_ctrl(b, BIO_C_GET_SOCKET, 0, c);
}

static inline long BIO_get_event(BIO* b, HANDLE* c)
{
	return BIO_ctrl(b, BIO_C_GET_EVENT, 0, (void*)c);
}

static inline long BIO_set_handle(BIO* b, HANDLE h)
{
	return BIO_ctrl(b, BIO_C_SET_HANDLE, 0, h);
}

static inline long BIO_set_nonblock(BIO* b, long c)
{
	return BIO_ctrl(b, BIO_C_SET_NONBLOCK, c, nullptr);
}

WINPR_ATTR_NODISCARD
static inline long BIO_read_blocked(BIO* b)
{
	return BIO_ctrl(b, BIO_C_READ_BLOCKED, 0, nullptr);
}

WINPR_ATTR_NODISCARD
static inline long BIO_write_blocked(BIO* b)
{
	return BIO_ctrl(b, BIO_C_WRITE_BLOCKED, 0, nullptr);
}

static inline long BIO_wait_read(BIO* b, long c)
{
	return BIO_ctrl(b, BIO_C_WAIT_READ, c, nullptr);
}

WINPR_ATTR_NODISCARD
static inline long BIO_wait_write(BIO* b, long c)
{
	return BIO_ctrl(b, BIO_C_WAIT_WRITE, c, nullptr);
}

/* Tell the buffered socket BIO that the writes that follow are replies to what is being read,
 * which no writer waits for: it bounds what of them is pending for a peer that does not read. */
static inline long BIO_set_replying(BIO* b, long c)
{
	return BIO_ctrl(b, BIO_C_SET_REPLYING, c, nullptr);
}

WINPR_ATTR_NODISCARD
FREERDP_LOCAL const BIO_METHOD* BIO_s_simple_socket(void);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL const BIO_METHOD* BIO_s_buffered_socket(void);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL freerdp_tcp_set_keep_alive_mode(const rdpSettings* settings, int sockfd);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL int freerdp_tcp_connect(rdpContext* context, const char* hostname, int port,
                                      DWORD timeout);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL int freerdp_tcp_default_connect(rdpContext* context, rdpSettings* settings,
                                              const char* hostname, int port, DWORD timeout);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL rdpTransportLayer*
freerdp_tcp_connect_layer(rdpContext* context, const char* hostname, int port, DWORD timeout);

/* the socket of a layer made by freerdp_tcp_connect_layer(), -1 for any other layer */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL int freerdp_tcp_layer_get_socket(const rdpTransportLayer* layer);

/** How reading from a freerdp_tcp_connect_layer() ended: 0 when the other side closed it, else the
 * socket's error. @return FALSE while it has not */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL freerdp_tcp_layer_get_read_end(const rdpTransportLayer* layer, int* error);

/** The peer's signs of life on a TCP connection. The system tells how long ago something came, not
 *  how often: a time later than the last one seen counts as one more. */
typedef struct
{
	UINT64 received;
	UINT64 acked;
	UINT64 lastReceived; /* ms, GetTickCount64() */
	UINT64 lastAcked;
	BOOL asked; /* the keep-alive's delay is shortened, see freerdp_tcp_ask() */
	BOOL addressSeen; /* see freerdp_tcp_is_address_gone() */
} rdpTcpLife;

/** @param waiting something was sent that the peer has not confirmed
 *  @return FALSE where the system does not tell (all but Linux), or for no TCP socket: nothing is
 *          known then, life and waiting stay as they are */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL freerdp_tcp_get_life(const rdpSettings* settings, int sockfd, rdpTcpLife* life,
                                        BOOL* waiting);

/** Lets the system's keep-alive ask the peer now, if the connection was quiet for a second. The
 *  answer counts as acked. The delay of the settings is back with the next sign of life.
 *  @return FALSE without a keep-alive, or where freerdp_tcp_get_life() can't see its answer */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL freerdp_tcp_ask(const rdpSettings* settings, int sockfd, rdpTcpLife* life);

/** Whether this computer has lost the address the connection uses: nothing can arrive any more. An
 *  address that is still listed is there, also a deprecated one. One that never was listed (a
 *  transparent proxy's) can't get lost.
 *  @return FALSE too where nothing can be said: 127.0.0.1 and ::1, no TCP socket, no list of the
 *          addresses, all systems but Linux */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL freerdp_tcp_is_address_gone(int sockfd, rdpTcpLife* life);

/** The same for another connection's own address, QUIC's */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL freerdp_tcp_is_own_address_gone(const struct sockaddr* own, rdpTcpLife* life);

#if defined(__linux__)
struct ifaddrs;
/** @return 1 own is in the list, 0 it isn't, -1 that says nothing */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL int freerdp_tcp_find_address(const struct ifaddrs* list, const struct sockaddr* own);
#endif

/** The close of the socket ends the connection at once and throws away what is still to be sent */
FREERDP_LOCAL void freerdp_tcp_drop_unsent(int sockfd);

WINPR_ATTR_MALLOC(free, 1)
WINPR_ATTR_NODISCARD
FREERDP_LOCAL char* freerdp_tcp_get_peer_address(SOCKET sockfd);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL struct addrinfo* freerdp_tcp_resolve_host(const char* hostname, int port,
                                                        int ai_flags);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL char* freerdp_tcp_address_to_string(const struct sockaddr_storage* addr, BOOL* pIPv6);

FREERDP_LOCAL BOOL freerdp_tcp_set_nodelay(wLog* log, DWORD level, int sockfd);

#endif /* FREERDP_LIB_CORE_TCP_H */
