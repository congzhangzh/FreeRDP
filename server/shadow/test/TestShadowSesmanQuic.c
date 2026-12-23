/* /quic:sesman across a restart of the session manager (shadow_sesman_udp_claim_quic): the session
 * manager owns the UDP port and relays QUIC to the shadow server that claimed it. When it restarts
 * and the shadow server does not, the next connection it relays must claim QUIC again; it did not
 * (quicOpen stayed set), and every client fell back to TCP until the shadow server ended too.
 *
 * A client that is connected meanwhile is told that its connection is gone (a stateless reset,
 * libfreerdp/core/quic_cid.h) when the session manager gave a key, and waits as before when it is
 * an older one; no packet ever gets a reset for a connection that is alive.
 *
 * The session manager here is its UDP side only: a real UDP listener and a thread that answers the
 * claims. The shadow server's side and the QUIC client are the real ones.
 *
 * And who is let in: behind a session manager a client that names another user than the server's
 * is sent to TCP, where that user's own server is; a server that stands alone, one port for all,
 * takes any name (the login decides, as over TCP). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <unistd.h>
#include <sys/socket.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <winpr/crypto.h>
#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>
#include <freerdp/listener.h>
#include <freerdp/peer.h>
#include <freerdp/server/shadow.h>
#include <freerdp/settings.h>

#include "../../../libfreerdp/core/listener.h"
#include "../../../libfreerdp/core/listener_quic.h"
#include "../../../libfreerdp/core/quic.h"
#include "../../../libfreerdp/core/udplistener.h"
#include "../sesman/sesman_udp.h"
#include "../shadow_sesman_udp.h"

/* more restarts than a listener has QUIC slots (LISTENER_QUIC_MAX, 8): a closed relay's is freed */
#define RESTARTS 10

#define TEST(cond)                                                                \
	do                                                                            \
	{                                                                             \
		if (!(cond))                                                              \
		{                                                                         \
			(void)fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #cond); \
			return FALSE;                                                         \
		}                                                                         \
	} while (0)

typedef struct
{
	freerdp_udp_listener* udp;
	int ctl[2]; /* [0] the session manager's, [1] the shadow server's */
	HANDLE thread;
	LONG claims; /* that reached the session manager */
	const uint8_t* key;     /* in its answer; nullptr: an older one, no key */
	rdpTransportLayer* old; /* the server's end of a connection of the last session manager */
	volatile LONG oldAlive; /* it was alive when the claim came */
} Sesman;

static char* bio_to_string(BIO* bio)
{
	char* data = nullptr;
	const long len = BIO_get_mem_data(bio, &data);
	char* str = (len > 0) ? calloc((size_t)len + 1, 1) : nullptr;
	if (str)
		memcpy(str, data, (size_t)len);
	return str;
}

static BOOL set_certificate(rdpSettings* settings)
{
	BOOL rc = FALSE;
	EVP_PKEY* pkey = EVP_RSA_gen(2048);
	X509* x = X509_new();
	BIO* cb = BIO_new(BIO_s_mem());
	BIO* kb = BIO_new(BIO_s_mem());
	char* certPem = nullptr;
	char* keyPem = nullptr;
	if (!pkey || !x || !cb || !kb)
		goto out;
	(void)X509_set_version(x, 2);
	(void)ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
	(void)X509_gmtime_adj(X509_getm_notBefore(x), -60);
	(void)X509_gmtime_adj(X509_getm_notAfter(x), 3600);
	(void)X509_set_pubkey(x, pkey);
	(void)X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC,
	                                 (const unsigned char*)"127.0.0.1", -1, -1, 0);
	(void)X509_set_issuer_name(x, X509_get_subject_name(x));
	if ((X509_sign(x, pkey, EVP_sha256()) <= 0) || (PEM_write_bio_X509(cb, x) != 1) ||
	    (PEM_write_bio_PrivateKey(kb, pkey, nullptr, nullptr, 0, nullptr, nullptr) != 1))
		goto out;
	certPem = bio_to_string(cb);
	keyPem = bio_to_string(kb);
	if (certPem && keyPem)
	{
		rdpPrivateKey* key = freerdp_key_new_from_pem(keyPem);
		rdpCertificate* cert = freerdp_certificate_new_from_pem(certPem);
		rc = key && cert &&
		     freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerRsaKey, key, 1) &&
		     freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerCertificate, cert, 1);
	}
out:
	free(certPem);
	free(keyPem);
	BIO_free(cb);
	BIO_free(kb);
	X509_free(x);
	EVP_PKEY_free(pkey);
	return rc;
}

