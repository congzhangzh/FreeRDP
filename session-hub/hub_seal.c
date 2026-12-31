/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: the second seal, from helper to helper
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

#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include "hub_seal.h"

/* not the line's own name: what one of the two handshakes says is worth nothing in the other */
#define SEAL_ALPN "\x0drdp-hub-seal1"
/* a connection that only asks for the key; the handshake protects this word too */
#define ASK_ALPN "\x0drdp-hub-key/1"
/* and one in which the two helpers tell each other where they can be reached (hub_offer.h) */
#define WAY_ALPN "\x0drdp-hub-way/1"
/* a browser and the hub: the words, inside its WebTransport session */
#define WEB_ALPN "\x0drdp-hub-web/1"

struct hubSealTls
{
	SSL_CTX* ctx;
	int server;
	int words;
	hubMay may;
	void* user;
};

struct hubSeal
{
	hubSealCalls calls;
	SSL* ssl;
	BIO* in; /* the two belong to ssl */
	BIO* out;
	char fingerprint[HUB_FINGERPRINT];
	int broken;
	int ended;
};

static int seal_verify(X509_STORE_CTX* store, void* arg)
{
	const hubSealTls* tls = arg;
	SSL* ssl = X509_STORE_CTX_get_ex_data(store, SSL_get_ex_data_X509_STORE_CTX_idx());
	hubSeal* seal = ssl ? SSL_get_app_data(ssl) : NULL;
	const X509* cert = X509_STORE_CTX_get0_cert(store);
	char fingerprint[HUB_FINGERPRINT] = "";
	if (!seal || !cert || (hub_fingerprint(cert, fingerprint) != 0) ||
	    !tls->may(tls->user, fingerprint))
	{
		X509_STORE_CTX_set_error(store, X509_V_ERR_CERT_REJECTED);
		return 0;
	}
	memcpy(seal->fingerprint, fingerprint, sizeof(seal->fingerprint));
	X509_STORE_CTX_set_error(store, X509_V_OK);
	return 1;
}

static int seal_alpn(SSL* ssl, const unsigned char** out, unsigned char* outLen,
                     const unsigned char* in, unsigned int inLen, void* arg)
{
	(void)ssl;
	const hubSealTls* tls = arg;
	unsigned char* found = NULL;
	static const unsigned char ours[] = SEAL_ALPN ASK_ALPN WAY_ALPN;
	static const unsigned char words[] = WEB_ALPN;
	if (SSL_select_next_proto(&found, outLen, tls->words ? words : ours,
	                          tls->words ? sizeof(words) - 1 : sizeof(ours) - 1, in,
	                          inLen) != OPENSSL_NPN_NEGOTIATED)
		return SSL_TLSEXT_ERR_ALERT_FATAL;
	*out = found;
	return SSL_TLSEXT_ERR_OK;
}

