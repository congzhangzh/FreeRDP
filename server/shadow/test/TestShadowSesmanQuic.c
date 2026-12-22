/* /quic:sesman across a restart of the session manager (shadow_sesman_udp_claim_quic): the session
 * manager owns the UDP port and relays QUIC to the shadow server that claimed it. When it restarts
 * and the shadow server does not, the next connection it relays must claim QUIC again; it did not
 * (quicOpen stayed set), and every client fell back to TCP until the shadow server ended too.
 *
 * The session manager here is its UDP side only: a real UDP listener and a thread that answers the
 * claims. The shadow server's side and the QUIC client are the real ones. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>
#include <sys/socket.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <winpr/crypto.h>
#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>
#include <freerdp/listener.h>
#include <freerdp/server/shadow.h>
#include <freerdp/settings.h>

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
		const int rc = sesman_udp_read_offer(s->ctl[0], hash, &fd);
		if (rc != 2)
			break; /* the control socket closed */
		(void)InterlockedIncrement(&s->claims);
		const BOOL taken = freerdp_udp_listener_set_other(s->udp, fd);
		if (!taken)
			(void)close(fd);
		(void)sesman_udp_answer(s->ctl[0], taken);
	}
	return 0;
}

static BOOL sesman_start(Sesman* s, UINT16 port)
{
	memset(s, 0, sizeof(*s));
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

static BOOL quic_survives_restarts(rdpShadowServer* server, UINT16 port)
{
	for (int run = 0; run <= RESTARTS; run++)
	{
		Sesman sesman;
		TEST(sesman_start(&sesman, port));

		/* the engine hears of the old relay's end on its own thread: like the session manager's
		 * pre-start, another try follows */
		for (int x = 0; (x < 100) && (sesman.claims == 0); x++)
		{
			shadow_sesman_udp_claim_quic(server, sesman.ctl[1]);
			if (sesman.claims == 0)
				Sleep(20);
		}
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
	if (quic_survives_restarts(server, (UINT16)(40000u + (r % 20000u))))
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
