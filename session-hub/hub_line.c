/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: the sealed line between a device and the hub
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
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include "h3wt.h"
#include "hub_line.h"
#include "hub_pipe.h"
#include "hub_queue.h"
#include "hub_seal.h"

#define HUB_ALPN "\x0drdp-hub-line1"
/* What a device says in a handshake with the hub is worth nothing in one with another device. */
#define HUB_ALPN_DIRECT "\x0drdp-hub-dev/1"
#define HUB_ALPN_LEN (sizeof(HUB_ALPN) - 1)
_Static_assert(sizeof(HUB_ALPN) == sizeof(HUB_ALPN_DIRECT), "one length for both");
#define HUB_CID_LEN 8
#define HUB_CIDS 16
#define HUB_PKT 1452
/* a session's packet in a packet of the line: type, length and flow; short header with the
 * longest packet number, connection number and the seal (ngtcp2_pkt_datagram_framelen()) */
#define HUB_FLOW_LEN 2
#define HUB_FRAME_LEN (1 + 2 + HUB_FLOW_LEN)
#define HUB_HEAD_LEN(cid) (1 + (cid) + 4 + 16)
#define HUB_IDLE (30 * NGTCP2_SECONDS)
#define HUB_KEEP_ALIVE (3 * NGTCP2_SECONDS)
#define HUB_HANDSHAKE (5 * NGTCP2_SECONDS)
#define HUB_RETRY_LIFE (5 * NGTCP2_SECONDS)
#define HUB_TEXT 0 /* QUIC's number of the first stream a device opens: the words */
#define HUB_PARTS 8
#define HUB_WEB_REQUEST 0 /* a browser's first stream: its request, and there our answer */
#define HUB_WEB_UNIS 8    /* streams a browser opens for HTTP/3 itself */
/* WebTransport's numbers for a stream that was broken off, in HTTP/3's own range */
#define HUB_WEB_ERROR(why) (0x52e4a40fa8dbULL + (uint64_t)(why))

struct hubTls
{
	SSL_CTX* ctx;
	int server;
	const uint8_t* alpn;
	size_t pipeWindow;
	hubMay may;
	void* user;
	X509* webCert;
	EVP_PKEY* webKey;
	char* webOrigins;
	const hubSealTls* webSeal;
};

struct hubLine
{
	hubCalls calls;
	void* user;
	const hubTls* tls;
	ngtcp2_conn* conn;
	ngtcp2_crypto_conn_ref ref;
	ngtcp2_crypto_ossl_ctx* octx;
	SSL* ssl;
	struct sockaddr_storage local;
	socklen_t localLen;
	ngtcp2_cid cid[HUB_CIDS]; /* the numbers the other side may use for this line */
	size_t cids;
	uint8_t resetSecret[32];
	char fingerprint[HUB_FINGERPRINT];
	int up;   /* QUIC's handshake is over */
	int open; /* and both have shown their keys */
	int ended;
	int full; /* the other side takes no words any more */
	hubQueue queue;
	hubNumbers n;

	hubPipe text;
	hubPipe pipes[2 * HUB_PIPES]; /* opened here, and by the other side */
	size_t turn;                  /* the pipe that may go next */
	int pipesTurn;                /* pipes and packets take turns when both wait */
	char in[HUB_TEXT_MAX];
	size_t inLen;

	/* a browser's */
	int web;
	int webAccepted;
	int webBad;
	const char* webWhy; /* it was refused */
	hubPipe webControl; /* HTTP/3's settings */
	hubPipe webAnswer;
	uint8_t webRequest[4096];
	size_t webRequestLen;
	hubSeal* webSeal; /* around the words */
};

/* ------------------------------------------------------------------------------------------ */
/* keys                                                                                       */
/* ------------------------------------------------------------------------------------------ */

int hub_fingerprint(const X509* cert, char out[HUB_FINGERPRINT])
{
	uint8_t* der = NULL;
	const int len = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &der);
	if (len <= 0)
		return -1;
	uint8_t hash[EVP_MAX_MD_SIZE];
	unsigned int n = 0;
	const int ok = EVP_Digest(der, (size_t)len, hash, &n, EVP_sha256(), NULL);
	OPENSSL_free(der);
	if ((ok != 1) || (n != 32))
		return -1;
	for (size_t x = 0; x < n; x++)
		(void)snprintf(&out[2 * x], 3, "%02x", hash[x]);
	return 0;
}

int hub_key_read(const char* certFile, char fingerprint[HUB_FINGERPRINT])
{
	FILE* f = fopen(certFile, "r");
	if (!f)
		return -1;
	X509* cert = PEM_read_X509(f, NULL, NULL, NULL);
	(void)fclose(f);
	const int rc = cert ? hub_fingerprint(cert, fingerprint) : -1;
	X509_free(cert);
	return rc;
}

static FILE* hub_new_file(const char* name, mode_t mode)
{
	const int fd = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode);
	if (fd < 0)
		return NULL;
	FILE* f = fdopen(fd, "w");
	if (!f)
		(void)close(fd);
	return f;
}

int hub_key_make(const char* keyFile, const char* certFile, char fingerprint[HUB_FINGERPRINT])
{
	int rc = -1;
	int keyMade = 0;
	FILE* fk = NULL;
	FILE* fc = NULL;
	X509* cert = NULL;
	EVP_PKEY* key = EVP_EC_gen("P-256");
	if (!key)
		return -1;
	cert = X509_new();
	if (!cert)
		goto out;
	uint8_t serial[8];
	if (RAND_bytes(serial, sizeof(serial)) != 1)
		goto out;
	serial[0] &= 0x7f;
	BIGNUM* bn = BN_bin2bn(serial, sizeof(serial), NULL);
	const int serialOk = bn && BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(cert));
	BN_free(bn);
	/* the certificate only wraps the key: the fingerprint of the key is what counts, so the name
	 * says nothing about the device and the dates never end a line */
	X509_NAME* name = X509_get_subject_name(cert);
	if (!serialOk || (X509_set_version(cert, X509_VERSION_3) != 1) ||
	    !ASN1_TIME_set_string(X509_getm_notBefore(cert), "20200101000000Z") ||
	    !ASN1_TIME_set_string(X509_getm_notAfter(cert), "99991231235959Z") ||
	    (X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const uint8_t*)"rdp session hub", -1,
	                                -1, 0) != 1) ||
	    (X509_set_issuer_name(cert, name) != 1) || (X509_set_pubkey(cert, key) != 1) ||
	    (X509_sign(cert, key, EVP_sha256()) == 0) || (hub_fingerprint(cert, fingerprint) != 0))
		goto out;

	fk = hub_new_file(keyFile, 0600);
	if (!fk)
		goto out;
	keyMade = 1;
	fc = hub_new_file(certFile, 0644);
	if (!fc)
		goto out;
	if ((PEM_write_PrivateKey(fk, key, NULL, NULL, 0, NULL, NULL) == 1) &&
	    (PEM_write_X509(fc, cert) == 1))
		rc = 0;
