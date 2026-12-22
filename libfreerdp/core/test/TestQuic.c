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

#include <freerdp/config.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <winpr/crt.h>
#include <winpr/environment.h>
#include <winpr/file.h>
#include <winpr/interlocked.h>
#include <winpr/path.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <freerdp/client.h>
#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>
#include <freerdp/freerdp.h>
#include <freerdp/listener.h>
#include <freerdp/metrics.h>
#include <freerdp/peer.h>
#include <freerdp/settings.h>

#include "../quic.h"
#include "../quicmemory.h"
#include "../nego.h"
#include "../transport.h"
#include "../../crypto/tls.h"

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

static rdpQuicListener* listen_any(const rdpSettings* settings, UINT16* port)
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

/* The server's RDP session ends (a read failed, the user logged off): the peer disconnects its
 * transport. Over QUIC the transport's TLS is QUIC's own and holds no BIO, so disconnect must close
 * the QUIC layer itself. When it did not, the connection stayed open behind the ended session, both
 * keep-alives held it, and the client waited on it for good (the hangs of 2026-12-13). The client
 * must see the end at once, not after the idle timeout. */
static int run_server_session_ends(rdpQuicListener* listener, UINT16 port)
{
	int rc = -1;
	rdpTransportLayer* client = nullptr;
	rdpContext* context = nullptr;
	BOOL refused = FALSE;
	rdpQuicConn* cconn = quic_client_connect(nullptr, "127.0.0.1", port, 10000, &refused);
	if (!cconn)
		goto out;
	quic_conn_hold(cconn); /* ours, to ask how it ended */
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
	{
		rdpQuicConn* sconn = quic_listener_accept(listener);
		if (!sconn)
			goto out;

		/* the server's side as freerdp_peer has it: the layer, then QUIC's TLS (the certificate) */
		RDP_CLIENT_ENTRY_POINTS ep = WINPR_C_ARRAY_INIT;
		ep.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
		ep.Version = RDP_CLIENT_INTERFACE_VERSION;
		ep.ContextSize = sizeof(rdpClientContext);
		context = freerdp_client_context_new(&ep);
		rdpTransport* transport = context ? freerdp_get_transport(context) : nullptr;
		if (!transport)
		{
			quic_conn_unref(sconn);
			goto out;
		}
		if (!transport_attach_quic(transport, sconn))
			goto out;
		rdpTls* tls = freerdp_tls_new(context);
		if (!tls || !transport_set_tls(transport, tls))
		{
			freerdp_tls_free(tls);
			goto out;
		}

		/* the session ran: the server answered (else the client's own answer timeout ends it) */
		wStream* answer = Stream_New(nullptr, 19);
		if (!answer)
			goto out;
		Stream_Write_UINT8(answer, 3);
		Stream_Zero(answer, 2);
		Stream_Write_UINT8(answer, 19);
		Stream_Zero(answer, 15);
		Stream_SealLength(answer);
		const int written = transport_write(transport, answer);
		Stream_Free(answer, TRUE);
		if (written < 0)
			goto out;
		size_t got = 0;
		BYTE in[19];
		const UINT64 tw = GetTickCount64();
		while ((got < sizeof(in)) && (GetTickCount64() - tw < 10000))
		{
			errno = 0;
			const int k = client->Read(client->userContext, &in[got], (int)(sizeof(in) - got));
			if (k > 0)
				got += (size_t)k;
			else if ((k < 0) && (errno == EAGAIN))
				(void)client->Wait(client->userContext, FALSE, 1000);
			else
				break;
		}
		if (got != sizeof(in))
		{
			(void)fprintf(stderr, "server session ends: the server's answer did not come\n");
			goto out;
		}

		/* the session ends */
		if (!transport_disconnect(transport))
			goto out;
	}

	BYTE buf[64];
	const UINT64 t0 = GetTickCount64();
	int n = 0;
	for (;;)
	{
		errno = 0;
		n = client->Read(client->userContext, buf, sizeof(buf));
		if ((n < 0) && (errno == EAGAIN) && (GetTickCount64() - t0 < 10000))
		{
			(void)client->Wait(client->userContext, FALSE, 1000);
			continue;
		}
		if (n > 0)
			continue;
		break;
	}
	const UINT64 dt = GetTickCount64() - t0;
	printf("server session ends: the client read %d after %" PRIu64 " ms\n", n, dt);
	if ((n != 0) || (dt > 3000) || quic_conn_got_no_answer(cconn))
	{
		(void)fprintf(stderr, "server session ends: the client still waits on the QUIC "
		                      "connection (no close came)\n");
		goto out;
	}
	rc = 0;
out:
	transport_layer_free(client);
	freerdp_client_context_free(context);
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

/* reads what the echo sends back; FALSE: the connection ended, or timeout ms passed */
static BOOL layer_read_all(rdpTransportLayer* layer, BYTE* data, size_t len, UINT64 timeout)
{
	size_t got = 0;
	const UINT64 t0 = GetTickCount64();
	while (got < len)
	{
		errno = 0;
		const int n = layer->Read(layer->userContext, &data[got], (int)(len - got));
		if (n > 0)
			got += (size_t)n;
		else if ((n < 0) && (errno == EAGAIN) && (GetTickCount64() - t0 < timeout))
			(void)layer->Wait(layer->userContext, FALSE, 200);
		else
			return FALSE;
	}
	return TRUE;
}

/* A client that stands still (a phone app in the background) while the server's answers wait in its
 * socket. 10 s and 25 s: the session goes on. 40 s: over at once after waking, for the idle
 * timeout, also after shorter sleeps before it. Before, the waiting answers read as a round trip as
 * long as the sleep and the client held the dead session for 135 s. The clock is moved, nobody
 * waits for it. deviceAsleep: the whole device slept, and the clock ngtcp2 sees stood still with
 * it. where: the I/O thread can be stopped at any place, a busy one is rarely stopped while it
 * waits. */
static int run_client_sleeps(rdpQuicListener* listener, UINT16 port, BOOL deviceAsleep,
                             quicTestFreeze where, const UINT32* sleeps, size_t count)
{
	int rc = -1;
	rdpTransportLayer* client = nullptr;
	rdpTransportLayer* server = nullptr;
	HANDLE thread = nullptr;
	echoArgs args = WINPR_C_ARRAY_INIT;
	BYTE out[1024];
	BYTE in[1024];
	for (size_t x = 0; x < sizeof(out); x++)
		out[x] = pattern(x);

	BOOL refused = FALSE;
	rdpQuicConn* cconn = quic_client_connect(nullptr, "127.0.0.1", port, 10000, &refused);
	if (!cconn)
		goto out;
	client = quic_conn_new_layer(cconn, nullptr);
	if (!client)
	{
		quic_conn_unref(cconn);
		goto out;
	}
	if (!layer_write_all(client, out, sizeof(out)))
		goto out;
	if (WaitForSingleObject(quic_listener_get_event(listener), 10000) != WAIT_OBJECT_0)
		goto out;
	{
		rdpQuicConn* sconn = quic_listener_accept(listener);
		if (!sconn)
			goto out;
		server = quic_conn_new_layer(sconn, nullptr);
		if (!server)
		{
			quic_conn_unref(sconn);
			goto out;
		}
	}
	args.layer = server;
	thread = CreateThread(nullptr, 0, echo_thread, &args, 0, nullptr);
	if (!thread || !layer_read_all(client, in, sizeof(in), 10000))
		goto out;

	for (size_t x = 0; x < count; x++)
	{
		const UINT32 s = sleeps[x] / 1000;
		const BOOL over = sleeps[x] > 30000;
		memset(in, 0, sizeof(in));
		quic_set_test_freeze(sleeps[x], deviceAsleep, where);
		if (!layer_write_all(client, out, sizeof(out)))
			goto out;

		/* the answer that waited comes in any case; whether the session lives shows after it */
		const UINT64 t0 = GetTickCount64();
		const BOOL first = layer_read_all(client, in, sizeof(in), 10000);
		const BOOL alive = first && (memcmp(in, out, sizeof(in)) == 0) &&
		                   layer_write_all(client, out, sizeof(out)) &&
		                   layer_read_all(client, in, sizeof(in), 10000);
		if (over)
		{
			/* the end itself, not only silence */
			errno = 0;
			const int n = client->Read(client->userContext, in, sizeof(in));
			const BOOL waits = (n < 0) && (errno == EAGAIN);
			const UINT64 dt = GetTickCount64() - t0;
			printf("%s asleep for %" PRIu32 " s: %s after %" PRIu64 " ms\n",
			       deviceAsleep ? "device" : "client", s,
			       (alive || waits) ? "still open" : "closed", dt);
			if (alive || waits || (dt > 3000))
			{
				(void)fprintf(stderr, "client asleep for %" PRIu32 " s: the dead session stays\n",
				              s);
				goto out;
			}
		}
		else if (!alive)
		{
			(void)fprintf(stderr, "client asleep for %" PRIu32 " s: the session ended\n", s);
			goto out;
		}
		else
			printf("%s asleep for %" PRIu32 " s: goes on\n", deviceAsleep ? "device" : "client", s);
	}
	/* the device slept, the server's clock went on as usual: it is still there, and sees the close
	 * at once, not after its own idle timeout */
	if (deviceAsleep)
	{
		const UINT64 t0 = GetTickCount64();
		if (WaitForSingleObject(thread, 3000) != WAIT_OBJECT_0)
		{
			(void)fprintf(stderr, "device asleep: the server still waits for the dead client\n");
			goto out;
		}
		printf("device asleep: the server saw the close after %" PRIu64 " ms\n",
		       GetTickCount64() - t0);
	}
	rc = 0;
out:
	quic_set_test_freeze(0, FALSE, QUIC_FREEZE_WAITING);
	transport_layer_free(client);
	if (thread)
	{
		(void)WaitForSingleObject(thread, 15000);
		(void)CloseHandle(thread);
	}
	transport_layer_free(server);
	return rc;
}

/* ---- /transport: the mode the user named is kept, or the connection ends with the reason ---- */

static SOCKET tcp_listen(UINT16 port)
{
	SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET)
		return s;
	struct sockaddr_in sin = WINPR_C_ARRAY_INIT;
	sin.sin_family = AF_INET;
	sin.sin_port = htons(port);
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	const int one = 1;
	(void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));
	if ((bind(s, (struct sockaddr*)&sin, sizeof(sin)) != 0) || (listen(s, 8) != 0))
	{
		closesocket(s);
		return INVALID_SOCKET;
	}
	return s;
}

