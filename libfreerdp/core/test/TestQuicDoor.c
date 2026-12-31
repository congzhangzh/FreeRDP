/* QUIC at the door (freerdp_listener_door_quic(), quic.h QUIC_GATE_DOOR): a client proves its
 * address first, at most QUIC_DOOR_CONNS are taken, and what it named is not lost on the way. The
 * relay between the clients and the server (the session manager's part, udpother.h) is this test:
 * it counts what goes by, and makes the tickets for the clients' next connections (quicticket.h).
 */

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <winpr/wtypes.h>
#include <winpr/crt.h>
#include <winpr/environment.h>
#include <winpr/interlocked.h>
#include <winpr/path.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>
#include <freerdp/freerdp.h>
#include <freerdp/settings.h>

#include "../quic.h"
#include "../quicticket.h"
#include "../udpother.h"
#include "../utils.h"

#define TEST(cond)                                                           \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

typedef struct
{
	SOCKET udp;   /* the port the clients know */
	SOCKET relay; /* the server's other end */
	UINT16 port;
	LONG stop;
	LONG firsts;  /* the clients' Initial packets without a token */
	LONG retries; /* the server's Retry packets */
	LONG largest; /* of those, in bytes */
	LONG back;    /* first packets the server gave back (UDPOTHER_KEEP) */
	LONG asked;   /* tickets the server asked for (UDPOTHER_TICKET): the n-th is all n */
	LONG shown;   /* the clients' first packets with a ticket */
	LONG last;    /* the number of the last one shown */
	HANDLE thread;
} Relay;

/* a client's Initial packet whose token is empty (RFC 9000 17.2.2): the lengths of the two IDs
 * stand before them, then the token's */
static BOOL has_no_token(const BYTE* data, size_t length)
{
	if (!udpother_is_quic_initial(data, length))
		return FALSE;
	const size_t scid = 6u + data[5];
	const size_t token = scid + 1u + data[scid];
	return (token < length) && (data[token] == 0);
}

static DWORD WINAPI relay_thread(LPVOID arg)
{
	Relay* r = arg;
	while (InterlockedCompareExchange(&r->stop, 0, 0) == 0)
	{
		BYTE m[4096];
		struct timeval tv = { 0, 20000 };
		fd_set fds;
		FD_ZERO(&fds);
		FD_SET(r->udp, &fds);
		FD_SET(r->relay, &fds);
		if (select((int)MAX(r->udp, r->relay) + 1, &fds, nullptr, nullptr, &tv) <= 0)
			continue;
		if (FD_ISSET(r->udp, &fds))
		{
			struct sockaddr_storage from = WINPR_C_ARRAY_INIT;
			int len = sizeof(from);
			const int n = _recvfrom(r->udp, (char*)&m[UDPOTHER_HEADER], sizeof(m) - UDPOTHER_HEADER,
			                        0, (struct sockaddr*)&from, &len);
			if ((n > 0) && has_no_token(&m[UDPOTHER_HEADER], (size_t)n))
				(void)InterlockedIncrement(&r->firsts);
			const BYTE* ticket =
			    (n > 0) ? quicticket_find(&m[UDPOTHER_HEADER], (size_t)n) : nullptr;
			if (ticket)
			{
				(void)InterlockedExchange(&r->last, ticket[1]);
				(void)InterlockedIncrement(&r->shown);
			}
			if ((n > 0) && udpother_encode(m, (struct sockaddr*)&from, (size_t)len))
				(void)_send(r->relay, (const char*)m, UDPOTHER_HEADER + n, 0);
		}
		if (FD_ISSET(r->relay, &fds))
		{
			struct sockaddr_storage to = WINPR_C_ARRAY_INIT;
			size_t len = 0;
			const int n = _recv(r->relay, (char*)m, sizeof(m), 0);
			if ((n == UDPOTHER_HEADER) && (m[0] == UDPOTHER_TICKET))
			{
				memset(&m[UDPOTHER_HEADER], InterlockedIncrement(&r->asked), QUICTICKET_LEN);
				m[UDPOTHER_HEADER] = QUICTICKET_MARK;
				(void)_send(r->relay, (const char*)m, UDPOTHER_HEADER + QUICTICKET_LEN, 0);
				continue;
			}
			if (n <= UDPOTHER_HEADER)
				continue;
			if (m[0] == UDPOTHER_KEEP)
			{
				(void)InterlockedIncrement(&r->back);
				continue;
			}
			m[0] = UDPOTHER_VERSION;
			/* the long header form, version 1, packet type 3: a Retry (RFC 9000 17.2.5) */
			if ((m[UDPOTHER_HEADER] & 0xF0) == 0xF0)
			{
				(void)InterlockedIncrement(&r->retries);
				if (n - UDPOTHER_HEADER > InterlockedCompareExchange(&r->largest, 0, 0))
					(void)InterlockedExchange(&r->largest, n - UDPOTHER_HEADER);
			}
			if (udpother_decode(m, (size_t)n, &to, &len))
				(void)_sendto(r->udp, (const char*)&m[UDPOTHER_HEADER], n - UDPOTHER_HEADER, 0,
				              (const struct sockaddr*)&to, (int)len);
		}
	}
	return 0;
}