out:
	if (fk && (fclose(fk) != 0))
		rc = -1;
	if (fc && (fclose(fc) != 0))
		rc = -1;
	if ((rc != 0) && keyMade)
	{
		(void)unlink(keyFile);
		if (fc)
			(void)unlink(certFile);
	}
	X509_free(cert);
	EVP_PKEY_free(key);
	return rc;
}

/* In place of a chain of authorities: the fingerprint of the key must be on the list. That the
 * other side really holds the key is proved by TLS itself (CertificateVerify). */
static int hub_verify(X509_STORE_CTX* store, void* arg)
{
	const hubTls* tls = arg;
	SSL* ssl = X509_STORE_CTX_get_ex_data(store, SSL_get_ex_data_X509_STORE_CTX_idx());
	const ngtcp2_crypto_conn_ref* ref = ssl ? SSL_get_app_data(ssl) : NULL;
	const X509* cert = X509_STORE_CTX_get0_cert(store);
	hubLine* line = ref ? ref->user_data : NULL;
	char fingerprint[HUB_FINGERPRINT] = "";
	if (!line || !cert || (hub_fingerprint(cert, fingerprint) != 0) ||
	    !tls->may(tls->user, fingerprint))
	{
		X509_STORE_CTX_set_error(store, X509_V_ERR_CERT_REJECTED);
		return 0;
	}
	memcpy(line->fingerprint, fingerprint, sizeof(line->fingerprint));
	X509_STORE_CTX_set_error(store, X509_V_OK);
	return 1;
}

static hubLine* hub_line_of_ssl(const SSL* ssl)
{
	const ngtcp2_crypto_conn_ref* ref = SSL_get_app_data(ssl);
	return ref ? ref->user_data : NULL;
}

/* A browser says h3 and can't show a key here: it gets the browsers' certificate and is asked for
 * none. Its key comes in the seal; until then the line isn't open. */
static int hub_hello(SSL* ssl, int* alert, void* arg)
{
	const hubTls* tls = arg;
	hubLine* line = hub_line_of_ssl(ssl);
	const unsigned char* ext = NULL;
	size_t len = 0;
	(void)alert;
	if (!tls->webCert || !line ||
	    !SSL_client_hello_get0_ext(ssl, TLSEXT_TYPE_application_layer_protocol_negotiation, &ext,
	                               &len))
		return SSL_CLIENT_HELLO_SUCCESS;
	for (size_t x = 2; x < len; x += 1U + ext[x])
	{
		if ((ext[x] == 2) && (x + 2 < len) && (memcmp(&ext[x + 1], H3WT_ALPN, 2) == 0))
			line->web = 1;
	}
	if (!line->web)
		return SSL_CLIENT_HELLO_SUCCESS;
	SSL_certs_clear(ssl);
	SSL_set_verify(ssl, SSL_VERIFY_NONE, NULL);
	if ((SSL_use_certificate(ssl, tls->webCert) != 1) ||
	    (SSL_use_PrivateKey(ssl, tls->webKey) != 1))
	{
		*alert = SSL_AD_INTERNAL_ERROR;
		return SSL_CLIENT_HELLO_ERROR;
	}
	return SSL_CLIENT_HELLO_SUCCESS;
}

static int hub_alpn(SSL* ssl, const unsigned char** out, unsigned char* outLen,
                    const unsigned char* in, unsigned int inLen, void* arg)
{
	const hubTls* tls = arg;
	const hubLine* line = hub_line_of_ssl(ssl);
	const int web = line && line->web;
	unsigned char* found = NULL;
	if (SSL_select_next_proto(&found, outLen, web ? (const uint8_t*)"\x02" H3WT_ALPN : tls->alpn,
	                          web ? 3 : HUB_ALPN_LEN, in, inLen) != OPENSSL_NPN_NEGOTIATED)
		return SSL_TLSEXT_ERR_ALERT_FATAL;
	*out = found;
	return SSL_TLSEXT_ERR_OK;
}

