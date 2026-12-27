/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * WebTransport: the browsers' certificates, kept a year ahead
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

#ifndef FREERDP_LIB_CORE_WTCERTS_H
#define FREERDP_LIB_CORE_WTCERTS_H

#include <time.h>

#include <openssl/evp.h>
#include <openssl/x509.h>

#include <winpr/wtypes.h>
#include <freerdp/api.h>

/* A browser takes a self-signed certificate for WebTransport only by its SHA-256, and only one
 * valid for at most 14 days. A page that pinned one hash would need a new one every 12 days and
 * at every server start. So the server keeps a chain: certificates of 13 days, each starting 12
 * days after the one before, a year ahead, in a folder of its own (0700) beside its certificate,
 * one file each with its key (0600). The page pins the whole list; a restart reuses the files;
 * every check drops the expired ones and adds at the end, so the list always covers a year. */

#define WTCERTS_VALID_S (13LL * 24 * 3600)  /* each certificate's life (browsers: at most 14 d) */
#define WTCERTS_STEP_S (12LL * 24 * 3600)   /* the next one starts a day before this one ends */
#define WTCERTS_AHEAD_S (365LL * 24 * 3600) /* how far ahead the chain reaches */
#define WTCERTS_MAX 40                      /* 365 / 12 + the current one, and room */
#define WTCERTS_SAN "DNS:freerdp-webtransport.invalid"
#define WTCERTS_HASHES_FILE "hashes.json" /* the list, for tools (the kit's doctor) */

typedef struct
{
	X509* cert;
	EVP_PKEY* key;
	INT64 notBefore; /* seconds since 1970, UTC */
	INT64 notAfter;
	BYTE hash[32]; /* SHA-256 of the certificate (DER): what the page pins */
} wtCert;

typedef struct
{
	wtCert c[WTCERTS_MAX]; /* by notBefore, oldest first */
	size_t n;
} wtCertChain;

#ifdef __cplusplus
extern "C"
{
#endif

	/** A new certificate and key: ECDSA P-256, valid from notBefore for WTCERTS_VALID_S, the
	 * fixed SAN (Chrome refuses one without extensions; no name is checked for a pinned one). */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL wtcerts_make(INT64 notBefore, X509** cert,
	                                                     EVP_PKEY** key);

	/** Loads the chain from dir (made 0700 when missing), deletes the expired files, adds
	 * certificates until it reaches now + WTCERTS_AHEAD_S, and writes WTCERTS_HASHES_FILE when
	 * the list changed. A file that is not one of ours (no key, another key type, a life over 14
	 * days) is left alone and not used. chain is emptied first; free it with wtcerts_free. */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL wtcerts_ensure(const char* dir, INT64 now,
	                                                       wtCertChain* chain);

	/** The same, only read: no folder, file or list is made, written or deleted. The chain has what
	 * the folder has and has not ended; FALSE when none of it is valid now. */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL wtcerts_look(const char* dir, INT64 now,
	                                                     wtCertChain* chain);

	/** The certificate to show now: the newest one already valid; nullptr when none is. */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL const wtCert* wtcerts_current(const wtCertChain* chain,
	                                                                 INT64 now);

	FREERDP_LOCAL void wtcerts_free(wtCertChain* chain);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_CORE_WTCERTS_H */
