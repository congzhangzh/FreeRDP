/* The session manager's answer to QUIC (sesman_quic.h): a real ngtcp2 client's first datagram
 * gets a CONNECTION_CLOSE the client reads (CONNECTION_REFUSED, the reason), so it stops at once;
 * anything else gets no answer. And its answer to a packet of a connection whose server is gone:
 * the reset that user's own server would send, not before the wait is over. */

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>

#include "../../../../libfreerdp/core/quic_cid.h"
#include "../sesman_key.h"
#include "../sesman_quic.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

typedef struct
{
	ngtcp2_crypto_conn_ref ref;
	ngtcp2_conn* conn;
} Client;

static ngtcp2_conn* get_conn(ngtcp2_crypto_conn_ref* ref)
{
	return ((Client*)ref->user_data)->conn;
}

static void cb_rand(uint8_t* dest, size_t len, const ngtcp2_rand_ctx* ctx)
{
	(void)ctx;
	(void)RAND_bytes(dest, (int)len);
}

static int cb_new_cid(ngtcp2_conn* conn, ngtcp2_cid* cid, ngtcp2_stateless_reset_token* token,
                      size_t cidlen, void* user)
{
	(void)conn;
	(void)user;
	if ((RAND_bytes(cid->data, (int)cidlen) != 1) ||
	    (RAND_bytes(token->data, (int)sizeof(token->data)) != 1))
		return NGTCP2_ERR_CALLBACK_FAILURE;
	cid->datalen = cidlen;
	return 0;
}

static ngtcp2_tstamp now_ns(void)
{
	struct timespec ts;
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (ngtcp2_tstamp)ts.tv_sec * NGTCP2_SECONDS + (ngtcp2_tstamp)ts.tv_nsec;
}

/* a client's first datagram, from ngtcp2 as FreeRDP's client sends it (libfreerdp/core/quic.c) */
static int client_first_datagram(Client* c, SSL_CTX* ctx, SSL** ssl, ngtcp2_crypto_ossl_ctx** octx,
                                 ngtcp2_path_storage* ps, uint8_t* out, size_t size, size_t* len)
{
	ngtcp2_callbacks cb = { 0 };
	cb.client_initial = ngtcp2_crypto_client_initial_cb;
	cb.recv_retry = ngtcp2_crypto_recv_retry_cb;
	cb.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
	cb.encrypt = ngtcp2_crypto_encrypt_cb;
	cb.decrypt = ngtcp2_crypto_decrypt_cb;
	cb.hp_mask = ngtcp2_crypto_hp_mask_cb;
	cb.update_key = ngtcp2_crypto_update_key_cb;
	cb.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
	cb.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
	cb.get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
	cb.version_negotiation = ngtcp2_crypto_version_negotiation_cb;
	cb.rand = cb_rand;
	cb.get_new_connection_id2 = cb_new_cid;

	ngtcp2_settings st;
	ngtcp2_transport_params tp;
	ngtcp2_settings_default(&st);
	st.initial_ts = now_ns();
	ngtcp2_transport_params_default(&tp);
	tp.initial_max_streams_bidi = 1;
	tp.initial_max_data = 1 << 20;
	tp.initial_max_stream_data_bidi_local = 1 << 20;

	ngtcp2_cid dcid = { .datalen = 18 };
	ngtcp2_cid scid = { .datalen = 17 };
	CHECK(RAND_bytes(dcid.data, (int)dcid.datalen) == 1);
	CHECK(RAND_bytes(scid.data, (int)scid.datalen) == 1);

	static struct sockaddr_in local;
	static struct sockaddr_in remote;
	local.sin_family = remote.sin_family = AF_INET;
	local.sin_port = htons(40000);
	remote.sin_port = htons(3387);
	local.sin_addr.s_addr = remote.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	ngtcp2_path_storage_init(ps, (const ngtcp2_sockaddr*)&local, sizeof(local),
	                         (const ngtcp2_sockaddr*)&remote, sizeof(remote), NULL);

	c->ref.get_conn = get_conn;
	c->ref.user_data = c;
	CHECK(ngtcp2_conn_client_new(&c->conn, &dcid, &scid, &ps->path, NGTCP2_PROTO_VER_V1, &cb, &st,
	                             &tp, NULL, c) == 0);
	*ssl = SSL_new(ctx);
	CHECK(*ssl);
	CHECK(ngtcp2_crypto_ossl_ctx_new(octx, *ssl) == 0);
	SSL_set_app_data(*ssl, &c->ref);
	SSL_set_connect_state(*ssl);
	static const unsigned char alpn[] = "\x09"
	                                    "freerdp-1";
	CHECK(SSL_set_alpn_protos(*ssl, alpn, sizeof(alpn) - 1) == 0);
	CHECK(ngtcp2_crypto_ossl_configure_client_session(*ssl) == 0);
	ngtcp2_conn_set_tls_native_handle(c->conn, *octx);

	ngtcp2_pkt_info pi = { 0 };
	const ngtcp2_ssize n = ngtcp2_conn_write_pkt(c->conn, &ps->path, &pi, out, size, now_ns());
	CHECK(n > 0);
	*len = (size_t)n;
	return 0;
}

