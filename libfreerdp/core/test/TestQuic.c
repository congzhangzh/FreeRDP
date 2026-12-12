/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC: stream 0 as a transport layer, client and listener in one process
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

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/environment.h>
#include <winpr/interlocked.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>
#include <freerdp/freerdp.h>
#include <freerdp/settings.h>

#include "../quic.h"

#define PAYLOAD (4u * 1024u * 1024u)

static BYTE pattern(size_t offset)
{
	return (BYTE)((offset * 31u) + (offset >> 13));
}

static char* bio_to_string(BIO* bio)
{
	char* data = nullptr;
	const long len = BIO_get_mem_data(bio, &data);
	if (len <= 0)
		return nullptr;
	char* str = calloc((size_t)len + 1, 1);
	if (str)
		memcpy(str, data, (size_t)len);
	return str;
}

/* a throwaway RSA certificate for 127.0.0.1, as PEM */
static BOOL make_cert(char** certPem, char** keyPem)
{
	BOOL rc = FALSE;
	EVP_PKEY* pkey = EVP_RSA_gen(2048);
	X509* x = X509_new();
	BIO* cb = BIO_new(BIO_s_mem());
	BIO* kb = BIO_new(BIO_s_mem());
	if (!pkey || !x || !cb || !kb)
		goto out;
	(void)X509_set_version(x, 2);
	(void)ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
	(void)X509_gmtime_adj(X509_getm_notBefore(x), -60);
	(void)X509_gmtime_adj(X509_getm_notAfter(x), 3600);
	(void)X509_set_pubkey(x, pkey);
	/* no X509_NAME variable: wincrypt.h defines X509_NAME as a macro (kit run 46725462011) */
	(void)X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC,
	                                 (const unsigned char*)"127.0.0.1", -1, -1, 0);
	(void)X509_set_issuer_name(x, X509_get_subject_name(x));
	if (X509_sign(x, pkey, EVP_sha256()) <= 0)
		goto out;
	if ((PEM_write_bio_X509(cb, x) != 1) ||
	    (PEM_write_bio_PrivateKey(kb, pkey, nullptr, nullptr, 0, nullptr, nullptr) != 1))
		goto out;
	*certPem = bio_to_string(cb);
	*keyPem = bio_to_string(kb);
	rc = (*certPem && *keyPem);
out:
	BIO_free(cb);
	BIO_free(kb);
	X509_free(x);
	EVP_PKEY_free(pkey);
	return rc;
}

/* write all of it, waiting while the send buffer is full */
static BOOL layer_write_all(rdpTransportLayer* layer, const BYTE* data, size_t len)
{
	size_t done = 0;
	while (done < len)
	{
		const int chunk = (int)MIN(len - done, 60000u);
		errno = 0;
		const int n = layer->Write(layer->userContext, &data[done], chunk);
		if (n > 0)
			done += (size_t)n;
		else if ((n < 0) && (errno == EAGAIN))
		{
			if (!layer->Wait(layer->userContext, TRUE, 10000))
				return FALSE;
		}
		else
			return FALSE;
	}
	return TRUE;
}

typedef struct
{
	rdpTransportLayer* layer;
	size_t echoed;
	BOOL eof;
} echoArgs;

/* the server side: echo stream 0 until the client closes it */
static DWORD WINAPI echo_thread(LPVOID arg)
{
	echoArgs* a = arg;
	BYTE buf[32768];
	for (;;)
	{
		errno = 0;
		const int n = a->layer->Read(a->layer->userContext, buf, sizeof(buf));
		if (n > 0)
		{
			if (!layer_write_all(a->layer, buf, (size_t)n))
				break;
			a->echoed += (size_t)n;
		}
		else if ((n < 0) && (errno == EAGAIN))
		{
			if (!a->layer->Wait(a->layer->userContext, FALSE, 15000))
				break;
		}
		else
		{
			a->eof = (n == 0);
			break;
		}
	}
	return 0;
}

