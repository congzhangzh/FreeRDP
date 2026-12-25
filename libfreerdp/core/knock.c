/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A knock: is the server there? Asked beside a connection that is lost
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

#include <stdio.h>
#include <time.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <freerdp/freerdp.h>
#include <freerdp/log.h>
#include <freerdp/settings.h>

#include "knock.h"
#include "tcp.h"
#include "utils.h"
#if defined(WITH_QUIC)
#include "quic.h"
#include "quicmemory.h"
#endif

#define TAG FREERDP_TAG("core.knock")

/* a server that is there answers within this */
#define KNOCK_MS 2000
/* QUIC's part of it when TCP is asked after it */
#define KNOCK_QUIC_MS 1000

/* One thread for all knocks, so there is never more than one at a time. A name's lookup can't be
 * cancelled and takes many seconds without a network: nobody ever waits for the thread. The caller
 * and the thread hold a reference each, the last one frees. */
struct rdp_knock
{
	volatile LONG refs;
	char* host;
	UINT16 port;
	UINT16 quicPort; /* 0: no QUIC */
	BOOL tcp;        /* after QUIC, or alone */
	pKnockLookup lookup;
	char* memory; /* the folder of quicmemory.h where a silent host is not asked over QUIC */

	HANDLE go;     /* manual reset: there is something to do */
	HANDLE cancel; /* manual reset: what runs is not wanted any more */
	HANDLE done;   /* manual reset: the last knock ended by itself */

	CRITICAL_SECTION lock; /* everything below */
	BOOL quit;
	BOOL wanted;
	BOOL answered;
	UINT32 turn; /* which knock: an answer to an earlier one is dropped */
};

static void knock_unref(rdpKnock* knock)
{
	if (!knock || (InterlockedDecrement(&knock->refs) > 0))
		return;
	if (knock->go)
		(void)CloseHandle(knock->go);
	if (knock->cancel)
		(void)CloseHandle(knock->cancel);
	if (knock->done)
		(void)CloseHandle(knock->done);
	DeleteCriticalSection(&knock->lock);
	free(knock->host);
	free(knock->memory);
	free(knock);
}

static BOOL knock_cancelled(const rdpKnock* knock)
{
	return WaitForSingleObject(knock->cancel, 0) == WAIT_OBJECT_0;
}

/* connected before the time <end>? The connection is closed at once, not a byte is sent. */
static BOOL knock_tcp_address(const rdpKnock* knock, const struct addrinfo* ai, UINT64 end)
{
	BOOL rc = FALSE;
	HANDLE events[2] = { CreateEvent(nullptr, TRUE, FALSE, nullptr), knock->cancel };
	SOCKET sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
	if (!events[0] || (sock == INVALID_SOCKET))
		goto fail;
	/* sets the socket non-blocking too */
	if (WSAEventSelect(sock, events[0], FD_CONNECT | FD_WRITE) != 0)
		goto fail;

	if (_connect(sock, ai->ai_addr, WINPR_ASSERTING_INT_CAST(int, ai->ai_addrlen)) != 0)
	{
		const int error = WSAGetLastError();
		if ((error != WSAEINPROGRESS) && (error != WSAEWOULDBLOCK))
			goto fail;
		const UINT64 now = GetTickCount64();
		if ((now >= end) || (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE,
		                                            (DWORD)(end - now)) != WAIT_OBJECT_0))
			goto fail;
	}

	{
		INT32 error = 0;
		socklen_t len = sizeof(error);
		struct sockaddr_storage peer = WINPR_C_ARRAY_INIT;
		socklen_t peerLen = sizeof(peer);
		/* the peer's name too: not every system leaves the reason of a refusal in SO_ERROR */
		rc = (getsockopt(sock, SOL_SOCKET, SO_ERROR, (void*)&error, &len) == 0) && (error == 0) &&
		     (getpeername(sock, (struct sockaddr*)&peer, &peerLen) == 0);
	}
fail:
	if (sock != INVALID_SOCKET)
		closesocket(sock);
	if (events[0])
		(void)CloseHandle(events[0]);
	return rc;
}

static BOOL knock_tcp(const rdpKnock* knock, const struct addrinfo* addrs, UINT64 end)
{
	size_t left = 0;
	for (const struct addrinfo* ai = addrs; ai; ai = ai->ai_next)
		left++;
	for (const struct addrinfo* ai = addrs; ai && !knock_cancelled(knock); ai = ai->ai_next)
	{
		/* a silent address does not use up the time of the ones after it */
		const UINT64 now = GetTickCount64();
		if (now >= end)
			break;
		if (knock_tcp_address(knock, ai, now + (end - now) / left--))
			return TRUE;
	}
	return FALSE;
}

