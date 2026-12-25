/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A knock: is the server there?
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
#if defined(__linux__)
#include <dirent.h>
#endif
#include <time.h>

#include <winpr/crt.h>
#include <winpr/file.h>
#include <winpr/interlocked.h>
#include <winpr/path.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/winsock.h>

#include <freerdp/freerdp.h>
#include <freerdp/settings.h>

#include "../knock.h"

#if defined(WITH_QUIC)
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>

#include "../quic.h"
#include "../quicmemory.h"
#endif

/* long enough for a busy machine; a knock takes 2 s at most */
#define SOON_MS 10000
/* no call waits for the network */
#define AT_ONCE_MS 500

#define TEST(cond)                                                                  \
	do                                                                              \
	{                                                                               \
		if (!(cond))                                                                \
		{                                                                           \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			goto fail;                                                              \
		}                                                                           \
	} while (0)

/* a socket on 127.0.0.1; *port 0: any, written back */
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

static void drop(SOCKET* s)
{
	if (*s != INVALID_SOCKET)
		closesocket(*s);
	*s = INVALID_SOCKET;
}

static BOOL readable(SOCKET s, long ms)
{
	fd_set rset;
	struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
	FD_ZERO(&rset);
	FD_SET(s, &rset);
	return select((int)s + 1, &rset, nullptr, nullptr, &tv) > 0;
}

/* how many connections wait at the listener; each must have been closed without a byte */
static int visitors(SOCKET listener)
{
	int count = 0;
	while (readable(listener, 100))
	{
		char byte = 0;
		SOCKET s = accept(listener, nullptr, nullptr);
		if (s == INVALID_SOCKET)
			return -1;
		const BOOL ended = readable(s, SOON_MS) && (recv(s, &byte, 1, 0) == 0);
		closesocket(s);
		if (!ended)
			return -1;
		count++;
	}
	return count;
}

static int datagrams(SOCKET s)
{
	int count = 0;
	char buf[2048];
	while (readable(s, 0) && (recv(s, buf, sizeof(buf), 0) > 0))
		count++;
	return count;
}

static rdpSettings* to_port(UINT16 port, UINT32 mode)
{
	rdpSettings* settings = freerdp_settings_new(0);
	if (settings && freerdp_settings_set_string(settings, FreeRDP_ServerHostname, "127.0.0.1") &&
	    freerdp_settings_set_uint32(settings, FreeRDP_ServerPort, port) &&
	    freerdp_settings_set_uint32(settings, FreeRDP_TransportMode, mode))
		return settings;
	freerdp_settings_free(settings);
	return nullptr;
}

#if defined(__linux__)
/* From now on the listener is silent: its queue is full, the system drops what comes */
static BOOL fill(SOCKET listener, UINT16 port, SOCKET* full, size_t count)
{
	if (listen(listener, 0) != 0)
		return FALSE;
	for (size_t x = 0; x < count; x++)
	{
		struct sockaddr_in a = WINPR_C_ARRAY_INIT;
		u_long on = 1;
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		full[x] = socket(AF_INET, SOCK_STREAM, 0);
		if ((full[x] == INVALID_SOCKET) || (_ioctlsocket(full[x], FIONBIO, &on) != 0))
			return FALSE;
		(void)connect(full[x], (struct sockaddr*)&a, sizeof(a));
	}
	return TRUE;
}
#endif

/* 1: answered, 0: not, -1: it did not end */
static int once(rdpKnock* knock)
{
	freerdp_knock_start(knock);
	if (WaitForSingleObject(freerdp_knock_get_event(knock), SOON_MS) != WAIT_OBJECT_0)
		return -1;
	return freerdp_knock_answered(knock) ? 1 : 0;
}

