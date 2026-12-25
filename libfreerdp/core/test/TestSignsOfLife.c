/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The server's signs of life on a connection, over TCP and over QUIC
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
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/winsock.h>

#include <freerdp/client.h>
#include <freerdp/freerdp.h>
#include <freerdp/settings.h>

#include "../tcp.h"
#include "../transport.h"

#if defined(WITH_QUIC)
#include <winpr/interlocked.h>
#include <winpr/thread.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>

#include "../quic.h"
#endif

/* long enough for a busy machine, and shorter than the keep-alives that would answer without a
 * question: TCP's is set to a minute here, QUIC's comes after 10 s */
#define SOON_MS 6000

#define TEST(cond)                                                                  \
	do                                                                              \
	{                                                                               \
		if (!(cond))                                                                \
		{                                                                           \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			goto fail;                                                              \
		}                                                                           \
	} while (0)

typedef struct
{
	BOOL known;
	UINT64 received;
	UINT64 acked;
	BOOL waiting;
} signs;

/* ------------------------------------------------------------------ TCP */

static SOCKET tcp_listen(int* port)
{
	struct sockaddr_in a = WINPR_C_ARRAY_INIT;
	socklen_t len = sizeof(a);
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET)
		return s;
	if ((bind(s, (struct sockaddr*)&a, sizeof(a)) != 0) || (listen(s, 1) != 0) ||
	    (getsockname(s, (struct sockaddr*)&a, &len) != 0))
	{
		closesocket(s);
		return INVALID_SOCKET;
	}
	*port = ntohs(a.sin_port);
	return s;
}

static rdpTransportLayer* tcp_connect(rdpContext* context, SOCKET listener, int port, SOCKET* peer)
{
	rdpTransportLayer* layer = freerdp_tcp_connect_layer(context, "127.0.0.1", port, 5000);
	if (!layer)
		return nullptr;
	if (!transport_attach_layer(freerdp_get_transport(context), layer))
	{
		transport_layer_free(layer);
		return nullptr;
	}
	*peer = accept(listener, nullptr, nullptr);
	return (*peer == INVALID_SOCKET) ? nullptr : layer; /* the transport's from here on */
}

static signs tcp_signs(rdpContext* context)
{
	signs s = WINPR_C_ARRAY_INIT;
	s.known = freerdp_get_life(context, &s.received, &s.acked, &s.waiting);
	return s;
}

