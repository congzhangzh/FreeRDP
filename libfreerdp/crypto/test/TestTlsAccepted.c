/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * TestTlsAccepted: a certificate accepted once is not asked about again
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
#include <stdio.h>

#include <openssl/pem.h>
#include <openssl/x509.h>

#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/string.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/freerdp.h>
#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/certificate_store.h>

#include "../certificate.h"
#include "../tls.h"

static const char host[] = "accepted.test";
static const UINT16 port = 3389;

enum
{
	DECLINE = 0,
	ONCE = 2 /* what VerifyX509Certificate returns for "accept, but don't store" */
};

typedef enum
{
	TARGET,
	GATEWAY,
	HTTP
} Kind;

typedef struct
{
	const char* what;
	BOOL restart; /* the app was closed and started again before this connection */
	Kind kind;
	size_t cert;
	int answer;
	BOOL asked;
	TlsHandshakeResult want;
} Connection;

static int s_answer = DECLINE;
static size_t s_asked = 0;

static int ask(WINPR_ATTR_UNUSED freerdp* instance, WINPR_ATTR_UNUSED const BYTE* data,
               WINPR_ATTR_UNUSED size_t length, WINPR_ATTR_UNUSED const char* hostname,
               WINPR_ATTR_UNUSED UINT16 hostport, WINPR_ATTR_UNUSED DWORD flags)
{
	s_asked++;
	return s_answer;
}

static X509* load_x509(const char* name)
{
	char* path = GetCombinedPath(TEST_SOURCE_DIR, name);
	if (!path)
		return nullptr;
	X509* x509 = nullptr;
	BIO* bio = BIO_new_file(path, "rb");
	if (bio)
		x509 = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
	BIO_free(bio);
	free(path);
	return x509;
}

static void stop(freerdp* instance)
{
	if (instance)
		freerdp_context_free(instance);
	freerdp_free(instance);
}

static freerdp* start(const char* config)
{
	freerdp* instance = freerdp_new();
	if (!instance || !freerdp_context_new(instance) ||
	    !freerdp_settings_set_string(instance->context->settings, FreeRDP_ConfigPath, config))
	{
		stop(instance);
		return nullptr;
	}
	instance->VerifyX509Certificate = ask;
	return instance;
}

/* the certificate of an earlier day, kept in the known hosts store */
static BOOL store(freerdp* instance, X509* x509)
{
	rdpCertificate* cert = freerdp_certificate_new_from_x509(x509, nullptr);
	rdpCertificateStore* known = freerdp_certificate_store_new(instance->context->settings);
	rdpCertificateData* data = cert ? freerdp_certificate_data_new(host, port, cert) : nullptr;
	const BOOL rc = known && data && freerdp_certificate_store_save_data(known, data);
	freerdp_certificate_data_free(data);
	freerdp_certificate_store_free(known);
	freerdp_certificate_free(cert);
	return rc;
}

static BOOL connection(freerdp* instance, const Connection* c, X509* x509, const char* name)
{
	rdpTls* tls = freerdp_tls_new(instance->context);
	if (!tls)
		return FALSE;
	tls->hostname = host;
	tls->port = port;
	tls->isGatewayTransport = (c->kind == GATEWAY);
	tls->isHttpRequest = (c->kind == HTTP);

	s_answer = c->answer;
	s_asked = 0;
	const TlsHandshakeResult got = freerdp_tls_adopt_certificate(tls, x509, nullptr, TRUE);
	freerdp_tls_free(tls);

	const size_t asked = c->asked ? 1 : 0;
	const BOOL ok = (got == c->want) && (s_asked == asked);
	(void)fprintf(stderr, "%s, %s: %s (got %d, want %d; asked %" PRIuz ", want %" PRIuz ")\n", name,
	              c->what, ok ? "ok" : "FAIL", got, c->want, s_asked, asked);
	return ok;
}

static BOOL run(const char* config, X509* const certs[3], BOOL changed)
{
	const char* name = changed ? "another one is stored" : "nothing is stored";
	const Connection connections[] = {
		{ "declined", FALSE, TARGET, 0, DECLINE, TRUE, TLS_HANDSHAKE_VERIFY_ERROR },
		{ "asked again, accepted once", FALSE, TARGET, 0, ONCE, TRUE, TLS_HANDSHAKE_SUCCESS },
		{ "the same one after a cut", FALSE, TARGET, 0, DECLINE, FALSE, TLS_HANDSHAKE_SUCCESS },
		{ "and after one more", FALSE, TARGET, 0, DECLINE, FALSE, TLS_HANDSHAKE_SUCCESS },
		{ "a web request shows it", FALSE, HTTP, 0, DECLINE, TRUE, TLS_HANDSHAKE_VERIFY_ERROR },
		{ "a gateway shows it", FALSE, GATEWAY, 0, DECLINE, TRUE, TLS_HANDSHAKE_VERIFY_ERROR },
		{ "the target still may", FALSE, TARGET, 0, DECLINE, FALSE, TLS_HANDSHAKE_SUCCESS },
		{ "another one", FALSE, TARGET, 1, DECLINE, TRUE, TLS_HANDSHAKE_VERIFY_ERROR },
		{ "another one, accepted once", FALSE, TARGET, 1, ONCE, TRUE, TLS_HANDSHAKE_SUCCESS },
		{ "the other one after a cut", FALSE, TARGET, 1, DECLINE, FALSE, TLS_HANDSHAKE_SUCCESS },
		{ "started anew", TRUE, TARGET, 1, DECLINE, TRUE, TLS_HANDSHAKE_VERIFY_ERROR },
	};

	BOOL rc = FALSE;
	freerdp* instance = start(config);
	if (!instance || (changed && !store(instance, certs[2])))
		goto fail;

	rc = TRUE;
	for (size_t x = 0; x < ARRAYSIZE(connections); x++)
	{
		const Connection* c = &connections[x];
		if (c->restart)
		{
			stop(instance);
			instance = start(config);
			if (!instance)
				return FALSE;
		}
		if (!connection(instance, c, certs[c->cert], name))
			rc = FALSE;
	}

fail:
	stop(instance);
	return rc;
}

int TestTlsAccepted(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = -1;
	char* config = nullptr;
	X509* certs[3] = { load_x509("rsa_pkcs1_sha256_cert.pem"),
		               load_x509("rsa_pkcs1_sha384_cert.pem"),
		               load_x509("rsa_pkcs1_sha512_cert.pem") };
	if (!certs[0] || !certs[1] || !certs[2])
	{
		(void)fprintf(stderr, "no test certificates\n");
		goto fail;
	}

	{
		char* tmp = GetKnownPath(KNOWN_PATH_TEMP);
		char name[64] = { 0 };
		(void)_snprintf(name, sizeof(name), "TestTlsAccepted-%" PRIu32 "-%" PRIu64,
		                GetCurrentProcessId(), GetTickCount64());
		config = tmp ? GetCombinedPath(tmp, name) : nullptr;
		free(tmp);
	}
	if (!config || !winpr_PathMakePath(config, nullptr))
		goto fail;

	/* nothing stored first: the second run leaves a certificate in the store */
	rc = run(config, certs, FALSE) ? 0 : -1;
	if (!run(config, certs, TRUE))
		rc = -1;

fail:
	if (config)
		(void)winpr_RemoveDirectory_RecursiveA(config);
	free(config);
	for (size_t x = 0; x < ARRAYSIZE(certs); x++)
		X509_free(certs[x]);
	return rc;
}
