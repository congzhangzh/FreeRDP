/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * How often a client logs in at a server that ends its sessions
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

#include <stdio.h>

#include <winpr/crt.h>
#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <freerdp/client.h>
#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>
#include <freerdp/freerdp.h>
#include <freerdp/peer.h>
#include <freerdp/redirection.h>

#include "../rdp.h"
#include "../transport.h"
#include "../../crypto/tls.h"

#include "TestFuzzServerCerts.h"

/* A real server and a real client in one program, TLS over 127.0.0.1. Each login succeeds; what
 * the server then does is written down for each. The logins are counted at the server. */

/* longer than a session has to last to count as one */
#define LIVES 10500
/* right after the login */
#define SHORT 50
/* the pause the client is given between two tries */
#define PAUSE 500
/* the client is stopped here: without a limit it goes on for ever */
#define TOO_MANY 15

typedef enum
{
	CLOSES,  /* the server ends the connection, as a program does that ends */
	LEAVES,  /* the same, and it doesn't wait for what the client still sends */
	RESETS,  /* the line breaks */
	SENDS_ON /* to another server: here it is always the same one */
} HOW;

typedef struct
{
	HOW how;
	UINT32 after; /* ms after the login */
} END;

typedef struct
{
	const END* ends; /* the last one is for all that follow */
	size_t count;
	SOCKET listener;
	volatile LONG stop;
	volatile LONG logins;
	UINT64 loginAt[TOO_MANY + 5];
	UINT64 endAt[TOO_MANY + 5];
} SERVER;

typedef struct
{
	size_t pause; /* the user stops at this one, 0: never */
	int at;       /* ms after it began, less than 0: before it, the connection has just ended */
} STOP;

static size_t s_asked = 0;
static BOOL s_types = FALSE; /* the client sends after the login, before it reads again */
static STOP s_stop = WINPR_C_ARRAY_INIT;
static UINT64 s_stopped = 0;
static HANDLE s_stopping = nullptr;

WINPR_ATTR_NODISCARD
static BOOL welcome(WINPR_ATTR_UNUSED freerdp_peer* peer)
{
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL peer_configure(freerdp_peer* peer)
{
	BOOL rc = FALSE;
	char* crt = getTestCredentialsFileNameFor("crt");
	char* pem = getTestCredentialsFileNameFor("key");
	rdpCertificate* cert = crt ? freerdp_certificate_new_from_file(crt) : nullptr;
	rdpPrivateKey* key = pem ? freerdp_key_new_from_file(pem) : nullptr;
	free(crt);
	free(pem);

	peer->ContextSize = sizeof(rdpContext);
	if (!cert || !key || !freerdp_peer_context_new(peer))
		goto fail;
	rdpSettings* settings = peer->context->settings;
	if (!freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerCertificate, cert, 1))
		goto fail;
	cert = nullptr;
	if (!freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerRsaKey, key, 1))
		goto fail;
	key = nullptr;
	if (!freerdp_settings_set_bool(settings, FreeRDP_TlsSecurity, TRUE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE))
		goto fail;
	peer->PostConnect = welcome;
	peer->Activate = welcome;
	rc = peer->Initialize(peer);
fail:
	freerdp_certificate_free(cert);
	freerdp_key_free(key);
	return rc;
}

/* what is still on its way must not turn the end into a reset */
static void close_quietly(SOCKET s)
{
	if (_shutdown(s, SD_SEND) != 0)
		return;
	const UINT64 until = GetTickCount64() + 1000;
	while (GetTickCount64() < until)
	{
		char dropped[1024];
		const int rc = _recv(s, dropped, sizeof(dropped), 0);
		if (rc == 0)
			return;
		if (rc < 0)
			Sleep(1);
	}
}

/* neither a last word of TLS nor an orderly end: the peer lets go of the socket, and it is reset as
 * serve() closes it */
static void break_line(freerdp_peer* peer, SOCKET s)
{
	const struct linger hard = { 1, 0 };
	rdpTls* tls = transport_get_tls(peer->context->rdp->transport);
	WINPR_ASSERT(tls);
	SSL_set_quiet_shutdown(tls->ssl, 1);
	for (BIO* bio = SSL_get_wbio(tls->ssl); bio; bio = BIO_next(bio))
		(void)BIO_set_close(bio, BIO_NOCLOSE);
	(void)_setsockopt(s, SOL_SOCKET, SO_LINGER, (const char*)&hard, sizeof(hard));
}