static int run_tcp(void)
{
	int rc = -1;
	int port = 0;
	SOCKET listener = INVALID_SOCKET;
	SOCKET peer = INVALID_SOCKET;
	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.ContextSize = sizeof(rdpClientContext);
	rdpContext* context = freerdp_client_context_new(&entry);
	TEST(context);
	TEST(freerdp_settings_set_uint32(context->settings, FreeRDP_TcpKeepAliveDelay, 60));

	/* no connection: nothing is known, nothing can be asked */
	TEST(!tcp_signs(context).known);
	TEST(!freerdp_ask_for_life(context));

	listener = tcp_listen(&port);
	TEST(listener != INVALID_SOCKET);
	rdpTransportLayer* layer = tcp_connect(context, listener, port, &peer);
	TEST(layer);

#if !defined(__linux__)
	/* the system does not tell: said so, never taken for silence */
	TEST(!tcp_signs(context).known);
	TEST(!freerdp_ask_for_life(context));
	printf("TCP: not known on this system\n");
#else
	signs a = tcp_signs(context);
	TEST(a.known && !a.waiting);

	/* something from the server counts as received */
	Sleep(300);
	TEST(send(peer, "abc", 3, 0) == 3);
	signs b = a;
	for (UINT64 t0 = GetTickCount64();
	     (b.received == a.received) && (GetTickCount64() - t0 < SOON_MS);)
	{
		Sleep(20);
		b = tcp_signs(context);
	}
	TEST(b.known && (b.received > a.received));

	/* quiet: no sign, however often one looks */
	Sleep(300);
	a = tcp_signs(context);
	for (int x = 0; x < 50; x++)
	{
		Sleep(20);
		b = tcp_signs(context);
		TEST(b.known && (b.received == a.received) && (b.acked == a.acked) && !b.waiting);
	}

	/* asked: the server's system answers, the session has sent and got nothing */
	TEST(freerdp_ask_for_life(context));
	for (UINT64 t0 = GetTickCount64(); (b.acked == a.acked) && (GetTickCount64() - t0 < SOON_MS);)
	{
		Sleep(20);
		b = tcp_signs(context);
	}
	TEST(b.acked > a.acked);
	TEST(b.received == a.received);

	/* the keep-alive's own delay is back: the question was asked once */
	{
		UINT32 delay = 0;
		socklen_t len = sizeof(delay);
		TEST(getsockopt(freerdp_tcp_layer_get_socket(layer), IPPROTO_TCP, TCP_KEEPIDLE, &delay,
		                &len) == 0);
		TEST(delay == 60);
	}

	/* the server takes no more: what it has not confirmed is waiting, until it reads on */
	{
		static BYTE block[65536];
		for (int x = 0; x < 1000; x++)
		{
			if (layer->Write(layer->userContext, block, sizeof(block)) <= 0)
				break;
		}
		TEST(tcp_signs(context).waiting);
		for (UINT64 t0 = GetTickCount64();
		     tcp_signs(context).waiting && (GetTickCount64() - t0 < SOON_MS);)
			(void)recv(peer, (char*)block, sizeof(block), MSG_DONTWAIT);
		TEST(!tcp_signs(context).waiting);
	}

	/* the next connection begins anew */
	closesocket(peer);
	peer = INVALID_SOCKET;
	TEST(transport_disconnect(freerdp_get_transport(context)));
	TEST(!tcp_signs(context).known);
	TEST(tcp_connect(context, listener, port, &peer));
	a = tcp_signs(context);
	TEST(a.known && !a.waiting && (a.received <= 1) && (a.acked <= 1));

	/* through a proxy: its confirmations say nothing about the server */
	TEST(freerdp_settings_set_uint32(context->settings, FreeRDP_ProxyType, PROXY_TYPE_HTTP));
	TEST(!tcp_signs(context).known);
	TEST(!freerdp_ask_for_life(context));
	TEST(freerdp_settings_set_uint32(context->settings, FreeRDP_ProxyType, PROXY_TYPE_IGNORE));
	TEST(tcp_signs(context).known);

	/* a keep-alive that is off is not switched on */
	TEST(freerdp_settings_set_bool(context->settings, FreeRDP_TcpKeepAlive, FALSE));
	TEST(!freerdp_ask_for_life(context));
	printf("TCP: received, quiet, asked, waiting, a new connection, a proxy\n");
#endif
	rc = 0;
fail:
	if (peer != INVALID_SOCKET)
		closesocket(peer);
	if (listener != INVALID_SOCKET)
		closesocket(listener);
	freerdp_client_context_free(context);
	return rc;
}

/* ----------------------------------------------------------------- QUIC */

#if defined(WITH_QUIC)
static BOOL set_cert(rdpSettings* settings)
{
	BOOL rc = FALSE;
	char* data = nullptr;
	rdpCertificate* cert = nullptr;
	rdpPrivateKey* key = nullptr;
	EVP_PKEY* pkey = EVP_RSA_gen(2048);
	X509* x = X509_new();
	BIO* cb = BIO_new(BIO_s_mem());
	BIO* kb = BIO_new(BIO_s_mem());
	TEST(pkey && x && cb && kb);
	(void)X509_set_version(x, 2);
	(void)ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
	(void)X509_gmtime_adj(X509_getm_notBefore(x), -60);
	(void)X509_gmtime_adj(X509_getm_notAfter(x), 3600);
	(void)X509_set_pubkey(x, pkey);
	(void)X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC,
	                                 (const unsigned char*)"127.0.0.1", -1, -1, 0);
	(void)X509_set_issuer_name(x, X509_get_subject_name(x));
	TEST(X509_sign(x, pkey, EVP_sha256()) > 0);
	TEST(PEM_write_bio_X509(cb, x) == 1);
	TEST(PEM_write_bio_PrivateKey(kb, pkey, nullptr, nullptr, 0, nullptr, nullptr) == 1);
	TEST((BIO_write(cb, "", 1) == 1) && (BIO_write(kb, "", 1) == 1)); /* the strings' ends */
	(void)BIO_get_mem_data(cb, &data);
	cert = freerdp_certificate_new_from_pem(data);
	(void)BIO_get_mem_data(kb, &data);
	key = freerdp_key_new_from_pem(data);
	TEST(cert && key);
	TEST(freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerCertificate, cert, 1));
	cert = nullptr;
	TEST(freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerRsaKey, key, 1));
	key = nullptr;
	rc = TRUE;
fail:
	freerdp_certificate_free(cert);
	freerdp_key_free(key);
	BIO_free(cb);
	BIO_free(kb);
	X509_free(x);
	EVP_PKEY_free(pkey);
	return rc;
}

/* the way between the client and the server, which can be cut: datagrams are dropped then, as on a
 * network that is away, and nobody is told */
