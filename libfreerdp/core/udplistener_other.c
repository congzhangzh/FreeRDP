/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Server UDP listener: the datagrams that are no RDP-UDP (RDP over QUIC on the same port)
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

#include <string.h>

#include <winpr/assert.h>
#include <winpr/cast.h>
#include <winpr/interlocked.h>
#include <winpr/sysinfo.h>
#include <winpr/winsock.h>

#include <freerdp/log.h>

#include "udpother.h"
#include "udplistener_internal.h"

#define TAG FREERDP_TAG("core.udplistener")

/* the largest answer otherAnswer may write (a QUIC CONNECTION_CLOSE is far smaller) */
#define UDPLISTENER_ANSWER_MAX 512

/* ending back to 0 (it is 0 or 1) */
static void udplistener_other_not_ending(udpListenerOther* other)
{
	const LONG was = InterlockedCompareExchange(&other->ending, 0, 1);
	WINPR_UNUSED(was);
}

/* Caller holds the lock. */
static udpListenerRoute* udplistener_candidate_find(udpListenerOther* other,
                                                    const struct sockaddr_storage* addr,
                                                    size_t addrlen)
{
	for (size_t x = 0; x < other->candidateCount; x++)
	{
		if (udpsocket_address_equal(&other->candidates[x].addr, (const struct sockaddr*)addr,
		                            addrlen))
			return &other->candidates[x];
	}
	return nullptr;
}

/* Caller holds the lock. In a full table the one heard longest ago makes room. */
static udpListenerRoute* udplistener_candidate_add(udpListenerOther* other,
                                                   const struct sockaddr_storage* addr,
                                                   size_t addrlen)
{
	if (addrlen > sizeof(other->candidates[0].addr))
		return nullptr;
	udpListenerRoute* candidate = &other->candidates[0];
	if (other->candidateCount < UDPLISTENER_CANDIDATES)
		candidate = &other->candidates[other->candidateCount++];
	else
	{
		for (size_t x = 1; x < other->candidateCount; x++)
		{
			if (other->candidates[x].seen < candidate->seen)
				candidate = &other->candidates[x];
		}
	}
	memset(candidate, 0, sizeof(*candidate));
	memcpy(&candidate->addr, addr, addrlen);
	candidate->addrlen = addrlen;
	return candidate;
}

/* Caller holds the lock. */
static udpListenerRoute* udplistener_route_find(udpListenerOther* other,
                                                const struct sockaddr_storage* addr, size_t addrlen)
{
	for (size_t x = 0; x < other->routeCount; x++)
	{
		if (udpsocket_address_equal(&other->routes[x].addr, (const struct sockaddr*)addr, addrlen))
			return &other->routes[x];
	}
	return nullptr;
}

/* Caller holds the lock. A full table first forgets the routes idle past
 * UDPLISTENER_ROUTE_IDLE_MS; nullptr when it is still full. */
static udpListenerRoute* udplistener_route_add(udpListenerOther* other,
                                               const struct sockaddr_storage* addr, size_t addrlen)
{
	if (addrlen > sizeof(other->routes[0].addr))
		return nullptr;
	if (other->routeCount >= UDPLISTENER_ROUTES)
	{
		const UINT64 now = GetTickCount64();
		size_t kept = 0;
		for (size_t x = 0; x < other->routeCount; x++)
		{
			if (now - other->routes[x].seen <= UDPLISTENER_ROUTE_IDLE_MS)
				other->routes[kept++] = other->routes[x];
		}
		other->routeCount = kept;
	}
	if (other->routeCount >= UDPLISTENER_ROUTES)
		return nullptr;
	udpListenerRoute* route = &other->routes[other->routeCount++];
	memset(route, 0, sizeof(*route));
	memcpy(&route->addr, addr, addrlen);
	route->addrlen = addrlen;
	return route;
}

/* Sends from the local address the client sent to, or lets the system choose when that address
 * is gone. Caller holds the lock (the socket stays open). */
static void udplistener_other_send(SOCKET sockfd, const struct sockaddr_storage* to, size_t tolen,
                                   const udpLocalAddress* local, const BYTE* data, size_t length)
{
	if (local->valid)
	{
		if (udpsocket_send_from(sockfd, to, tolen, local, data, length))
			return;
		int error = 0;
		if (!udpsocket_source_address_unavailable(&error))
		{
			/* a lost datagram is the protocol's to resend */
			WLog_DBG(TAG, "a datagram for another protocol was not sent (error %d)", error);
			return;
		}
	}
	if (_sendto(sockfd, (const char*)data, WINPR_ASSERTING_INT_CAST(int, length), 0,
	            (const struct sockaddr*)to, WINPR_ASSERTING_INT_CAST(int, tolen)) < 0)
		WLog_DBG(TAG, "a datagram for another protocol was not sent (error %d)", WSAGetLastError());
}