static BOOL test_possible(void)
{
	BOOL rc = FALSE;
	rdpSettings* s = to_port(3389, FREERDP_TRANSPORT_MODE_TCP);
	TEST(s && freerdp_knock_possible(s));
	TEST(freerdp_settings_set_bool(s, FreeRDP_GatewayEnabled, TRUE));
	TEST(!freerdp_knock_possible(s) && !freerdp_knock_new(s));
	TEST(freerdp_settings_set_bool(s, FreeRDP_GatewayEnabled, FALSE));
	TEST(freerdp_settings_set_uint32(s, FreeRDP_ProxyType, PROXY_TYPE_HTTP));
	TEST(!freerdp_knock_possible(s));
	TEST(freerdp_settings_set_uint32(s, FreeRDP_ProxyType, PROXY_TYPE_IGNORE));
	TEST(freerdp_knock_possible(s));
	static const char* const hosts[] = { "", "/run/rdp.sock", "|", "vsock://3" };
	for (size_t x = 0; x < ARRAYSIZE(hosts); x++)
	{
		TEST(freerdp_settings_set_string(s, FreeRDP_ServerHostname, hosts[x]));
		TEST(!freerdp_knock_possible(s));
	}
	rc = TRUE;
fail:
	freerdp_settings_free(s);
	return rc;
}

/* A lookup that takes as long as the test wants: the first one waits for <hold> */
static struct
{
	HANDLE hold;
	volatile LONG calls;
	BOOL fail; /* the first one */
} slow;

static int slow_lookup(const char* host, const char* service, const struct addrinfo* hints,
                       struct addrinfo** addrs)
{
	if (InterlockedIncrement(&slow.calls) == 1)
	{
		(void)WaitForSingleObject(slow.hold, SOON_MS);
		if (slow.fail)
			return EAI_AGAIN;
	}
	return getaddrinfo(host, service, hints, addrs);
}

/* a knock that is in its first lookup now */
static rdpKnock* in_lookup(const rdpSettings* settings, BOOL fails)
{
	(void)ResetEvent(slow.hold);
	slow.calls = 0;
	slow.fail = fails;
	rdpKnock* knock = knock_new(settings, slow_lookup);
	if (!knock)
		return nullptr;
	freerdp_knock_start(knock);
	for (int x = 0; x < SOON_MS / 10; x++)
	{
		if (InterlockedCompareExchange(&slow.calls, 0, 0) == 1)
			return knock;
		Sleep(10);
	}
	freerdp_knock_free(knock);
	return nullptr;
}

/* A new knock while the name of the one before is still looked up */
static BOOL test_lookup(void)
{
	BOOL rc = FALSE;
	UINT16 port = 0;
	rdpKnock* knock = nullptr;
	rdpSettings* s = nullptr;
	SOCKET listener = bound(SOCK_STREAM, &port);
	slow.hold = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	TEST(slow.hold && (listener != INVALID_SOCKET) && (listen(listener, 5) == 0));
	s = to_port(port, FREERDP_TRANSPORT_MODE_TCP);
	TEST(s);

	for (int fails = 0; fails < 2; fails++)
	{
		knock = in_lookup(s, fails != 0);
		TEST(knock);
		HANDLE done = freerdp_knock_get_event(knock);
		freerdp_knock_start(knock);
		TEST(WaitForSingleObject(done, 100) != WAIT_OBJECT_0);
		(void)SetEvent(slow.hold);
		/* an old address serves the new knock; an old failure does not, it is looked up again */
		TEST(WaitForSingleObject(done, SOON_MS) == WAIT_OBJECT_0);
		TEST(freerdp_knock_answered(knock));
		TEST(slow.calls == (fails ? 2 : 1));
		TEST(visitors(listener) == 1);
		freerdp_knock_free(knock);

		/* stopped: nothing is opened after the lookup, nothing is said */
		knock = in_lookup(s, fails != 0);
		TEST(knock);
		freerdp_knock_stop(knock);
		(void)SetEvent(slow.hold);
		TEST(WaitForSingleObject(freerdp_knock_get_event(knock), 200) != WAIT_OBJECT_0);
		TEST(visitors(listener) == 0);
		freerdp_knock_free(knock);
		knock = nullptr;
	}
	printf("lookup: a new knock during it, stopped during it\n");
	rc = TRUE;
fail:
	if (slow.hold)
		(void)SetEvent(slow.hold);
	freerdp_knock_free(knock);
	freerdp_settings_free(s);
	drop(&listener);
	/* slow.hold stays: a thread may still look at it after a failure */
	return rc;
}

#if defined(__linux__)
static size_t entries(const char* path)
{
	size_t count = 0;
	DIR* dir = opendir(path);
	while (dir && readdir(dir))
		count++;
	if (dir)
		closedir(dir);
	return count;
}

typedef struct
{
	size_t files;
	size_t threads;
} held;