static DWORD WINAPI sesman_thread(LPVOID arg)
{
	Sesman* s = arg;
	for (;;)
	{
		uint8_t hash[SESMAN_UDP_HASH_LEN] = WINPR_C_ARRAY_INIT;
		int fd = -1;
		const int rc = sesman_udp_read_offer(s->ctl[0], hash, &fd, nullptr);
		if (rc != 2)
			break; /* the control socket closed */
		if (s->old && (s->old->Write(s->old->userContext, "x", 1) > 0))
			(void)InterlockedIncrement(&s->oldAlive);
		(void)InterlockedIncrement(&s->claims);
		const BOOL taken = freerdp_udp_listener_set_other(s->udp, fd);
		if (!taken)
			(void)close(fd);
		if (taken && s->key)
			(void)sesman_udp_answer_key(s->ctl[0], s->key);
		else
			(void)sesman_udp_answer(s->ctl[0], taken);
	}
	return 0;
}

static BOOL sesman_start(Sesman* s, UINT16 port, const uint8_t* key, rdpTransportLayer* old)
{
	memset(s, 0, sizeof(*s));
	s->key = key;
	s->old = old;
	TEST(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, s->ctl) == 0);
	s->udp = freerdp_udp_listener_new();
	TEST(s->udp);
	TEST(freerdp_udp_listener_open(s->udp, "127.0.0.1", port));
	TEST(freerdp_udp_listener_start(s->udp));
	s->thread = CreateThread(nullptr, 0, sesman_thread, s, 0, nullptr);
	TEST(s->thread);
	return TRUE;
}

/* the session manager's process ends: its port and its relay go */
static BOOL sesman_end(Sesman* s)
{
	(void)close(s->ctl[1]);
	TEST(WaitForSingleObject(s->thread, 10000) == WAIT_OBJECT_0);
	(void)CloseHandle(s->thread);
	(void)close(s->ctl[0]);
	freerdp_udp_listener_free(s->udp);
	return TRUE;
}

static BOOL client_connects(UINT16 port)
{
	BOOL refused = FALSE;
	rdpQuicConn* conn = quic_client_connect(nullptr, "127.0.0.1", port, 5000, &refused);
	if (!conn)
		return FALSE;
	/* closes it, as a client that ends */
	rdpTransportLayer* layer = quic_conn_new_layer(conn, nullptr);
	if (!layer)
		quic_conn_unref(conn);
	transport_layer_free(layer);
	return TRUE;
}

/* the engine hears of the old relay's end on its own thread: like the session manager's pre-start,
 * another try follows */
static void claim(rdpShadowServer* server, Sesman* sesman)
{
	for (int x = 0; (x < 100) && (sesman->claims == 0); x++)
	{
		shadow_sesman_udp_claim_quic(server, sesman->ctl[1]);
		if (sesman->claims == 0)
			Sleep(20);
	}
}

