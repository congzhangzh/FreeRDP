/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * One UDP port for RDP-UDP and RDP over QUIC: the datagrams the UDP listener hands on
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

#ifndef FREERDP_LIB_CORE_UDPOTHER_H
#define FREERDP_LIB_CORE_UDPOTHER_H

/* RDP-UDP ([MS-RDPEUDP]) and RDP over QUIC (quic.h) share one UDP port, as WebRTC shares one
 * for STUN, DTLS and RTP (RFC 9443): the UDP listener (udplistener.h) owns the port, keeps the
 * datagrams of RDP-UDP tunnels, and hands every other one on, over a socket, to the one who
 * serves QUIC (freerdp_udp_listener_set_other()). Each new sender is sorted by its first
 * datagram:
 *
 * - an RDP-UDP SYN: snSourceAck -1 (FF FF FF FF), the RDPUDP_FLAG_SYN flag, at least
 *   RDPUDP_MIN_MTU (1132) bytes, the cookie hash of a session ([MS-RDPEUDP] 2.2.2.5,
 *   rdpudp_get_syn_cookie_hash()). Its first byte is 0xFF.
 * - a QUIC v1 Initial (RFC 9000 17.2.2): the long header form with the fixed bit (first byte
 *   0xC0-0xCF once header protection masks its low 4 bits), version 00000001, in a datagram of
 *   at least 1200 bytes (RFC 9000 14.1). udpother_is_quic_initial().
 *
 * Nothing else starts a sender. After its first datagram a sender is sorted by its address: a
 * tunnel's address is bound to its flow, a QUIC sender's to its route, so later RDP-UDP
 * datagrams (any first byte: snSourceAck counts on) and QUIC short headers (0x40-0x7F) go where
 * the first one went.
 *
 * A QUIC client keeps its connection when its address changes (RFC 9000 9: a router that gives it
 * another port, Wi-Fi to mobile data), and goes on with short headers from there. A short header
 * from an unknown address is therefore handed on too, udpother_is_quic_short(), but the address is
 * only a candidate until QUIC's server answers it: that one alone can tell, by the connection ID
 * and the packet's encryption, whether it belongs to a connection.
 *
 * On the socket between the listener and QUIC's server, each message is one datagram with a
 * header: to the server it names the client who sent it, from the server the client to send it
 * to. Both ends are on one computer; the listener sends only to clients that sent it QUIC. A
 * message with UDPOTHER_ANSWER_ONLY, from the server only, does not make its receiver a client: a
 * stateless reset (quic_cid.h) goes to whoever sent a packet of a connection that is gone, and
 * strangers who get one must not take the places of clients.
 *
 * While nobody serves QUIC, the listener may keep the first packets of new clients for the next
 * server (freerdp_udp_listener_keep_other()). It tells a server so, UDPOTHER_KEEPS; a server that
 * takes nobody new because its desktop ends then gives a client's first packet back,
 * UDPOTHER_KEEP, and refuses it only when the listener keeps none. Each side drops a message it
 * does not know. */

#include <string.h>

#include <winpr/wtypes.h>
#include <winpr/winsock.h>

/** the header: [0] UDPOTHER_VERSION, [1] 4 or 6, [2..3] the port, [4..19] the address (IPv4 in
 *  the first 4 bytes), [20..23] the IPv6 scope id; numbers in network byte order */
#define UDPOTHER_VERSION 1
/** in place of UDPOTHER_VERSION: a listener that does not know it drops the message */
#define UDPOTHER_ANSWER_ONLY 2
/** from the listener, the header alone: [1] is 1 when it keeps first packets, 0 when not */
#define UDPOTHER_KEEPS 3
/** from the server: the first packet of the client the header names, for the next server */
#define UDPOTHER_KEEP 4
/** from the server, the header alone: a client has logged in, a ticket for its next connection is
 *  wanted (quicticket.h). From the listener, its answer: the header, then the ticket. An older
 *  listener or server drops both */
#define UDPOTHER_TICKET 5
#define UDPOTHER_HEADER 24