static LONG retries(Relay* r)
{
	return InterlockedExchange(&r->retries, 0);
}

/* each first packet got a Retry: one, or more for a client whose first message needs more packets
 * (it goes by the first Retry). A client that waited would send its first packet once more: not
 * told apart here */
static BOOL retried(Relay* r)
{
	const LONG firsts = InterlockedExchange(&r->firsts, 0);
	const LONG sent = retries(r);
	(void)printf("%" PRId32 " first packets, %" PRId32 " retries\n", (INT32)firsts, (INT32)sent);
	return (firsts > 0) && (sent == firsts);
}

static BOOL relay_start(Relay* r, SOCKET relay)
{
	struct sockaddr_in in = WINPR_C_ARRAY_INIT;
	int len = sizeof(in);
	r->relay = relay;
	r->udp = _socket(AF_INET, SOCK_DGRAM, 0);
	in.sin_family = AF_INET;
	in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	TEST(r->udp != INVALID_SOCKET);
	TEST(_bind(r->udp, (struct sockaddr*)&in, sizeof(in)) == 0);
	TEST(_getsockname(r->udp, (struct sockaddr*)&in, &len) == 0);
	r->port = ntohs(in.sin_port);
	r->thread = CreateThread(nullptr, 0, relay_thread, r, 0, nullptr);
	return r->thread != nullptr;
}

/* a connection with the congestion control it names; nullptr: none */
static rdpQuicConn* come(const Relay* r, const char* cc, const char** peer)
{
	rdpContext context = WINPR_C_ARRAY_INIT;
	BOOL refused = FALSE;
	context.settings = freerdp_settings_new(0);
	rdpQuicConn* c = nullptr;
	if (context.settings &&
	    freerdp_settings_set_string(context.settings, FreeRDP_QuicCongestionControl, cc))
		c = quic_client_connect(&context, "127.0.0.1", r->port, 5000, &refused);
	const char* here = nullptr;
	if (c && peer && !quic_conn_get_congestion_control(c, &here, peer))
		*peer = nullptr;
	freerdp_settings_free(context.settings);
	return c;
}

static BOOL count_becomes(rdpQuicListener* listener, size_t want)
{
	for (int x = 0; x < 500; x++)
	{
		if (quic_listener_count(listener) == want)
			return TRUE;
		Sleep(10);
	}
	(void)fprintf(stderr, "%" PRIuz " connections, not %" PRIuz "\n", quic_listener_count(listener),
	              want);
	return FALSE;
}

/* a refusal comes at once: the client does not wait for its own time to end */
static BOOL turned_away(const Relay* r)
{
	const UINT64 start = GetTickCount64();
	rdpQuicConn* c = come(r, nullptr, nullptr);
	if (c)
		quic_conn_close(c);
	TEST(!c);
	TEST(GetTickCount64() - start < 2000);
	return TRUE;
}

static DWORD WINAPI open_gate_thread(LPVOID arg)
{
	LONG* gate = arg;
	Sleep(300);
	(void)InterlockedExchange(gate, 0);
	return 0;
}

/* the settings of ann, who keeps tickets in this folder */
static BOOL ann(rdpSettings* settings, const char* config, const char* user)
{
	return settings && freerdp_settings_set_string(settings, FreeRDP_ConfigPath, config) &&
	       freerdp_settings_set_string(settings, FreeRDP_Username, user);
}

static size_t tickets_left(const char* path)
{
	struct stat st;
	return (stat(path, &st) == 0) ? (size_t)st.st_size / (8 + QUICTICKET_LEN) : 0;
}

static BOOL tickets_become(const char* path, size_t want)
{
	for (int x = 0; (tickets_left(path) != want) && (x < 300); x++)
		Sleep(10);
	(void)printf("%" PRIuz " tickets kept, %" PRIuz " wanted\n", tickets_left(path), want);
	return tickets_left(path) == want;
}

/* what the server gives after a login is kept only once the client knows of the login, and comes
 * back in the first packet of its next connection, each time another one */