static held held_now(void)
{
	const held h = { entries("/proc/self/fd"), entries("/proc/self/task") };
	return h;
}

/* a thread that is let go needs a moment to end */
static BOOL back_to(held before)
{
	held h = held_now();
	for (int x = 0;
	     (x < SOON_MS / 10) && ((h.files != before.files) || (h.threads != before.threads)); x++)
	{
		Sleep(10);
		h = held_now();
	}
	printf("open files %zu -> %zu, threads %zu -> %zu\n", before.files, h.files, before.threads,
	       h.threads);
	return (h.files == before.files) && (h.threads == before.threads);
}

/* A client may knock hundreds of times: nothing piles up */
static BOOL test_nothing_left(void)
{
	BOOL rc = FALSE;
	UINT16 ports[3] = WINPR_C_ARRAY_INIT; /* there, refused, silent */
	rdpKnock* knock = nullptr;
	rdpSettings* s = nullptr;
	SOCKET there = bound(SOCK_STREAM, &ports[0]);
	SOCKET refused = bound(SOCK_STREAM, &ports[1]); /* bound, not listening */
	SOCKET silent = bound(SOCK_STREAM, &ports[2]);
	SOCKET full[4] = { INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET };
	TEST((there != INVALID_SOCKET) && (refused != INVALID_SOCKET) && (silent != INVALID_SOCKET));
	TEST((listen(there, 5) == 0) && fill(silent, ports[2], full, ARRAYSIZE(full)));

	for (size_t x = 0; x < ARRAYSIZE(ports); x++)
	{
		s = to_port(ports[x], FREERDP_TRANSPORT_MODE_TCP);
		TEST(s);
		const held none = held_now();
		knock = freerdp_knock_new(s);
		TEST(knock);
		if (x < 2)
			TEST(once(knock) == (x == 0 ? 1 : 0));
		if (x == 0)
			TEST(visitors(there) == 1);
		const held one = held_now();
		for (int y = 0; y < 200; y++)
		{
			if (x < 2)
				TEST(once(knock) == (x == 0 ? 1 : 0));
			else
			{
				freerdp_knock_start(knock);
				Sleep(5);
				freerdp_knock_stop(knock);
			}
			if (x == 0)
				TEST(visitors(there) == 1);
		}
		TEST(back_to(one));
		freerdp_knock_free(knock);
		knock = nullptr;
		TEST(back_to(none));

		if (x == 0)
		{
			/* let go during a lookup: its thread stays until the lookup ends, then nothing does */
			knock = in_lookup(s, FALSE);
			TEST(knock);
			const UINT64 t0 = GetTickCount64();
			freerdp_knock_free(knock);
			knock = nullptr;
			TEST(GetTickCount64() - t0 < AT_ONCE_MS);
			TEST(held_now().threads == none.threads + 1);
			(void)SetEvent(slow.hold);
			TEST(back_to(none));
			TEST(visitors(there) == 0);
		}
		freerdp_settings_free(s);
		s = nullptr;
	}
	rc = TRUE;
fail:
	if (slow.hold)
		(void)SetEvent(slow.hold);
	freerdp_knock_free(knock);
	freerdp_settings_free(s);
	for (size_t x = 0; x < ARRAYSIZE(full); x++)
		drop(&full[x]);
	drop(&there);
	drop(&refused);
	drop(&silent);
	return rc;
}
#endif

