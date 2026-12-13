/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * TestTlsPin: a pinned fingerprint beats the known hosts store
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
#include <string.h>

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

static const char host[] = "pin.test";
static const UINT16 port = 3389;
static const char wrongPin[] =
    "sha256:0000000000000000000000000000000000000000000000000000000000000000";

typedef struct
{
	const char* what;
	BOOL stored;      /* the certificate was kept on first use (/cert:tofu) earlier */
	BOOL gateway;     /* the connection is a gateway's, not the target's */
	BOOL ignore;      /* /cert:ignore */
	const char* pins; /* /cert:fingerprint, nullptr: none; "@": the certificate's own */
	TlsHandshakeResult want;
} PinCase;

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

/* one connection in a fresh client context whose configuration lives in <config> */
static BOOL run_case(const PinCase* c, X509* x509, const char* config)
{
	BOOL ok = FALSE;
	rdpTls* tls = nullptr;
	rdpCertificate* cert = nullptr;
	rdpCertificateData* data = nullptr;
	char* ownPin = nullptr;

	freerdp* instance = freerdp_new();
	if (!instance || !freerdp_context_new(instance))
		goto fail;

	rdpSettings* settings = instance->context->settings;
	if (!freerdp_settings_set_string(settings, FreeRDP_ConfigPath, config) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_AutoDenyCertificate, TRUE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_IgnoreCertificate, c->ignore))
		goto fail;

	cert = freerdp_certificate_new_from_x509(x509, nullptr);
	if (!cert)
		goto fail;

	const char* pins = c->pins;
	if (pins && (strcmp(pins, "@") == 0))
	{
		char* fp = freerdp_certificate_get_fingerprint_by_hash_ex(cert, "sha256", FALSE);
		if (!fp)
			goto fail;
		size_t len = 0;
		winpr_asprintf(&ownPin, &len, "%s,sha256:%s", wrongPin, fp);
		free(fp);
		if (!ownPin)
			goto fail;
		pins = ownPin;
	}
	if (!freerdp_settings_set_string(settings, FreeRDP_CertificateAcceptedFingerprints, pins))
		goto fail;

	tls = freerdp_tls_new(instance->context);
	if (!tls)
		goto fail;
	tls->hostname = host;
	tls->port = port;
	tls->isGatewayTransport = c->gateway;

	if (c->stored)
	{
		rdpCertificateStore* store = freerdp_certificate_store_new(settings);
		data = freerdp_certificate_data_new(host, port, cert);
		const BOOL saved = store && data && freerdp_certificate_store_save_data(store, data);
		freerdp_certificate_store_free(store);
		if (!saved)
		{
			(void)fprintf(stderr, "%s: could not store the certificate\n", c->what);
			goto fail;
		}
	}

	const TlsHandshakeResult got = freerdp_tls_adopt_certificate(tls, x509, nullptr, TRUE);
	ok = (got == c->want);
	(void)fprintf(stderr, "%s: %s (got %d, want %d)\n", c->what, ok ? "ok" : "FAIL", got, c->want);

	/* the next case starts with nothing stored */
	if (c->stored)
	{
		rdpCertificateStore* store = freerdp_certificate_store_new(settings);
		if (!store || !freerdp_certificate_store_remove_data(store, data))
			ok = FALSE;
		freerdp_certificate_store_free(store);
	}

fail:
	free(ownPin);
	freerdp_certificate_data_free(data);
	freerdp_certificate_free(cert);
	freerdp_tls_free(tls);
	if (instance)
		freerdp_context_free(instance);
	freerdp_free(instance);
	return ok;
}

/* A certificate kept on first use (/cert:tofu) was accepted from the known hosts store before
 * the pin was looked at, so /cert:deny,fingerprint:<another> still connected to that server.
 * A pin now names the only certificates the target may show; a gateway keeps the pin as one
 * more accepted certificate. */
int TestTlsPin(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	const PinCase cases[] = {
		{ "stored, a pin that names another certificate", TRUE, FALSE, FALSE, wrongPin,
		  TLS_HANDSHAKE_VERIFY_ERROR },
		{ "nothing stored, a pin that names another certificate", FALSE, FALSE, FALSE, wrongPin,
		  TLS_HANDSHAKE_VERIFY_ERROR },
		{ "/cert:ignore, a pin that names another certificate", FALSE, FALSE, TRUE, wrongPin,
		  TLS_HANDSHAKE_VERIFY_ERROR },
		{ "nothing stored, a pin list that names it", FALSE, FALSE, FALSE, "@",
		  TLS_HANDSHAKE_SUCCESS },
		{ "stored, a pin list that names it", TRUE, FALSE, FALSE, "@", TLS_HANDSHAKE_SUCCESS },
		{ "stored, no pin (tofu as before)", TRUE, FALSE, FALSE, nullptr, TLS_HANDSHAKE_SUCCESS },
		{ "nothing stored, no pin, deny", FALSE, FALSE, FALSE, nullptr,
		  TLS_HANDSHAKE_VERIFY_ERROR },
		{ "gateway, stored, a pin for another certificate (as before)", TRUE, TRUE, FALSE, wrongPin,
		  TLS_HANDSHAKE_SUCCESS },
	};

	int rc = -1;
	char* config = nullptr;
	X509* x509 = load_x509("rsa_pkcs1_sha256_cert.pem");
	if (!x509)
	{
		(void)fprintf(stderr, "no test certificate\n");
		goto fail;
	}

	{
		char* tmp = GetKnownPath(KNOWN_PATH_TEMP);
		char name[64] = { 0 };
		(void)_snprintf(name, sizeof(name), "TestTlsPin-%" PRIu32 "-%" PRIu64,
		                GetCurrentProcessId(), GetTickCount64());
		config = tmp ? GetCombinedPath(tmp, name) : nullptr;
		free(tmp);
	}
	if (!config || !winpr_PathMakePath(config, nullptr))
		goto fail;

	rc = 0;
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		if (!run_case(&cases[x], x509, config))
			rc = -1;
	}

fail:
	if (config)
		(void)winpr_RemoveDirectory_RecursiveA(config);
	free(config);
	X509_free(x509);
	return rc;
}