/* a UDP port that takes the client's packets and never answers (UDP dropped on the way) */
static SOCKET udp_silent(UINT16 port)
{
	SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == INVALID_SOCKET)
		return s;
	struct sockaddr_in sin = WINPR_C_ARRAY_INIT;
	sin.sin_family = AF_INET;
	sin.sin_port = htons(port);
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(s, (struct sockaddr*)&sin, sizeof(sin)) != 0)
	{
		closesocket(s);
		return INVALID_SOCKET;
	}
	return s;
}

/* a TCP connection waiting on the listener within ms: taken and closed, TRUE */
static BOOL tcp_took(SOCKET listener, UINT32 ms)
{
	fd_set set;
	FD_ZERO(&set);
	FD_SET(listener, &set);
	struct timeval tv = { (long)(ms / 1000), (long)((ms % 1000) * 1000) };
	if (select((int)listener + 1, &set, nullptr, nullptr, &tv) <= 0)
		return FALSE;
	SOCKET c = accept(listener, nullptr, nullptr);
	if (c == INVALID_SOCKET)
		return FALSE;
	closesocket(c);
	return TRUE;
}

static char* s_config = nullptr; /* never the user's own: /transport:auto keeps a file there */

static rdpContext* mode_context_size(UINT32 mode, BOOL quicTransport, size_t size)
{
	RDP_CLIENT_ENTRY_POINTS ep = WINPR_C_ARRAY_INIT;
	ep.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	ep.Version = RDP_CLIENT_INTERFACE_VERSION;
	ep.ContextSize = (DWORD)size;
	rdpContext* context = freerdp_client_context_new(&ep);
	if (!context)
		return nullptr;
	rdpSettings* settings = context->settings;
	/* no proxy from the environment (https_proxy): the paths below are direct */
	if (!freerdp_settings_set_uint32(settings, FreeRDP_TransportMode, mode) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_QuicTransport, quicTransport) ||
	    !freerdp_settings_set_uint32(settings, FreeRDP_ProxyType, PROXY_TYPE_IGNORE) ||
	    !freerdp_settings_set_string(settings, FreeRDP_ServerHostname, "127.0.0.1") ||
	    !freerdp_settings_set_string(settings, FreeRDP_ConfigPath, s_config) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_IgnoreCertificate, TRUE))
	{
		freerdp_client_context_free(context);
		return nullptr;
	}
	return context;
}

static rdpContext* mode_context(UINT32 mode, BOOL quicTransport)
{
	return mode_context_size(mode, quicTransport, sizeof(rdpClientContext));
}

static BOOL starts(const char* s, const char* prefix)
{
	return s && (strncmp(s, prefix, strlen(prefix)) == 0);
}

static BOOL ends(const char* s, const char* suffix)
{
	const size_t a = s ? strlen(s) : 0;
	const size_t b = strlen(suffix);
	return (a >= b) && (strcmp(&s[a - b], suffix) == 0);
}

/* a port where UDP is swallowed and TCP answers; 0: none found */
static UINT16 silent_port(SOCKET* udp, SOCKET* tcp)
{
	for (int attempt = 0; attempt < 20; attempt++)
	{
		UINT32 r = 0;
		(void)winpr_RAND(&r, sizeof(r));
		const UINT16 port = (UINT16)(20000u + (r % 15000u));
		*udp = udp_silent(port);
		if (*udp == INVALID_SOCKET)
			continue;
		*tcp = tcp_listen(port);
		if (*tcp != INVALID_SOCKET)
			return port;
		closesocket(*udp);
		*udp = INVALID_SOCKET;
	}
	return 0;
}

/* one transport_connect() with a mode: the result, the name (or the refusal) and whether the
 * TCP listener was reached */
typedef struct
{
	const char* what;
	UINT32 mode;
	BOOL quicTransport; /* QuicTransport set too: a mode wins over it */
	UINT16 port;
	BOOL wantConnected;
	BOOL wantTcp;           /* the TCP listener got the connection */
	BOOL wantMemory;        /* the host is remembered as silent afterwards */
	const char* namePrefix; /* rdpMetrics::Transport (connected) */
	const char* nameSuffix;
	const char* refusalPrefix; /* rdpMetrics::TransportRefusal (refused) */
	const char* refusalSuffix;
} modeCase;

