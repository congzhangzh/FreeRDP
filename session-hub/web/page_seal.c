/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: the seal in a browser, for the page's hub.js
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

#include <emscripten.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include "hub_seal.h"

#define KEY "/line.key"
#define CRT "/line.crt"
/* no AES in hardware for WebAssembly: ChaCha20 is three times as fast there */
#define SUITES "TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256:TLS_AES_256_GCM_SHA384"

typedef struct
{
	uint8_t* data;
	size_t len;
	size_t size;
} pile;

/* one seal, with what waits for JavaScript in two piles */
typedef struct
{
	hubSealTls* tls;
	hubSeal* seal;
	char want[HUB_FINGERPRINT];
	pile sealed;
	pile plain;
	int failed;
	int refused; /* it showed another key */
} pageSeal;

static void put(pageSeal* s, pile* p, const uint8_t* data, size_t len)
{
	if (p->len + len > p->size)
	{
		uint8_t* more = realloc(p->data, 2 * (p->len + len));
		if (!more)
		{
			s->failed = 1;
			return;
		}
		p->data = more;
		p->size = 2 * (p->len + len);
	}
	memcpy(&p->data[p->len], data, len);
	p->len += len;
}

static void on_sealed(void* user, const uint8_t* data, size_t len)
{
	pageSeal* s = user;
	put(s, &s->sealed, data, len);
}

static void on_plain(void* user, const uint8_t* data, size_t len)
{
	pageSeal* s = user;
	put(s, &s->plain, data, len);
}

/* only the key we know; with none known the page asks its user, before anything is sent */
static int may(void* user, const char* fingerprint)
{
	pageSeal* s = user;
	s->refused = (s->want[0] != '\0') && (strcmp(s->want, fingerprint) != 0);
	return !s->refused;
}

int hub_fingerprint(const X509* cert, char out[HUB_FINGERPRINT])
{
	uint8_t* der = NULL;
	uint8_t hash[EVP_MAX_MD_SIZE];
	unsigned int n = 0;
	const int len = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &der);
	const int ok = (len > 0) && (EVP_Digest(der, (size_t)len, hash, &n, EVP_sha256(), NULL) == 1);
	OPENSSL_free(der);
	for (unsigned int x = 0; ok && (x < n); x++)
		(void)snprintf(&out[2 * x], 3, "%02x", hash[x]);
	return ok && (n == 32) ? 0 : -1;
}

/** This browser's own key, into the two files that hub_seal.c reads. @return 0 */
EMSCRIPTEN_KEEPALIVE int page_key_make(void)
{
	int ok = 0;
	EVP_PKEY* key = EVP_EC_gen("P-256");
	X509* cert = X509_new();
	if (key && cert)
	{
		X509_NAME* name = X509_get_subject_name(cert);
		ok = (X509_set_version(cert, X509_VERSION_3) == 1) &&
		     (ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) == 1) &&
		     ASN1_TIME_set_string(X509_getm_notBefore(cert), "20200101000000Z") &&
		     ASN1_TIME_set_string(X509_getm_notAfter(cert), "99991231235959Z") &&
		     (X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
		                                 (const uint8_t*)"rdp session hub", -1, -1, 0) == 1) &&
		     (X509_set_issuer_name(cert, name) == 1) && (X509_set_pubkey(cert, key) == 1) &&
		     (X509_sign(cert, key, EVP_sha256()) > 0);
	}
	FILE* fk = ok ? fopen(KEY, "w") : NULL;
	FILE* fc = ok ? fopen(CRT, "w") : NULL;
	ok = fk && fc && (PEM_write_PrivateKey(fk, key, NULL, NULL, 0, NULL, NULL) == 1) &&
	     (PEM_write_X509(fc, cert) == 1);
	if (fk)
		(void)fclose(fk);
	if (fc)
		(void)fclose(fc);
	X509_free(cert);
	EVP_PKEY_free(key);
	return ok ? 0 : -1;
}

/** @param kind 0: a session, 1: only to see the computer's key, 2: the words with the hub
 * @param want the fingerprint the other side must have; "" only for kind 1
 * @return NULL: out of memory, or no fingerprint where one is needed */
EMSCRIPTEN_KEEPALIVE pageSeal* page_seal_new(int kind, const char* want)
{
	/* without a key only its question may go out: "" must never come to mean "any" */
	if ((kind != 1) && ((strlen(want) != HUB_FINGERPRINT - 1) ||
	                    (strspn(want, "0123456789abcdef") != HUB_FINGERPRINT - 1)))
		return NULL;
	pageSeal* s = calloc(1, sizeof(pageSeal));
	if (!s)
		return NULL;
	(void)snprintf(s->want, sizeof(s->want), "%s", want);
	const hubSealCalls calls = { .user = s, .sealed = on_sealed, .plain = on_plain };
	s->tls = hub_seal_tls_new(0, KEY, CRT, may, s);
	if (s->tls)
	{
		hub_seal_tls_prefer(s->tls, SUITES);
		if (kind == 2)
			hub_seal_tls_words(s->tls);
		s->seal = kind == 1 ? hub_seal_ask(s->tls, &calls) : hub_seal_new(s->tls, &calls);
	}
	if (s->seal)
		return s;
	hub_seal_tls_free(s->tls);
	free(s);
	return NULL;
}

EMSCRIPTEN_KEEPALIVE void page_seal_free(pageSeal* s)
{
	hub_seal_free(s->seal);
	hub_seal_tls_free(s->tls);
	free(s->sealed.data);
	free(s->plain.data);
	free(s);
}

/** @return 0: go on, 1: the other side has said its end, -1: broken, or a wrong key */
EMSCRIPTEN_KEEPALIVE int page_seal_read(pageSeal* s, const uint8_t* data, size_t len)
{
	const hubSealState state = hub_seal_read(s->seal, data, len);
	return (state == HUB_SEAL_BROKEN) || s->failed ? -1 : state == HUB_SEAL_END;
}

EMSCRIPTEN_KEEPALIVE int page_seal_write(pageSeal* s, const uint8_t* data, size_t len)
{
	return s->failed ? -1 : hub_seal_write(s->seal, data, len);
}

EMSCRIPTEN_KEEPALIVE int page_seal_open(const pageSeal* s)
{
	return hub_seal_open(s->seal);
}

EMSCRIPTEN_KEEPALIVE int page_seal_refused(const pageSeal* s)
{
	return s->refused;
}

EMSCRIPTEN_KEEPALIVE const char* page_seal_key(const pageSeal* s)
{
	return hub_seal_fingerprint(s->seal);
}

/** What waits: which 0 for the other side, 1 for FreeRDP. Read it, then page_seal_took(). */
EMSCRIPTEN_KEEPALIVE const uint8_t* page_seal_data(const pageSeal* s, int which)
{
	return which ? s->plain.data : s->sealed.data;
}

EMSCRIPTEN_KEEPALIVE size_t page_seal_len(const pageSeal* s, int which)
{
	return which ? s->plain.len : s->sealed.len;
}

EMSCRIPTEN_KEEPALIVE void page_seal_took(pageSeal* s, int which)
{
	pile* p = which ? &s->plain : &s->sealed;
	p->len = 0;
}
