/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * TestQuicStop: a stop ends the wait for a QUIC server at once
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

#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <freerdp/freerdp.h>
#include <freerdp/settings.h>

/* the wait for a silent QUIC server is 5 s */
#define STOP_AFTER_MS 300
#define SOON_MS 2500

static SOCKET bound(int type, UINT16* port)
{
	struct sockaddr_in a = WINPR_C_ARRAY_INIT;
	socklen_t len = sizeof(a);
	a.sin_family = AF_INET;
	a.sin_port = htons(*port);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	SOCKET s = socket(AF_INET, type, 0);
	if (s == INVALID_SOCKET)
		return s;
	if ((bind(s, (struct sockaddr*)&a, sizeof(a)) != 0) ||
	    (getsockname(s, (struct sockaddr*)&a, &len) != 0))
	{
		closesocket(s);
		return INVALID_SOCKET;
	}
	*port = ntohs(a.sin_port);
	return s;
}

static BOOL readable(SOCKET s, long ms)
{
	fd_set rset;
	struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
	FD_ZERO(&rset);
	FD_SET(s, &rset);
	return select((int)s + 1, &rset, nullptr, nullptr, &tv) > 0;
}

static DWORD WINAPI stop_soon(LPVOID arg)
{
	Sleep(STOP_AFTER_MS);
	return freerdp_abort_connect_context((rdpContext*)arg) ? 0 : 1;
}

/* The server is silent over UDP and would answer over TCP. A stop while QUIC is waited for ends the
 * connect soon, as the user's own end, and TCP is not tried instead */
static BOOL stopped(const char* what, UINT32 mode)
{
	BOOL rc = FALSE;
	UINT16 port = 0;
	HANDLE thread = nullptr;
	SOCKET udp = INVALID_SOCKET;
	SOCKET tcp = INVALID_SOCKET;
	freerdp* instance = freerdp_new();
	if (!instance || !freerdp_context_new(instance))
		goto fail;

	/* one number free for both */
	for (int x = 0; (x < 20) && (udp == INVALID_SOCKET); x++)
	{
		port = 0;
		tcp = bound(SOCK_STREAM, &port);
		if (tcp == INVALID_SOCKET)
			break;
		udp = bound(SOCK_DGRAM, &port);
		if (udp == INVALID_SOCKET)
		{
			closesocket(tcp);
			tcp = INVALID_SOCKET;
		}
	}
	if ((udp == INVALID_SOCKET) || (tcp == INVALID_SOCKET) || (listen(tcp, 4) != 0))
	{
		(void)fprintf(stderr, "%s: no port\n", what);
		goto fail;
	}

	rdpSettings* settings = instance->context->settings;
	if (!freerdp_settings_set_string(settings, FreeRDP_ServerHostname, "127.0.0.1") ||
	    !freerdp_settings_set_uint32(settings, FreeRDP_ServerPort, port) ||
	    !freerdp_settings_set_uint32(settings, FreeRDP_TransportMode, mode))
		goto fail;

	thread = CreateThread(nullptr, 0, stop_soon, instance->context, 0, nullptr);
	if (!thread)
		goto fail;
	const UINT64 begin = GetTickCount64();
	const BOOL connected = freerdp_connect(instance);
	const UINT64 took = GetTickCount64() - begin;
	const UINT32 error = freerdp_get_last_error(instance->context);
	printf("%s: ended after %" PRIu64 " ms with %s\n", what, took,
	       freerdp_get_last_error_name(error));

	if (connected || (error != FREERDP_ERROR_CONNECT_CANCELLED))
		(void)fprintf(stderr, "%s: not the user's own end\n", what);
	else if (!readable(udp, 0))
		(void)fprintf(stderr, "%s: QUIC was not asked\n", what);
	else if ((took < STOP_AFTER_MS / 2) || (took > SOON_MS))
		(void)fprintf(stderr, "%s: not the stop ended it, or late\n", what);
	else if (readable(tcp, 200))
		(void)fprintf(stderr, "%s: TCP was tried after the stop\n", what);
	else
		rc = TRUE;
fail:
	if (thread)
	{
		(void)WaitForSingleObject(thread, INFINITE);
		(void)CloseHandle(thread);
	}
	if (udp != INVALID_SOCKET)
		closesocket(udp);
	if (tcp != INVALID_SOCKET)
		closesocket(tcp);
	if (instance)
		freerdp_context_free(instance);
	freerdp_free(instance);
	return rc;
}

int TestQuicStop(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;
	BOOL ok = stopped("QUIC only", FREERDP_TRANSPORT_MODE_QUIC);
	ok = stopped("auto", FREERDP_TRANSPORT_MODE_AUTO) && ok;
	WSACleanup();
	return ok ? 0 : -1;
}