hubSealTls* hub_seal_tls_new(int server, const char* keyFile, const char* certFile, hubMay may,
                             void* user)
{
	hubSealTls* tls = calloc(1, sizeof(hubSealTls));
	if (!tls)
		return NULL;
	tls->server = server;
	tls->may = may;
	tls->user = user;
	tls->ctx = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
	if (!tls->ctx || (SSL_CTX_set_min_proto_version(tls->ctx, TLS1_3_VERSION) != 1) ||
	    (SSL_CTX_use_certificate_file(tls->ctx, certFile, SSL_FILETYPE_PEM) != 1) ||
	    (SSL_CTX_use_PrivateKey_file(tls->ctx, keyFile, SSL_FILETYPE_PEM) != 1) ||
	    (SSL_CTX_check_private_key(tls->ctx) != 1) ||
	    (!server && (SSL_CTX_set_alpn_protos(tls->ctx, (const uint8_t*)SEAL_ALPN,
	                                         sizeof(SEAL_ALPN) - 1) != 0)))
	{
		hub_seal_tls_free(tls);
		return NULL;
	}
	SSL_CTX_set_session_cache_mode(tls->ctx, SSL_SESS_CACHE_OFF);
	(void)SSL_CTX_set_options(tls->ctx, SSL_OP_NO_TICKET);
	(void)SSL_CTX_set_num_tickets(tls->ctx, 0);
	SSL_CTX_set_verify(tls->ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
	SSL_CTX_set_cert_verify_callback(tls->ctx, seal_verify, tls);
	if (server)
		SSL_CTX_set_alpn_select_cb(tls->ctx, seal_alpn, tls);
	return tls;
}

void hub_seal_tls_words(hubSealTls* tls)
{
	tls->words = 1;
	if (!tls->server)
		(void)SSL_CTX_set_alpn_protos(tls->ctx, (const uint8_t*)WEB_ALPN, sizeof(WEB_ALPN) - 1);
}

void hub_seal_tls_prefer(hubSealTls* tls, const char* suites)
{
	(void)SSL_CTX_set_ciphersuites(tls->ctx, suites);
}

void hub_seal_tls_free(hubSealTls* tls)
{
	if (!tls)
		return;
	SSL_CTX_free(tls->ctx);
	free(tls);
}

static void seal_out(hubSeal* seal)
{
	uint8_t buf[16384];
	int n = 0;
	while ((n = BIO_read(seal->out, buf, sizeof(buf))) > 0)
		seal->calls.sealed(seal->calls.user, buf, (size_t)n);
}

/* @return 1: done, 0: it waits for the other side, -1: broken */
static int seal_result(hubSeal* seal, int rc)
{
	if (rc > 0)
		return 1;
	const int why = SSL_get_error(seal->ssl, rc);
	if ((why == SSL_ERROR_WANT_READ) || (why == SSL_ERROR_WANT_WRITE))
		return 0;
	if (why == SSL_ERROR_ZERO_RETURN)
		seal->ended = 1;
	else
		seal->broken = 1;
	return -1;
}

static hubSeal* seal_start(const hubSealTls* tls, const hubSealCalls* calls, const char* alpn)
{
	hubSeal* seal = calloc(1, sizeof(hubSeal));
	if (!seal)
		return NULL;
	seal->calls = *calls;
	seal->ssl = SSL_new(tls->ctx);
	seal->in = BIO_new(BIO_s_mem());
	seal->out = BIO_new(BIO_s_mem());
	if (!seal->ssl || !seal->in || !seal->out ||
	    (alpn && (SSL_set_alpn_protos(seal->ssl, (const uint8_t*)alpn, sizeof(ASK_ALPN) - 1) != 0)))
	{
		BIO_free(seal->in);
		BIO_free(seal->out);
		SSL_free(seal->ssl);
		free(seal);
		return NULL;
	}
	SSL_set_bio(seal->ssl, seal->in, seal->out);
	SSL_set_app_data(seal->ssl, seal);
	if (tls->server)
		SSL_set_accept_state(seal->ssl);
	else
	{
		SSL_set_connect_state(seal->ssl);
		ERR_clear_error();
		(void)seal_result(seal, SSL_do_handshake(seal->ssl));
		seal_out(seal);
	}
	return seal;
}

hubSeal* hub_seal_new(const hubSealTls* tls, const hubSealCalls* calls)
{
	return seal_start(tls, calls, NULL);
}

hubSeal* hub_seal_ask(const hubSealTls* tls, const hubSealCalls* calls)
{
	return seal_start(tls, calls, ASK_ALPN);
}

hubSeal* hub_seal_way(const hubSealTls* tls, const hubSealCalls* calls)
{
	return seal_start(tls, calls, WAY_ALPN);
}

static int seal_is(const hubSeal* seal, const char* alpn)
{
	const unsigned char* word = NULL;
	unsigned int len = 0;
	SSL_get0_alpn_selected(seal->ssl, &word, &len);
	return (len == sizeof(ASK_ALPN) - 2) && (memcmp(word, &alpn[1], len) == 0);
}

int hub_seal_asked(const hubSeal* seal)
{
	return seal_is(seal, ASK_ALPN);
}

int hub_seal_ways(const hubSeal* seal)
{
	return seal_is(seal, WAY_ALPN);
}

void hub_seal_free(hubSeal* seal)
{
	if (!seal)
		return;
	SSL_free(seal->ssl);
	free(seal);
}

hubSealState hub_seal_read(hubSeal* seal, const uint8_t* data, size_t len)
{
	ERR_clear_error();
	if (seal->broken || (BIO_write(seal->in, data, (int)len) != (int)len))
		return HUB_SEAL_BROKEN;
	int rc = 1;
	if (!SSL_is_init_finished(seal->ssl))
	{
		rc = seal_result(seal, SSL_do_handshake(seal->ssl));
		if ((rc == 1) && seal->calls.greeted)
			seal->calls.greeted(seal->calls.user, seal->fingerprint);
	}
	while (rc == 1)
	{
		uint8_t buf[16384];
		const int n = SSL_read(seal->ssl, buf, sizeof(buf));
		rc = seal_result(seal, n);
		if (rc == 1)
			seal->calls.plain(seal->calls.user, buf, (size_t)n);
		OPENSSL_cleanse(buf, n > 0 ? (size_t)n : 0);
	}
	seal_out(seal); /* also the reason, when it is broken */
	return seal->broken ? HUB_SEAL_BROKEN : seal->ended ? HUB_SEAL_END : HUB_SEAL_OK;
}

int hub_seal_open(const hubSeal* seal)
{
	return !seal->broken && SSL_is_init_finished(seal->ssl);
}

const char* hub_seal_fingerprint(const hubSeal* seal)
{
	return seal->fingerprint;
}

int hub_seal_write(hubSeal* seal, const uint8_t* data, size_t len)
{
	if (!hub_seal_open(seal))
		return -1;
	ERR_clear_error();
	const int rc = seal_result(seal, SSL_write(seal->ssl, data, (int)len));
	seal_out(seal);
	return rc == 1 ? 0 : -1;
}

void hub_seal_end(hubSeal* seal)
{
	if (!hub_seal_open(seal))
		return;
	ERR_clear_error();
	(void)SSL_shutdown(seal->ssl);
	seal_out(seal);
}