static int run_echo(rdpQuicListener* listener, UINT16 port, X509* serverCert, double loss)
{
	int rc = -1;
	rdpTransportLayer* client = nullptr;
	rdpTransportLayer* server = nullptr;
	HANDLE thread = nullptr;
	echoArgs args = WINPR_C_ARRAY_INIT;
	BYTE* buf = malloc(PAYLOAD);
	BYTE* back = malloc(PAYLOAD);
	if (!buf || !back)
		goto out;
	for (size_t x = 0; x < PAYLOAD; x++)
		buf[x] = pattern(x);

	quic_set_test_loss(loss);
	const UINT64 t0 = GetTickCount64();
	BOOL refused = FALSE;
	rdpQuicConn* cconn = quic_client_connect(nullptr, "127.0.0.1", port, 10000, &refused);
	if (!cconn)
	{
		(void)fprintf(stderr, "loss %.1f%%: no QUIC connection\n", loss);
		goto out;
	}
	const UINT64 tHandshake = GetTickCount64();

	/* the certificate the client got is the server's */
	X509* got = nullptr;
	STACK_OF(X509)* chain = nullptr;
	if (!quic_conn_get_certificate(cconn, &got, &chain) || (X509_cmp(got, serverCert) != 0))
	{
		(void)fprintf(stderr, "loss %.1f%%: the client did not get the server certificate\n", loss);
		X509_free(got);
		sk_X509_pop_free(chain, X509_free);
		quic_conn_unref(cconn);
		goto out;
	}
	X509_free(got);
	sk_X509_pop_free(chain, X509_free);

	client = quic_conn_new_layer(cconn, nullptr);
	if (!client)
	{
		quic_conn_unref(cconn);
		goto out;
	}

	/* the server sees the connection once the client sent on stream 0, as RDP's X.224 does */
	if (!layer_write_all(client, buf, 1024))
		goto out;
	if (WaitForSingleObject(quic_listener_get_event(listener), 10000) != WAIT_OBJECT_0)
	{
		(void)fprintf(stderr, "loss %.1f%%: the listener accepted nothing\n", loss);
		goto out;
	}
	rdpQuicConn* sconn = quic_listener_accept(listener);
	if (!sconn)
		goto out;
	server = quic_conn_new_layer(sconn, nullptr);
	if (!server)
	{
		quic_conn_unref(sconn);
		goto out;
	}
	args.layer = server;
	thread = CreateThread(nullptr, 0, echo_thread, &args, 0, nullptr);
	if (!thread)
		goto out;

	if (!layer_write_all(client, &buf[1024], PAYLOAD - 1024))
	{
		(void)fprintf(stderr, "loss %.1f%%: client write failed\n", loss);
		goto out;
	}
	size_t got_len = 0;
	while (got_len < PAYLOAD)
	{
		errno = 0;
		const int n = client->Read(client->userContext, &back[got_len], (int)(PAYLOAD - got_len));
		if (n > 0)
			got_len += (size_t)n;
		else if ((n < 0) && (errno == EAGAIN))
		{
			if (!client->Wait(client->userContext, FALSE, 30000))
				break;
		}
		else
			break;
	}
	const UINT64 tEcho = GetTickCount64();
	if ((got_len != PAYLOAD) || (memcmp(buf, back, PAYLOAD) != 0))
	{
		(void)fprintf(stderr, "loss %.1f%%: echo wrong: %" PRIuz " of %u bytes back\n", loss,
		              got_len, PAYLOAD);
		goto out;
	}

	/* the client closes: the server reads the end of the stream */
	transport_layer_free(client);
	client = nullptr;
	if (WaitForSingleObject(thread, 10000) != WAIT_OBJECT_0)
	{
		(void)fprintf(stderr, "loss %.1f%%: the server did not see the close\n", loss);
		goto out;
	}
	if (!args.eof || (args.echoed != PAYLOAD))
	{
		(void)fprintf(stderr, "loss %.1f%%: server eof %d echoed %" PRIuz "\n", loss, args.eof,
		              args.echoed);
		goto out;
	}

	printf("loss %.1f%%: handshake %" PRIu64 " ms, %u bytes echoed in %" PRIu64 " ms\n", loss,
	       tHandshake - t0, PAYLOAD, tEcho - tHandshake);
	rc = 0;
out:
	quic_set_test_loss(0.0);
	transport_layer_free(client);
	if (thread)
	{
		(void)WaitForSingleObject(thread, 15000);
		(void)CloseHandle(thread);
	}
	transport_layer_free(server);
	free(buf);
	free(back);
	return rc;
}