typedef struct
{
	SOCKET front;
	SOCKET back;
	volatile LONG cut;
	volatile LONG junk; /* so many datagrams to the client that the server never sent */
	volatile LONG drop; /* so many datagrams from the client get lost */
	volatile LONG stop;
} way;

static SOCKET udp_socket(UINT16* port)
{
	struct sockaddr_in a = WINPR_C_ARRAY_INIT;
	socklen_t len = sizeof(a);
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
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

static DWORD WINAPI way_thread(LPVOID arg)
{
	way* w = arg;
	static BYTE buf[65536];
	struct sockaddr_in client = WINPR_C_ARRAY_INIT;
	socklen_t clientLen = 0;
	static BYTE last[2048]; /* from the server */
	size_t lastLen = 0;

	while (InterlockedCompareExchange(&w->stop, 0, 0) == 0)
	{
		if ((InterlockedCompareExchange(&w->junk, 0, 0) > 0) && (lastLen > 0))
		{
			/* from the server's address, to the right connection: its last datagram with one byte
			 * changed, then one of noise */
			BYTE noise[64];
			memset(noise, 0x5A, sizeof(noise));
			last[lastLen - 1] ^= 0xFF;
			(void)sendto(w->front, (const char*)last, (int)lastLen, 0, (struct sockaddr*)&client,
			             clientLen);
			last[lastLen - 1] ^= 0xFF;
			(void)sendto(w->front, (const char*)noise, sizeof(noise), 0, (struct sockaddr*)&client,
			             clientLen);
			(void)InterlockedDecrement(&w->junk);
		}
		fd_set rset;
		struct timeval tv = { 0, 20000 };
		FD_ZERO(&rset);
		FD_SET(w->front, &rset);
		FD_SET(w->back, &rset);
		const SOCKET top = (w->front > w->back) ? w->front : w->back;
		if (select((int)top + 1, &rset, nullptr, nullptr, &tv) <= 0)
			continue;
		const BOOL cut = InterlockedCompareExchange(&w->cut, 0, 0) != 0;
		if (FD_ISSET(w->front, &rset))
		{
			struct sockaddr_in from = WINPR_C_ARRAY_INIT;
			socklen_t len = sizeof(from);
			const int n =
			    (int)recvfrom(w->front, (char*)buf, sizeof(buf), 0, (struct sockaddr*)&from, &len);
			if ((n > 0) && !cut)
			{
				client = from;
				clientLen = len;
				if (InterlockedCompareExchange(&w->drop, 0, 0) > 0)
					(void)InterlockedDecrement(&w->drop);
				else
					(void)send(w->back, (const char*)buf, n, 0);
			}
		}
		if (FD_ISSET(w->back, &rset))
		{
			const int n = (int)recv(w->back, (char*)buf, sizeof(buf), 0);
			if ((n > 0) && ((size_t)n <= sizeof(last)))
			{
				memcpy(last, buf, (size_t)n);
				lastLen = (size_t)n;
			}
			if ((n > 0) && !cut && (clientLen > 0))
				(void)sendto(w->front, (const char*)buf, n, 0, (struct sockaddr*)&client,
				             clientLen);
		}
	}
	return 0;
}

static signs quic_signs(rdpQuicConn* conn)
{
	signs s = WINPR_C_ARRAY_INIT;
	s.known = quic_conn_get_life(conn, &s.received, &s.acked, &s.waiting);
	return s;
}

/* until nothing more comes for half a second: what the start of a connection still had to say */
static BOOL quic_quiet(rdpQuicConn* conn, signs* now)
{
	UINT64 since = GetTickCount64();
	*now = quic_signs(conn);
	for (const UINT64 t0 = since; GetTickCount64() - t0 < SOON_MS;)
	{
		Sleep(20);
		const signs s = quic_signs(conn);
		if ((s.received != now->received) || s.waiting)
			since = GetTickCount64();
		*now = s;
		if (GetTickCount64() - since >= 500)
			return TRUE;
	}
	return FALSE;
}

/* a sign of life later than <before>, soon */
static BOOL quic_heard(rdpQuicConn* conn, const signs* before, signs* now)
{
	*now = quic_signs(conn);
	for (const UINT64 t0 = GetTickCount64();
	     (now->received == before->received) && (GetTickCount64() - t0 < SOON_MS);)
	{
		Sleep(20);
		*now = quic_signs(conn);
	}
	return now->received > before->received;
}

/* The end of a connection on which nothing was said for longer than a silent server is waited for:
 * the client writes its last words and closes. With the line away nobody confirms them, and the
 * close must not wait for that. On a line that was only idle they arrive, the first datagram lost
 * or not, and the server learns of the end at once. */
static int quic_end(way* w, rdpQuicListener* listener, UINT16 front, BOOL away)
{
	int rc = -1;
	static const BYTE hello[19] = { 3, 0, 0, 19 };
	BYTE got[64] = WINPR_C_ARRAY_INIT;
	BOOL refused = FALSE;
	rdpQuicConn* server = nullptr;
	rdpTransportLayer* layer = nullptr;
	rdpTransportLayer* answer = nullptr;
	signs s = WINPR_C_ARRAY_INIT;

	rdpQuicConn* client = quic_client_connect(nullptr, "127.0.0.1", front, 10000, &refused);
	TEST(client);
	quic_conn_hold(client); /* ours, beside the layer's */
	layer = quic_conn_new_layer(client, nullptr);
	if (!layer)
		quic_conn_unref(client);
	TEST(layer);
	TEST(layer->Write(layer->userContext, hello, sizeof(hello)) == (int)sizeof(hello));
	TEST(WaitForSingleObject(quic_listener_get_event(listener), 10000) == WAIT_OBJECT_0);
	server = quic_listener_accept(listener);
	TEST(server);
	answer = quic_conn_new_layer(server, nullptr);
	TEST(answer);
	server = nullptr; /* the layer's */
	TEST(answer->Write(answer->userContext, hello, sizeof(hello)) == (int)sizeof(hello));
	TEST(quic_quiet(client, &s));

	if (away)
	{
		(void)InterlockedExchange(&w->cut, 1);
		TEST(layer->Write(layer->userContext, hello, sizeof(hello)) == (int)sizeof(hello));
	}
	Sleep(3500);
	if (!away)
	{
		(void)InterlockedExchange(&w->drop, 1);
		TEST(layer->Write(layer->userContext, hello, sizeof(hello)) == (int)sizeof(hello));
	}

	const UINT64 t0 = GetTickCount64();
	transport_layer_free(layer);
	layer = nullptr;
	const UINT64 closed = GetTickCount64() - t0;

	size_t have = 0;
	BOOL ended = FALSE;
	while (!away && !ended && (GetTickCount64() - t0 < SOON_MS))
	{
		const int n = answer->Read(answer->userContext, &got[have], (int)(sizeof(got) - have));
		if (n > 0)
			have += (size_t)n;
		else if (n == 0)
			ended = TRUE;
		else
			(void)answer->Wait(answer->userContext, FALSE, 50);
	}
	const UINT64 known = GetTickCount64() - t0;
	const LONG drop = InterlockedCompareExchange(&w->drop, 0, 0);
	(void)InterlockedExchange(&w->cut, 0);
	printf("QUIC: %s: closed after %" PRIu64 " ms", away ? "line away" : "idle line", closed);
	if (!away)
		printf(", the server has %" PRIuz " bytes and the end after %" PRIu64 " ms", have, known);
	printf("\n");

	if (away)
		TEST(closed < 300);
	else
	{
		TEST(drop == 0);
		TEST(ended && (have == 2 * sizeof(hello)));
		TEST((closed < 1500) && (known < 1500));
	}
	rc = 0;
fail:
	transport_layer_free(layer);
	transport_layer_free(answer);
	if (server)
		quic_conn_unref(server);
	if (client)
		quic_conn_unref(client);
	return rc;
}

static int run_quic(void)
{
	int rc = -1;
	static const BYTE hello[19] = { 3, 0, 0, 19 };
	way w = { INVALID_SOCKET, INVALID_SOCKET, 0, 0, 0, 0 };
	UINT16 front = 0;
	UINT16 back = 0;
	UINT16 port = 0;
	HANDLE thread = nullptr;
	BOOL refused = FALSE;
	rdpQuicListener* listener = nullptr;
	rdpQuicConn* client = nullptr;
	rdpQuicConn* server = nullptr;
	rdpTransportLayer* layer = nullptr;
	signs a = WINPR_C_ARRAY_INIT;
	signs b = WINPR_C_ARRAY_INIT;
	rdpSettings* settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
	TEST(settings && set_cert(settings));

	for (int x = 0; (x < 10) && !listener; x++)
	{
		/* a port that is free now */
		SOCKET s = udp_socket(&port);
		TEST(s != INVALID_SOCKET);
		closesocket(s);
		listener = quic_listener_new("127.0.0.1", port, settings);
	}
	TEST(listener);

	w.front = udp_socket(&front);
	w.back = udp_socket(&back);
	TEST((w.front != INVALID_SOCKET) && (w.back != INVALID_SOCKET));
	{
		struct sockaddr_in to = WINPR_C_ARRAY_INIT;
		to.sin_family = AF_INET;
		to.sin_port = htons(port);
		to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		TEST(connect(w.back, (struct sockaddr*)&to, sizeof(to)) == 0);
	}
	thread = CreateThread(nullptr, 0, way_thread, &w, 0, nullptr);
	TEST(thread);

	client = quic_client_connect(nullptr, "127.0.0.1", front, 10000, &refused);
	TEST(client);
	quic_conn_hold(client); /* ours, beside the layer's */
	layer = quic_conn_new_layer(client, nullptr);
	if (!layer)
		quic_conn_unref(client);
	TEST(layer);
	TEST(layer->Write(layer->userContext, hello, sizeof(hello)) == (int)sizeof(hello));
	TEST(WaitForSingleObject(quic_listener_get_event(listener), 10000) == WAIT_OBJECT_0);
	server = quic_listener_accept(listener);
	TEST(server);

	/* an answer on the stream: without one the client gives the connection up after 5 s */
	{
		quic_conn_hold(server);
		rdpTransportLayer* answer = quic_conn_new_layer(server, nullptr);
		if (!answer)
			quic_conn_unref(server);
		TEST(answer);
		const int n = answer->Write(answer->userContext, hello, sizeof(hello));

		/* what we sent is confirmed */
		const BOOL quiet = quic_quiet(client, &a);

		/* asked: an answer comes, and the session has sent and got nothing */
		quic_conn_ask(client);
		const BOOL heard = quic_heard(client, &a, &b);

		/* what the server did not send is no sign of it */
		signs j = WINPR_C_ARRAY_INIT;
		const BOOL quietBefore = quic_quiet(client, &j);
		(void)InterlockedExchange(&w.junk, 10);
		for (int x = 0; (x < 200) && (InterlockedCompareExchange(&w.junk, 0, 0) > 0); x++)
			Sleep(20);
		Sleep(200);
		const LONG junk = InterlockedCompareExchange(&w.junk, 0, 0);
		const signs fooled = quic_signs(client);

		/* away: what we send waits, a question gets no answer, nothing is counted */
		signs c = WINPR_C_ARRAY_INIT;
		const BOOL quietAgain = quic_quiet(client, &c);
		(void)InterlockedExchange(&w.cut, 1);
		const int m = layer->Write(layer->userContext, hello, sizeof(hello));
		quic_conn_ask(client);
		Sleep(1500);
		const signs away = quic_signs(client);

		/* back: heard again and confirmed, on the same connection */
		(void)InterlockedExchange(&w.cut, 0);
		quic_conn_ask(client);
		signs d = WINPR_C_ARRAY_INIT;
		const BOOL back2 = quic_heard(client, &away, &d);
		signs e = WINPR_C_ARRAY_INIT;
		const BOOL settled = quic_quiet(client, &e);
		transport_layer_free(answer);

		TEST(n == (int)sizeof(hello));
		TEST(quiet && a.known && (a.received > 0) && (a.acked == sizeof(hello)) && !a.waiting);
		TEST(heard && (b.acked == a.acked) && !b.waiting);
		TEST(quietBefore && (junk == 0));
		TEST(fooled.known && (fooled.received == j.received));
		TEST(quietAgain && (m == (int)sizeof(hello)));
		TEST(away.known && (away.received == c.received) && (away.acked == c.acked));
		TEST(away.waiting);
		TEST(back2);
		TEST(settled && (e.acked == 2 * sizeof(hello)) && !e.waiting);
	}
	printf("QUIC: confirmed, asked, not fooled, away, back\n");
	{
		const int idle = quic_end(&w, listener, front, FALSE);
		const int away = quic_end(&w, listener, front, TRUE);
		TEST((idle == 0) && (away == 0));
	}
	rc = 0;
fail:
	transport_layer_free(layer);
	if (server)
		quic_conn_unref(server);
	if (client)
		quic_conn_unref(client);
	quic_listener_free(listener);
	if (thread)
	{
		(void)InterlockedExchange(&w.stop, 1);
		(void)WaitForSingleObject(thread, INFINITE);
		(void)CloseHandle(thread);
	}
	if (w.front != INVALID_SOCKET)
		closesocket(w.front);
	if (w.back != INVALID_SOCKET)
		closesocket(w.back);
	freerdp_settings_free(settings);
	return rc;
}
#endif

/* The client tells "the server is silent" from what freerdp_get_life() counts: every count must
 * mean that the server was there, a question must bring one from a server that is there, and a line
 * that is away must bring none. */
int TestSignsOfLife(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;
	int rc = run_tcp();
#if defined(WITH_QUIC)
	if (run_quic() != 0)
		rc = -1;
#endif
	WSACleanup();
	return rc;
}