static BOOL test_tcp(void)
{
	BOOL rc = FALSE;
	UINT16 port = 0;
	rdpKnock* knock = nullptr;
	rdpSettings* s = nullptr;
	SOCKET full[4] = { INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET };
	SOCKET listener = bound(SOCK_STREAM, &port);
	TEST((listener != INVALID_SOCKET) && (listen(listener, 5) == 0));
	s = to_port(port, FREERDP_TRANSPORT_MODE_TCP);
	TEST(s);
	knock = freerdp_knock_new(s);
	TEST(knock);
	freerdp_settings_free(s); /* not needed any more */
	s = nullptr;

	/* nothing before the first start */
	TEST(visitors(listener) == 0);
	TEST(WaitForSingleObject(freerdp_knock_get_event(knock), 0) != WAIT_OBJECT_0);

	/* there: one connection each, closed without a byte */
	TEST(once(knock) == 1);
	TEST(visitors(listener) == 1);
	TEST(once(knock) == 1);
	TEST(visitors(listener) == 1);

	/* a stop takes the answer back */
	freerdp_knock_stop(knock);
	TEST(WaitForSingleObject(freerdp_knock_get_event(knock), 0) != WAIT_OBJECT_0);

	/* nobody listens: no answer; and somebody again */
	drop(&listener);
	TEST(once(knock) == 0);
	listener = bound(SOCK_STREAM, &port);
	TEST((listener != INVALID_SOCKET) && (listen(listener, 5) == 0));
	TEST(once(knock) == 1);
	drop(&listener);
	freerdp_knock_free(knock);
	knock = nullptr;

#if defined(__linux__)
	/* a silent address */
	port = 0;
	listener = bound(SOCK_STREAM, &port);
	TEST((listener != INVALID_SOCKET) && fill(listener, port, full, ARRAYSIZE(full)));
	s = to_port(port, FREERDP_TRANSPORT_MODE_TCP);
	TEST(s);
	knock = freerdp_knock_new(s);
	TEST(knock);
	{
		UINT64 t0 = GetTickCount64();
		TEST(once(knock) == 0);
		TEST(GetTickCount64() - t0 >= 1500);

		/* stopped, started over and let go in the middle: nobody waits for it */
		t0 = GetTickCount64();
		freerdp_knock_start(knock);
		Sleep(100);
		freerdp_knock_start(knock);
		freerdp_knock_stop(knock);
		Sleep(100);
		TEST(WaitForSingleObject(freerdp_knock_get_event(knock), 0) != WAIT_OBJECT_0);
		freerdp_knock_start(knock);
		Sleep(100);
		freerdp_knock_free(knock);
		knock = nullptr;
		TEST(GetTickCount64() - t0 < 300 + AT_ONCE_MS);
	}
#endif
	printf("TCP: there, away, there again, silent, stopped\n");
	rc = TRUE;
fail:
	freerdp_knock_free(knock);
	freerdp_settings_free(s);
	for (size_t x = 0; x < ARRAYSIZE(full); x++)
		drop(&full[x]);
	drop(&listener);
	return rc;
}

#if defined(WITH_QUIC)
/* QUIC is silent at the port, TCP listens there */
static BOOL test_ways(void)
{
	static const struct
	{
		UINT32 mode;
		BOOL remembered; /* as silent */
		BOOL quic;       /* asked over it */
		BOOL tcp;
	} rows[] = { { FREERDP_TRANSPORT_MODE_AUTO, FALSE, TRUE, TRUE },
		         { FREERDP_TRANSPORT_MODE_AUTO, TRUE, FALSE, TRUE },
		         { FREERDP_TRANSPORT_MODE_QUIC, TRUE, TRUE, FALSE },
		         { FREERDP_TRANSPORT_MODE_TCP, FALSE, FALSE, TRUE },
		         { FREERDP_TRANSPORT_MODE_TCP_UDP, FALSE, FALSE, TRUE } };
	BOOL rc = FALSE;
	rdpKnock* knock = nullptr;
	rdpSettings* s = nullptr;
	SOCKET tcp = INVALID_SOCKET;
	SOCKET udp = INVALID_SOCKET;
	UINT16 port = 0;
	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "TestKnock-%08" PRIx32, GetCurrentProcessId());
	char* dir = GetKnownSubPath(KNOWN_PATH_TEMP, name);
	TEST(dir && winpr_PathMakePath(dir, nullptr));

	for (int x = 0; (x < 20) && (udp == INVALID_SOCKET); x++)
	{
		drop(&tcp);
		port = 0;
		tcp = bound(SOCK_STREAM, &port);
		TEST(tcp != INVALID_SOCKET);
		udp = bound(SOCK_DGRAM, &port);
	}
	TEST((udp != INVALID_SOCKET) && (listen(tcp, 5) == 0));

	for (size_t x = 0; x < ARRAYSIZE(rows); x++)
	{
		const UINT64 now = (UINT64)time(nullptr);
		if (rows[x].remembered)
			TEST(quic_memory_add(dir, "127.0.0.1", port, now));
		s = to_port(port, rows[x].mode);
		TEST(s && freerdp_settings_set_string(s, FreeRDP_ConfigPath, dir));
		knock = freerdp_knock_new(s);
		TEST(knock);
		const int answer = once(knock);
		const int asked = datagrams(udp);
		const int came = visitors(tcp);
		printf("mode %" PRIu32 "%s: answer %d, QUIC packets %d, TCP connections %d\n", rows[x].mode,
		       rows[x].remembered ? ", remembered as silent" : "", answer, asked, came);
		TEST(answer == (rows[x].tcp ? 1 : 0));
		TEST((asked > 0) == rows[x].quic);
		TEST(came == (rows[x].tcp ? 1 : 0));
		/* a knock teaches nothing about UDP */
		TEST(quic_memory_has(dir, "127.0.0.1", port, now) == rows[x].remembered);
		quic_memory_remove(dir, "127.0.0.1", port, now);
		freerdp_knock_free(knock);
		knock = nullptr;
		freerdp_settings_free(s);
		s = nullptr;
	}

	/* QUIC only, and its port says at once that nobody is there: not TCP then either */
	drop(&udp);
	s = to_port(port, FREERDP_TRANSPORT_MODE_QUIC);
	TEST(s);
	knock = freerdp_knock_new(s);
	TEST(knock);
	TEST(once(knock) == 0);
	TEST(visitors(tcp) == 0);
	rc = TRUE;