static BOOL knock_quic(const rdpKnock* knock, UINT64 end)
{
#if defined(WITH_QUIC)
	if ((knock->quicPort == 0) ||
	    (knock->memory &&
	     quic_memory_has(knock->memory, knock->host, knock->quicPort, (UINT64)time(nullptr))))
		return FALSE;
	const UINT64 now = GetTickCount64();
	if (now >= end)
		return FALSE;
	const DWORD left = (DWORD)(end - now);
	/* Silence is not remembered: a server that is gone is silent too, that says nothing about UDP
	 */
	return quic_client_answers(knock->host, knock->quicPort,
	                           knock->tcp ? MIN(left, KNOCK_QUIC_MS) : left, knock->cancel, TRUE);
#else
	WINPR_UNUSED(knock);
	WINPR_UNUSED(end);
	return FALSE;
#endif
}

/* the knock that is wanted now; FALSE: none */
static BOOL knock_take(rdpKnock* knock, UINT32* turn, BOOL* quit)
{
	EnterCriticalSection(&knock->lock);
	const BOOL wanted = knock->wanted && !knock->quit;
	*quit = knock->quit;
	*turn = knock->turn;
	(void)ResetEvent(knock->cancel);
	if (!wanted && !knock->quit)
		(void)ResetEvent(knock->go);
	LeaveCriticalSection(&knock->lock);
	return wanted;
}

static DWORD WINAPI knock_thread(LPVOID arg)
{
	rdpKnock* knock = arg;
	WINPR_ASSERT(knock);

	for (;;)
	{
		UINT32 turn = 0;
		BOOL quit = FALSE;
		if (!knock_take(knock, &turn, &quit))
		{
			if (quit || (WaitForSingleObject(knock->go, INFINITE) != WAIT_OBJECT_0))
				break;
			continue;
		}

		char service[16] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(service, sizeof(service), "%" PRIu16, knock->port);
		struct addrinfo hints = WINPR_C_ARRAY_INIT;
		hints.ai_family = AF_UNSPEC;
		hints.ai_socktype = SOCK_STREAM;
		hints.ai_protocol = IPPROTO_TCP;
		struct addrinfo* addrs = nullptr;
		const BOOL found = (knock->lookup(knock->host, service, &hints, &addrs) == 0) && addrs;

		/* That may have taken longer than its knock was wanted. An address serves the knock of now
		 * too; a failure does not, the network may be back since: the name is looked up again.
		 * Nothing is opened for a knock that is not wanted any more. */
		BOOL answered = FALSE;
		const UINT32 asked = turn;
		const BOOL wanted = knock_take(knock, &turn, &quit);
		if (wanted && !found && (turn != asked))
			continue;
		if (wanted && found)
		{
			const UINT64 end = GetTickCount64() + KNOCK_MS;
			answered = knock_quic(knock, end);
			if (!answered && knock->tcp)
				answered = knock_tcp(knock, addrs, end);
		}
		if (addrs)
			freeaddrinfo(addrs);

		EnterCriticalSection(&knock->lock);
		if (knock->wanted && !knock->quit && (knock->turn == turn))
		{
			WLog_DBG(TAG, "%s:%" PRIu16 " %s", knock->host, knock->port,
			         answered ? "answers" : (found ? "does not answer" : "is not found"));
			knock->wanted = FALSE;
			knock->answered = answered;
			(void)SetEvent(knock->done);
		}
		LeaveCriticalSection(&knock->lock);
	}
	knock_unref(knock);
	return 0;
}

BOOL freerdp_knock_possible(const rdpSettings* settings)
{
	WINPR_ASSERT(settings);
#if defined(__EMSCRIPTEN__)
	return FALSE; /* a page has no sockets */
#else
	const char* host = freerdp_settings_get_string(settings, FreeRDP_ServerHostname);
	const UINT32 port = freerdp_settings_get_uint32(settings, FreeRDP_ServerPort);
	const UINT32 proxy = freerdp_settings_get_uint32(settings, FreeRDP_ProxyType);
	/* a unix socket, a socket that was handed over, a virtual machine's */
	if (!host || (host[0] == '\0') || (host[0] == '/') || (host[0] == '|') || utils_is_vsock(host))
		return FALSE;
	if ((port == 0) || (port > UINT16_MAX))
		return FALSE;
	if (freerdp_settings_get_bool(settings, FreeRDP_GatewayEnabled) ||
	    ((proxy != PROXY_TYPE_NONE) && (proxy != PROXY_TYPE_IGNORE)))
		return FALSE;
	/* the server may be at another address than its name's */
	if (freerdp_settings_get_bool(settings, FreeRDP_RemoteAssistanceMode) ||
	    (freerdp_settings_get_uint32(settings, FreeRDP_TargetNetAddressCount) > 0))
		return FALSE;
#if !defined(WITH_QUIC)
	if (freerdp_settings_get_uint32(settings, FreeRDP_TransportMode) == FREERDP_TRANSPORT_MODE_QUIC)
		return FALSE;
#endif
	return TRUE;
#endif
}