hubTls* hub_tls_new(int server, const char* keyFile, const char* certFile, hubMay may, void* user)
{
	if (ngtcp2_crypto_ossl_init() != 0)
		return NULL;
	hubTls* tls = calloc(1, sizeof(hubTls));
	if (!tls)
		return NULL;
	tls->server = server;
	tls->alpn = (const uint8_t*)HUB_ALPN;
	tls->pipeWindow = HUB_PIPE_WINDOW;
	tls->may = may;
	tls->user = user;
	tls->ctx = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
	if (!tls->ctx || (SSL_CTX_set_min_proto_version(tls->ctx, TLS1_3_VERSION) != 1) ||
	    (SSL_CTX_use_certificate_file(tls->ctx, certFile, SSL_FILETYPE_PEM) != 1) ||
	    (SSL_CTX_use_PrivateKey_file(tls->ctx, keyFile, SSL_FILETYPE_PEM) != 1) ||
	    (SSL_CTX_check_private_key(tls->ctx) != 1))
	{
		hub_tls_free(tls);
		return NULL;
	}
	/* every line shows its key anew: a resumed one would skip that, and with it a removal */
	SSL_CTX_set_session_cache_mode(tls->ctx, SSL_SESS_CACHE_OFF);
	(void)SSL_CTX_set_options(tls->ctx, SSL_OP_NO_TICKET);
	(void)SSL_CTX_set_num_tickets(tls->ctx, 0);
	SSL_CTX_set_verify(tls->ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
	SSL_CTX_set_cert_verify_callback(tls->ctx, hub_verify, tls);
	if (server)
	{
		SSL_CTX_set_alpn_select_cb(tls->ctx, hub_alpn, tls);
		SSL_CTX_set_client_hello_cb(tls->ctx, hub_hello, tls);
	}
	return tls;
}

void hub_tls_web(hubTls* tls, X509* cert, EVP_PKEY* key, const char* origins,
                 const hubSealTls* seal)
{
	const int open = cert && key && (X509_up_ref(cert) == 1);
	const int whole = open && (EVP_PKEY_up_ref(key) == 1);
	if (open && !whole)
		X509_free(cert);
	X509_free(tls->webCert);
	EVP_PKEY_free(tls->webKey);
	free(tls->webOrigins);
	tls->webCert = whole ? cert : NULL;
	tls->webKey = whole ? key : NULL;
	tls->webOrigins = whole ? strdup(origins) : NULL;
	tls->webSeal = seal;
}

void hub_tls_pipe_window(hubTls* tls, size_t bytes)
{
	tls->pipeWindow = bytes;
}

void hub_tls_direct(hubTls* tls)
{
	tls->alpn = (const uint8_t*)HUB_ALPN_DIRECT;
}

void hub_tls_free(hubTls* tls)
{
	if (!tls)
		return;
	SSL_CTX_free(tls->ctx);
	X509_free(tls->webCert);
	EVP_PKEY_free(tls->webKey);
	free(tls->webOrigins);
	free(tls);
}

/* ------------------------------------------------------------------------------------------ */
/* what ngtcp2 calls                                                                          */
/* ------------------------------------------------------------------------------------------ */

static ngtcp2_conn* hub_get_conn(ngtcp2_crypto_conn_ref* ref)
{
	return ((hubLine*)ref->user_data)->conn;
}

static void hub_cb_rand(uint8_t* dest, size_t len, const ngtcp2_rand_ctx* ctx)
{
	(void)ctx;
	(void)RAND_bytes(dest, (int)len);
}

static int hub_cid_add(hubLine* line, const ngtcp2_cid* cid)
{
	if (line->cids >= HUB_CIDS)
		return -1;
	line->cid[line->cids++] = *cid;
	return 0;
}

static int hub_cb_new_cid(ngtcp2_conn* conn, ngtcp2_cid* cid, ngtcp2_stateless_reset_token* token,
                          size_t len, void* user)
{
	(void)conn;
	hubLine* line = user;
	if (RAND_bytes(cid->data, (int)len) != 1)
		return NGTCP2_ERR_CALLBACK_FAILURE;
	cid->datalen = len;
	if ((ngtcp2_crypto_generate_stateless_reset_token(token->data, line->resetSecret,
	                                                  sizeof(line->resetSecret), cid) != 0) ||
	    (hub_cid_add(line, cid) != 0))
		return NGTCP2_ERR_CALLBACK_FAILURE;
	return 0;
}

static int hub_cb_remove_cid(ngtcp2_conn* conn, const ngtcp2_cid* cid, void* user)
{
	(void)conn;
	hubLine* line = user;
	for (size_t x = 0; x < line->cids; x++)
	{
		if (ngtcp2_cid_eq(&line->cid[x], cid))
		{
			line->cid[x] = line->cid[--line->cids];
			break;
		}
	}
	return 0;
}

static int hub_cb_handshake(ngtcp2_conn* conn, void* user)
{
	(void)conn;
	hubLine* line = user;
	line->up = 1;
	line->open = !line->web;
	return 0;
}

static hubPipe* hub_pipe_find(hubLine* line, int64_t id)
{
	for (size_t x = 0; (id > HUB_TEXT) && (x < 2 * HUB_PIPES); x++)
	{
		if (line->pipes[x].used && (line->pipes[x].id == id))
			return &line->pipes[x];
	}
	return NULL;
}

static hubPipe* hub_pipe_place(hubLine* line, int64_t id)
{
	for (size_t x = 0; x < 2 * HUB_PIPES; x++)
	{
		if (!line->pipes[x].used)
		{
			line->pipes[x] = (hubPipe){ .used = 1, .id = id };
			return &line->pipes[x];
		}
	}
	return NULL;
}

/* its user forgets it now; the memory stays until QUIC has closed the stream */
static void hub_pipe_gone(hubLine* line, hubPipe* pipe, int broken)
{
	if (pipe->dead)
		return;
	pipe->dead = 1;
	line->calls.pipe_gone(line->user, line, pipe->id, broken);
}

static int hub_cb_stream_open(ngtcp2_conn* conn, int64_t sid, void* user)
{
	(void)conn;
	if (!ngtcp2_is_bidi_stream(sid))
		return ((hubLine*)user)->web ? 0 : NGTCP2_ERR_CALLBACK_FAILURE;
	if ((sid != HUB_TEXT) && !hub_pipe_place(user, sid))
		return NGTCP2_ERR_CALLBACK_FAILURE;
	return 0;
}

static int hub_text_in(hubLine* line, const uint8_t* data, size_t len)
{
	for (size_t x = 0; x < len; x++)
	{
		if (data[x] == '\n')
		{
			line->in[line->inLen] = '\0';
			line->inLen = 0;
			line->calls.text(line->user, line, line->in);
		}
		else if ((data[x] < 0x20) || (data[x] > 0x7e) || (line->inLen + 1 >= sizeof(line->in)))
			return -1; /* no text of ours: those are printable ASCII, and shown as they come */
		else
			line->in[line->inLen++] = (char)data[x];
	}
	return 0;
}

/* ---- a browser ---- */

static void hub_web_sealed(void* user, const uint8_t* data, size_t len)
{
	hubLine* line = user;
	if (hub_pipe_push(&line->text, data, len) != 0)
		line->webBad = 1;
}

static void hub_web_plain(void* user, const uint8_t* data, size_t len)
{
	hubLine* line = user;
	if (hub_text_in(line, data, len) != 0)
		line->webBad = 1;
}

static int hub_web_words(hubLine* line, const uint8_t* data, size_t len)
{
	/* the words in it are for somebody whose key is known: the line opens before they are read */
	const hubSealState state = hub_seal_read(line->webSeal, data, len);
	if ((state == HUB_SEAL_OK) && !line->webBad)
		return 0;
	if (!line->open)
		line->webWhy = "its key is not on the list, and no invitation is open for it";
	return -1;
}

/* its keys are shown: who it is stands in the line, as for every other device */
static void hub_web_greeted(void* user, const char* fingerprint)
{
	hubLine* line = user;
	memcpy(line->fingerprint, fingerprint, sizeof(line->fingerprint));
	line->open = 1;
}

/* the request for a session, then nothing we need until its end */
static int hub_web_request(hubLine* line, const uint8_t* data, size_t len)
{
	size_t used = 0;
	if (line->webRequestLen + len > sizeof(line->webRequest))
		return -1;
	memcpy(&line->webRequest[line->webRequestLen], data, len);
	line->webRequestLen += len;
	while (line->webRequestLen > 0)
	{
		h3wtRequest req = { 0 };
		uint8_t out[96];
		char why[96];
		/* one request: a second one would be work for a stranger, and is an error without req */
		const int answered = line->webAnswer.used;
		const h3wtFrame f = h3wt_connect_stream_next(line->webRequest, line->webRequestLen, &used,
		                                             answered ? NULL : &req);
		if (f == H3WT_NEED_MORE)
			return 0;
		if ((f == H3WT_CLOSE) || (f == H3WT_ERROR))
			return -1;
		if (f == H3WT_REQUEST)
		{
			const h3wtAnswer a = h3wt_request_check(&req, line->tls->webOrigins, why, sizeof(why));
			/* nothing the browser sent goes into the log */
			if (a == H3WT_FORBIDDEN)
				line->webWhy = "its page has another address than the invited one";
			else if (a != H3WT_ACCEPT)
				line->webWhy = "it asked for something else than the hub";
			const size_t n = h3wt_response(out, sizeof(out), a);
			line->webAnswer = (hubPipe){ .used = 1, .id = HUB_WEB_REQUEST };
			if ((n == 0) || (hub_pipe_push(&line->webAnswer, out, n) != 0))
				return -1;
			line->webAnswer.fin = a != H3WT_ACCEPT;
			line->webAccepted = a == H3WT_ACCEPT;
		}
		line->webRequestLen -= used;
		memmove(line->webRequest, &line->webRequest[used], line->webRequestLen);
	}
	return 0;
}

/* @return the pipe if these bytes are its own; NULL: they were used here, *rc says how */
static hubPipe* hub_web_stream(hubLine* line, int64_t sid, const uint8_t** data, size_t* len,
                               int* rc)
{
	*rc = 0;
	if (ngtcp2_is_bidi_stream(sid) && (sid != HUB_WEB_REQUEST) && (sid != line->text.id))
	{
		hubPipe* pipe = hub_pipe_find(line, sid);
		if (!pipe || pipe->dead || pipe->begun)
			return pipe;
		UINT64 signal = 0;
		UINT64 session = 0;
		const size_t had = pipe->headLen;
		size_t take = sizeof(pipe->head) - had;
		take = *len < take ? *len : take;
		memcpy(&pipe->head[had], *data, take);
		pipe->headLen += take;
		const size_t head = h3wt_stream_header(pipe->head, pipe->headLen, &signal, &session);
		if ((head == 0) && (pipe->headLen < sizeof(pipe->head)))
			return NULL;
		if ((head == 0) || !line->webAccepted || (signal != H3WT_BIDI_SIGNAL) ||
		    (session != HUB_WEB_REQUEST))
		{
			*rc = -1;
			return NULL;
		}
		pipe->begun = 1;
		*data += head - had;
		*len -= head - had;
		(void)ngtcp2_conn_extend_max_stream_offset(line->conn, sid, head);
		if (line->text.used)
		{
			/* a pipe is for somebody whose key is known */
			*rc = line->open ? 0 : -1;
			if (!line->open)
				line->webWhy = "it wanted a pipe before it had shown its key";
			return line->open ? pipe : NULL;
		}
		/* the first one is for the words */
		const hubSealCalls calls = { .user = line,
			                         .sealed = hub_web_sealed,
			                         .plain = hub_web_plain,
			                         .greeted = hub_web_greeted };
		hub_pipe_clear(pipe);
		line->text.used = 1;
		line->text.id = sid;
		line->webSeal = hub_seal_new(line->tls->webSeal, &calls);
		if (!line->webSeal)
		{
			*rc = -1;
			return NULL;
		}
	}
	(void)ngtcp2_conn_extend_max_stream_offset(line->conn, sid, *len);
	if (sid == HUB_WEB_REQUEST)
		*rc = hub_web_request(line, *data, *len);
	else if (line->text.used && (sid == line->text.id) && (*len > 0))
		*rc = hub_web_words(line, *data, *len);
	return NULL;
}

/* the line ends with this stream */
static int hub_is_words(const hubLine* line, int64_t sid)
{
	return (sid == HUB_TEXT) || (line->web && line->text.used && (sid == line->text.id));
}

static int hub_cb_stream(ngtcp2_conn* conn, uint32_t flags, int64_t sid, uint64_t offset,
                         const uint8_t* data, size_t len, void* user, void* streamUser)
{
	(void)offset;
	(void)streamUser;
	hubLine* line = user;
	/* the limit of the whole line never holds anything up: one slow pipe must not stop the rest.
	 * What may wait is limited pipe by pipe (hub_line_pipe_took()). */
	ngtcp2_conn_extend_max_offset(conn, len);
	if (line->web)
	{
		int rc = 0;
		if (!hub_web_stream(line, sid, &data, &len, &rc))
			return ((rc != 0) || ((flags & NGTCP2_STREAM_DATA_FLAG_FIN) && hub_is_words(line, sid)))
			           ? NGTCP2_ERR_CALLBACK_FAILURE
			           : 0;
	}
	else if (sid == HUB_TEXT)
	{
		if ((hub_text_in(line, data, len) != 0) ||
		    (ngtcp2_conn_extend_max_stream_offset(conn, sid, len) != 0))
			return NGTCP2_ERR_CALLBACK_FAILURE;
		return 0;
	}
	const hubPipe* pipe = hub_pipe_find(line, sid);
	if (!pipe || pipe->dead)
		return 0;
	line->n.pipeIn += len;
	line->calls.pipe(line->user, line, sid, data, len,
	                 (flags & NGTCP2_STREAM_DATA_FLAG_FIN) ? 1 : 0);
	return 0;
}

static int hub_cb_acked(ngtcp2_conn* conn, int64_t sid, uint64_t offset, uint64_t len, void* user,
                        void* streamUser)
{
	(void)conn;
	(void)streamUser;
	hubLine* line = user;
	hubPipe* pipe = hub_pipe_find(line, sid);
	if (line->text.used && (sid == line->text.id))
		pipe = &line->text;
	else if (line->web && (sid == HUB_WEB_REQUEST))
		pipe = &line->webAnswer;
	else if (line->web && !ngtcp2_is_bidi_stream(sid))
		pipe = &line->webControl;
	if (pipe)
		hub_pipe_acked(pipe, offset + len);
	return 0;
}

static uint64_t hub_error(const hubLine* line, int why)
{
	return line->web ? HUB_WEB_ERROR(why) : (uint64_t)why;
}

/* QUIC's error code of a pipe is our word for it */
static int hub_why(uint64_t error)
{
	return error == HUB_PIPE_UNTAKEN ? HUB_PIPE_UNTAKEN : HUB_PIPE_BROKEN;
}

static int hub_cb_stream_close(ngtcp2_conn* conn, uint32_t flags, int64_t sid, uint64_t error,
                               void* user, void* streamUser)
{
	(void)streamUser;
	hubPipe* pipe = hub_pipe_find(user, sid);
	if (((hubLine*)user)->web && hub_is_words(user, sid))
		return NGTCP2_ERR_CALLBACK_FAILURE;
	if (!pipe)
		return 0;
	const int broken = (flags & NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET) && error;
	hub_pipe_gone(user, pipe, broken ? hub_why(error) : 0);
	hub_pipe_clear(pipe);
	if (!ngtcp2_conn_is_local_stream2(conn, sid))
		ngtcp2_conn_extend_max_streams_bidi(conn, 1);
	return 0;
}

/* a connection that broke on the other side is broken here too, both directions */
static int hub_cb_stream_reset(ngtcp2_conn* conn, int64_t sid, uint64_t size, uint64_t error,
                               void* user, void* streamUser)
{
	(void)size;
	(void)streamUser;
	if (hub_is_words(user, sid))
		return NGTCP2_ERR_CALLBACK_FAILURE;
	hubPipe* pipe = hub_pipe_find(user, sid);
	if (pipe)
		hub_pipe_gone(user, pipe, hub_why(error));
	return ngtcp2_conn_shutdown_stream(conn, 0, sid, hub_error(user, HUB_PIPE_BROKEN)) == 0
	           ? 0
	           : NGTCP2_ERR_CALLBACK_FAILURE;
}

static int hub_cb_datagram(ngtcp2_conn* conn, uint32_t flags, const uint8_t* data, size_t len,
                           void* user)
{
	(void)conn;
	(void)flags;
	hubLine* line = user;
	if ((len < HUB_FLOW_LEN) || !line->open || line->web) /* a browser's sessions are pipes */
		return 0;
	line->n.received++;
	line->calls.packet(line->user, line, ((uint32_t)data[0] << 8) | data[1], &data[HUB_FLOW_LEN],
	                   len - HUB_FLOW_LEN);
	return 0;
}

static void hub_callbacks(ngtcp2_callbacks* cb, int server)
{
	memset(cb, 0, sizeof(*cb));
	if (server)
		cb->recv_client_initial = ngtcp2_crypto_recv_client_initial_cb;
	else
	{
		cb->client_initial = ngtcp2_crypto_client_initial_cb;
		cb->recv_retry = ngtcp2_crypto_recv_retry_cb;
	}
	cb->recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
	cb->encrypt = ngtcp2_crypto_encrypt_cb;
	cb->decrypt = ngtcp2_crypto_decrypt_cb;
	cb->hp_mask = ngtcp2_crypto_hp_mask_cb;
	cb->update_key = ngtcp2_crypto_update_key_cb;
	cb->delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
	cb->delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
	cb->get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
	cb->version_negotiation = ngtcp2_crypto_version_negotiation_cb;
	cb->rand = hub_cb_rand;
	cb->get_new_connection_id2 = hub_cb_new_cid;
	cb->remove_connection_id = hub_cb_remove_cid;
	cb->handshake_completed = hub_cb_handshake;
	cb->stream_open = hub_cb_stream_open;
	cb->recv_stream_data = hub_cb_stream;
	cb->acked_stream_data_offset = hub_cb_acked;
	cb->stream_close = hub_cb_stream_close;
	cb->stream_reset = hub_cb_stream_reset;
	cb->recv_datagram = hub_cb_datagram;
}

/* the sizes to try on the road, the likely one first: two of our packets' heads in 1500 bytes fit,
 * and the smallest one that still carries a session's first packet */
static const uint16_t hub_probes[] = { 1350, HUB_PKT, 1252 };

static void hub_settings(ngtcp2_settings* st, ngtcp2_transport_params* tp, size_t pipeWindow,
                         uint64_t now)
{
	ngtcp2_settings_default(st);
	st->initial_ts = now;
	/* Cubic gives way at every lost packet; BBR has a floor: what really arrives */
	st->cc_algo = NGTCP2_CC_ALGO_BBR;
	st->handshake_timeout = HUB_HANDSHAKE;
	st->max_tx_udp_payload_size = HUB_PKT;
	st->pmtud_probes = hub_probes;
	st->pmtud_probeslen = sizeof(hub_probes) / sizeof(hub_probes[0]);

	ngtcp2_transport_params_default(tp);
	tp->initial_max_stream_data_bidi_local = pipeWindow;
	tp->initial_max_stream_data_bidi_remote = pipeWindow;
	tp->initial_max_data = HUB_PIPES * (uint64_t)pipeWindow;
	tp->initial_max_streams_bidi = HUB_PIPES;
	tp->initial_max_streams_uni = HUB_WEB_UNIS; /* a browser's; ours open none */
	tp->initial_max_stream_data_uni = 64 * 1024;
	tp->max_idle_timeout = HUB_IDLE;
	tp->max_datagram_frame_size = 65535;
}

/* ------------------------------------------------------------------------------------------ */
/* the line                                                                                   */
/* ------------------------------------------------------------------------------------------ */

static hubLine* hub_line_new(const hubTls* tls, const hubCalls* calls, const struct sockaddr* local,
                             socklen_t localLen, uint64_t queueLimit)
{
	hubLine* line = calloc(1, sizeof(hubLine));
	if (!line)
		return NULL;
	line->tls = tls;
	line->calls = *calls;
	line->user = calls->user;
	memcpy(&line->local, local, localLen);
	line->localLen = localLen;
	hub_queue_init(&line->queue, queueLimit);
	if (RAND_bytes(line->resetSecret, sizeof(line->resetSecret)) != 1)
	{
		hub_line_free(line);
		return NULL;
	}
	return line;
}

static int hub_line_tls(hubLine* line)
{
	line->ref.get_conn = hub_get_conn;
	line->ref.user_data = line;
	line->ssl = SSL_new(line->tls->ctx);
	if (!line->ssl || (ngtcp2_crypto_ossl_ctx_new(&line->octx, line->ssl) != 0))
		return -1;
	SSL_set_app_data(line->ssl, &line->ref);
	if (line->tls->server)
	{
		SSL_set_accept_state(line->ssl);
		if (ngtcp2_crypto_ossl_configure_server_session(line->ssl) != 0)
			return -1;
	}
	else
	{
		SSL_set_connect_state(line->ssl);
		if ((SSL_set_alpn_protos(line->ssl, line->tls->alpn, HUB_ALPN_LEN) != 0) ||
		    (ngtcp2_crypto_ossl_configure_client_session(line->ssl) != 0))
			return -1;
	}
	ngtcp2_conn_set_tls_native_handle(line->conn, line->octx);
	ngtcp2_conn_set_keep_alive_timeout(line->conn, HUB_KEEP_ALIVE);
	return 0;
}

static ngtcp2_path hub_path(const struct sockaddr* local, socklen_t localLen,
                            const struct sockaddr* remote, socklen_t remoteLen)
{
	ngtcp2_path path = { 0 };
	path.local.addr = (ngtcp2_sockaddr*)local;
	path.local.addrlen = localLen;
	path.remote.addr = (ngtcp2_sockaddr*)remote;
	path.remote.addrlen = remoteLen;
	return path;
}

hubLine* hub_line_connect(const hubTls* tls, const hubCalls* calls, const struct sockaddr* local,
                          socklen_t localLen, const struct sockaddr* remote, socklen_t remoteLen,
                          uint64_t queueLimit, uint64_t now)
{
	uint8_t first[HUB_FIRST];
	if (RAND_bytes(first, sizeof(first)) != 1)
		return NULL;
	return hub_line_connect_as(tls, calls, first, local, localLen, remote, remoteLen, queueLimit,
	                           now);
}

hubLine* hub_line_connect_as(const hubTls* tls, const hubCalls* calls,
                             const uint8_t first[HUB_FIRST], const struct sockaddr* local,
                             socklen_t localLen, const struct sockaddr* remote, socklen_t remoteLen,
                             uint64_t queueLimit, uint64_t now)
{
	hubLine* line = hub_line_new(tls, calls, local, localLen, queueLimit);
	if (!line)
		return NULL;
	ngtcp2_cid dcid = { 0 };
	ngtcp2_cid scid = { 0 };
	dcid.datalen = HUB_FIRST;
	memcpy(dcid.data, first, HUB_FIRST);
	scid.datalen = HUB_CID_LEN;
	ngtcp2_callbacks cb;
	ngtcp2_settings st;
	ngtcp2_transport_params tp;
	hub_callbacks(&cb, 0);
	hub_settings(&st, &tp, tls->pipeWindow, now);
	const ngtcp2_path path =
	    hub_path((const struct sockaddr*)&line->local, localLen, remote, remoteLen);
	if ((RAND_bytes(scid.data, (int)scid.datalen) != 1) || (hub_cid_add(line, &scid) != 0) ||
	    (ngtcp2_conn_client_new(&line->conn, &dcid, &scid, &path, NGTCP2_PROTO_VER_V1, &cb, &st,
	                            &tp, NULL, line) != 0) ||
	    (hub_line_tls(line) != 0))
	{
		hub_line_free(line);
		return NULL;
	}
	return line;
}

/* QUIC's Retry: prove that you get what is sent to your address. One small packet, nothing kept. */
static void hub_retry(const hubCalls* calls, const ngtcp2_pkt_hd* hd, const uint8_t* secret,
                      size_t secretLen, const struct sockaddr* remote, socklen_t remoteLen,
                      size_t cameIn, uint64_t now)
{
	ngtcp2_cid scid = { 0 };
	scid.datalen = HUB_CID_LEN;
	uint8_t token[NGTCP2_CRYPTO_MAX_RETRY_TOKENLEN2];
	uint8_t out[256];
	if (RAND_bytes(scid.data, (int)scid.datalen) != 1)
		return;
	const ngtcp2_ssize tokenLen = ngtcp2_crypto_generate_retry_token2(
	    token, secret, secretLen, hd->version, (const ngtcp2_sockaddr*)remote, remoteLen, &scid,
	    &hd->dcid, now);
	if (tokenLen < 0)
		return;
	const ngtcp2_ssize n = ngtcp2_crypto_write_retry(out, sizeof(out), hd->version, &hd->scid,
	                                                 &scid, &hd->dcid, token, (size_t)tokenLen);
	if ((n > 0) && ((size_t)n < cameIn))
		calls->send(calls->user, NULL, remote, remoteLen, out, (size_t)n);
}

hubLine* hub_line_accept(const hubTls* tls, const hubCalls* calls, const uint8_t* secret,
                         size_t secretLen, const struct sockaddr* local, socklen_t localLen,
                         const struct sockaddr* remote, socklen_t remoteLen, const uint8_t* data,
                         size_t len, uint64_t queueLimit, uint64_t now)
{
	ngtcp2_pkt_hd hd = { 0 };
	/* another version, too short, not a first packet: no answer at all */
	if ((ngtcp2_accept(&hd, data, len) != 0) || (hd.version != NGTCP2_PROTO_VER_V1))
		return NULL;
	ngtcp2_cid odcid = hd.dcid;
	if (secret && ((hd.tokenlen == 0) || (ngtcp2_crypto_verify_retry_token2(
	                                          &odcid, hd.token, hd.tokenlen, secret, secretLen,
	                                          hd.version, (const ngtcp2_sockaddr*)remote, remoteLen,
	                                          &hd.dcid, HUB_RETRY_LIFE, now) != 0)))
	{
		hub_retry(calls, &hd, secret, secretLen, remote, remoteLen, len, now);
		return NULL;
	}

	hubLine* line = hub_line_new(tls, calls, local, localLen, queueLimit);
	if (!line)
		return NULL;
	ngtcp2_cid scid = { 0 };
	scid.datalen = HUB_CID_LEN;
	ngtcp2_callbacks cb;
	ngtcp2_settings st;
	ngtcp2_transport_params tp;
	hub_callbacks(&cb, 1);
	hub_settings(&st, &tp, tls->pipeWindow, now);
	if (secret)
	{
		st.token = hd.token;
		st.tokenlen = hd.tokenlen;
		st.token_type = NGTCP2_TOKEN_TYPE_RETRY;
		tp.retry_scid = hd.dcid;
		tp.retry_scid_present = 1;
	}
	tp.initial_max_streams_bidi = HUB_PIPES + 1; /* and the words */
	tp.original_dcid = odcid;
	tp.original_dcid_present = 1;
	const ngtcp2_path path =
	    hub_path((const struct sockaddr*)&line->local, localLen, remote, remoteLen);
	if ((RAND_bytes(scid.data, (int)scid.datalen) != 1) || (hub_cid_add(line, &scid) != 0) ||
	    (hub_cid_add(line, &hd.dcid) != 0) ||
	    (ngtcp2_conn_server_new(&line->conn, &hd.scid, &scid, &path, hd.version, &cb, &st, &tp,
	                            NULL, line) != 0) ||
	    (hub_line_tls(line) != 0))
	{
		hub_line_free(line);
		return NULL;
	}
	return line;
}

int hub_line_is_first(const uint8_t* data, size_t len, const uint8_t first[HUB_FIRST])
{
	ngtcp2_pkt_hd hd = { 0 };
	return (ngtcp2_accept(&hd, data, len) == 0) && (hd.dcid.datalen == HUB_FIRST) &&
	       (CRYPTO_memcmp(hd.dcid.data, first, HUB_FIRST) == 0);
}

void hub_line_remote(const hubLine* line, struct sockaddr_storage* remote)
{
	const ngtcp2_path* path = ngtcp2_conn_get_path2(line->conn);
	memset(remote, 0, sizeof(*remote));
	memcpy(remote, path->remote.addr, path->remote.addrlen);
}

int hub_line_owns(const hubLine* line, const uint8_t* data, size_t len)
{
	ngtcp2_version_cid vc;
	if (ngtcp2_pkt_decode_version_cid(&vc, data, len, HUB_CID_LEN) != 0)
		return 0;
	for (size_t x = 0; x < line->cids; x++)
	{
		if ((line->cid[x].datalen == vc.dcidlen) &&
		    (memcmp(line->cid[x].data, vc.dcid, vc.dcidlen) == 0))
			return 1;
	}
	return 0;
}

static void hub_line_goodbye(hubLine* line, int error, uint64_t now)
{
	if (line->ended || !line->conn)
		return;
	line->ended = 1;
	uint8_t buf[HUB_PKT];
	ngtcp2_path_storage ps;
	ngtcp2_pkt_info pi = { 0 };
	ngtcp2_ccerr why;
	ngtcp2_path_storage_zero(&ps);
	ngtcp2_ccerr_default(&why);
	if (error == NGTCP2_ERR_CRYPTO)
		ngtcp2_ccerr_set_tls_alert(&why, ngtcp2_conn_get_tls_alert(line->conn), NULL, 0);
	else if (error != 0)
		ngtcp2_ccerr_set_liberr(&why, error, NULL, 0);
	const ngtcp2_ssize n =
	    ngtcp2_conn_write_connection_close(line->conn, &ps.path, &pi, buf, sizeof(buf), &why, now);
	if (n > 0)
		line->calls.send(line->user, line, (const struct sockaddr*)ps.path.remote.addr,
		                 ps.path.remote.addrlen, buf, (size_t)n);
}

int hub_line_read(hubLine* line, const struct sockaddr* from, socklen_t fromLen,
                  const uint8_t* data, size_t len, uint64_t now)
{
	if (line->ended)
		return -1;
	const ngtcp2_path path =
	    hub_path((const struct sockaddr*)&line->local, line->localLen, from, fromLen);
	ngtcp2_pkt_info pi = { 0 };
	const int rc = ngtcp2_conn_read_pkt(line->conn, &path, &pi, data, len, now);
	if (rc == 0)
		return 0;
	if ((rc == NGTCP2_ERR_DRAINING) || (rc == NGTCP2_ERR_CLOSING) || (rc == NGTCP2_ERR_DROP_CONN))
		line->ended = 1;
	else
		hub_line_goodbye(line, rc, now);
	return -1;
}

/* the largest session packet that fits into one packet of the line now */
static size_t hub_line_room(const hubLine* line)
{
	const size_t whole = ngtcp2_conn_get_path_max_tx_udp_payload_size2(line->conn);
	const size_t head = HUB_HEAD_LEN(ngtcp2_conn_get_dcid(line->conn)->datalen) + HUB_FRAME_LEN;
	return whole > head ? whole - head : 0;
}

int hub_line_fits(const hubLine* line)
{
	return line->open && (hub_line_room(line) >= HUB_PACKET_MIN);
}

int hub_line_packet(hubLine* line, uint32_t flow, const uint8_t* data, size_t len, uint64_t now)
{
	if (line->ended || !line->open || (flow > 0xffff))
		return -1;
	/* asked by size: ngtcp2 would answer 0, the same as for its brake */
	if (len > hub_line_room(line))
	{
		line->n.tooBig++;
		return -1;
	}
	return hub_queue_push(&line->queue, flow, data, len, now);
}

int hub_line_text(hubLine* line, const char* text)
{
	char out[HUB_TEXT_MAX];
	const size_t len = strlen(text);
	if (line->ended || line->full || (len + 1 >= HUB_TEXT_MAX))
		return -1;
	/* it asks and never reads the answers: the line ends at its next turn, not here, in the middle
	 * of what ngtcp2 reads */
	if (hub_pipe_waits(&line->text) > HUB_TEXT_WAITS)
	{
		line->full = 1;
		return -1;
	}
	memcpy(out, text, len);
	out[len] = '\n';
	if (line->web)
		return line->webSeal ? hub_seal_write(line->webSeal, (const uint8_t*)out, len + 1) : -1;
	return hub_pipe_push(&line->text, (const uint8_t*)out, len + 1);
}

int64_t hub_line_pipe_open(hubLine* line)
{
	int64_t id = -1;
	/* the first stream is the one for the words */
	if (line->ended || !line->open || (!line->tls->server && !line->text.used) ||
	    (ngtcp2_conn_open_bidi_stream(line->conn, &id, NULL) != 0))
		return -1;
	if (!hub_pipe_place(line, id))
	{
		(void)ngtcp2_conn_shutdown_stream(line->conn, 0, id, HUB_PIPE_BROKEN);
		return -1;
	}
	return id;
}

int hub_line_pipe_write(hubLine* line, int64_t id, const uint8_t* data, size_t len, int end)
{
	hubPipe* pipe = hub_pipe_find(line, id);
	if (line->ended || !pipe || pipe->dead || pipe->fin || (hub_pipe_push(pipe, data, len) != 0))
		return -1;
	pipe->fin = end;
	if (hub_pipe_waits(pipe) > line->n.pileMax)
		line->n.pileMax = hub_pipe_waits(pipe);
	return 0;
}

size_t hub_line_pipe_waits(hubLine* line, int64_t id)
{
	const hubPipe* pipe = hub_pipe_find(line, id);
	return pipe ? hub_pipe_waits(pipe) : 0;
}

void hub_line_pipe_took(hubLine* line, int64_t id, size_t len)
{
	const hubPipe* pipe = hub_pipe_find(line, id);
	if (pipe && !pipe->dead && !line->ended)
		(void)ngtcp2_conn_extend_max_stream_offset(line->conn, id, len);
}

void hub_line_pipe_end(hubLine* line, int64_t id, int why)
{
	hubPipe* pipe = hub_pipe_find(line, id);
	if (!pipe || pipe->dead)
		return;
	pipe->dead = 1;
	if (!line->ended)
		(void)ngtcp2_conn_shutdown_stream(line->conn, 0, id, hub_error(line, why));
}

/* the stream whose bytes may go now: the words first, then the pipes one after the other */
static hubPipe* hub_line_ready(hubLine* line, int words)
{
	if (!line->up)
		return NULL;
	if (words && line->web)
	{
		hubPipe* const own[] = { &line->webControl, &line->webAnswer, &line->text };
		for (size_t x = 0; x < sizeof(own) / sizeof(own[0]); x++)
		{
			if (own[x]->used && !own[x]->blocked && hub_pipe_ready(own[x]))
				return own[x];
		}
		return NULL;
	}
	if (words)
	{
		if (!hub_pipe_ready(&line->text) || line->text.blocked)
			return NULL;
		if (!line->text.used && !line->tls->server)
		{
			int64_t id = -1;
			if (ngtcp2_conn_open_bidi_stream(line->conn, &id, NULL) != 0)
				return NULL;
		}
		line->text.used = 1;
		return &line->text;
	}
	for (size_t x = 0; x < 2 * HUB_PIPES; x++)
	{
		hubPipe* pipe = &line->pipes[(line->turn + x) % (2 * HUB_PIPES)];
		if (pipe->used && !pipe->blocked && hub_pipe_ready(pipe))
			return pipe;
	}
	return NULL;
}

/* one packet with bytes of this stream. @return as ngtcp2; NGTCP2_ERR_STREAM_DATA_BLOCKED: try
 * something else */
static ngtcp2_ssize hub_line_pipe_flush(hubLine* line, hubPipe* pipe, ngtcp2_path_storage* ps,
                                        ngtcp2_pkt_info* pi, uint8_t* buf, size_t size,
                                        uint64_t now)
{
	hubBytes parts[HUB_PARTS] = { 0 };
	ngtcp2_vec vec[HUB_PARTS] = { 0 };
	int all = 0;
	ngtcp2_ssize took = -1;
	const size_t count = hub_pipe_next(pipe, parts, HUB_PARTS, &all);
	size_t given = 0;
	for (size_t x = 0; x < count; x++)
	{
		vec[x].base = (uint8_t*)parts[x].base;
		vec[x].len = parts[x].len;
		given += parts[x].len;
	}
	const uint32_t flags =
	    all && pipe->fin ? NGTCP2_WRITE_STREAM_FLAG_FIN : NGTCP2_WRITE_STREAM_FLAG_NONE;
	const ngtcp2_ssize n = ngtcp2_conn_writev_stream(line->conn, &ps->path, pi, buf, size, &took,
	                                                 flags, pipe->id, vec, count, now);
	if ((n == NGTCP2_ERR_STREAM_DATA_BLOCKED) || (n == NGTCP2_ERR_STREAM_SHUT_WR) ||
	    (n == NGTCP2_ERR_STREAM_NOT_FOUND))
	{
		pipe->blocked = 1;
		return NGTCP2_ERR_STREAM_DATA_BLOCKED;
	}
	if ((n < 0) || (took < 0))
		return n;
	hub_pipe_sent(pipe, (size_t)took);
	if (flags && ((size_t)took == given))
		pipe->finSent = 1;
	if ((pipe >= &line->pipes[0]) && (pipe <= &line->pipes[2 * HUB_PIPES - 1]))
	{
		line->n.pipeOut += (uint64_t)took;
		line->turn = (size_t)(pipe - line->pipes) + 1;
		if (took > 0)
			line->calls.pipe_sent(line->user, line, pipe->id, (size_t)took);
	}
	return n;
}

static int hub_line_flush(hubLine* line, uint64_t now)
{
	uint8_t buf[HUB_PKT];
	ngtcp2_path_storage ps;
	ngtcp2_pkt_info pi = { 0 };
	const size_t quantum = ngtcp2_conn_get_send_quantum2(line->conn);
	size_t sent = 0;

	line->text.blocked = line->webControl.blocked = line->webAnswer.blocked = 0;
	if (line->web && line->up && !line->webControl.used)
	{
		uint8_t out[64];
		const size_t n = h3wt_control_stream(out, sizeof(out));
		int64_t id = -1;
		if ((n > 0) && (ngtcp2_conn_open_uni_stream(line->conn, &id, NULL) == 0))
		{
			line->webControl = (hubPipe){ .used = 1, .id = id };
			(void)hub_pipe_push(&line->webControl, out, n);
		}
	}
	for (size_t x = 0; x < 2 * HUB_PIPES; x++)
		line->pipes[x].blocked = 0;
	ngtcp2_path_storage_zero(&ps);
	while (sent < quantum)
	{
		ngtcp2_vec vec[2] = { 0 };
		ngtcp2_ssize n = 0;
		hubPipe* pipe = hub_line_ready(line, 1);
		if (!pipe && (line->pipesTurn || !hub_queue_peek(&line->queue, now)))
			pipe = hub_line_ready(line, 0);
		if (pipe)
		{
			n = hub_line_pipe_flush(line, pipe, &ps, &pi, buf, sizeof(buf), now);
			if (n == NGTCP2_ERR_STREAM_DATA_BLOCKED)
				continue;
			line->pipesTurn = 0;
		}
		else
		{
			line->pipesTurn = 1;
			const hubPacket* p = line->open ? hub_queue_peek(&line->queue, now) : NULL;
			if (p && (p->len > hub_line_room(line)))
			{
				line->n.tooBig++; /* the road got narrower while it waited */
				hub_queue_pop(&line->queue);
				continue;
			}
			if (p)
			{
				uint8_t flow[HUB_FLOW_LEN] = { (uint8_t)(p->flow >> 8), (uint8_t)p->flow };
				int took = 0;
				vec[0].base = flow;
				vec[0].len = sizeof(flow);
				vec[1].base = p->data;
				vec[1].len = p->len;
				n = ngtcp2_conn_writev_datagram(line->conn, &ps.path, &pi, buf, sizeof(buf), &took,
				                                NGTCP2_WRITE_DATAGRAM_FLAG_NONE, 0, vec, 2, now);
				if (took)
				{
					const uint64_t waited = now > p->since ? now - p->since : 0;
					line->n.waited += waited;
					if (waited > line->n.waitedMax)
						line->n.waitedMax = waited;
					line->n.sent++;
					hub_queue_pop(&line->queue);
				}
				else if (n == 0)
				{
					if (ngtcp2_conn_get_cwnd_left2(line->conn) == 0)
						line->n.byWindow++;
					else
						line->n.byPacing++;
				}
			}
			else
			{
				/* Nothing waits. Only a call without a message tells ngtcp2 so, and it must come
				 * before the pacing is updated below: else BBR takes the desktop's quiet moments
				 * for the speed of the road. */
				n = ngtcp2_conn_writev_stream(line->conn, &ps.path, &pi, buf, sizeof(buf), NULL,
				                              NGTCP2_WRITE_STREAM_FLAG_NONE, -1, NULL, 0, now);
				if (n == 0)
					line->n.quiet++;
			}
		}
		if (n < 0)
		{
			hub_line_goodbye(line, (int)n, now);
			return -1;
		}
		if (n == 0)
			break;
		line->calls.send(line->user, line, (const struct sockaddr*)ps.path.remote.addr,
		                 ps.path.remote.addrlen, buf, (size_t)n);
		sent += (size_t)n;
	}
	ngtcp2_conn_update_pkt_tx_time(line->conn, now);
	return 0;
}

int hub_line_service(hubLine* line, uint64_t now)
{
	if (line->ended)
		return -1;
	if (line->full)
	{
		hub_line_goodbye(line, 0, now);
		return -1;
	}
	if (ngtcp2_conn_get_expiry2(line->conn) <= now)
	{
		const int rc = ngtcp2_conn_handle_expiry(line->conn, now);
		if (rc != 0)
		{
			if ((rc == NGTCP2_ERR_IDLE_CLOSE) || (rc == NGTCP2_ERR_HANDSHAKE_TIMEOUT))
				line->ended = 1;
			else
				hub_line_goodbye(line, rc, now);
			return -1;
		}
	}
	return hub_line_flush(line, now);
}

uint64_t hub_line_due(const hubLine* line)
{
	return line->ended ? 0 : ngtcp2_conn_get_expiry2(line->conn);
}

int hub_line_open(const hubLine* line)
{
	return line->open && !line->ended;
}

int hub_line_web(const hubLine* line)
{
	return line->web;
}

const char* hub_line_web_why(hubLine* line)
{
	const char* why = line->webWhy;
	line->webWhy = NULL;
	return why;
}

const char* hub_line_fingerprint(const hubLine* line)
{
	return line->fingerprint;
}

void hub_line_numbers(const hubLine* line, hubNumbers* numbers)
{
	*numbers = line->n;
	numbers->dropped = line->queue.dropped;
	ngtcp2_conn_info info;
	ngtcp2_conn_get_conn_info2(line->conn, &info);
	numbers->window = info.cwnd;
	numbers->inFlight = info.bytes_in_flight;
	numbers->rtt = info.smoothed_rtt;
	numbers->room = hub_line_room(line);
}

int hub_line_refused(const hubLine* line)
{
	/* a TLS alert of the other side; ours for its key would not be found here */
	const ngtcp2_ccerr* why = ngtcp2_conn_get_ccerr(line->conn);
	return why && (why->type == NGTCP2_CCERR_TYPE_TRANSPORT) &&
	       (why->error_code >= NGTCP2_CRYPTO_ERROR) &&
	       (why->error_code < NGTCP2_CRYPTO_ERROR + 0x100);
}

void hub_line_close(hubLine* line, uint64_t now)
{
	hub_line_goodbye(line, 0, now);
}

void hub_line_free(hubLine* line)
{
	if (!line)
		return;
	ngtcp2_conn_del(line->conn);
	if (line->ssl)
		SSL_set_app_data(line->ssl, NULL);
	ngtcp2_crypto_ossl_ctx_del(line->octx);
	SSL_free(line->ssl);
	hub_queue_clear(&line->queue);
	hub_pipe_clear(&line->text);
	hub_pipe_clear(&line->webControl);
	hub_pipe_clear(&line->webAnswer);
	hub_seal_free(line->webSeal);
	for (size_t x = 0; x < 2 * HUB_PIPES; x++)
		hub_pipe_clear(&line->pipes[x]);
	OPENSSL_cleanse(line->resetSecret, sizeof(line->resetSecret));
	free(line);
}

void hub_line_set_user(hubLine* line, void* user)
{
	line->user = user;
}

void* hub_line_user(const hubLine* line)
{
	return line->user;
}