static BOOL quic_survives_restarts(rdpShadowServer* server, UINT16 port)
{
	for (int run = 0; run <= RESTARTS; run++)
	{
		Sesman sesman;
		TEST(sesman_start(&sesman, port, nullptr, nullptr));

		claim(server, &sesman);
		const BOOL connected = client_connects(port);
		printf("session manager %d: %" PRId32 " claim(s), a QUIC client %s\n", run,
		       (INT32)sesman.claims, connected ? "connects" : "does not connect");
		TEST(sesman.claims == 1);
		TEST(server->quicOpen);
		TEST(connected);

		/* served already: the next connection claims nothing, and QUIC goes on */
		shadow_sesman_udp_claim_quic(server, sesman.ctl[1]);
		TEST(sesman.claims == 1);
		TEST(client_connects(port));

		TEST(sesman_end(&sesman));

		/* the listener's events say so at once: no QUIC to offer, before any next connection */
		TEST(server->quicOpen);
		for (int x = 0; server->quicOpen && (x < 10); x++)
		{
			HANDLE events[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
			const DWORD count =
			    server->listener->GetEventHandles(server->listener, events, ARRAYSIZE(events));
			TEST(count > 1);
			TEST(WaitForMultipleObjects(count, events, FALSE, 5000) != WAIT_TIMEOUT);
			TEST(server->listener->CheckFileDescriptor(server->listener));
			shadow_sesman_udp_check_quic(server);
		}
		TEST(!server->quicOpen);
	}
	return TRUE;
}

/* between the client and the port: it reads the connection ID the client sends to */
typedef struct
{
	int in;  /* the client's */
	int out; /* connected to the port */
	UINT16 port;
	volatile LONG stop;
	pthread_mutex_t lock;
	uint8_t cid[18];
	BOOL seen;
	pthread_t thread;
} Tap;

static void* tap_thread(void* arg)
{
	Tap* tap = arg;
	struct sockaddr_in client = WINPR_C_ARRAY_INIT;
	while (!tap->stop)
	{
		struct pollfd fds[2] = { { .fd = tap->in, .events = POLLIN },
			                     { .fd = tap->out, .events = POLLIN } };
		if (poll(fds, 2, 50) <= 0)
			continue;
		uint8_t data[2048];
		if (fds[0].revents)
		{
			socklen_t length = sizeof(client);
			const ssize_t n =
			    recvfrom(tap->in, data, sizeof(data), 0, (struct sockaddr*)&client, &length);
			if (n > 0)
				(void)send(tap->out, data, (size_t)n, MSG_NOSIGNAL);
			if ((n > 19) && ((data[0] & 0xC0) == 0x40))
			{
				pthread_mutex_lock(&tap->lock);
				memcpy(tap->cid, &data[1], sizeof(tap->cid));
				tap->seen = TRUE;
				pthread_mutex_unlock(&tap->lock);
			}
		}
		if (fds[1].revents)
		{
			/* the send above may have taken the error poll() saw: then there is nothing to read */
			const ssize_t n = recv(tap->out, data, sizeof(data), MSG_DONTWAIT);
			if ((n > 0) && (client.sin_family == AF_INET))
				(void)sendto(tap->in, data, (size_t)n, 0, (const struct sockaddr*)&client,
				             sizeof(client));
		}
	}
	return nullptr;
}

static int udp_socket(const char* host)
{
	const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	struct sockaddr_in addr = { .sin_family = AF_INET };
	if ((fd < 0) || (inet_pton(AF_INET, host, &addr.sin_addr) != 1) ||
	    (bind(fd, (const struct sockaddr*)&addr, sizeof(addr)) != 0))
		return -1;
	return fd;
}

static BOOL to_port(int fd, UINT16 port)
{
	struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(port) };
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	return connect(fd, (const struct sockaddr*)&addr, sizeof(addr)) == 0;
}

static BOOL tap_start(Tap* tap, UINT16 port)
{
	memset(tap, 0, sizeof(*tap));
	TEST(pthread_mutex_init(&tap->lock, nullptr) == 0);
	tap->in = udp_socket("127.0.0.1");
	tap->out = udp_socket("127.0.0.1");
	TEST((tap->in >= 0) && (tap->out >= 0));
	TEST(to_port(tap->out, port));
	struct sockaddr_in addr = WINPR_C_ARRAY_INIT;
	socklen_t length = sizeof(addr);
	TEST(getsockname(tap->in, (struct sockaddr*)&addr, &length) == 0);
	tap->port = ntohs(addr.sin_port);
	TEST(pthread_create(&tap->thread, nullptr, tap_thread, tap) == 0);
	return TRUE;
}

static BOOL tap_cid(Tap* tap, uint8_t cid[18])
{
	pthread_mutex_lock(&tap->lock);
	const BOOL seen = tap->seen;
	memcpy(cid, tap->cid, sizeof(tap->cid));
	pthread_mutex_unlock(&tap->lock);
	return seen;
}

static void tap_stop(Tap* tap)
{
	(void)InterlockedIncrement(&tap->stop);
	(void)pthread_join(tap->thread, nullptr);
	(void)close(tap->in);
	(void)close(tap->out);
	(void)pthread_mutex_destroy(&tap->lock);
}

/* A stranger (each at an address of its own: one reset a second for each) sends 40 bytes that look
 * like a packet for cid: the length of the answer, 0 for none. */
static size_t stranger(const char* host, UINT16 port, const uint8_t cid[18], uint8_t answer[64])
{
	uint8_t packet[40] = { 0x41 };
	memcpy(&packet[1], cid, 18);
	(void)winpr_RAND(&packet[19], sizeof(packet) - 19);
	const int fd = udp_socket(host);
	size_t length = 0;
	if ((fd >= 0) && to_port(fd, port) && (send(fd, packet, sizeof(packet), 0) > 0))
	{
		struct pollfd p = { .fd = fd, .events = POLLIN };
		if (poll(&p, 1, 400) == 1)
		{
			const ssize_t n = recv(fd, answer, 64, 0);
			length = (n > 0) ? (size_t)n : 0;
		}
	}
	if (fd >= 0)
		(void)close(fd);
	return length;
}