static int run_mode_case(const modeCase* c, SOCKET tcp)
{
	int rc = -1;
	rdpContext* context = mode_context(c->mode, c->quicTransport);
	if (!context)
		return -1;
	rdpTransport* transport = freerdp_get_transport(context);
	const UINT64 t0 = GetTickCount64();
	const BOOL connected = transport_connect(transport, "127.0.0.1", c->port, 1000);
	const UINT64 dt = GetTickCount64() - t0;
	const BOOL gotTcp = tcp_took(tcp, 300);
	const char* name = context->metrics->Transport;
	const char* refusal = context->metrics->TransportRefusal;
	printf("mode %s: %s after %" PRIu64 " ms, \"%s\"%s%s%s, TCP %s\n", c->what,
	       connected ? "connected" : "refused", dt, name, refusal[0] ? ", refused: \"" : "",
	       refusal, refusal[0] ? "\"" : "", gotTcp ? "reached" : "untouched");

	if (connected != c->wantConnected)
		(void)fprintf(stderr, "mode %s: want %s\n", c->what,
		              c->wantConnected ? "connected" : "refused");
	else if (gotTcp != c->wantTcp)
		(void)fprintf(stderr, "mode %s: the TCP listener was %s\n", c->what,
		              gotTcp ? "reached" : "not reached");
	else if (connected && (!starts(name, c->namePrefix) || !ends(name, c->nameSuffix)))
		(void)fprintf(stderr, "mode %s: want the name \"%s...%s\"\n", c->what, c->namePrefix,
		              c->nameSuffix);
	else if (connected && (refusal[0] != '\0'))
		(void)fprintf(stderr, "mode %s: connected, but a refusal is named\n", c->what);
	else if (!connected &&
	         (!starts(refusal, c->refusalPrefix) || !ends(refusal, c->refusalSuffix) ||
	          (freerdp_get_last_error(context) != FREERDP_ERROR_CONNECT_TRANSPORT_FAILED)))
		(void)fprintf(stderr, "mode %s: want the refusal \"%s...%s\" (error 0x%08" PRIx32 ")\n",
		              c->what, c->refusalPrefix, c->refusalSuffix, freerdp_get_last_error(context));
	else if (quic_memory_has(s_config, "127.0.0.1", c->port, (UINT64)time(nullptr)) !=
	         c->wantMemory)
		(void)fprintf(stderr, "mode %s: the host is %s\n", c->what,
		              c->wantMemory ? "not remembered" : "remembered");
	else
		rc = 0;

	(void)transport_disconnect(transport);
	freerdp_client_context_free(context);
	return rc;
}