/* Caller holds the lock. QUIC's server answers a candidate: it knows the connection, the client
 * moved there. Its route, nullptr when the table is full. */
static udpListenerRoute* udplistener_candidate_accept(udpListenerOther* other,
                                                      udpListenerRoute* candidate)
{
	const udpListenerRoute moved = *candidate;
	*candidate = other->candidates[--other->candidateCount];
	udpListenerRoute* route = udplistener_route_add(other, &moved.addr, moved.addrlen);
	if (!route)
		return nullptr;
	route->sockfd = moved.sockfd;
	route->local = moved.local;
	route->seen = moved.seen;
	WLog_INFO(TAG, "a QUIC client goes on from another address");
	return route;
}

void udplistener_other_receive(freerdp_udp_listener* listener, const udpListenerSocket* sock,
                               const struct sockaddr_storage* addr, size_t addrlen,
                               const udpLocalAddress* local, const BYTE* data, size_t length)
{
	WINPR_ASSERT(listener);
	WINPR_ASSERT(sock);
	WINPR_ASSERT(addr);
	WINPR_ASSERT(local);

	udpListenerOther* other = &listener->other;
	const BOOL open = (other->sockfd != INVALID_SOCKET) &&
	                  (InterlockedCompareExchange(&other->ending, 0, 0) == 0);
	udpListenerRoute* route = open ? udplistener_route_find(other, addr, addrlen) : nullptr;
	if (!route && open && udpother_is_quic_short(data, length))
	{
		/* maybe a client whose address changed: QUIC's server can tell */
		route = udplistener_candidate_find(other, addr, addrlen);
		if (!route)
			route = udplistener_candidate_add(other, addr, addrlen);
	}
	if (!route)
	{
		/* a new sender: only a QUIC Initial starts one (udpother.h); with nobody to serve QUIC, the
		 * packet of a connection that is gone gets an answer too */
		if (!udpother_is_quic_initial(data, length) &&
		    (open || !udpother_is_quic_short(data, length)))
		{
			WLog_DBG(TAG, "discarding a datagram from an unrecognized client");
			return;
		}
		if (!open)
		{
			BYTE out[UDPLISTENER_ANSWER_MAX];
			const size_t n = listener->otherAnswer
			                     ? listener->otherAnswer(listener->otherAnswerCustom,
			                                             (const struct sockaddr*)addr, data, length,
			                                             out, sizeof(out))
			                     : 0;
			if ((n > 0) && (n <= sizeof(out)))
				udplistener_other_send(sock->sockfd, addr, addrlen, local, out, n);
			return;
		}
		route = udplistener_route_add(other, addr, addrlen);
		if (!route)
		{
			WLog_DBG(TAG, "%d QUIC senders already: a new one is not heard", UDPLISTENER_ROUTES);
			return;
		}
	}
	route->sockfd = sock->sockfd;
	route->local = *local;
	route->seen = GetTickCount64();

	BYTE message[UDPOTHER_HEADER + UDPFLOW_MAX_DATAGRAM];
	if ((length > UDPFLOW_MAX_DATAGRAM) ||
	    !udpother_encode(message, (const struct sockaddr*)addr, addrlen))
		return;
	memcpy(&message[UDPOTHER_HEADER], data, length);
	if (_send(other->sockfd, (const char*)message,
	          WINPR_ASSERTING_INT_CAST(int, UDPOTHER_HEADER + length),
	          MSG_DONTWAIT | MSG_NOSIGNAL) >= 0)
		return;
	/* full: dropped, the protocol resends; gone: the relay thread ends it */
	if (udpsocket_peer_closed() && (InterlockedCompareExchange(&other->ending, 1, 0) == 0))
		udplistener_wake_relays(listener);
}

