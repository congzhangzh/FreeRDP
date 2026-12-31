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

#include "quicticket.h"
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
	route->user = -1;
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

/* Caller holds the lock. What was kept may be from a socket that is closed since: its number may be
 * another file's by now */
static BOOL udplistener_socket_is_open(const freerdp_udp_listener* listener, SOCKET sockfd)
{
	for (size_t x = 0; x < listener->socketCount; x++)
	{
		if (listener->sockets[x].sockfd == sockfd)
			return TRUE;
	}
	return FALSE;
}

/* Caller holds the lock. otherAnswer's word to a sender of whom nothing is kept */
static void udplistener_other_answer(freerdp_udp_listener* listener, const udpListenerRoute* to,
                                     const BYTE* data, size_t length)
{
	BYTE out[UDPLISTENER_ANSWER_MAX];
	const size_t n =
	    listener->otherAnswer
	        ? listener->otherAnswer(listener->otherAnswerCustom, (const struct sockaddr*)&to->addr,
	                                data, length, out, sizeof(out))
	        : 0;
	if ((n == 0) || (n > sizeof(out)))
		return;
	if (udplistener_socket_is_open(listener, to->sockfd))
		udplistener_other_send(to->sockfd, &to->addr, to->addrlen, &to->local, out, n);
}

/* Caller holds the lock. Whether a new client is for the user a server waits for */
static BOOL udplistener_other_is_for(const udpListenerOther* other, INT64 user)
{
	return !other->some || (user == other->user);
}

/* Caller holds the lock. Whom a new client's first packet is for, -1: it does not say. Its ticket
 * is used with that, also when every client is taken: nobody can send it once more */
static INT64 udplistener_other_who(freerdp_udp_listener* listener,
                                   const struct sockaddr_storage* addr, size_t addrlen,
                                   const BYTE* data, size_t length, BOOL* comes)
{
	const udpListenerOther* other = &listener->other;
	*comes = FALSE;
	for (size_t x = 0; x < other->keptCount; x++)
	{
		/* sent once more, or the second packet of a long first message: as the first one */
		if (udpsocket_address_equal(&other->kept[x].from.addr, (const struct sockaddr*)addr,
		                            addrlen))
		{
			*comes = TRUE;
			return other->kept[x].from.user;
		}
	}
	const BYTE* ticket = quicticket_find(data, length);
	return (ticket && listener->otherWho)
	           ? listener->otherWho(listener->otherTicketCustom, ticket, comes)
	           : -1;
}

/* Caller holds the lock. comes: the next server will be for this one's user. FALSE: not kept, the
 * sender needs an answer */
static BOOL udplistener_other_keep(udpListenerOther* other, const udpListenerRoute* from,
                                   BOOL comes, const BYTE* data, size_t length)
{
	if (!other->keep || !udpother_is_quic_initial(data, length) ||
	    (length > UDPLISTENER_KEPT_SIZE) || !(comes || udplistener_other_is_for(other, from->user)))
		return FALSE;
	for (size_t x = 0; x < other->keptCount; x++)
	{
		/* sent once more, or the second packet of a long first message: one is enough to be heard
		 */
		if (udpsocket_address_equal(&other->kept[x].from.addr, (const struct sockaddr*)&from->addr,
		                            from->addrlen))
			return TRUE;
	}
	if (other->keptCount >= UDPLISTENER_KEPT)
		return FALSE;
	udpListenerKept* kept = &other->kept[other->keptCount++];
	kept->from = *from;
	kept->from.seen = GetTickCount64();
	kept->length = length;
	memcpy(kept->data, data, length);
	return TRUE;
}