/* the memory's file: what it keeps, for how long, and what it never writes */
static int run_memory_file(void)
{
	const UINT64 now = 1800000000ull;
	const UINT64 life = QUIC_MEMORY_DAYS * 24ull * 3600ull;
	const char* dir = s_config;
	char* path = GetCombinedPath(dir, QUIC_MEMORY_FILE);
	int rc = -1;
	if (!path)
		return -1;
#define WANT(cond)                                                 \
	do                                                             \
	{                                                              \
		if (!(cond))                                               \
		{                                                          \
			(void)fprintf(stderr, "memory file: not %s\n", #cond); \
			goto out;                                              \
		}                                                          \
	} while (0)

	/* nothing there: nothing known, and forgetting writes no file */
	WANT(!quic_memory_has(dir, "a.test", 3389, now));
	quic_memory_remove(dir, "a.test", 3389, now);
	WANT(!winpr_PathFileExists(path));

	/* one host on one port, any case, for QUIC_MEMORY_DAYS */
	WANT(quic_memory_add(dir, "a.test", 3389, now));
	WANT(quic_memory_has(dir, "A.Test", 3389, now));
	WANT(!quic_memory_has(dir, "a.test", 3390, now));
	WANT(!quic_memory_has(dir, "b.test", 3389, now));
	WANT(quic_memory_has(dir, "a.test", 3389, now + life));
	WANT(!quic_memory_has(dir, "a.test", 3389, now + life + 1));
	WANT(!quic_memory_has(dir, "a.test", 3389, now - life - 1)); /* the clock was far ahead */

	/* silent again: one line still, the new time */
	WANT(quic_memory_add(dir, "a.test", 3389, now + 5));
	WANT(quic_memory_add(dir, "2001:db8::5", 3389, now + 6));
	{
		char text[128] = WINPR_C_ARRAY_INIT;
		FILE* fp = winpr_fopen(path, "r");
		WANT(fp);
		const size_t n = fread(text, 1, sizeof(text) - 1, fp);
		(void)fclose(fp);
		WANT(n > 0);
		WANT(strcmp(text, "a.test 3389 1800000005\n2001:db8::5 3389 1800000006\n") == 0);
	}
	quic_memory_remove(dir, "a.test", 3389, now);
	WANT(!quic_memory_has(dir, "a.test", 3389, now));
	WANT(quic_memory_has(dir, "2001:db8::5", 3389, now));

	/* a name that would break the line, no name, no folder */
	WANT(!quic_memory_add(dir, "a b", 3389, now));
	WANT(!quic_memory_add(dir, "a\nb", 3389, now));
	WANT(!quic_memory_add(dir, "", 3389, now));
	WANT(!quic_memory_add(nullptr, "a.test", 3389, now));
	WANT(!quic_memory_has(nullptr, "a.test", 3389, now));

	/* full: the oldest goes */
	for (size_t x = 0; x < QUIC_MEMORY_HOSTS; x++)
	{
		char host[32] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(host, sizeof(host), "h%" PRIuz ".test", x);
		WANT(quic_memory_add(dir, host, 3389, now + 10 + x));
	}
	WANT(!quic_memory_has(dir, "2001:db8::5", 3389, now));
	WANT(quic_memory_has(dir, "h0.test", 3389, now));
	WANT(quic_memory_add(dir, "last.test", 3389, now + 100));
	WANT(!quic_memory_has(dir, "h0.test", 3389, now));
	WANT(quic_memory_has(dir, "h1.test", 3389, now));

	/* a damaged file: its good lines count */
	{
		FILE* fp = winpr_fopen(path, "w");
		WANT(fp);
		(void)fprintf(fp, "junk\n\nc.test 99999 1800000000\nc.test 3389\nd.test 3389 %" PRIu64 "\n",
		              now);
		(void)fclose(fp);
		WANT(!quic_memory_has(dir, "c.test", 3389, now));
		WANT(quic_memory_has(dir, "d.test", 3389, now));
	}
	rc = 0;
#undef WANT
out:
	(void)winpr_DeleteFile(path);
	free(path);
	return rc;
}

static BOOL memory_becomes(UINT16 port, BOOL want)
{
	for (int x = 0; x < 100; x++)
	{
		if (quic_memory_has(s_config, "127.0.0.1", port, (UINT64)time(nullptr)) == want)
			return TRUE;
		Sleep(50);
	}
	return FALSE;
}

/* A remembered host gets TCP at once, whatever QUIC would say now, and is asked again beside the
 * session: QUIC's answer forgets it, so the connection after that is QUIC; silence keeps it; a
 * disconnect does not wait for the question. */
static int run_memory_check(rdpQuicListener* listener, UINT16 port)
{
	int rc = -1;
	rdpQuicConn* asked = nullptr;
	rdpContext* context = nullptr;
	SOCKET tcp = tcp_listen(port);
	if ((tcp == INVALID_SOCKET) ||
	    !quic_memory_add(s_config, "127.0.0.1", port, (UINT64)time(nullptr)))
		goto out;

	context = mode_context(FREERDP_TRANSPORT_MODE_AUTO, FALSE);
	if (!context)
		goto out;
	{
		char want[96] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(want, sizeof(want),
		                "TCP (auto: QUIC skipped, no answer last time at 127.0.0.1:%" PRIu16 ")",
		                port);
		const UINT64 t0 = GetTickCount64();
		const BOOL ok = transport_connect(freerdp_get_transport(context), "127.0.0.1", port, 5000);
		const UINT64 dt = GetTickCount64() - t0;
		const BOOL forgotten = ok && memory_becomes(port, FALSE);
		printf("remembered: %s after %" PRIu64 " ms, \"%s\", then %s\n",
		       ok ? "connected" : "failed", dt, context->metrics->Transport,
		       forgotten ? "forgotten" : "still remembered");
		if (!ok || (dt > 500) || !tcp_took(tcp, 300) || !forgotten ||
		    (strcmp(context->metrics->Transport, want) != 0))
		{
			(void)fprintf(stderr, "remembered: want \"%s\" at once, then forgotten\n", want);
			goto out;
		}
	}
	/* the question's own connection, so the next one the listener gives out is ours */
	if (WaitForSingleObject(quic_listener_get_event(listener), 2000) == WAIT_OBJECT_0)
		asked = quic_listener_accept(listener);
	(void)transport_disconnect(freerdp_get_transport(context));
	freerdp_client_context_free(context);
	context = mode_context(FREERDP_TRANSPORT_MODE_AUTO, FALSE);
	if (!context || !transport_connect(freerdp_get_transport(context), "127.0.0.1", port, 5000) ||
	    !starts(context->metrics->Transport, "QUIC (UDP "))
	{
		(void)fprintf(stderr, "forgotten: want QUIC, got \"%s\"\n",
		              context ? context->metrics->Transport : "");
		goto out;
	}
	(void)transport_disconnect(freerdp_get_transport(context));
	freerdp_client_context_free(context);
	context = nullptr;

	/* silent still, and the user leaves at once: no wait for the question, the host stays known */
	{
		SOCKET silentUdp = INVALID_SOCKET;
		SOCKET silentTcp = INVALID_SOCKET;
		const UINT16 silent = silent_port(&silentUdp, &silentTcp);
		BOOL ok =
		    (silent != 0) && quic_memory_add(s_config, "127.0.0.1", silent, (UINT64)time(nullptr));
		context = ok ? mode_context(FREERDP_TRANSPORT_MODE_AUTO, FALSE) : nullptr;
		ok =
		    context && transport_connect(freerdp_get_transport(context), "127.0.0.1", silent, 5000);
		const UINT64 t0 = GetTickCount64();
		if (context)
			(void)transport_disconnect(freerdp_get_transport(context));
		freerdp_client_context_free(context);
		context = nullptr;
		const UINT64 dt = GetTickCount64() - t0;
		ok = ok && (dt < 1500) && memory_becomes(silent, TRUE);
		printf("left while asking: %s, gone after %" PRIu64 " ms\n", ok ? "good" : "bad", dt);

		/* nobody leaves: the silence is heard out and the time renewed */
		const UINT64 old = (UINT64)time(nullptr) - 1000;
		ok = ok && quic_memory_add(s_config, "127.0.0.1", silent, old);
		rdpQuicCheck* check = ok ? quic_check_new(s_config, "127.0.0.1", silent, 1000) : nullptr;
		ok = check != nullptr;
		Sleep(2500);
		quic_check_free(check);
		ok = ok && quic_memory_has(s_config, "127.0.0.1", silent,
		                           old + 500 + (QUIC_MEMORY_DAYS * 24ull * 3600ull));
		printf("silent still: the time is %s\n", ok ? "renewed" : "not renewed");
		if (silentTcp != INVALID_SOCKET)
			closesocket(silentTcp);

		/* TCP does not connect either (the network is down, the host is off): the silence says
		 * nothing about UDP, so nothing is remembered */
		quic_memory_remove(s_config, "127.0.0.1", silent, (UINT64)time(nullptr));
		context = ok ? mode_context(FREERDP_TRANSPORT_MODE_AUTO, FALSE) : nullptr;
		const BOOL up =
		    context && transport_connect(freerdp_get_transport(context), "127.0.0.1", silent, 1000);
		ok = context && !up &&
		     !quic_memory_has(s_config, "127.0.0.1", silent, (UINT64)time(nullptr));
		printf("no TCP either: %s\n", ok ? "not remembered" : "connected or remembered");
		if (silentUdp != INVALID_SOCKET)
			closesocket(silentUdp);
		if (!ok)
			goto out;
	}
	rc = 0;
out:
	if (context)
	{
		(void)transport_disconnect(freerdp_get_transport(context));
		freerdp_client_context_free(context);
	}
	quic_conn_unref(asked);
	if (tcp != INVALID_SOCKET)
		closesocket(tcp);
	return rc;
}

static int run_modes(UINT16 port)
{
	int rc = -1;
	char quicName[64] = WINPR_C_ARRAY_INIT;
	char noAnswer[96] = WINPR_C_ARRAY_INIT;
	char autoNoAnswer[96] = WINPR_C_ARRAY_INIT;
	char autoSkipped[96] = WINPR_C_ARRAY_INIT;
	char legacyNoAnswer[96] = WINPR_C_ARRAY_INIT;
	char openForwarded[160] = WINPR_C_ARRAY_INIT;
	SOCKET tcp = tcp_listen(port);
	SOCKET silentUdp = INVALID_SOCKET;
	SOCKET silentTcp = INVALID_SOCKET;
	const UINT16 silent = silent_port(&silentUdp, &silentTcp);
	if ((tcp == INVALID_SOCKET) || (silentTcp == INVALID_SOCKET))
	{
		(void)fprintf(stderr, "modes: no TCP listener\n");
		goto out;
	}
	(void)_snprintf(quicName, sizeof(quicName), "QUIC (UDP 127.0.0.1:%" PRIu16, port);
	(void)_snprintf(noAnswer, sizeof(noAnswer),
	                "QUIC only: no answer from 127.0.0.1:%" PRIu16 " over UDP in 1.", silent);
	(void)_snprintf(openForwarded, sizeof(openForwarded),
	                " s (is UDP %" PRIu16 " open/forwarded?) If this computer was just set up, "
	                "connect once with Transport \"Auto\".",
	                silent);
	(void)_snprintf(autoNoAnswer, sizeof(autoNoAnswer),
	                "TCP (auto: QUIC got no answer at 127.0.0.1:%" PRIu16 " in 1.", silent);
	(void)_snprintf(autoSkipped, sizeof(autoSkipped),
	                "TCP (auto: QUIC skipped, no answer last time at 127.0.0.1:%" PRIu16 ")",
	                silent);
	(void)_snprintf(legacyNoAnswer, sizeof(legacyNoAnswer),
	                "TCP (QUIC got no answer at 127.0.0.1:%" PRIu16 " in 1.", silent);

	{
		const modeCase cases[] = {
			/* QUIC answers */
			{ "quic", FREERDP_TRANSPORT_MODE_QUIC, FALSE, port, TRUE, FALSE, FALSE, quicName,
			  ") (forced)", nullptr, nullptr },
			{ "auto", FREERDP_TRANSPORT_MODE_AUTO, FALSE, port, TRUE, FALSE, FALSE, quicName,
			  ") (auto)", nullptr, nullptr },
			/* QUIC answers, and is never tried (QuicTransport set too: the mode wins) */
			{ "tcp", FREERDP_TRANSPORT_MODE_TCP, TRUE, port, TRUE, TRUE, FALSE, "TCP (forced)",
			  "TCP (forced)", nullptr, nullptr },
			{ "tcp+udp", FREERDP_TRANSPORT_MODE_TCP_UDP, TRUE, port, TRUE, TRUE, FALSE,
			  "TCP (forced; RDP-UDP not up yet)", "TCP (forced; RDP-UDP not up yet)", nullptr,
			  nullptr },
			/* UDP dropped: QUIC gets no answer */
			{ "quic, UDP dropped", FREERDP_TRANSPORT_MODE_QUIC, FALSE, silent, FALSE, FALSE, FALSE,
			  nullptr, nullptr, noAnswer, openForwarded },
			/* no mode, /quic set by hand: the name as before, and no memory of it */
			{ "unset+QuicTransport, UDP dropped", FREERDP_TRANSPORT_MODE_UNSET, TRUE, silent, TRUE,
			  TRUE, FALSE, legacyNoAnswer, " s)", nullptr, nullptr },
			/* auto waits once, then goes straight to TCP */
			{ "auto, UDP dropped", FREERDP_TRANSPORT_MODE_AUTO, FALSE, silent, TRUE, TRUE, TRUE,
			  autoNoAnswer, " s, remembered)", nullptr, nullptr },
			{ "auto again, UDP dropped", FREERDP_TRANSPORT_MODE_AUTO, FALSE, silent, TRUE, TRUE,
			  TRUE, autoSkipped, autoSkipped, nullptr, nullptr },
			/* remembered, but the user names QUIC: tried, and refused with its reason */
			{ "quic, remembered", FREERDP_TRANSPORT_MODE_QUIC, FALSE, silent, FALSE, FALSE, TRUE,
			  nullptr, nullptr, noAnswer, openForwarded },
			{ "unset", FREERDP_TRANSPORT_MODE_UNSET, FALSE, port, TRUE, TRUE, FALSE, "TCP", "TCP",
			  nullptr, nullptr },
		};
		for (size_t x = 0; x < ARRAYSIZE(cases); x++)
		{
			if (run_mode_case(&cases[x], cases[x].port == port ? tcp : silentTcp) != 0)
				goto out;
		}
	}
	rc = 0;
out:
	if (tcp != INVALID_SOCKET)
		closesocket(tcp);
	if (silentTcp != INVALID_SOCKET)
		closesocket(silentTcp);
	if (silentUdp != INVALID_SOCKET)
		closesocket(silentUdp);
	return rc;
}

/* QUIC and RDP-UDP go to the server directly: through a proxy, quic and tcp+udp end at once */
static int run_mode_proxy(void)
{
	const struct
	{
		UINT32 mode;
		const char* words;
	} cases[] = { { FREERDP_TRANSPORT_MODE_QUIC, "QUIC only: a proxy carries TCP only" },
		          { FREERDP_TRANSPORT_MODE_TCP_UDP,
		            "TCP + RDP-UDP: RDP-UDP does not go through a proxy" } };
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		rdpContext* context = mode_context(cases[x].mode, FALSE);
		if (!context)
			return -1;
		rdpSettings* settings = context->settings;
		BOOL ok = freerdp_settings_set_uint32(settings, FreeRDP_ProxyType, PROXY_TYPE_HTTP) &&
		          freerdp_settings_set_string(settings, FreeRDP_ProxyHostname, "127.0.0.1") &&
		          freerdp_settings_set_uint16(settings, FreeRDP_ProxyPort, 9);
		const BOOL connected =
		    ok && transport_connect(freerdp_get_transport(context), "127.0.0.1", 3389, 1000);
		const char* refusal = context->metrics->TransportRefusal;
		printf("mode %s through a proxy: %s \"%s\"\n", freerdp_transport_mode_name(cases[x].mode),
		       connected ? "connected" : "refused", refusal);
		ok = ok && !connected && (strcmp(refusal, cases[x].words) == 0);
		freerdp_client_context_free(context);
		if (!ok)
		{
			(void)fprintf(stderr, "proxy: want the refusal \"%s\"\n", cases[x].words);
			return -1;
		}
	}
	return 0;
}