static int test_real_client(void)
{
	SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
	CHECK(ctx);
	CHECK(SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) == 1);

	Client c = { 0 };
	SSL* ssl = NULL;
	ngtcp2_crypto_ossl_ctx* octx = NULL;
	ngtcp2_path_storage ps;
	uint8_t first[1500];
	size_t len = 0;
	CHECK(client_first_datagram(&c, ctx, &ssl, &octx, &ps, first, sizeof(first), &len) == 0);
	CHECK(len >= SESMAN_QUIC_INITIAL_MIN);

	uint8_t answer[SESMAN_QUIC_ANSWER_MAX];
	const size_t alen = sesman_quic_answer(first, len, answer, sizeof(answer));
	CHECK(alen > 0);
	CHECK(alen < len); /* amplifies nothing */

	/* the client reads it as a close from the server: it drains, the handshake is over */
	ngtcp2_pkt_info pi = { 0 };
	const int rv = ngtcp2_conn_read_pkt(c.conn, &ps.path, &pi, answer, alen, now_ns());
	CHECK(rv == NGTCP2_ERR_DRAINING);
	const ngtcp2_ccerr* err = ngtcp2_conn_get_ccerr(c.conn);
	CHECK(err->type == NGTCP2_CCERR_TYPE_TRANSPORT);
	CHECK(err->error_code == NGTCP2_CONNECTION_REFUSED);
	CHECK(err->reasonlen == strlen(SESMAN_QUIC_REASON));
	CHECK(memcmp(err->reason, SESMAN_QUIC_REASON, err->reasonlen) == 0);

	/* not answered: a datagram cut below 1200 bytes, another version, a short header */
	CHECK(sesman_quic_answer(first, SESMAN_QUIC_INITIAL_MIN - 1, answer, sizeof(answer)) == 0);
	uint8_t other[1500];
	memcpy(other, first, len);
	other[1] = 0x6b; /* version 0x6b000001: not v1 */
	CHECK(sesman_quic_answer(other, len, answer, sizeof(answer)) == 0);
	memcpy(other, first, len);
	other[0] &= 0x7f;
	CHECK(sesman_quic_answer(other, len, answer, sizeof(answer)) == 0);
	/* a long header that is no Initial (0-RTT, Handshake, Retry) */
	memcpy(other, first, len);
	other[0] = (uint8_t)((other[0] & 0xcf) | 0x20);
	CHECK(sesman_quic_answer(other, len, answer, sizeof(answer)) == 0);
	/* too little room for the answer */
	CHECK(sesman_quic_answer(first, len, answer, SESMAN_QUIC_ANSWER_MAX - 1) == 0);

	ngtcp2_conn_del(c.conn);
	ngtcp2_crypto_ossl_ctx_del(octx);
	SSL_free(ssl);
	SSL_CTX_free(ctx);
	return 0;
}