/* A UDP relay between the client and the listener whose client side closes for a moment: the
 * client's datagrams then meet a closed port, and its host answers ICMP "port unreachable", which
 * a connected socket reports as an error of a later send or receive (ECONNREFUSED, on Windows
 * WSAECONNRESET), as a route flapping on a mesh VPN does to a client far away. */
typedef struct
{
	UINT16 front;   /* the port the client connects to */
	UINT16 back;    /* the listener's */
	size_t closeAt; /* close the client side once this many client bytes went through */
	DWORD closedMs; /* for this long */
	volatile LONG stop;
	BOOL closed; /* it was closed and opened again */
} proxyArgs;

static SOCKET proxy_socket(UINT16 port)
{
	SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == INVALID_SOCKET)
		return s;
	struct sockaddr_in a = WINPR_C_ARRAY_INIT;
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(s, (struct sockaddr*)&a, sizeof(a)) != 0)
	{
		closesocket(s);
		return INVALID_SOCKET;
	}
	return s;
}

static DWORD WINAPI proxy_thread(LPVOID arg)
{
	proxyArgs* a = arg;
	BYTE buf[65536];
	SOCKET front = proxy_socket(a->front);
	SOCKET back = proxy_socket(0);
	struct sockaddr_in server = WINPR_C_ARRAY_INIT;
	server.sin_family = AF_INET;
	server.sin_port = htons(a->back);
	server.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	struct sockaddr_in peer = WINPR_C_ARRAY_INIT;
	BOOL havePeer = FALSE;
	size_t fromClient = 0;
	if ((front == INVALID_SOCKET) || (back == INVALID_SOCKET) ||
	    (connect(back, (struct sockaddr*)&server, sizeof(server)) != 0))
		goto out;

	while (!a->stop)
	{
		if (!a->closed && (fromClient >= a->closeAt))
		{
			closesocket(front);
			Sleep(a->closedMs);
			front = proxy_socket(a->front);
			if (front == INVALID_SOCKET)
				goto out;
			a->closed = TRUE;
		}
		fd_set rset;
		FD_ZERO(&rset);
		FD_SET(front, &rset);
		FD_SET(back, &rset);
		struct timeval tv = { 0, 20000 };
		const int maxfd = (int)((front > back) ? front : back);
		if (select(maxfd + 1, &rset, nullptr, nullptr, &tv) <= 0)
			continue;
		if (FD_ISSET(front, &rset))
		{
			struct sockaddr_in from = WINPR_C_ARRAY_INIT;
			socklen_t fromLen = sizeof(from);
			const int n =
			    (int)recvfrom(front, (char*)buf, sizeof(buf), 0, (struct sockaddr*)&from, &fromLen);
			if (n > 0)
			{
				peer = from;
				havePeer = TRUE;
				fromClient += (size_t)n;
				(void)send(back, (const char*)buf, n, 0);
			}
		}
		if (FD_ISSET(back, &rset))
		{
			const int n = (int)recv(back, (char*)buf, sizeof(buf), 0);
			if ((n > 0) && havePeer)
				(void)sendto(front, (const char*)buf, n, 0, (struct sockaddr*)&peer, sizeof(peer));
		}
	}
out:
	if (front != INVALID_SOCKET)
		closesocket(front);
	if (back != INVALID_SOCKET)
		closesocket(back);
	return 0;
}

/* the connection is up, and its port closes for a moment on the client's way: the client carries
 * on (it dropped its connection there, silently, and the server ended it 30 s later) */