/* After the handshake the server's QUIC sends the client to TCP (another user's desktop), or
 * never answers RDP's first request: auto goes on over TCP (nego's retry, the reason in the
 * name), quic ends with the reason and never touches TCP. */
typedef struct
{
	rdpQuicListener* listener;
	BOOL useTcp; /* else: take the request and never answer */
	volatile LONG stop;
	rdpQuicConn* held;
	BOOL tookQuic;
	SOCKET tcp; /* the same port over TCP: nego's retry is taken and closed */
	BOOL tookTcp;
} negoServer;

static DWORD WINAPI nego_server_thread(LPVOID arg)
{
	negoServer* srv = arg;
	if (WaitForSingleObject(quic_listener_get_event(srv->listener), 10000) != WAIT_OBJECT_0)
		return 0;
	rdpQuicConn* sconn = quic_listener_accept(srv->listener);
	if (!sconn)
		return 0;
	srv->tookQuic = TRUE;
	if (!srv->useTcp)
		srv->held = sconn; /* never answered; let go by the test */
	else
	{
		quic_conn_set_close_error(sconn, QUIC_RDP_ERROR_USE_TCP);
		rdpTransportLayer* layer = quic_conn_new_layer(sconn, nullptr);
		if (layer)
			transport_layer_free(layer); /* closes with the code */
		else
			quic_conn_unref(sconn);
	}
	/* until the client is done: a TCP connection is counted, and closed so its read ends */
	while (InterlockedCompareExchange(&srv->stop, 0, 0) == 0)
	{
		if (tcp_took(srv->tcp, 100))
			srv->tookTcp = TRUE;
	}
	return 0;
}

static int run_mode_nego(rdpQuicListener* listener, UINT16 port, UINT32 mode, BOOL useTcp,
                         const char* want)
{
	int rc = -1;
	negoServer srv = WINPR_C_ARRAY_INIT;
	srv.listener = listener;
	srv.useTcp = useTcp;
	SOCKET tcp = tcp_listen(port);
	srv.tcp = tcp;
	rdpContext* context = mode_context(mode, FALSE);
	rdpNego* nego = context ? nego_new(freerdp_get_transport(context)) : nullptr;
	HANDLE thread = nullptr;
	if ((tcp == INVALID_SOCKET) || !nego || !nego_set_target(nego, "127.0.0.1", port))
		goto out;
	nego_set_negotiation_enabled(nego, TRUE); /* the X.224 request goes first */
	nego_enable_rdp(nego, FALSE);
	nego_enable_nla(nego, FALSE);
	nego_enable_ext(nego, FALSE);
	nego_enable_rdstls(nego, FALSE);
	nego_enable_aad(nego, FALSE);
	nego_enable_tls(nego, TRUE);
	thread = CreateThread(nullptr, 0, nego_server_thread, &srv, 0, nullptr);
	if (!thread)
		goto out;

	{
		const UINT64 t0 = GetTickCount64();
		/* auto: the retry's TCP connection is taken and closed, so its read ends */
		const BOOL ok = nego_connect(nego);
		const UINT64 dt = GetTickCount64() - t0;
		Sleep(200); /* a TCP connection the client may still be making */
		(void)InterlockedExchange(&srv.stop, 1);
		(void)WaitForSingleObject(thread, 15000);
		const BOOL gotTcp = srv.tookTcp;
		const char* name = context->metrics->Transport;
		const char* refusal = context->metrics->TransportRefusal;
		printf("nego %s, %s: %s after %" PRIu64 " ms, \"%s\", refused \"%s\", TCP %s\n",
		       freerdp_transport_mode_name(mode), useTcp ? "QUIC says TCP" : "no answer",
		       ok ? "connected" : "ended", dt, name, refusal, gotTcp ? "reached" : "untouched");
		if (!srv.tookQuic)
			(void)fprintf(stderr, "nego: the server never took the QUIC connection\n");
		else if (mode == FREERDP_TRANSPORT_MODE_QUIC)
		{
			if (ok || gotTcp || (strcmp(refusal, want) != 0))
				(void)fprintf(stderr, "nego: want no TCP and the refusal \"%s\"\n", want);
			else
				rc = 0;
		}
		else if (!gotTcp || (refusal[0] != '\0') || (strcmp(name, want) != 0))
			(void)fprintf(stderr, "nego: want TCP and the name \"%s\"\n", want);
		else
			rc = 0;
	}
out:
	(void)InterlockedExchange(&srv.stop, 1);
	if (thread)
	{
		(void)WaitForSingleObject(thread, 15000);
		(void)CloseHandle(thread);
	}
	if (srv.held)
		quic_conn_unref(srv.held);
	nego_free(nego);
	if (context)
		(void)transport_disconnect(freerdp_get_transport(context));
	freerdp_client_context_free(context);
	if (tcp != INVALID_SOCKET)
		closesocket(tcp);
	return rc;
}

static int run_mode_negos(rdpQuicListener* listener, UINT16 port)
{
	char words[192] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(words, sizeof(words),
	                "QUIC only: the server's QUIC at 127.0.0.1:%" PRIu16
	                " is another user's desktop (it sends this client to TCP)",
	                port);
	if (run_mode_nego(listener, port, FREERDP_TRANSPORT_MODE_QUIC, TRUE, words) != 0)
		return -1;
	(void)_snprintf(words, sizeof(words),
	                "TCP (auto: QUIC at 127.0.0.1:%" PRIu16 " is another user's desktop)", port);
	if (run_mode_nego(listener, port, FREERDP_TRANSPORT_MODE_AUTO, TRUE, words) != 0)
		return -1;
	(void)_snprintf(words, sizeof(words),
	                "QUIC only: QUIC at 127.0.0.1:%" PRIu16
	                " connected, but nothing came back over it in 5 s (UDP blocked on the way "
	                "after the handshake?)",
	                port);
	return run_mode_nego(listener, port, FREERDP_TRANSPORT_MODE_QUIC, FALSE, words);
}