DWORD udplistener_other_kept_check(freerdp_udp_listener* listener)
{
	WINPR_ASSERT(listener);
	udpListenerOther* other = &listener->other;
	const UINT64 now = GetTickCount64();
	size_t over = 0;
	while ((over < other->keptCount) &&
	       (!other->keep || (now - other->kept[over].from.seen >= UDPLISTENER_KEPT_MS)))
	{
		const udpListenerKept* kept = &other->kept[over++];
		udplistener_other_answer(listener, &kept->from, kept->data, kept->length);
	}
	other->keptCount -= over;
	memmove(other->kept, &other->kept[over], other->keptCount * sizeof(other->kept[0]));
	if (other->keptCount == 0)
		return INFINITE;
	return (DWORD)(UDPLISTENER_KEPT_MS - (now - other->kept[0].from.seen));
}

/* Caller holds the lock. A sender's datagram to the relay */
static void udplistener_other_hand_on(freerdp_udp_listener* listener, const udpListenerRoute* from,
                                      const BYTE* data, size_t length)
{
	udpListenerOther* other = &listener->other;
	BYTE message[UDPOTHER_HEADER + UDPFLOW_MAX_DATAGRAM];
	if ((length > UDPFLOW_MAX_DATAGRAM) ||
	    !udpother_encode(message, (const struct sockaddr*)&from->addr, from->addrlen))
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

/* Caller holds the lock. Tells the relay's server whether it may give first packets back */
static void udplistener_other_tell_keep(udpListenerOther* other)
{
	const BYTE message[UDPOTHER_HEADER] = { UDPOTHER_KEEPS, other->keep ? 1 : 0 };
	if (_send(other->sockfd, (const char*)message, sizeof(message), MSG_DONTWAIT | MSG_NOSIGNAL) <
	    0)
		WLog_DBG(TAG, "the other protocol's relay was not told about first packets (error %d)",
		         WSAGetLastError());
}

void freerdp_udp_listener_keep_other(freerdp_udp_listener* listener, BOOL keep)
{
	WINPR_ASSERT(listener);
	EnterCriticalSection(&listener->lock);
	udpListenerOther* other = &listener->other;
	const BOOL changed = other->keep != keep;
	other->keep = keep;
	(void)udplistener_other_kept_check(listener);
	if (changed && (other->sockfd != INVALID_SOCKET))
		udplistener_other_tell_keep(other);
	LeaveCriticalSection(&listener->lock);
}

void freerdp_udp_listener_set_other_tickets(freerdp_udp_listener* listener,
                                            FreeRDP_UdpOtherWhoFn who,
                                            FreeRDP_UdpOtherTicketFn ticket, void* custom)
{
	WINPR_ASSERT(listener);
	EnterCriticalSection(&listener->lock);
	listener->otherWho = who;
	listener->otherTicket = ticket;
	listener->otherTicketCustom = custom;
	LeaveCriticalSection(&listener->lock);
}

void freerdp_udp_listener_set_other_user(freerdp_udp_listener* listener, INT64 user, BOOL waits)
{
	WINPR_ASSERT(listener);
	EnterCriticalSection(&listener->lock);
	udpListenerOther* other = &listener->other;
	other->some = user >= 0;
	other->user = user;
	other->waits = waits;
	size_t left = 0;
	for (size_t x = 0; x < other->keptCount; x++)
	{
		const udpListenerKept* kept = &other->kept[x];
		if (!udplistener_other_is_for(other, kept->from.user))
			udplistener_other_answer(listener, &kept->from, kept->data, kept->length);
		else if (left++ != x)
			other->kept[left - 1] = *kept;
	}
	other->keptCount = left;
	LeaveCriticalSection(&listener->lock);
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
		udpListenerRoute from = { .addrlen = addrlen, .sockfd = sock->sockfd, .local = *local };
		if (addrlen > sizeof(from.addr))
			return;
		memcpy(&from.addr, addr, addrlen);
		BOOL comes = FALSE;
		from.user = udplistener_other_who(listener, addr, addrlen, data, length, &comes);
		const BOOL stranger = open && other->waits && !udplistener_other_is_for(other, from.user);
		if (!open || stranger)
		{
			if ((stranger && !comes) || !udplistener_other_keep(other, &from, comes, data, length))
				udplistener_other_answer(listener, &from, data, length);
			return;
		}
		route = udplistener_route_add(other, addr, addrlen);
		if (!route)
		{
			WLog_DBG(TAG, "%d QUIC senders already: a new one is not heard", UDPLISTENER_ROUTES);
			return;
		}
		route->user = from.user;
	}
	route->sockfd = sock->sockfd;
	route->local = *local;
	route->seen = GetTickCount64();

	udplistener_other_hand_on(listener, route, data, length);
}