/** the smallest datagram that carries a client's first QUIC packet (RFC 9000 14.1) */
#define UDPOTHER_QUIC_MIN_INITIAL 1200

/** TRUE when data is a client's first QUIC v1 datagram: an Initial packet first (RFC 9000
 *  17.2.2; a 0-RTT packet may follow it in the same datagram) in at least 1200 bytes */
static inline BOOL udpother_is_quic_initial(const BYTE* data, size_t length)
{
	if (!data || (length < UDPOTHER_QUIC_MIN_INITIAL))
		return FALSE;
	/* long header form, fixed bit, packet type 0 (Initial): 0xC0-0xCF */
	if ((data[0] & 0xF0) != 0xC0)
		return FALSE;
	return (data[1] == 0) && (data[2] == 0) && (data[3] == 0) && (data[4] == 1);
}

/** the smallest QUIC packet with a short header that can be valid (RFC 9000 10.3) */
#define UDPOTHER_QUIC_MIN_SHORT 21

/** TRUE when data may be a QUIC v1 packet of a connection that is up: short header form with the
 *  fixed bit (RFC 9000 17.3.1) */
static inline BOOL udpother_is_quic_short(const BYTE* data, size_t length)
{
	return data && (length >= UDPOTHER_QUIC_MIN_SHORT) && ((data[0] & 0xC0) == 0x40);
}

/** writes the header for addr; FALSE for a family other than IPv4 and IPv6 */
static inline BOOL udpother_encode(BYTE header[UDPOTHER_HEADER], const struct sockaddr* addr,
                                   size_t addrlen)
{
	memset(header, 0, UDPOTHER_HEADER);
	header[0] = UDPOTHER_VERSION;
	if ((addr->sa_family == AF_INET) && (addrlen >= sizeof(struct sockaddr_in)))
	{
		const struct sockaddr_in* in = (const struct sockaddr_in*)addr;
		header[1] = 4;
		memcpy(&header[2], &in->sin_port, 2);
		memcpy(&header[4], &in->sin_addr, 4);
		return TRUE;
	}
	if ((addr->sa_family == AF_INET6) && (addrlen >= sizeof(struct sockaddr_in6)))
	{
		const struct sockaddr_in6* in6 = (const struct sockaddr_in6*)addr;
		header[1] = 6;
		memcpy(&header[2], &in6->sin6_port, 2);
		memcpy(&header[4], &in6->sin6_addr, 16);
		const UINT32 scope = (UINT32)in6->sin6_scope_id;
		header[20] = (BYTE)(scope >> 24);
		header[21] = (BYTE)(scope >> 16);
		header[22] = (BYTE)(scope >> 8);
		header[23] = (BYTE)scope;
		return TRUE;
	}
	return FALSE;
}

/** reads the header of a message of length bytes into addr; FALSE when it is not one */
static inline BOOL udpother_decode(const BYTE* message, size_t length,
                                   struct sockaddr_storage* addr, size_t* addrlen)
{
	memset(addr, 0, sizeof(*addr));
	if (!message || (length < UDPOTHER_HEADER) || (message[0] != UDPOTHER_VERSION))
		return FALSE;
	if (message[1] == 4)
	{
		struct sockaddr_in* in = (struct sockaddr_in*)addr;
		in->sin_family = AF_INET;
		memcpy(&in->sin_port, &message[2], 2);
		memcpy(&in->sin_addr, &message[4], 4);
		*addrlen = sizeof(*in);
		return TRUE;
	}
	if (message[1] == 6)
	{
		struct sockaddr_in6* in6 = (struct sockaddr_in6*)addr;
		in6->sin6_family = AF_INET6;
		memcpy(&in6->sin6_port, &message[2], 2);
		memcpy(&in6->sin6_addr, &message[4], 16);
		in6->sin6_scope_id = ((UINT32)message[20] << 24) | ((UINT32)message[21] << 16) |
		                     ((UINT32)message[22] << 8) | (UINT32)message[23];
		*addrlen = sizeof(*in6);
		return TRUE;
	}
	return FALSE;
}

#endif /* FREERDP_LIB_CORE_UDPOTHER_H */