static BOOL a_client_is_told_that_its_connection_is_gone(rdpShadowServer* server, UINT16 port,
                                                         const uint8_t* key)
{
	Sesman first;
	TEST(sesman_start(&first, port, key, nullptr));
	claim(server, &first);
	TEST(server->quicOpen);

	Tap tap;
	TEST(tap_start(&tap, port));
	BOOL refused = FALSE;
	rdpQuicConn* conn = quic_client_connect(nullptr, "127.0.0.1", tap.port, 5000, &refused);
	TEST(conn);
	rdpTransportLayer* client = quic_conn_new_layer(conn, nullptr);
	TEST(client);

	/* the server hands a connection on once its first bytes came */
	uint8_t living[18] = WINPR_C_ARRAY_INIT;
	TEST(client->Write(client->userContext, "x", 1) == 1);
	for (int x = 0; !tap_cid(&tap, living) && (x < 100); x++)
		Sleep(20);
	TEST(tap_cid(&tap, living));
	TEST(living[0] == 0x2a);

	rdpListener* listener = (rdpListener*)server->listener->listener;
	TEST(listener->num_quic == 1);
	rdpQuicConn* accepted = nullptr;
	for (int x = 0; !accepted && (x < 100); x++)
	{
		accepted = quic_listener_accept((rdpQuicListener*)listener->quic[0]);
		if (!accepted)
			Sleep(20);
	}
	TEST(accepted);
	rdpTransportLayer* served = quic_conn_new_layer(accepted, nullptr);
	TEST(served);

	/* alive: silence for its ID and for one that is not ours; an unknown one of ours is answered */
	uint8_t answer[64] = WINPR_C_ARRAY_INIT;
	uint8_t unknown[18] = { 0x2a, 1, 2, 3 };
	const uint8_t foreign[18] = { 0x2b, 1, 2, 3 };
	TEST(stranger("127.0.0.2", port, living, answer) == 0);
	TEST(stranger("127.0.0.3", port, foreign, answer) == 0);
	const size_t told = stranger("127.0.0.4", port, unknown, answer);
	TEST(key ? ((told >= 21) && (told < 40)) : (told == 0));
	TEST(client->Write(client->userContext, "x", 1) == 1);
	TEST(served->Write(served->userContext, "x", 1) == 1);

	/* the session manager starts again, the shadow server stays: when it claims QUIC its old
	 * connection is no more */
	TEST(sesman_end(&first));
	Sesman second;
	TEST(sesman_start(&second, port, key, served));
	claim(server, &second);
	TEST(second.claims == 1);
	TEST(second.oldAlive == 0);

	const UINT64 start = GetTickCount64();
	BOOL closed = FALSE;
	while (!closed && (GetTickCount64() - start < 3000))
	{
		closed = client->Write(client->userContext, "x", 1) < 0;
		Sleep(20);
	}
	printf("%s: the client of the old connection %s after %" PRIu64 " ms\n",
	       key ? "with a key" : "an older session manager",
	       closed ? "knows that it is gone" : "still waits", GetTickCount64() - start);
	TEST(closed == (key != nullptr));

	/* its ID is unknown now: the same token to anybody who asks, in packets that differ */
	if (key)
	{
		uint8_t again[64] = WINPR_C_ARRAY_INIT;
		const size_t n = stranger("127.0.0.5", port, living, answer);
		const size_t m = stranger("127.0.0.6", port, living, again);
		TEST((n >= 21) && (m == n));
		TEST(memcmp(&answer[n - 16], &again[m - 16], 16) == 0);
		TEST(memcmp(answer, again, n) != 0);
	}
	TEST(client_connects(port));

	transport_layer_free(client);
	transport_layer_free(served);
	tap_stop(&tap);
	TEST(sesman_end(&second));
	for (int x = 0; server->quicOpen && (x < 100); x++)
	{
		Sleep(20);
		shadow_sesman_udp_check_quic(server);
	}
	TEST(!server->quicOpen);
	return TRUE;
}

/* The server's desktop is about to end: a new QUIC client is refused at once and goes on over TCP,
 * where the session manager lets it wait for the next desktop. Who is in stays in. */