BOOL udplistener_other_forward(freerdp_udp_listener* listener)
{
	WINPR_ASSERT(listener);
	udpListenerOther* other = &listener->other;
	if (InterlockedCompareExchange(&other->ending, 0, 0) != 0)
		return FALSE;

#if defined(_WIN32)
	u_long nonBlocking = 1;
	if (_ioctlsocket(other->sockfd, FIONBIO, &nonBlocking) != 0)
		return FALSE;
#endif
	for (size_t count = 0; count < UDPLISTENER_READ_BUDGET; count++)
	{
		/* One spare byte: POSIX truncates to buffer size, so a full message is too large. */
		BYTE message[UDPOTHER_HEADER + UDPFLOW_MAX_DATAGRAM + 1];
		const int rc = _recv(other->sockfd, (char*)message, sizeof(message), MSG_DONTWAIT);
		if (rc < 0)
		{
			const int error = WSAGetLastError();
			if (error == WSAEMSGSIZE)
				continue;
			return (error == WSAEWOULDBLOCK) || (error == WSAEINTR);
		}
		if (rc == 0)
			return FALSE; /* the other end closed */
		const size_t length = WINPR_ASSERTING_INT_CAST(size_t, rc);
		struct sockaddr_storage to = WINPR_C_ARRAY_INIT;
		size_t tolen = 0;
		const BOOL answerOnly = (message[0] == UDPOTHER_ANSWER_ONLY);
		if (answerOnly)
			message[0] = UDPOTHER_VERSION;
		if ((length <= UDPOTHER_HEADER) || (length > sizeof(message) - 1) ||
		    !udpother_decode(message, length, &to, &tolen))
		{
			WLog_DBG(TAG, "the other protocol's relay sent a malformed message");
			continue;
		}

		/* only to a client that sent to this relay, from where it sent to */
		EnterCriticalSection(&listener->lock);
		const udpListenerRoute* route = udplistener_route_find(other, &to, tolen);
		if (!route)
		{
			udpListenerRoute* candidate = udplistener_candidate_find(other, &to, tolen);
			if (candidate && answerOnly)
				route = candidate; /* where to send this one, nothing more */
			else if (candidate)
				route = udplistener_candidate_accept(other, candidate);
		}
		BOOL open = FALSE;
		for (size_t x = 0; route && (x < listener->socketCount); x++)
		{
			if (listener->sockets[x].sockfd == route->sockfd)
				open = TRUE;
		}
		if (open)
			udplistener_other_send(route->sockfd, &to, tolen, &route->local,
			                       &message[UDPOTHER_HEADER], length - UDPOTHER_HEADER);
		else
			WLog_DBG(TAG, "the other protocol's relay sent to a client it did not hear from");
		LeaveCriticalSection(&listener->lock);
	}
	return TRUE;
}

void udplistener_other_end(freerdp_udp_listener* listener)
{
	WINPR_ASSERT(listener);
	EnterCriticalSection(&listener->lock);
	udpListenerOther* other = &listener->other;
	const SOCKET sockfd = other->sockfd;
	other->sockfd = INVALID_SOCKET;
	other->routeCount = 0;
	other->candidateCount = 0;
	udplistener_other_not_ending(other);
	if (sockfd != INVALID_SOCKET)
	{
		/* Connectionless sockets do not signal closure automatically. */
		if (_send(sockfd, "", 0, MSG_DONTWAIT | MSG_NOSIGNAL) < 0)
			WLog_DBG(TAG, "the other protocol's end of the relay has already closed");
		closesocket(sockfd);
		/* under the lock: who waits for the end (udplistener_share_wait_ended()) may exit next */
		WLog_INFO(TAG, "the relay for RDP over QUIC on this port ended");
	}
	LeaveCriticalSection(&listener->lock);
}

BOOL freerdp_udp_listener_set_other(freerdp_udp_listener* listener, int fd)
{
	WINPR_ASSERT(listener);
	const SOCKET sockfd = (SOCKET)fd;
	if (!udpsocket_is_message_socket(sockfd))
		return FALSE;
	u_long nonBlocking = 1;
	if (_ioctlsocket(sockfd, FIONBIO, &nonBlocking) != 0)
		return FALSE;

	EnterCriticalSection(&listener->lock);
	const BOOL taken = (listener->other.sockfd == INVALID_SOCKET) &&
	                   (InterlockedCompareExchange(&listener->relayFailed, 0, 0) == 0) &&
	                   udplistener_start_relays(listener);
	if (taken)
	{
		listener->other.sockfd = sockfd;
		listener->other.routeCount = 0;
		listener->other.candidateCount = 0;
		udplistener_other_not_ending(&listener->other);
	}
	LeaveCriticalSection(&listener->lock);
	if (!taken)
		return FALSE;
	/* Sockets passed from another process may lose the close-on-exec flag. */
	udpsocket_set_no_inherit(sockfd);
	udplistener_wake_relays(listener);
	return TRUE;
}

BOOL freerdp_udp_listener_has_other(freerdp_udp_listener* listener)
{
	WINPR_ASSERT(listener);
	EnterCriticalSection(&listener->lock);
	const BOOL has = (listener->other.sockfd != INVALID_SOCKET) &&
	                 (InterlockedCompareExchange(&listener->other.ending, 0, 0) == 0);
	LeaveCriticalSection(&listener->lock);
	return has;
}

void freerdp_udp_listener_set_other_answer(freerdp_udp_listener* listener,
                                           FreeRDP_UdpOtherAnswerFn answer, void* custom)
{
	WINPR_ASSERT(listener);
	EnterCriticalSection(&listener->lock);
	listener->otherAnswer = answer;
	listener->otherAnswerCustom = custom;
	LeaveCriticalSection(&listener->lock);
}
