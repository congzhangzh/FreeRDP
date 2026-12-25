/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A pause of the client is no sign of life of the server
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

#include <winpr/crt.h>

#if defined(__linux__)
#include <pthread.h>
#include <signal.h>
#include <time.h>

#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <freerdp/client.h>
#include <freerdp/freerdp.h>
#include <freerdp/settings.h>

#include "../tcp.h"
#include "../transport.h"

#define PAUSES 25
#define PAUSE_MS 150
#define BETWEEN_MS 50

#define TEST(cond)                                                                  \
	do                                                                              \
	{                                                                               \
		if (!(cond))                                                                \
		{                                                                           \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			goto fail;                                                              \
		}                                                                           \
	} while (0)

static pthread_t reader;
static volatile LONG over = 0;

/* the thread stands still wherever it is, as one that gets no processor */
static void pause_here(WINPR_ATTR_UNUSED int sig)
{
	const struct timespec ts = { 0, PAUSE_MS * 1000000L };
	(void)nanosleep(&ts, nullptr);
}

static DWORD WINAPI pause_thread(WINPR_ATTR_UNUSED LPVOID arg)
{
	for (int x = 0; x < PAUSES; x++)
	{
		(void)pthread_kill(reader, SIGUSR1);
		Sleep(PAUSE_MS + BETWEEN_MS);
	}
	(void)InterlockedExchange(&over, 1);
	return 0;
}

static int run(void)
{
	int rc = -1;
	SOCKET listener = INVALID_SOCKET;
	SOCKET peer = INVALID_SOCKET;
	HANDLE thread = nullptr;
	struct sockaddr_in a = WINPR_C_ARRAY_INIT;
	socklen_t len = sizeof(a);
	struct sigaction action = WINPR_C_ARRAY_INIT;
	UINT64 received = 0;
	UINT64 acked = 0;
	BOOL waiting = FALSE;
	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.ContextSize = sizeof(rdpClientContext);
	rdpContext* context = freerdp_client_context_new(&entry);
	TEST(context);
	/* its answer would be a sign of life, and a true one */
	TEST(freerdp_settings_set_uint32(context->settings, FreeRDP_TcpKeepAliveDelay, 60));

	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	TEST(listener != INVALID_SOCKET);
	TEST(bind(listener, (struct sockaddr*)&a, sizeof(a)) == 0);
	TEST(listen(listener, 1) == 0);
	TEST(getsockname(listener, (struct sockaddr*)&a, &len) == 0);

	rdpTransportLayer* layer =
	    freerdp_tcp_connect_layer(context, "127.0.0.1", ntohs(a.sin_port), 5000);
	TEST(layer);
	if (!transport_attach_layer(freerdp_get_transport(context), layer))
	{
		transport_layer_free(layer);
		goto fail;
	}
	peer = accept(listener, nullptr, nullptr);
	TEST(peer != INVALID_SOCKET);

	/* the start of the connection is counted, then nothing comes any more */
	Sleep(300);
	TEST(freerdp_get_life(context, &received, &acked, &waiting));
	Sleep(300);
	TEST(freerdp_get_life(context, &received, &acked, &waiting));

	action.sa_handler = pause_here;
	action.sa_flags = SA_RESTART;
	TEST(sigaction(SIGUSR1, &action, nullptr) == 0);
	reader = pthread_self();
	thread = CreateThread(nullptr, 0, pause_thread, nullptr, 0, nullptr);
	TEST(thread);

	/* looked at without a break: many of the pauses fall into the question itself */
	UINT64 signs = 0;
	while (InterlockedCompareExchange(&over, 0, 0) == 0)
	{
		UINT64 r = 0;
		UINT64 c = 0;
		TEST(freerdp_get_life(context, &r, &c, &waiting));
		signs += (r - received) + (c - acked);
		received = r;
		acked = c;
	}
	printf("%d pauses of %d ms, %" PRIu64 " signs of life from a silent server\n", PAUSES, PAUSE_MS,
	       signs);
	TEST(signs == 0);

	/* and a real one still counts */
	TEST(send(peer, "abc", 3, 0) == 3);
	{
		UINT64 r = received;
		for (const UINT64 t0 = GetTickCount64(); (r == received) && (GetTickCount64() - t0 < 6000);)
		{
			Sleep(20);
			TEST(freerdp_get_life(context, &r, &acked, &waiting));
		}
		TEST(r > received);
	}
	rc = 0;
fail:
	if (thread)
	{
		(void)WaitForSingleObject(thread, INFINITE);
		(void)CloseHandle(thread);
	}
	if (peer != INVALID_SOCKET)
		closesocket(peer);
	if (listener != INVALID_SOCKET)
		closesocket(listener);
	freerdp_client_context_free(context);
	return rc;
}
#endif

/* A client that stood still for a moment must not take that for a word from the server: "No answer
 * from the server" would go away while the line is still cut. */
int TestSignsOfLifePause(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
#if defined(__linux__)
	return run();
#else
	printf("not known on this system\n");
	return 0;
#endif
}