/* the relay thread: the relay's server asks for a ticket for a client that logged in */
static void udplistener_other_give_ticket(freerdp_udp_listener* listener)
{
	BYTE message[UDPOTHER_HEADER + QUICTICKET_LEN] = { UDPOTHER_TICKET };
	if (!listener->otherTicket ||
	    !listener->otherTicket(listener->otherTicketCustom, &message[UDPOTHER_HEADER]))
		return;
	if (_send(listener->other.sockfd, (const char*)message, sizeof(message),
	          MSG_DONTWAIT | MSG_NOSIGNAL) < 0)
		WLog_DBG(TAG, "a ticket did not get to the other protocol's relay (error %d)",
		         WSAGetLastError());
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
		if ((length == UDPOTHER_HEADER) && (message[0] == UDPOTHER_TICKET))
		{
			udplistener_other_give_ticket(listener);
			continue;
		}
		struct sockaddr_storage to = WINPR_C_ARRAY_INIT;
		size_t tolen = 0;
		const BOOL answerOnly = (message[0] == UDPOTHER_ANSWER_ONLY);
		const BOOL giveBack = (message[0] == UDPOTHER_KEEP);
		if (answerOnly || giveBack)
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
		if (giveBack)
		{
			const BYTE* first = &message[UDPOTHER_HEADER];
			if (route &&
			    !udplistener_other_keep(other, route, FALSE, first, length - UDPOTHER_HEADER))
				udplistener_other_answer(listener, route, first, length - UDPOTHER_HEADER);
			LeaveCriticalSection(&listener->lock);
			(void)SetEvent(listener->wake); /* the listener's thread watches its time */
			continue;
		}
		if (!route)
		{
			udpListenerRoute* candidate = udplistener_candidate_find(other, &to, tolen);
			if (candidate && answerOnly)
				route = candidate; /* where to send this one, nothing more */
			else if (candidate)
				route = udplistener_candidate_accept(other, candidate);
		}
		if (route && udplistener_socket_is_open(listener, route->sockfd))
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
	const FreeRDP_UdpOtherEndedFn ended = listener->otherEnded;
	void* custom = listener->otherEndedCustom;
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
	if (ended && (sockfd != INVALID_SOCKET))
		ended(custom);
}

void freerdp_udp_listener_set_other_ended(freerdp_udp_listener* listener,
                                          FreeRDP_UdpOtherEndedFn ended, void* custom)
{
	WINPR_ASSERT(listener);
	EnterCriticalSection(&listener->lock);
	listener->otherEnded = ended;
	listener->otherEndedCustom = custom;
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
		if (listener->other.keep)
			udplistener_other_tell_keep(&listener->other);
		(void)udplistener_other_kept_check(listener);
		for (size_t x = 0; x < listener->other.keptCount; x++)
		{
			const udpListenerKept* kept = &listener->other.kept[x];
			if (!udplistener_socket_is_open(listener, kept->from.sockfd))
				continue;
			udpListenerRoute* route =
			    udplistener_route_add(&listener->other, &kept->from.addr, kept->from.addrlen);
			if (!route)
				break;
			*route = kept->from;
			route->seen = GetTickCount64();
			udplistener_other_hand_on(listener, route, kept->data, kept->length);
		}
		listener->other.keptCount = 0;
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