static int run_port_closed(rdpQuicListener* listener, UINT16 port, X509* serverCert)
{
	int rc = -1;
	proxyArgs args = WINPR_C_ARRAY_INIT;
	args.back = port;
	args.closeAt = 1024u * 1024u;
	args.closedMs = 300;
	HANDLE thread = nullptr;
	for (int attempt = 0; (attempt < 10) && !thread; attempt++)
	{
		UINT32 r = 0;
		(void)winpr_RAND(&r, sizeof(r));
		args.front = (UINT16)(20000u + (r % 15000u));
		SOCKET probe = proxy_socket(args.front);
		if (probe == INVALID_SOCKET)
			continue;
		closesocket(probe);
		thread = CreateThread(nullptr, 0, proxy_thread, &args, 0, nullptr);
	}
	if (!thread)
		return -1;
	Sleep(50);
	if (run_echo(listener, args.front, serverCert, 0.0) != 0)
		(void)fprintf(stderr,
		              "the port closed for %" PRIu32 " ms: the connection did not carry on\n",
		              args.closedMs);
	else if (!args.closed)
		(void)fprintf(stderr, "the relay never closed its port\n");
	else
	{
		printf("the port closed for %" PRIu32 " ms in the middle: the connection carried on\n",
		       args.closedMs);
		rc = 0;
	}
	(void)InterlockedExchange(&args.stop, 1);
	(void)WaitForSingleObject(thread, 5000);
	(void)CloseHandle(thread);
	return rc;
}

static BOOL same(const char* a, const char* b)
{
	return (!a && !b) || (a && b && (strcmp(a, b) == 0));
}

/* congestion control: what the client names (level 1) is what the server sends with, else the
 * server's /quic-cc (2), else FREERDP_QUIC_CC (4) or the default; a name not known is refused.
 * named/env may be nullptr; wantHere nullptr = the client must refuse */
static int run_cc(UINT16 port, const char* named, const char* env, const char* wantHere,
                  const char* wantServer)
{
	int rc = -1;
	rdpContext context = WINPR_C_ARRAY_INIT;
	context.settings = freerdp_settings_new(0);
	if (!context.settings ||
	    !freerdp_settings_set_string(context.settings, FreeRDP_QuicCongestionControl, named) ||
	    !SetEnvironmentVariableA("FREERDP_QUIC_CC", env))
		goto out;

	BOOL refused = FALSE;
	rdpQuicConn* c = quic_client_connect(&context, "127.0.0.1", port, 10000, &refused);
	const char* here = nullptr;
	const char* server = nullptr;
	if (c && !quic_conn_get_congestion_control(c, &here, &server))
		here = server = "?";
	printf("cc: named %s, FREERDP_QUIC_CC %s: %s here, the server %s%s\n", named ? named : "-",
	       env ? env : "-", here ? here : "-", server ? server : "-", refused ? " (refused)" : "");
	if (c)
	{
		rdpTransportLayer* layer = quic_conn_new_layer(c, nullptr);
		if (layer)
			transport_layer_free(layer); /* closes */
		else
			quic_conn_unref(c);
	}
	if (wantHere ? (c && same(here, wantHere) && same(server, wantServer)) : (!c && refused))
		rc = 0;
	else
		(void)fprintf(stderr, "cc: want %s here, the server %s\n",
		              wantHere ? wantHere : "a refusal", wantServer ? wantServer : "-");
out:
	(void)SetEnvironmentVariableA("FREERDP_QUIC_CC", nullptr);
	freerdp_settings_free(context.settings);
	return rc;
}

static rdpQuicListener* listen_any(rdpSettings* settings, UINT16* port)
{
	rdpQuicListener* listener = nullptr;
	for (int attempt = 0; (attempt < 10) && !listener; attempt++)
	{
		UINT32 r = 0;
		(void)winpr_RAND(&r, sizeof(r));
		*port = (UINT16)(40000u + (r % 20000u));
		listener = quic_listener_new("127.0.0.1", *port, settings);
	}
	return listener;
}