static BOOL run_tickets(rdpQuicListener* listener, Relay* r, LONG* gate, const char* config)
{
	rdpContext context = WINPR_C_ARRAY_INIT;
	rdpContext other = WINPR_C_ARRAY_INIT;
	BOOL refused = FALSE;
	context.settings = freerdp_settings_new(0);
	other.settings = freerdp_settings_new(0);
	TEST(ann(context.settings, config, "DOM\\ann") && ann(other.settings, config, "bob"));
	char* path = quicticket_path(context.settings, "127.0.0.1", r->port);
	TEST(path);

	(void)InterlockedExchange(gate, 0);
	for (LONG round = 0; round < 3; round++)
	{
		/* the last round is at the door: the Retry goes with a ticket as well */
		if (round == 2)
			(void)InterlockedExchange(gate, QUIC_GATE_DOOR);
		(void)InterlockedExchange(&r->shown, 0);
		(void)retries(r);
		rdpQuicConn* c = quic_client_connect(&context, "127.0.0.1", r->port, 5000, &refused);
		TEST(c);
		TEST((InterlockedCompareExchange(&r->shown, 0, 0) > 0) == (round > 0));
		TEST((retries(r) > 0) == (round == 2));
		/* one of the two newest, which come in any order */
		TEST((round == 0) || ((InterlockedCompareExchange(&r->last, 0, 0) + 1) / 2 == round));
		TEST(tickets_left(path) == (size_t)round);

		/* the server has a connection once the client's stream says something */
		int status = 0;
		rdpTransportLayer* layer = nullptr;
		quic_conn_hold(c);
		layer = quic_conn_new_layer(c, nullptr);
		TEST(layer);
		status = layer->Write(layer->userContext, "x", 1);
		TEST(status == 1);
		TEST(WaitForSingleObject(quic_listener_get_event(listener), 5000) == WAIT_OBJECT_0);
		rdpQuicConn* s = quic_listener_accept(listener);
		TEST(s);

		quic_conn_give_tickets(s);
		for (int x = 0;
		     (InterlockedCompareExchange(&r->asked, 0, 0) < 2 * (round + 1)) && (x < 300); x++)
			Sleep(10);
		TEST(InterlockedCompareExchange(&r->asked, 0, 0) == 2 * (round + 1));
		Sleep(200);
		TEST(tickets_left(path) == (size_t)round); /* no login that the client knows of */
		quic_conn_logged_on(c, context.settings);
		TEST(tickets_become(path, (size_t)round + 2));
		struct stat st;
		TEST((stat(path, &st) == 0) && ((st.st_mode & 0777) == 0600));

		quic_conn_close(s);
		transport_layer_free(layer);
		quic_conn_unref(c);
		TEST(count_becomes(listener, 0));
	}

	/* another user of the same server has none of them, and the name in two parts is the same */
	(void)InterlockedExchange(&r->shown, 0);
	rdpQuicConn* c = quic_client_connect(&other, "127.0.0.1", r->port, 5000, &refused);
	TEST(c);
	quic_conn_close(c);
	TEST(InterlockedCompareExchange(&r->shown, 0, 0) == 0);
	TEST(ann(context.settings, config, "ann"));
	TEST(freerdp_settings_set_string(context.settings, FreeRDP_Domain, "DOM"));
	char* same = quicticket_path(context.settings, "127.0.0.1", r->port);
	TEST(same && (strcmp(same, path) == 0));
	free(same);

	(void)unlink(path);
	free(path);
	freerdp_settings_free(context.settings);
	freerdp_settings_free(other.settings);
	return count_becomes(listener, 0);
}