/* Who is at the other end comes first: until the user trusts the certificate, the server gets
 * not one byte of RDP over QUIC. Its first packet names the user (Cookie: mstshash=), so that
 * name leaves only after the answer, inside QUIC's encryption. */
typedef struct
{
	rdpQuicListener* listener;
	volatile LONG stop;
	volatile LONG took; /* the listener hands a connection over at its first byte of data */
	volatile LONG got;  /* bytes the server read */
	char bytes[512];
} certServer;

typedef struct
{
	rdpClientContext common; /* first: the context FreeRDP allocates */
	certServer* srv;
	DWORD answer;
	int asked;
	LONG tookBefore; /* what the server had when the user answered */
	LONG gotBefore;
} certContext;

static DWORD cert_slow_user(freerdp* instance, WINPR_ATTR_UNUSED const char* host,
                            WINPR_ATTR_UNUSED UINT16 port, WINPR_ATTR_UNUSED const char* common,
                            WINPR_ATTR_UNUSED const char* subject,
                            WINPR_ATTR_UNUSED const char* issuer,
                            WINPR_ATTR_UNUSED const char* fingerprint,
                            WINPR_ATTR_UNUSED DWORD flags)
{
	certContext* ctx = (certContext*)instance->context;
	ctx->asked++;
	Sleep(1000); /* time enough for anything sent early to arrive */
	ctx->tookBefore = InterlockedCompareExchange(&ctx->srv->took, 0, 0);
	ctx->gotBefore = InterlockedCompareExchange(&ctx->srv->got, 0, 0);
	return ctx->answer;
}

static DWORD WINAPI cert_server_thread(LPVOID arg)
{
	certServer* srv = arg;
	rdpQuicConn* sconn = nullptr;
	/* the event may still be set from an earlier connection: until there is one to take */
	while (!sconn && (InterlockedCompareExchange(&srv->stop, 0, 0) == 0))
	{
		(void)WaitForSingleObject(quic_listener_get_event(srv->listener), 10);
		sconn = quic_listener_accept(srv->listener);
		if (!sconn)
			Sleep(1);
	}
	if (!sconn)
		return 0;
	(void)InterlockedExchange(&srv->took, 1);
	rdpTransportLayer* layer = quic_conn_new_layer(sconn, nullptr);
	if (!layer)
	{
		quic_conn_unref(sconn);
		return 0;
	}
	while (InterlockedCompareExchange(&srv->stop, 0, 0) == 0)
	{
		const LONG have = InterlockedCompareExchange(&srv->got, 0, 0);
		const int room = (int)sizeof(srv->bytes) - 1 - (int)have;
		const int rc = (room > 0) ? layer->Read(layer->userContext, &srv->bytes[have], room) : 0;
		if (rc > 0)
			(void)InterlockedExchange(&srv->got, have + rc);
		else
			Sleep(10);
	}
	transport_layer_free(layer);
	return 0;
}

/* this process's threads, 0 where not known: a client's engine left behind is one more */
static size_t thread_count(void)
{
	size_t count = 0;
#if defined(__linux__)
	FILE* fp = fopen("/proc/self/status", "r");
	char line[256] = WINPR_C_ARRAY_INIT;
	while (fp && fgets(line, sizeof(line), fp))
	{
		if (strncmp(line, "Threads:", 8) == 0)
			count = strtoul(&line[8], nullptr, 10);
	}
	if (fp)
		(void)fclose(fp);
#endif
	return count;
}

/* a thread that was joined may be counted a moment longer */
static BOOL no_thread_left(size_t before, const char* what)
{
	size_t left = thread_count();
	for (int x = 0; (left > before) && (x < 100); x++)
	{
		Sleep(20);
		left = thread_count();
	}
	if (left <= before)
		return TRUE;
	(void)fprintf(stderr, "%s: %" PRIuz " threads before, %" PRIuz " after\n", what, before, left);
	return FALSE;
}

static int run_cert_first(rdpQuicListener* listener, UINT16 port, DWORD answer)
{
	static const char named[] = "Cookie: mstshash=quicuser";
	int rc = -1;
	const size_t threads = thread_count();
	certServer srv = WINPR_C_ARRAY_INIT;
	srv.listener = listener;
	rdpContext* context =
	    mode_context_size(FREERDP_TRANSPORT_MODE_QUIC, FALSE, sizeof(certContext));
	if (!context)
		return -1;
	certContext* ctx = (certContext*)context;
	ctx->srv = &srv;
	ctx->answer = answer;
	context->instance->VerifyCertificateEx = cert_slow_user;
	rdpNego* nego = nego_new(freerdp_get_transport(context));
	HANDLE thread = nullptr;
	/* a throwaway certificate on a random port, in no known hosts file: the user is asked */
	if (!nego || !freerdp_settings_set_bool(context->settings, FreeRDP_IgnoreCertificate, FALSE) ||
	    !nego_set_target(nego, "127.0.0.1", port) || !nego_set_cookie(nego, "quicuser"))
		goto out;
	nego_set_cookie_max_length(nego, 255);
	nego_set_negotiation_enabled(nego, TRUE);
	nego_enable_rdp(nego, FALSE);
	nego_enable_nla(nego, FALSE);
	nego_enable_ext(nego, FALSE);
	nego_enable_rdstls(nego, FALSE);
	nego_enable_aad(nego, FALSE);
	nego_enable_tls(nego, TRUE);
	thread = CreateThread(nullptr, 0, cert_server_thread, &srv, 0, nullptr);
	if (!thread)
		goto out;

	/* trusted: it sends its request and gives up without a reply (5 s) */
	const BOOL ok = nego_connect(nego);
	Sleep(200);
	(void)InterlockedExchange(&srv.stop, 1);
	(void)WaitForSingleObject(thread, 15000);
	const LONG total = InterlockedCompareExchange(&srv.got, 0, 0);
	BOOL hasName = FALSE;
	for (size_t x = 0; x + sizeof(named) - 1 <= (size_t)total; x++)
	{
		if (memcmp(&srv.bytes[x], named, sizeof(named) - 1) == 0)
			hasName = TRUE;
	}
	printf("certificate %s: asked %d time(s), %" PRId32 " byte(s) before the answer, %" PRId32
	       " after, the user's name %s\n",
	       answer ? "trusted" : "refused", ctx->asked, ctx->gotBefore, total,
	       hasName ? "sent" : "not sent");
	const LONG took = InterlockedCompareExchange(&srv.took, 0, 0);
	if (ok || (ctx->asked != 1) || (ctx->tookBefore != 0) || (ctx->gotBefore != 0))
		(void)fprintf(stderr, "certificate: want one question and no data before its answer\n");
	else if (answer ? (!took || !hasName) : (took || (total != 0)))
		(void)fprintf(stderr, "certificate: want the name after a yes, no data after a no\n");
	else
		rc = 0;
out:
	(void)InterlockedExchange(&srv.stop, 1);
	if (thread)
	{
		(void)WaitForSingleObject(thread, 15000);
		(void)CloseHandle(thread);
	}
	nego_free(nego);
	(void)transport_disconnect(freerdp_get_transport(context));
	freerdp_client_context_free(context);
	/* a no ends the connection too */
	return no_thread_left(threads, answer ? "certificate trusted" : "certificate refused") ? rc
	                                                                                       : -1;
}

#if defined(WITH_RDPEUDP_SERVER)
/* what the listener's PeerAccepted got: the QUIC connection, taken from the peer */
static BOOL one_port_accepted(freerdp_listener* instance, freerdp_peer* client)
{
	rdpQuicConn** conn = instance->info;
	if (client->QuicConnection && !*conn)
	{
		*conn = client->QuicConnection;
		client->QuicConnection = nullptr;
	}
	freerdp_peer_free(client);
	return TRUE;
}