static int knock_lookup(const char* host, const char* service, const struct addrinfo* hints,
                        struct addrinfo** addrs)
{
	return getaddrinfo(host, service, hints, addrs);
}

rdpKnock* freerdp_knock_new(const rdpSettings* settings)
{
	return knock_new(settings, knock_lookup);
}

rdpKnock* knock_new(const rdpSettings* settings, pKnockLookup lookup)
{
	WINPR_ASSERT(settings);
	WINPR_ASSERT(lookup);
	if (!freerdp_knock_possible(settings))
		return nullptr;

	rdpKnock* knock = calloc(1, sizeof(rdpKnock));
	if (!knock)
		return nullptr;
	knock->refs = 1;
	knock->lookup = lookup;
	InitializeCriticalSection(&knock->lock);
	knock->host = _strdup(freerdp_settings_get_string(settings, FreeRDP_ServerHostname));
	knock->port = (UINT16)freerdp_settings_get_uint32(settings, FreeRDP_ServerPort);

	/* the same ways as the login after it: transport_connect() */
	const UINT32 mode = freerdp_settings_get_uint32(settings, FreeRDP_TransportMode);
	knock->tcp = (mode != FREERDP_TRANSPORT_MODE_QUIC);
#if defined(WITH_QUIC)
	if ((mode == FREERDP_TRANSPORT_MODE_AUTO) || (mode == FREERDP_TRANSPORT_MODE_QUIC) ||
	    ((mode == FREERDP_TRANSPORT_MODE_UNSET) &&
	     freerdp_settings_get_bool(settings, FreeRDP_QuicTransport)))
	{
		const UINT32 port = freerdp_settings_get_uint32(settings, FreeRDP_QuicPort);
		if (port <= UINT16_MAX)
			knock->quicPort = (port > 0) ? (UINT16)port : knock->port;
	}
	const char* dir = freerdp_settings_get_string(settings, FreeRDP_ConfigPath);
	if (dir && (mode == FREERDP_TRANSPORT_MODE_AUTO))
	{
		knock->memory = _strdup(dir);
		if (!knock->memory)
			goto fail;
	}
#endif

	knock->go = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	knock->cancel = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	knock->done = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (!knock->host || !knock->go || !knock->cancel || !knock->done)
		goto fail;

	{
		(void)InterlockedIncrement(&knock->refs); /* the thread's */
		HANDLE thread = CreateThread(nullptr, 0, knock_thread, knock, 0, nullptr);
		if (!thread)
		{
			(void)InterlockedDecrement(&knock->refs);
			goto fail;
		}
		(void)CloseHandle(thread); /* it ends on its own */
	}
	return knock;
fail:
	knock_unref(knock);
	return nullptr;
}

void freerdp_knock_free(rdpKnock* knock)
{
	if (!knock)
		return;
	EnterCriticalSection(&knock->lock);
	knock->quit = TRUE;
	knock->wanted = FALSE;
	(void)SetEvent(knock->cancel);
	(void)SetEvent(knock->go);
	LeaveCriticalSection(&knock->lock);
	knock_unref(knock);
}

void freerdp_knock_start(rdpKnock* knock)
{
	WINPR_ASSERT(knock);
	EnterCriticalSection(&knock->lock);
	knock->turn++;
	knock->wanted = TRUE;
	knock->answered = FALSE;
	(void)ResetEvent(knock->done);
	(void)SetEvent(knock->cancel); /* the one before, if it still runs */
	(void)SetEvent(knock->go);
	LeaveCriticalSection(&knock->lock);
}

void freerdp_knock_stop(rdpKnock* knock)
{
	WINPR_ASSERT(knock);
	EnterCriticalSection(&knock->lock);
	knock->wanted = FALSE;
	(void)ResetEvent(knock->done);
	(void)SetEvent(knock->cancel);
	LeaveCriticalSection(&knock->lock);
}

HANDLE freerdp_knock_get_event(rdpKnock* knock)
{
	WINPR_ASSERT(knock);
	return knock->done;
}

BOOL freerdp_knock_answered(rdpKnock* knock)
{
	WINPR_ASSERT(knock);
	EnterCriticalSection(&knock->lock);
	const BOOL answered = knock->answered;
	LeaveCriticalSection(&knock->lock);
	return answered;
}