static BOOL run(rdpQuicListener* listener, Relay* r, LONG* gate)
{
	rdpQuicConn* conns[QUIC_DOOR_CONNS + 1] = WINPR_C_ARRAY_INIT;
	const char* peer = nullptr;

	/* a server with its desktop: no Retry */
	conns[0] = come(r, nullptr, nullptr);
	TEST(conns[0]);
	TEST(retries(r) == 0);
	quic_conn_close(conns[0]);
	TEST(count_becomes(listener, 0));
	/* only now: the last packet of its handshake begins with an Initial without a token too */
	(void)InterlockedExchange(&r->firsts, 0);

	/* at the door: a Retry, smaller than the client's first packet, and the client is in */
	(void)InterlockedExchange(gate, QUIC_GATE_DOOR);
	conns[0] = come(r, nullptr, nullptr);
	TEST(conns[0]);
	TEST(retried(r));
	TEST(r->largest < UDPOTHER_QUIC_MIN_INITIAL);
	quic_conn_close(conns[0]);
	TEST(count_becomes(listener, 0));

	/* the server sends with what the client named, though the Retry changed the ID that says so */
	conns[0] = come(r, "reno", &peer);
	TEST(conns[0]);
	TEST(peer && (strcmp(peer, "Reno") == 0));
	quic_conn_close(conns[0]);
	TEST(count_becomes(listener, 0));
	TEST(retried(r));

	/* sixteen, and the next one is told at once */
	for (size_t x = 0; x < QUIC_DOOR_CONNS; x++)
	{
		conns[x] = come(r, nullptr, nullptr);
		TEST(conns[x]);
	}
	TEST(quic_listener_count(listener) == QUIC_DOOR_CONNS);
	TEST(turned_away(r));
	TEST(quic_listener_count(listener) == QUIC_DOOR_CONNS);

	/* one goes: the next one gets its place */
	quic_conn_close(conns[0]);
	TEST(count_becomes(listener, QUIC_DOOR_CONNS - 1));
	conns[0] = come(r, nullptr, nullptr);
	TEST(conns[0]);
	(void)retries(r);

	/* the desktop is open: no Retry, no such limit; those who are in stay */
	(void)InterlockedExchange(gate, 0);
	conns[QUIC_DOOR_CONNS] = come(r, nullptr, nullptr);
	TEST(conns[QUIC_DOOR_CONNS]);
	TEST(retries(r) == 0);
	TEST(quic_listener_count(listener) == QUIC_DOOR_CONNS + 1);

	/* held: refused at once, at the door too */
	(void)InterlockedExchange(gate, QUIC_GATE_DOOR | QUIC_GATE_HOLD);
	TEST(turned_away(r));
	TEST(retries(r) == 0);

	for (size_t x = 0; x < ARRAYSIZE(conns); x++)
		quic_conn_close(conns[x]);
	TEST(count_becomes(listener, 0));

	/* held, and the relay says it keeps first packets: the server gives them back and refuses
	 * nobody. The client asks again by itself and is in once clients are taken */
	const BYTE keeps[UDPOTHER_HEADER] = { UDPOTHER_KEEPS, 1 };
	TEST(_send(r->relay, (const char*)keeps, sizeof(keeps), 0) == sizeof(keeps));
	(void)InterlockedExchange(gate, QUIC_GATE_HOLD);
	HANDLE opens = CreateThread(nullptr, 0, open_gate_thread, gate, 0, nullptr);
	TEST(opens);
	conns[0] = come(r, nullptr, nullptr);
	(void)WaitForSingleObject(opens, INFINITE);
	(void)CloseHandle(opens);
	TEST(conns[0]);
	TEST(InterlockedExchange(&r->back, 0) > 0);
	quic_conn_close(conns[0]);
	return count_becomes(listener, 0);
}

static BOOL server_settings(rdpSettings* settings)
{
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
	TEST((BIO_write(cb, "", 1) == 1) && (BIO_write(kb, "", 1) == 1));
	char* certPem = nullptr;
	char* keyPem = nullptr;
	(void)BIO_get_mem_data(cb, &certPem);
	(void)BIO_get_mem_data(kb, &keyPem);
	rdpPrivateKey* key = freerdp_key_new_from_pem(keyPem);
	rdpCertificate* cert = freerdp_certificate_new_from_pem(certPem);
	TEST(key && cert);
	TEST(freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerRsaKey, key, 1));
	TEST(freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerCertificate, cert, 1));
	BIO_free(cb);
	BIO_free(kb);
	X509_free(x);
	EVP_PKEY_free(pkey);
	return TRUE;
}

int TestQuicDoor(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = -1;
	int pair[2] = { -1, -1 };
	LONG gate = 0;
	Relay relay = WINPR_C_ARRAY_INIT;
	rdpQuicListener* listener = nullptr;
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	rdpSettings* settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
	if ((WSAStartup(MAKEWORD(2, 2), &wsa) == 0) && settings && server_settings(settings) &&
	    (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0))
		listener = quic_listener_new_relay(pair[0], TRUE, settings, nullptr, &gate);
	char* name =
	    GetCombinedPath(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", "TestQuicDoorXXXXXX");
	const char* config = name ? mkdtemp(name) : nullptr;
	if (listener && config && relay_start(&relay, (SOCKET)pair[1]) &&
	    run(listener, &relay, &gate) && run_tickets(listener, &relay, &gate, config))
		rc = 0;
	if (config)
	{
		char* server = GetCombinedPath(config, "server");
		(void)rmdir(server);
		(void)rmdir(config);
		free(server);
	}
	free(name);

	(void)InterlockedExchange(&relay.stop, 1);
	if (relay.thread)
	{
		(void)WaitForSingleObject(relay.thread, INFINITE);
		(void)CloseHandle(relay.thread);
		closesocket(relay.udp);
	}
	quic_listener_free(listener);
	if (pair[1] >= 0)
		(void)close(pair[1]);
	freerdp_settings_free(settings);
	WSACleanup();
	return rc;
}