/* the client keeps the address: with load balance information it is the one to use. It ends the
 * line itself */
WINPR_ATTR_NODISCARD
static BOOL send_on(freerdp_peer* peer)
{
	const BYTE info[] = "Cookie: msts=1.2.3";
	rdpRedirection* redirection = redirection_new();
	const BOOL rc =
	    redirection && redirection_set_flags(redirection, LB_LOAD_BALANCE_INFO) &&
	    redirection_set_byte_option(redirection, LB_LOAD_BALANCE_INFO, info, sizeof(info) - 1) &&
	    peer->SendServerRedirection(peer, redirection);
	redirection_free(redirection);
	return rc;
}

static void serve(SERVER* server, SOCKET s)
{
	freerdp_peer* peer = freerdp_peer_new(WINPR_ASSERTING_INT_CAST(int, s));
	if (!peer)
	{
		closesocket(s);
		return;
	}
	if (!peer_configure(peer))
	{
		(void)fprintf(stderr, "the server's side can't be made\n");
		goto fail;
	}

	BOOL broken = FALSE;
	BOOL sent = FALSE;
	UINT64 end = 0;
	size_t at = 0;
	while (InterlockedCompareExchange(&server->stop, 0, 0) == 0)
	{
		HANDLE events[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
		const DWORD count = peer->GetEventHandles(peer, events, ARRAYSIZE(events));
		if (count == 0)
			break;
		(void)WaitForMultipleObjects(count, events, FALSE, 10);
		if (!peer->CheckFileDescriptor(peer))
			break;
		if (!peer->activated || sent)
			continue;
		const UINT64 now = GetTickCount64();
		if (end == 0)
		{
			at = (size_t)InterlockedIncrement(&server->logins) - 1;
			if (at >= ARRAYSIZE(server->loginAt))
				break;
			server->loginAt[at] = now;
			end = now + server->ends[MIN(at, server->count - 1)].after;
		}
		if (now >= end)
		{
			const HOW how = server->ends[MIN(at, server->count - 1)].how;
			server->endAt[at] = now;
			if (how == SENDS_ON)
			{
				/* the client leaves by itself */
				sent = TRUE;
				if (send_on(peer))
					continue;
				(void)fprintf(stderr, "the client can't be sent on\n");
			}
			else if (how == CLOSES)
				close_quietly(s);
			else if (how == RESETS)
			{
				broken = TRUE;
				break_line(peer, s);
			}
			break;
		}
	}
	peer->Disconnect(peer);
	if (broken)
		closesocket(s);
fail:
	freerdp_peer_context_free(peer);
	freerdp_peer_free(peer);
}

static DWORD WINAPI server_thread(LPVOID arg)
{
	SERVER* server = arg;
	while (InterlockedCompareExchange(&server->stop, 0, 0) == 0)
	{
		struct sockaddr_in from = WINPR_C_ARRAY_INIT;
		int len = sizeof(from);
		const SOCKET s = _accept(server->listener, (struct sockaddr*)&from, &len);
		if (s == INVALID_SOCKET)
			break;
		serve(server, s);
	}
	return 0;
}

WINPR_ATTR_NODISCARD
static UINT16 server_listen(SERVER* server)
{
	struct sockaddr_in addr = WINPR_C_ARRAY_INIT;
	int len = sizeof(addr);
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	server->listener = _socket(AF_INET, SOCK_STREAM, 0);
	if ((server->listener == INVALID_SOCKET) ||
	    (_bind(server->listener, (struct sockaddr*)&addr, sizeof(addr)) != 0) ||
	    (_listen(server->listener, 5) != 0) ||
	    (_getsockname(server->listener, (struct sockaddr*)&addr, &len) != 0))
		return 0;
	return ntohs(addr.sin_port);
}

static void stop(rdpContext* context)
{
	s_stopped = GetTickCount64();
	(void)freerdp_abort_connect_context(context);
}

static DWORD WINAPI stop_thread(LPVOID arg)
{
	Sleep((DWORD)s_stop.at);
	stop(arg);
	return 0;
}

WINPR_ATTR_NODISCARD
static SSIZE_T retry(freerdp* instance, WINPR_ATTR_UNUSED const char* what,
                     WINPR_ATTR_UNUSED size_t current, WINPR_ATTR_UNUSED void* userarg)
{
	if ((s_asked + 1 == s_stop.pause) && (s_stop.at >= 0))
	{
		HANDLE thread = CreateThread(nullptr, 0, stop_thread, instance->context, 0, nullptr);
		if (!thread)
			return -1;
		s_stopping = thread;
	}
	return (++s_asked < TOO_MANY) ? PAUSE : -1;
}

static void type(rdpContext* context)
{
	for (int x = 0; s_types && (x < 10); x++)
	{
		Sleep(5);
		if (!freerdp_input_send_synchronize_event(context->input, 0))
			break;
	}
}

/* as the clients do it: a connection that ended is followed by client_auto_reconnect() */
WINPR_ATTR_NODISCARD
static BOOL run_client(UINT16 port)
{
	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.ContextSize = sizeof(rdpClientContext);
	rdpContext* context = freerdp_client_context_new(&entry);
	if (!context)
		return FALSE;

	freerdp* instance = context->instance;
	rdpSettings* settings = context->settings;
	instance->RetryDialog = retry;
	instance->LoadChannels = nullptr;
	s_asked = 0;
	s_stopped = 0;
	const BOOL connected =
	    freerdp_settings_set_string(settings, FreeRDP_ServerHostname, "127.0.0.1") &&
	    freerdp_settings_set_uint32(settings, FreeRDP_ServerPort, port) &&
	    freerdp_settings_set_uint32(settings, FreeRDP_TransportMode, FREERDP_TRANSPORT_MODE_TCP) &&
	    freerdp_settings_set_string(settings, FreeRDP_Username, "tester") &&
	    freerdp_settings_set_string(settings, FreeRDP_Password, "password") &&
	    freerdp_settings_set_bool(settings, FreeRDP_IgnoreCertificate, TRUE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_DeactivateClientDecoding, TRUE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_AutoReconnectionEnabled, TRUE) &&
	    freerdp_connect(instance);

	type(context);
	while (connected && !freerdp_shall_disconnect_context(context))
	{
		HANDLE events[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
		const DWORD count = freerdp_get_event_handles(context, events, ARRAYSIZE(events));
		if ((count == 0) || (WaitForMultipleObjects(count, events, FALSE, INFINITE) == WAIT_FAILED))
			break;
		if (freerdp_check_event_handles(context))
			continue;
		if ((s_asked + 1 == s_stop.pause) && (s_stop.at < 0))
		{
			stop(context);
			Sleep((DWORD)-s_stop.at);
		}
		if (!client_auto_reconnect(instance))
			break;
		type(context);
	}
	const UINT64 ended = GetTickCount64();
	if (s_stopping)
	{
		(void)WaitForSingleObject(s_stopping, INFINITE);
		(void)CloseHandle(s_stopping);
		s_stopping = nullptr;
	}
	BOOL rc = connected;
	if (s_stop.pause > 0)
	{
		const UINT32 error = freerdp_get_last_error(context);
		const UINT64 took = ended - s_stopped;
		rc = rc && (s_stopped > 0) && (took < PAUSE / 2) &&
		     (error == FREERDP_ERROR_CONNECT_CANCELLED);
		(void)printf("over %" PRIu64 " ms after the stop, %s; ", took,
		             freerdp_get_last_error_name(error));
	}
	(void)freerdp_disconnect(instance);
	freerdp_client_context_free(context);
	return rc;
}

/* After a session that lived, and when it is sent on, the client logs in at once, after all others
 * with a pause */
WINPR_ATTR_NODISCARD
static BOOL test(const char* name, const END* ends, size_t count, LONG logins)
{
	SERVER server = { .ends = ends, .count = count, .listener = INVALID_SOCKET };
	const UINT16 port = server_listen(&server);
	HANDLE thread =
	    (port != 0) ? CreateThread(nullptr, 0, server_thread, &server, 0, nullptr) : nullptr;
	BOOL rc = thread && run_client(port);
	(void)InterlockedExchange(&server.stop, 1);
	if (server.listener != INVALID_SOCKET)
	{
		(void)_shutdown(server.listener, SD_BOTH);
		closesocket(server.listener);
	}
	if (thread)
	{
		(void)WaitForSingleObject(thread, INFINITE);
		(void)CloseHandle(thread);
	}

	if (server.logins != logins)
		rc = FALSE;
	(void)printf("%s: %s: %ld logins, wanted %ld;", rc ? "ok" : "FAILED", name, (long)server.logins,
	             (long)logins);
	const LONG shown = MIN(server.logins, (LONG)ARRAYSIZE(server.loginAt));
	for (LONG x = 1; x < shown; x++)
	{
		const UINT64 waited = server.loginAt[x] - server.endAt[x - 1];
		const END* end = &ends[MIN((size_t)x - 1, count - 1)];
		const BOOL quick = (end->how == SENDS_ON) || (end->after >= LIVES);
		const BOOL ok = quick ? (waited < PAUSE) : (waited >= PAUSE);
		(void)printf(" %" PRIu64 "%s", waited, ok ? "" : "(!)");
		rc = rc && ok;
	}
	(void)printf(" ms after the end before\n");
	(void)fflush(stdout);
	return rc;
}

int TestClientReconnectCount(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;

	static const END closes[] = { { CLOSES, SHORT } };
	static const END leaves[] = { { LEAVES, 0 } };
	static const END resets[] = { { RESETS, SHORT } };
	/* a session is lost, comes back at the third login after that, and is lost again */
	static const END lost[] = { { CLOSES, LIVES },
		                        { CLOSES, SHORT },
		                        { CLOSES, SHORT },
		                        { CLOSES, LIVES },
		                        { CLOSES, SHORT } };

	BOOL rc = test("a first connection, the server closes it", closes, ARRAYSIZE(closes), 1);
	/* the client has not read the last message of the login as its own one fails */
	s_types = TRUE;
#if defined(__linux__)
	/* elsewhere the failed write doesn't tell this from a broken line */
	rc = test("a first connection, the server is gone at once", leaves, ARRAYSIZE(leaves), 1) && rc;
#else
	WINPR_UNUSED(leaves);
#endif
	/* the line breaks at once, and again a write is the first to see it */
	static const END breaks[] = { { RESETS, 0 } };
	rc = test("a first connection, its line breaks at once", breaks, ARRAYSIZE(breaks), 9) && rc;
	s_types = FALSE;
	rc = test("a first connection, its line breaks", resets, ARRAYSIZE(resets), 9) && rc;
	rc = test("a session is lost, twice", lost, ARRAYSIZE(lost), 7) && rc;

	/* the user stops: no login after it */
	const STOP before = { 1, -50 };
	const STOP middle = { 1, PAUSE / 2 };
	const STOP later = { 3, -50 };
	const STOP never = WINPR_C_ARRAY_INIT;
	s_stop = before;
	rc = test("stopped 50 ms before the pause", resets, ARRAYSIZE(resets), 1) && rc;
	s_stop = middle;
	rc = test("stopped in the middle of the pause", resets, ARRAYSIZE(resets), 1) && rc;
	s_stop = later;
	rc = test("stopped 50 ms before the third pause", resets, ARRAYSIZE(resets), 3) && rc;
	s_stop = never;

	/* a broker, another one, the server: it lives, is lost and comes back over the broker */
	static const END chain[] = { { SENDS_ON, SHORT }, { SENDS_ON, SHORT }, { CLOSES, LIVES },
		                         { SENDS_ON, SHORT }, { SENDS_ON, SHORT }, { CLOSES, SHORT } };
	static const END ring[] = { { SENDS_ON, SHORT } };
	rc = test("sent on twice, then a session", chain, ARRAYSIZE(chain), 8) && rc;
	rc = test("sent on for ever", ring, ARRAYSIZE(ring), 11) && rc;

	WSACleanup();
	return rc ? 0 : -1;
}