static BOOL a_client_is_refused_while_the_desktop_ends(rdpShadowServer* server, UINT16 port,
                                                       const uint8_t* key)
{
	Sesman sesman;
	TEST(sesman_start(&sesman, port, key, nullptr));
	/* also a claim that comes while it ends */
	freerdp_listener_hold_quic(server->listener, TRUE);
	claim(server, &sesman);
	TEST(server->quicOpen);
	TEST(!client_connects(port));
	freerdp_listener_hold_quic(server->listener, FALSE);

	BOOL refused = FALSE;
	rdpQuicConn* conn = quic_client_connect(nullptr, "127.0.0.1", port, 5000, &refused);
	TEST(conn);
	rdpTransportLayer* in = quic_conn_new_layer(conn, nullptr);
	TEST(in);

	freerdp_listener_hold_quic(server->listener, TRUE);
	const UINT64 start = GetTickCount64();
	const BOOL connected = client_connects(port);
	const UINT64 took = GetTickCount64() - start;
	printf("the desktop ends: a new QUIC client %s after %" PRIu64 " ms\n",
	       connected ? "connects" : "does not connect", took);
	TEST(!connected);
	TEST(took < 1000);
	for (int x = 0; x < 20; x++)
	{
		TEST(in->Write(in->userContext, "x", 1) == 1);
		Sleep(10);
	}
	freerdp_listener_hold_quic(server->listener, FALSE);
	TEST(client_connects(port));

	transport_layer_free(in);
	TEST(sesman_end(&sesman));
	for (int x = 0; server->quicOpen && (x < 100); x++)
	{
		Sleep(20);
		shadow_sesman_udp_check_quic(server);
	}
	TEST(!server->quicOpen);
	return TRUE;
}

static BOOL keep_peer(freerdp_listener* instance, freerdp_peer* peer)
{
	freerdp_peer** kept = instance->info;
	if (*kept)
		freerdp_peer_free(peer);
	else
		*kept = peer;
	return TRUE;
}

/* the shadow server's side of a new client, up to the answer to its first request */
static BOOL peer_begins(freerdp_peer* peer)
{
	peer->ContextSize = sizeof(rdpContext);
	TEST(freerdp_peer_context_new(peer));
	rdpSettings* settings = peer->context->settings;
	TEST(set_certificate(settings)); /* its own: the settings free it */
	TEST(freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE));
	TEST(freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE));
	TEST(freerdp_settings_set_bool(settings, FreeRDP_TlsSecurity, TRUE));
	TEST(peer->Initialize(peer));
	return TRUE;
}

/* RDP's first request with a user's name in its cookie, over QUIC: *answered by RDP, or *useTcp,
 * the server closed QUIC with "connect over TCP" */
static BOOL first_request(rdpShadowServer* server, UINT16 port, const char* user, BOOL* answered,
                          BOOL* useTcp)
{
	*answered = FALSE;
	*useTcp = FALSE;
	freerdp_peer* peer = nullptr;
	server->listener->info = &peer;
	server->listener->PeerAccepted = keep_peer;

	BOOL refused = FALSE;
	rdpQuicConn* conn = quic_client_connect(nullptr, "127.0.0.1", port, 5000, &refused);
	TEST(conn);
	quic_conn_hold(conn); /* to ask why it closed */
	rdpTransportLayer* client = quic_conn_new_layer(conn, nullptr);
	TEST(client);

	/* TPKT, X.224 Connection Request, the cookie, RDP_NEG_REQ for TLS */
	BYTE request[256] = WINPR_C_ARRAY_INIT;
	const int cookie =
	    snprintf((char*)&request[11], sizeof(request) - 19, "Cookie: mstshash=%s\r\n", user);
	TEST((cookie > 0) && (cookie < 200));
	const int length = 11 + cookie + 8;
	const BYTE head[] = { 3, 0, 0, (BYTE)length, (BYTE)(length - 5), 0xE0, 0, 0, 0, 0, 0 };
	const BYTE neg[] = { 1, 0, 8, 0, 1, 0, 0, 0 };
	memcpy(request, head, sizeof(head));
	memcpy(&request[11 + cookie], neg, sizeof(neg));
	TEST(client->Write(client->userContext, request, length) == length);

	BOOL begun = FALSE;
	const UINT64 until = GetTickCount64() + 10000;
	while (!*answered && !*useTcp && (GetTickCount64() < until))
	{
		if (!peer)
			TEST(server->listener->CheckFileDescriptor(server->listener));
		if (peer && !begun)
		{
			TEST(peer_begins(peer));
			begun = TRUE;
		}
		/* its TLS never comes: the answer was sent before it waits for it */
		if (peer && begun && peer->CheckFileDescriptor && !peer->CheckFileDescriptor(peer))
			peer->CheckFileDescriptor = nullptr;
		if (peer && !peer->CheckFileDescriptor)
		{
			/* the shadow server's client thread ends: so does the connection */
			freerdp_peer_context_free(peer);
			freerdp_peer_free(peer);
			peer = nullptr;
			server->listener->PeerAccepted = nullptr;
		}
		BYTE answer[19] = WINPR_C_ARRAY_INIT;
		const int n = client->Read(client->userContext, answer, sizeof(answer));
		if (n > 5)
			*answered = (answer[0] == 3) && (answer[5] == 0xD0);
		*useTcp = quic_conn_get_peer_close_error(conn) == QUIC_RDP_ERROR_USE_TCP;
		if (!*answered && !*useTcp)
			Sleep(10);
	}
	server->listener->PeerAccepted = nullptr;
	transport_layer_free(client);
	quic_conn_unref(conn);
	if (peer)
	{
		if (begun)
			freerdp_peer_context_free(peer);
		freerdp_peer_free(peer);
	}
	return TRUE;
}