fail:
	freerdp_knock_free(knock);
	freerdp_settings_free(s);
	drop(&tcp);
	drop(&udp);
	if (dir)
		(void)winpr_RemoveDirectory_RecursiveA(dir);
	free(dir);
	return rc;
}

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

/* A QUIC server answers more knocks than it has room for clients: none of them is handed on as a
 * client, none keeps a place, and a client still gets in. */
static BOOL test_quic_server(void)
{
	static const BYTE hello[19] = { 3, 0, 0, 19 };
	BOOL rc = FALSE;
	BOOL refused = FALSE;
	UINT16 port = 0;
	rdpKnock* knock = nullptr;
	rdpQuicListener* listener = nullptr;
	rdpQuicConn* client = nullptr;
	rdpQuicConn* server = nullptr;
	rdpTransportLayer* layer = nullptr;
	rdpSettings* s = nullptr;
	rdpSettings* settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
	TEST(settings && set_cert(settings));
	for (int x = 0; (x < 10) && !listener; x++)
	{
		port = 0;
		SOCKET free_now = bound(SOCK_DGRAM, &port);
		TEST(free_now != INVALID_SOCKET);
		drop(&free_now);
		listener = quic_listener_new("127.0.0.1", port, settings);
	}
	TEST(listener);
	s = to_port(port, FREERDP_TRANSPORT_MODE_QUIC);
	TEST(s);
	knock = freerdp_knock_new(s);
	TEST(knock);

	const UINT64 t0 = GetTickCount64();
	for (int x = 0; x < 70; x++)
		TEST(once(knock) == 1);
	printf("QUIC: 70 knocks answered in %" PRIu64 " ms\n", GetTickCount64() - t0);
	TEST(WaitForSingleObject(quic_listener_get_event(listener), 200) != WAIT_OBJECT_0);

	client = quic_client_connect(nullptr, "127.0.0.1", port, SOON_MS, &refused);
	TEST(client);
	layer = quic_conn_new_layer(client, nullptr);
	TEST(layer);
	client = nullptr; /* the layer's */
	TEST(layer->Write(layer->userContext, hello, sizeof(hello)) == (int)sizeof(hello));
	TEST(WaitForSingleObject(quic_listener_get_event(listener), SOON_MS) == WAIT_OBJECT_0);
	server = quic_listener_accept(listener);
	TEST(server);
	rc = TRUE;
fail:
	freerdp_knock_free(knock);
	transport_layer_free(layer);
	if (client)
		quic_conn_unref(client);
	if (server)
		quic_conn_unref(server);
	quic_listener_free(listener);
	freerdp_settings_free(s);
	freerdp_settings_free(settings);
	return rc;
}
#endif

int TestKnock(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;
	BOOL ok = test_possible();
	ok = test_tcp() && ok;
	ok = test_lookup() && ok;
#if defined(__linux__)
	ok = test_nothing_left() && ok;
#endif
#if defined(WITH_QUIC)
	ok = test_ways() && ok;
	ok = test_quic_server() && ok;
#endif
	WSACleanup();
	return ok ? 0 : -1;
}