/* a client that named one refuses a server that sends with another or does not say, and says what
 * the user can do */
static int run_cc_refusal(void)
{
	char why[192] = WINPR_C_ARRAY_INIT;
	if (quic_cc_refused("BBRv3", "BBRv3", why, sizeof(why)) || (why[0] != '\0'))
	{
		(void)fprintf(stderr, "cc: the same algorithm refused: %s\n", why);
		return -1;
	}
	if (!quic_cc_refused("BBRv3", "CUBIC", why, sizeof(why)) ||
	    (strcmp(why, "the server can't use BBRv3 (it sends with CUBIC): connect without /quic-cc, "
	                 "or ask its admin") != 0))
	{
		(void)fprintf(stderr, "cc: refusal text: %s\n", why);
		return -1;
	}
	if (!quic_cc_refused("CUBIC", nullptr, why, sizeof(why)) ||
	    (strcmp(why, "the server can't use CUBIC (an older server: it does not say what it sends "
	                 "with): connect without /quic-cc, or ask its admin to update it") != 0))
	{
		(void)fprintf(stderr, "cc: older server text: %s\n", why);
		return -1;
	}
	printf("cc: refusals say what to do\n");
	return 0;
}

static int run_cc_levels(rdpQuicListener* listener, UINT16 port, rdpSettings* settings)
{
	int rc = -1;
	if (run_cc_refusal() != 0)
		return -1;
	rdpQuicListener* reno = nullptr;
	UINT16 renoPort = 0;

	/* the server's default (BBR) unless the client names one */
	if ((run_cc(port, nullptr, nullptr, "BBRv3", "BBRv3") != 0) ||
	    (run_cc(port, "bbr", nullptr, "BBRv3", "BBRv3") != 0) ||
	    (run_cc(port, "Reno", nullptr, "Reno", "Reno") != 0) ||
	    /* the environment is each end's own, the lowest level: not a request to the server */
	    (run_cc(port, nullptr, "cubic", "CUBIC", "BBRv3") != 0) ||
	    (run_cc(port, "reno", "cubic", "Reno", "Reno") != 0) ||
	    /* names not known: refused, never replaced */
	    (run_cc(port, "vegas", nullptr, nullptr, nullptr) != 0) ||
	    (run_cc(port, nullptr, "vegas", nullptr, nullptr) != 0))
		goto out;

	/* a server whose /quic-cc is reno: its choice for an open client; a client's name wins */
	if (!freerdp_settings_set_string(settings, FreeRDP_QuicCongestionControl, "reno"))
		goto out;
	reno = listen_any(settings, &renoPort);
	if (!reno || (run_cc(renoPort, nullptr, nullptr, "BBRv3", "Reno") != 0) ||
	    (run_cc(renoPort, "bbr", nullptr, "BBRv3", "BBRv3") != 0))
		goto out;

	/* a server /quic-cc not known: no listener */
	if (!freerdp_settings_set_string(settings, FreeRDP_QuicCongestionControl, "vegas"))
		goto out;
	rdpQuicListener* bad = quic_listener_new("127.0.0.1", 0, settings); /* refused before bind */
	if (bad)
	{
		(void)fprintf(stderr, "cc: a listener with /quic-cc:vegas\n");
		quic_listener_free(bad);
		goto out;
	}
	rc = 0;
out:
	quic_listener_free(reno);
	(void)freerdp_settings_set_string(settings, FreeRDP_QuicCongestionControl, nullptr);
	WINPR_UNUSED(listener);
	return rc;
}

/* A server closes a connection with an application error code (another user's QUIC on a shared
 * port: QUIC_RDP_ERROR_USE_TCP): the client's read fails and it learns the code. */