static BOOL one_port_send(rdpTransportLayer* from, rdpTransportLayer* to, const BYTE* data,
                          BYTE* back, size_t len, UINT64* ms)
{
	const UINT64 t0 = GetTickCount64();
	size_t sent = 0;
	size_t got = 0;
	while (got < len)
	{
		BOOL moved = FALSE;
		if (sent < len)
		{
			const int n = from->Write(from->userContext, &data[sent], (int)MIN(len - sent, 60000u));
			if (n > 0)
			{
				sent += (size_t)n;
				moved = TRUE;
			}
		}
		const int n = to->Read(to->userContext, &back[got], (int)MIN(len - got, 60000u));
		if (n > 0)
		{
			got += (size_t)n;
			moved = TRUE;
		}
		if (n == 0)
			return FALSE; /* the connection ended */
		if (!moved && !to->Wait(to->userContext, FALSE, 10000))
			return FALSE;
	}
	*ms = GetTickCount64() - t0;
	return memcmp(data, back, len) == 0;
}

/* TCP and QUIC on *port, 0: a free one. The process has one UDP listener, with one QUIC engine: the
 * end of an engine closed just before is seen on that listener's own thread, so another try follows
 */
static BOOL open_one_port(freerdp_listener* listener, UINT16* port, const rdpSettings* settings)
{
	const UINT16 wanted = *port;
	BOOL open = FALSE;
	for (int attempt = 0; (attempt < 10) && !open; attempt++)
	{
		if (wanted == 0)
		{
			UINT32 r = 0;
			(void)winpr_RAND(&r, sizeof(r));
			*port = (UINT16)(20000u + (r % 20000u));
		}
		open = listener->Open(listener, "127.0.0.1", *port);
	}
	for (int attempt = 0; open && (attempt < 40); attempt++)
	{
		if (listener->OpenQuic(listener, "127.0.0.1", *port, settings))
			return TRUE;
		Sleep(50);
	}
	(void)fprintf(stderr, "one port: TCP open %d, no QUIC on its port\n", open);
	return FALSE;
}

/* One port for TCP, RDP-UDP and QUIC, as a shadow server without a session manager opens it (the
 * only way on Windows and macOS): Open() and OpenQuic() on the same port, so QUIC comes through the
 * process's UDP listener and a socket pair (listener.c), which differs per system. A client gets a
 * connection there, it reaches PeerAccepted, and data passes both ways, whole and not at a crawl
 * (a pair or a timer that loses or delays datagrams shows here; the picture goes this way). */
static int run_one_port(const rdpSettings* settings)
{
	int rc = -1;
	rdpQuicConn* sconn = nullptr;
	rdpTransportLayer* client = nullptr;
	rdpTransportLayer* server = nullptr;
	freerdp_listener* listener = freerdp_listener_new();
	BYTE* data = malloc(PAYLOAD);
	BYTE* back = malloc(PAYLOAD);
	if (!listener || !data || !back)
		goto out;
	for (size_t x = 0; x < PAYLOAD; x++)
		data[x] = pattern(x);
	listener->info = &sconn;
	listener->PeerAccepted = one_port_accepted;

	UINT16 port = 0;
	if (!open_one_port(listener, &port, settings))
		goto out;

	BOOL refused = FALSE;
	rdpQuicConn* cconn = quic_client_connect(nullptr, "127.0.0.1", port, 10000, &refused);
	client = cconn ? quic_conn_new_layer(cconn, nullptr) : nullptr;
	if (!client)
	{
		(void)fprintf(stderr, "one port: no QUIC connection\n");
		quic_conn_unref(cconn);
		goto out;
	}
	BYTE hello[16] = WINPR_C_ARRAY_INIT;
	if (!layer_write_all(client, data, sizeof(hello)))
		goto out;

	/* the server's loop (shadow_server_thread) */
	const UINT64 until = GetTickCount64() + 10000;
	while (!sconn && (GetTickCount64() < until))
	{
		HANDLE events[8] = WINPR_C_ARRAY_INIT;
		const DWORD n = listener->GetEventHandles(listener, events, ARRAYSIZE(events));
		if ((n == 0) || (WaitForMultipleObjects(n, events, FALSE, 1000) == WAIT_FAILED) ||
		    !listener->CheckFileDescriptor(listener))
			goto out;
	}
	/* no session manager here: any user may log in, not only the account the server runs as (root
	 * for a macOS service: every user would be sent away) */
	if (sconn && quic_conn_is_relayed(sconn))
	{
		(void)fprintf(stderr, "one port: a standalone server takes its client for a relayed one\n");
		goto out;
	}
	server = sconn ? quic_conn_new_layer(sconn, nullptr) : nullptr;
	if (!server)
	{
		(void)fprintf(stderr, "one port: the listener accepted nothing\n");
		goto out;
	}
	sconn = nullptr;
	if (!server->Wait(server->userContext, FALSE, 10000) ||
	    (server->Read(server->userContext, hello, sizeof(hello)) != (int)sizeof(hello)) ||
	    (memcmp(hello, data, sizeof(hello)) != 0))
		goto out;

	UINT64 down = 0;
	UINT64 up = 0;
	if (!one_port_send(server, client, data, back, PAYLOAD, &down) ||
	    !one_port_send(client, server, data, back, PAYLOAD, &up))
	{
		(void)fprintf(stderr, "one port: the data did not pass\n");
		goto out;
	}
	printf("one port: %u bytes to the client in %" PRIu64 " ms, to the server in %" PRIu64 " ms\n",
	       PAYLOAD, down, up);
	rc = 0;
out:
	transport_layer_free(client);
	transport_layer_free(server);
	quic_conn_unref(sconn);
	if (listener)
		listener->Close(listener);
	freerdp_listener_free(listener);
	free(data);
	free(back);
	return rc;
}

static BOOL turned_away_check(freerdp_listener* instance)
{
	int* asked = instance->info;
	return ++(*asked) != 1; /* the first client: the server is full */
}

static BOOL turned_away_accepted(freerdp_listener* instance, freerdp_peer* client)
{
	(void)instance;
	(void)client;
	return FALSE; /* the second: no peer could be made of it */
}

/* a server that turns a client away (its limit of connections, or PeerAccepted fails) ends the
 * connection at once, as it closes a TCP socket: the client is not left to its own timeouts */
static int run_turned_away(const rdpSettings* settings)
{
	int rc = -1;
	int asked = 0;
	freerdp_listener* listener = freerdp_listener_new();
	if (!listener)
		return -1;
	listener->info = &asked;
	listener->CheckPeerAcceptRestrictions = turned_away_check;
	listener->PeerAccepted = turned_away_accepted;

	UINT16 port = 0;
	if (!open_one_port(listener, &port, settings))
		goto out;

	for (int run = 1; run <= 2; run++)
	{
		BOOL refused = FALSE;
		rdpQuicConn* conn = quic_client_connect(nullptr, "127.0.0.1", port, 10000, &refused);
		rdpTransportLayer* client = conn ? quic_conn_new_layer(conn, nullptr) : nullptr;
		if (!client)
		{
			quic_conn_close(conn);
			goto out;
		}
		BYTE hello[19] = { 3, 0, 0, 19 };
		const BOOL sent = layer_write_all(client, hello, sizeof(hello));
		const UINT64 t0 = GetTickCount64();
		int got = -1;
		while (sent && (got < 0) && (GetTickCount64() - t0 < 3000))
		{
			if (!listener->CheckFileDescriptor(listener))
				break;
			if (client->Wait(client->userContext, FALSE, 20))
				got = client->Read(client->userContext, hello, sizeof(hello));
		}
		printf("turned away %d: %s after %" PRIu64 " ms\n", run, (got == 0) ? "closed" : "open",
		       GetTickCount64() - t0);
		transport_layer_free(client);
		if ((got != 0) || (asked != run))
		{
			(void)fprintf(stderr, "turned away %d: want the connection closed\n", run);
			goto out;
		}
	}
	rc = 0;
out:
	listener->Close(listener);
	freerdp_listener_free(listener);
	return rc;
}