static int test_not_quic(void)
{
	uint8_t junk[1300] = { 0 };
	uint8_t answer[SESMAN_QUIC_ANSWER_MAX];
	CHECK(sesman_quic_answer(junk, sizeof(junk), answer, sizeof(answer)) == 0);
	memset(junk, 0xff, sizeof(junk));
	CHECK(sesman_quic_answer(junk, sizeof(junk), answer, sizeof(answer)) == 0);
	CHECK(sesman_quic_answer(NULL, sizeof(junk), answer, sizeof(answer)) == 0);
	return 0;
}

static struct sockaddr_in client(uint32_t number)
{
	struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(4000) };
	addr.sin_addr.s_addr = htonl(0xC0000200u + number); /* 192.0.2.0/24 */
	return addr;
}

static size_t reset_for(uint32_t number, uint64_t now, const uint8_t* packet, size_t length,
                        uint8_t out[512])
{
	const struct sockaddr_in from = client(number);
	return sesman_quic_reset((const struct sockaddr*)&from, now, packet, length, out, 512);
}

static int test_reset(void)
{
	uint8_t packet[40] = { 0x41, QUIC_SCID_FIRST, 1, 2, 3 };
	uint8_t out[512];
	uint8_t own[QUIC_RESET_MAX];
	uint8_t key[SESMAN_KEY_LEN];
	uint64_t now = 100000;

	/* nobody served QUIC yet */
	CHECK(sesman_key_init(NULL) == SESMAN_KEY_UNSAVED);
	sesman_quic_reset_wait(0);
	CHECK(reset_for(1, now, packet, sizeof(packet), out) == 0);

	/* the token that user's next server would send, and not another user's */
	sesman_key_set_last(1000);
	const size_t n = reset_for(1, now, packet, sizeof(packet), out);
	CHECK((n >= 21) && (n < sizeof(packet)));
	const struct sockaddr_in from = client(1);
	quicResetLimit limit = { 0 };
	CHECK(sesman_key_for_user(1000, key));
	CHECK(quic_reset_answer(&limit, key, (const struct sockaddr*)&from, now, packet, sizeof(packet),
	                        own) == n);
	CHECK(memcmp(&own[n - 16], &out[n - 16], 16) == 0);
	CHECK(sesman_key_for_user(1001, key));
	CHECK(quic_reset_answer(&limit, key, (const struct sockaddr*)&from, now + 1000, packet,
	                        sizeof(packet), own) == n);
	CHECK(memcmp(&own[n - 16], &out[n - 16], 16) != 0);

	/* the same limits: one a second to an address */
	CHECK(reset_for(1, now + 999, packet, sizeof(packet), out) == 0);
	CHECK(reset_for(1, now + 1000, packet, sizeof(packet), out) > 0);
	/* only IDs that can be ours, and no room for less than a whole answer */
	packet[1]++;
	CHECK(reset_for(2, now, packet, sizeof(packet), out) == 0);
	packet[1]--;
	const struct sockaddr_in third = client(3);
	CHECK(sesman_quic_reset((const struct sockaddr*)&third, now, packet, sizeof(packet), out,
	                        QUIC_RESET_MAX - 1) == 0);

	/* the next server is on its way: silence for the wait, from the first packet on */
	now += 50000;
	sesman_quic_reset_wait(15000);
	CHECK(reset_for(4, now, packet, sizeof(packet), out) == 0);
	CHECK(reset_for(4, now + 14999, packet, sizeof(packet), out) == 0);
	CHECK(reset_for(4, now + 15000, packet, sizeof(packet), out) > 0);
	/* it came and went: the wait starts again */
	sesman_quic_reset_wait(15000);
	CHECK(reset_for(5, now + 40000, packet, sizeof(packet), out) == 0);
	CHECK(reset_for(5, now + 55000, packet, sizeof(packet), out) > 0);

	sesman_key_set_last(-1);
	CHECK(reset_for(6, now + 60000, packet, sizeof(packet), out) == 0);
	return 0;
}

int TestSesmanQuic(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if (!sesman_quic_init())
	{
		(void)fprintf(stderr, "sesman_quic_init failed\n");
		return -1;
	}
	if ((test_not_quic() != 0) || (test_real_client() != 0) || (test_reset() != 0))
		return -1;
	printf("TestSesmanQuic: ok\n");
	return 0;
}