static int run_close_code(rdpQuicListener* listener, UINT16 port)
{
	int rc = -1;
	rdpTransportLayer* client = nullptr;
	rdpTransportLayer* server = nullptr;
	BOOL refused = FALSE;
	rdpQuicConn* cconn = quic_client_connect(nullptr, "127.0.0.1", port, 10000, &refused);
	if (!cconn)
		goto out;
	quic_conn_hold(cconn); /* ours, to ask once the layer is gone */
	client = quic_conn_new_layer(cconn, nullptr);
	if (!client)
	{
		quic_conn_unref(cconn);
		quic_conn_unref(cconn);
		cconn = nullptr;
		goto out;
	}
	{
		const BYTE hello[19] = { 3, 0, 0, 19 };
		if (!layer_write_all(client, hello, sizeof(hello)))
			goto out;
	}
	if (WaitForSingleObject(quic_listener_get_event(listener), 10000) != WAIT_OBJECT_0)
		goto out;
	rdpQuicConn* sconn = quic_listener_accept(listener);
	if (!sconn)
		goto out;
	if (quic_conn_is_relayed(sconn))
	{
		(void)fprintf(stderr, "close code: a listener's own connection says it was relayed\n");
		quic_conn_unref(sconn);
		goto out;
	}
	quic_conn_set_close_error(sconn, QUIC_RDP_ERROR_USE_TCP);
	server = quic_conn_new_layer(sconn, nullptr);
	if (!server)
	{
		quic_conn_unref(sconn);
		goto out;
	}
	transport_layer_free(server);
	server = nullptr;

	BYTE buf[64];
	const UINT64 t0 = GetTickCount64();
	for (;;)
	{
		errno = 0;
		const int n = client->Read(client->userContext, buf, sizeof(buf));
		if ((n < 0) && (errno == EAGAIN) && (GetTickCount64() - t0 < 10000))
		{
			(void)client->Wait(client->userContext, FALSE, 1000);
			continue;
		}
		if (n > 0)
			continue;
		break;
	}
	const UINT64 code = quic_conn_get_peer_close_error(cconn);
	if (code != QUIC_RDP_ERROR_USE_TCP)
	{
		(void)fprintf(stderr, "close code: the client got 0x%" PRIx64 ", not 0x%x\n", code,
		              QUIC_RDP_ERROR_USE_TCP);
		goto out;
	}
	if (quic_conn_got_no_answer(cconn))
	{
		(void)fprintf(stderr,
		              "close code: a closed connection taken for one that never answered\n");
		goto out;
	}
	printf("close code: the client read 0x%" PRIx64 " after %" PRIu64 " ms\n", code,
	       GetTickCount64() - t0);
	rc = 0;
out:
	transport_layer_free(client);
	transport_layer_free(server);
	if (cconn)
		quic_conn_unref(cconn);
	return rc;
}

/* The handshake passes, the server takes the client's first request and never answers (a path
 * that drops what comes after the handshake, a relay with nobody behind it): the client closes by
 * itself after QUIC_ANSWER_TIMEOUT (5 s), not after the idle timeout (30-60 s), and says why, so
 * transport_connect() can go on over TCP. */