/* a server closes its listener and opens it again on the same port, no client on it: the port's UDP
 * listener stays, and must have let go of the first QUIC engine (one at a time) without a packet
 * that would show it the closed socket pair */
static int run_one_port_again(const rdpSettings* settings)
{
	UINT16 port = 0;
	for (int round = 0; round < 3; round++)
	{
		freerdp_listener* listener = freerdp_listener_new();
		if (!listener)
			return -1;
		const BOOL open = open_one_port(listener, &port, settings);
		listener->Close(listener);
		freerdp_listener_free(listener);
		if (!open)
		{
			(void)fprintf(stderr, "one port: opened %d time(s) before\n", round);
			return -1;
		}
	}
	return 0;
}
#endif

/* a client that connected and wrote len bytes; the caller's layer */
static rdpTransportLayer* come(UINT16 port, size_t len)
{
	static const BYTE hello[19] = { 3, 0, 0, 19 };
	BOOL refused = FALSE;
	rdpQuicConn* conn = quic_client_connect(nullptr, "127.0.0.1", port, 10000, &refused);
	if (!conn)
		return nullptr;
	rdpTransportLayer* layer = quic_conn_new_layer(conn, nullptr);
	if (!layer)
	{
		quic_conn_unref(conn);
		return nullptr;
	}
	if ((len > 0) && !layer_write_all(layer, hello, MIN(len, sizeof(hello))))
	{
		transport_layer_free(layer);
		return nullptr;
	}
	return layer;
}

/* the listener has want connections within ms */
static BOOL count_becomes(rdpQuicListener* listener, size_t want, UINT64 ms)
{
	const UINT64 end = GetTickCount64() + ms;
	while (quic_listener_count(listener) != want)
	{
		if (GetTickCount64() >= end)
			return FALSE;
		Sleep(10);
	}
	return TRUE;
}

/* a few clients connect, send and leave before the server accepts them: each one is taken out of
 * the accept queue as it ends, so nothing stale is left in it and the next client is served */
static int run_come_and_go(const rdpSettings* settings, X509* serverCert)
{
	int rc = -1;
	UINT16 port = 0;
	rdpTransportLayer* layer[4] = WINPR_C_ARRAY_INIT;
	rdpQuicListener* listener = listen_any(settings, &port);
	if (!listener)
		return -1;
	/* they connect and send, so each becomes ready and waits in the accept queue (nobody accepts)
	 */
	for (size_t x = 0; x < ARRAYSIZE(layer); x++)
	{
		layer[x] = come(port, 19);
		if (!layer[x])
		{
			(void)fprintf(stderr, "come and go: client %" PRIuz " has no connection\n", x + 1);
			goto out;
		}
	}
	if (!count_becomes(listener, ARRAYSIZE(layer), 5000))
	{
		(void)fprintf(stderr, "come and go: %" PRIuz " of %" PRIuz " connections are up\n",
		              quic_listener_count(listener), ARRAYSIZE(layer));
		goto out;
	}
	/* the connections count as up before they are ready; wait until the server has actually put at
	 * least one of them in the accept queue, so leaving really takes one out of it */
	if (WaitForSingleObject(quic_listener_get_event(listener), 5000) != WAIT_OBJECT_0)
	{
		(void)fprintf(stderr, "come and go: no connection reached the accept queue\n");
		goto out;
	}
	/* all leave before the server takes any */
	for (size_t x = 0; x < ARRAYSIZE(layer); x++)
	{
		transport_layer_free(layer[x]);
		layer[x] = nullptr;
	}
	if (!count_becomes(listener, 0, 5000))
	{
		(void)fprintf(stderr, "come and go: %" PRIuz " connections left\n",
		              quic_listener_count(listener));
		goto out;
	}
	/* nothing stale waits to be accepted */
	rdpQuicConn* left = quic_listener_accept(listener);
	if (left)
	{
		(void)fprintf(stderr,
		              "come and go: a connection that ended is still in the accept queue\n");
		quic_conn_close(left);
		goto out;
	}
	if (run_echo(listener, port, serverCert, 0.0) != 0)
		goto out;
	printf(
	    "come and go: connections that left the queue leave nothing stale, the next is served\n");
	rc = 0;
out:
	for (size_t x = 0; x < ARRAYSIZE(layer); x++)
		transport_layer_free(layer[x]);
	quic_listener_free(listener);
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
		UINT32 r = 0;
		char name[48] = WINPR_C_ARRAY_INIT;
		(void)winpr_RAND(&r, sizeof(r));
		(void)_snprintf(name, sizeof(name), "TestQuic-%08" PRIx32, r);
		s_config = GetKnownSubPath(KNOWN_PATH_TEMP, name);
		if (!s_config || !winpr_PathMakePath(s_config, nullptr))
			goto out;
	}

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
	if (run_come_and_go(settings, serverCert) != 0)
		goto out;
#if defined(WITH_RDPEUDP_SERVER)
	if ((run_one_port_again(settings) != 0) || (run_one_port(settings) != 0) ||
	    (run_turned_away(settings) != 0))
		goto out;
#endif
	if (run_close_code(listener, port) != 0)
		goto out;
	if (run_server_session_ends(listener, port) != 0)
		goto out;
	if (run_no_answer(listener, port) != 0)
		goto out;
	{
		static const UINT32 once[] = { 40000 };
		static const UINT32 often[] = { 10000, 25000, 40000 };
		static const struct
		{
			quicTestFreeze where;
			const char* name;
		} places[] = { { QUIC_FREEZE_WAITING, "before it waits" },
			           { QUIC_FREEZE_BEFORE_READ, "before it reads" },
			           { QUIC_FREEZE_IN_PACKET, "in a packet" },
			           { QUIC_FREEZE_AFTER_PACKET, "between two packets" },
			           { QUIC_FREEZE_BEFORE_SERVICE, "after it has read" } };
		BOOL ok = TRUE;
		for (size_t x = 0; x < ARRAYSIZE(places); x++)
		{
			const quicTestFreeze where = places[x].where;
			printf("the client's I/O thread stopped %s:\n", places[x].name);
			const int a = run_client_sleeps(listener, port, FALSE, where, once, ARRAYSIZE(once));
			const int b = run_client_sleeps(listener, port, FALSE, where, often, ARRAYSIZE(often));
			const int d = run_client_sleeps(listener, port, TRUE, where, often, ARRAYSIZE(often));
			if ((a != 0) || (b != 0) || (d != 0))
			{
				(void)fprintf(stderr, "stopped %s: FAILED\n", places[x].name);
				ok = FALSE;
			}
		}
		if (!ok)
			goto out;
	}
	if (run_port_closed(listener, port, serverCert) != 0)
		goto out;
	if (run_cc_levels(listener, port, settings) != 0)
		goto out;
	if (run_memory_file() != 0)
		goto out;
	if (run_modes(port) != 0)
		goto out;
	if (run_memory_check(listener, port) != 0)
		goto out;
	if (run_mode_proxy() != 0)
		goto out;
	if (run_mode_negos(listener, port) != 0)
		goto out;
	/* 2: for this connection only, nothing is written to the user's known hosts */
	if ((run_cert_first(listener, port, 0) != 0) || (run_cert_first(listener, port, 2) != 0))
		goto out;

	rc = 0;
out:
	quic_listener_free(listener);
	X509_free(serverCert);
	free(certPem);
	free(keyPem);
	freerdp_settings_free(settings);
	if (s_config)
		(void)winpr_RemoveDirectory_RecursiveA(s_config);
	free(s_config);
	WSACleanup();
	return rc;
}