static BOOL who_is_let_in(rdpShadowServer* server, UINT16 port)
{
	const struct passwd* owner = getpwuid(geteuid());
	TEST(owner && owner->pw_name);
	char other[128] = WINPR_C_ARRAY_INIT;
	(void)snprintf(other, sizeof(other), "not-%.100s", owner->pw_name);
	BOOL answered = FALSE;
	BOOL useTcp = FALSE;

	/* behind a session manager */
	Sesman sesman;
	TEST(sesman_start(&sesman, port, nullptr, nullptr));
	claim(server, &sesman);
	TEST(server->quicOpen);
	TEST(first_request(server, port, owner->pw_name, &answered, &useTcp));
	printf("session manager, the server's user: answered %d, sent to TCP %d\n", answered, useTcp);
	TEST(answered && !useTcp);
	TEST(first_request(server, port, other, &answered, &useTcp));
	printf("session manager, another user: answered %d, sent to TCP %d\n", answered, useTcp);
	TEST(!answered && useTcp);
	TEST(sesman_end(&sesman));

	/* on its own: one port with TCP */
	const UINT16 alone = (UINT16)(port - 20000u);
	TEST(server->listener->Open(server->listener, "127.0.0.1", alone));
	TEST(server->listener->OpenQuic(server->listener, "127.0.0.1", alone, server->settings));
	TEST(first_request(server, alone, owner->pw_name, &answered, &useTcp));
	printf("on its own, the server's user: answered %d, sent to TCP %d\n", answered, useTcp);
	TEST(answered && !useTcp);
	TEST(first_request(server, alone, other, &answered, &useTcp));
	printf("on its own, another user: answered %d, sent to TCP %d\n", answered, useTcp);
	TEST(answered && !useTcp);
	return TRUE;
}

int TestShadowSesmanQuic(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int rc = -1;
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;
	rdpShadowServer* server = calloc(1, sizeof(rdpShadowServer));
	if (!server)
		goto out;
	server->settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
	server->listener = freerdp_listener_new();
	server->quicSesman = TRUE;
	if (!server->settings || !server->listener || !set_certificate(server->settings) ||
	    !freerdp_settings_set_bool(server->settings, FreeRDP_QuicTransport, TRUE) ||
	    /* a TCP socket too, as a server has: without one the listener has no events */
	    !server->listener->Open(server->listener, "127.0.0.1", 0))
		goto out;

	UINT32 r = 0;
	(void)winpr_RAND(&r, sizeof(r));
	const UINT16 port = (UINT16)(40000u + (r % 20000u));
	uint8_t key[SESMAN_UDP_KEY_LEN] = WINPR_C_ARRAY_INIT;
	(void)winpr_RAND(key, sizeof(key));
	if (quic_survives_restarts(server, port) &&
	    a_client_is_refused_while_the_desktop_ends(server, port, key) &&
	    a_client_is_told_that_its_connection_is_gone(server, port, key) &&
	    a_client_is_told_that_its_connection_is_gone(server, port, nullptr) &&
	    who_is_let_in(server, port))
		rc = 0;
out:
	if (server)
	{
		if (server->listener)
			server->listener->Close(server->listener);
		freerdp_listener_free(server->listener);
		freerdp_settings_free(server->settings);
	}
	free(server);
	(void)WSACleanup();
	return rc;
}