static int run_no_answer(rdpQuicListener* listener, UINT16 port)
{
	int rc = -1;
	rdpTransportLayer* client = nullptr;
	rdpQuicConn* sconn = nullptr;
	BOOL refused = FALSE;
	rdpQuicConn* cconn = quic_client_connect(nullptr, "127.0.0.1", port, 10000, &refused);
	if (!cconn)
		goto out;
	quic_conn_hold(cconn); /* ours, to ask once the layer is gone */
	client = quic_conn_new_layer(cconn, nullptr);
	if (!client)
	{
		quic_conn_unref(cconn);
		quic_conn_unref(cconn);
		cconn = nullptr;
		goto out;
	}
	if (quic_conn_got_no_answer(cconn))
	{
		(void)fprintf(stderr, "no answer: said before anything was asked\n");
		goto out;
	}
	const UINT64 t0 = GetTickCount64();
	{
		const BYTE hello[19] = { 3, 0, 0, 19 };
		if (!layer_write_all(client, hello, sizeof(hello)))
			goto out;
	}
	if (WaitForSingleObject(quic_listener_get_event(listener), 10000) != WAIT_OBJECT_0)
		goto out;
	sconn = quic_listener_accept(listener); /* taken, never answered */
	if (!sconn)
		goto out;

	BYTE buf[64];
	int n = -1;
	for (;;)
	{
		errno = 0;
		n = client->Read(client->userContext, buf, sizeof(buf));
		if ((n < 0) && (errno == EAGAIN) && (GetTickCount64() - t0 < 20000))
		{
			(void)client->Wait(client->userContext, FALSE, 1000);
			continue;
		}
		break;
	}
	const UINT64 dt = GetTickCount64() - t0;
	if (n > 0)
	{
		(void)fprintf(stderr, "no answer: the client read %d bytes nobody sent\n", n);
		goto out;
	}
	if (!quic_conn_got_no_answer(cconn))
	{
		(void)fprintf(stderr, "no answer: the read ended after %" PRIu64 " ms, not as no answer\n",
		              dt);
		goto out;
	}
	if ((dt < 4500) || (dt > 8000))
	{
		(void)fprintf(stderr, "no answer: closed after %" PRIu64 " ms, not ~5 s\n", dt);
		goto out;
	}
	printf("no answer: the client closed after %" PRIu64 " ms\n", dt);
	rc = 0;
out:
	transport_layer_free(client);
	if (sconn)
		quic_conn_unref(sconn);
	if (cconn)
		quic_conn_unref(cconn);
	return rc;
}

int TestQuic(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = -1;
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	char* certPem = nullptr;
	char* keyPem = nullptr;
	X509* serverCert = nullptr;
	rdpQuicListener* listener = nullptr;
	rdpSettings* settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);

	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		goto out;
	if (!settings || !make_cert(&certPem, &keyPem))
		goto out;

	{
		rdpPrivateKey* key = freerdp_key_new_from_pem(keyPem);
		rdpCertificate* cert = freerdp_certificate_new_from_pem(certPem);
		if (!key || !cert ||
		    !freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerRsaKey, key, 1) ||
		    !freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerCertificate, cert, 1))
			goto out;
		BIO* b = BIO_new_mem_buf(certPem, -1);
		serverCert = b ? PEM_read_bio_X509(b, nullptr, nullptr, nullptr) : nullptr;
		BIO_free(b);
		if (!serverCert)
			goto out;
	}

	UINT16 port = 0;
	for (int attempt = 0; (attempt < 10) && !listener; attempt++)
	{
		UINT32 r = 0;
		(void)winpr_RAND(&r, sizeof(r));
		port = (UINT16)(40000u + (r % 20000u));
		listener = quic_listener_new("127.0.0.1", port, settings);
	}
	if (!listener)
	{
		(void)fprintf(stderr, "no QUIC listener\n");
		goto out;
	}

	/* nothing listens on the port below ours: the client must give up fast (TCP fallback) */
	{
		const UINT64 t0 = GetTickCount64();
		BOOL refused = FALSE;
		rdpQuicConn* none =
		    quic_client_connect(nullptr, "127.0.0.1", (UINT16)(port - 1), 5000, &refused);
		const UINT64 dt = GetTickCount64() - t0;
		if (none || refused)
		{
			(void)fprintf(stderr, "a QUIC connection to a closed port, or a refusal?\n");
			quic_conn_unref(none);
			goto out;
		}
		printf("closed port: no QUIC after %" PRIu64 " ms\n", dt);
	}

	if (run_echo(listener, port, serverCert, 0.0) != 0)
		goto out;
	if (run_echo(listener, port, serverCert, 3.0) != 0)
		goto out;
	if (run_close_code(listener, port) != 0)
		goto out;
	if (run_no_answer(listener, port) != 0)
		goto out;
	if (run_port_closed(listener, port, serverCert) != 0)
		goto out;
	if (run_cc_levels(listener, port, settings) != 0)
		goto out;

	rc = 0;
out:
	quic_listener_free(listener);
	X509_free(serverCert);
	free(certPem);
	free(keyPem);
	freerdp_settings_free(settings);
	WSACleanup();
	return rc;
}
