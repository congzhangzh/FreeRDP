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

#include <freerdp/config.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509v3.h>

#include <winpr/assert.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/thread.h>
#include <winpr/string.h>
#include <winpr/synch.h>

#include <freerdp/log.h>
#include <freerdp/webtransport.h>

#include "wtcerts.h"

#define TAG FREERDP_TAG("core.quic")

#define WTCERTS_PATTERN "wt-*.pem"
#define WTCERTS_MAX_LIFE_S (14LL * 24 * 3600) /* what a browser takes */

/* seconds since 1970 (UTC) of an ASN1_TIME */
static BOOL wtcerts_time(const ASN1_TIME* t, INT64* out)
{
	ASN1_TIME* epoch = ASN1_TIME_set(nullptr, 0);
	int days = 0;
	int secs = 0;
	const BOOL ok = epoch && t && (ASN1_TIME_diff(&days, &secs, epoch, t) == 1);
	ASN1_TIME_free(epoch);
	if (ok)
		*out = (INT64)days * 86400 + secs;
	return ok;
}

static BOOL wtcerts_fill(wtCert* c)
{
	unsigned int len = 0;
	return wtcerts_time(X509_get0_notBefore(c->cert), &c->notBefore) &&
	       wtcerts_time(X509_get0_notAfter(c->cert), &c->notAfter) &&
	       (X509_digest(c->cert, EVP_sha256(), c->hash, &len) == 1) && (len == sizeof(c->hash));
}

static void wtcerts_clear(wtCert* c)
{
	X509_free(c->cert);
	EVP_PKEY_free(c->key);
	memset(c, 0, sizeof(*c));
}

void wtcerts_free(wtCertChain* chain)
{
	if (!chain)
		return;
	for (size_t x = 0; x < chain->n; x++)
		wtcerts_clear(&chain->c[x]);
	chain->n = 0;
}

static BOOL wtcerts_san(X509* x)
{
	X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, WTCERTS_SAN);
	const BOOL ok = ext && (X509_add_ext(x, ext, -1) == 1);
	X509_EXTENSION_free(ext);
	return ok;
}

BOOL wtcerts_make(INT64 notBefore, X509** cert, EVP_PKEY** key)
{
	WINPR_ASSERT(cert);
	WINPR_ASSERT(key);
	UINT64 serial = 0;
	EVP_PKEY* k = EVP_EC_gen("P-256");
	X509* x = X509_new();
	X509_NAME* name = x ? X509_get_subject_name(x) : nullptr;
	const BOOL ok = k && x && name && (RAND_bytes((BYTE*)&serial, sizeof(serial)) == 1) &&
	                (X509_set_version(x, 2) == 1) &&
	                (ASN1_INTEGER_set_uint64(X509_get_serialNumber(x), serial >> 1) == 1) &&
	                ASN1_TIME_set(X509_getm_notBefore(x), (time_t)notBefore) &&
	                ASN1_TIME_set(X509_getm_notAfter(x), (time_t)(notBefore + WTCERTS_VALID_S)) &&
	                (X509_set_pubkey(x, k) == 1) &&
	                (X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
	                                            (const unsigned char*)"FreeRDP WebTransport", -1,
	                                            -1, 0) == 1) &&
	                (X509_set_issuer_name(x, name) == 1) && wtcerts_san(x) &&
	                (X509_sign(x, k, EVP_sha256()) > 0);
	if (!ok)
	{
		X509_free(x);
		EVP_PKEY_free(k);
		return FALSE;
	}
	*cert = x;
	*key = k;
	return TRUE;
}

/* one of ours: our key with it, ECDSA, a life a browser takes */
static BOOL wtcerts_load(const char* path, wtCert* c)
{
	BIO* bio = BIO_new_file(path, "rb");
	if (!bio)
		return FALSE;
	c->key = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
	c->cert = c->key ? PEM_read_bio_X509(bio, nullptr, nullptr, nullptr) : nullptr;
	BIO_free(bio);
	if (!c->cert || !c->key || (X509_check_private_key(c->cert, c->key) != 1) ||
	    !EVP_PKEY_is_a(c->key, "EC") || !wtcerts_fill(c) || (c->notAfter <= c->notBefore) ||
	    (c->notAfter - c->notBefore > WTCERTS_MAX_LIFE_S))
	{
		wtcerts_clear(c);
		return FALSE;
	}
	return TRUE;
}

/* the whole content to a new file only the server's user reads, then renamed into place */
static BOOL wtcerts_write_file(const char* dir, const char* name, const char* data, size_t len)
{
	char* path = GetCombinedPath(dir, name);
	char* tmp = GetCombinedPathV(dir, ".%s.%" PRIu32 ".tmp", name, GetCurrentProcessId());
	BOOL ok = FALSE;
	if (path && tmp)
	{
		(void)winpr_DeleteFile(tmp);
#if defined(_WIN32)
		FILE* fp = winpr_fopen(tmp, "wb"); /* the profile's folder: the user's own ACL */
#else
		const int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		FILE* fp = (fd >= 0) ? fdopen(fd, "wb") : nullptr;
		if (!fp && (fd >= 0))
			close(fd);
#endif
		if (fp)
		{
			ok = (fwrite(data, 1, len, fp) == len);
			if (fclose(fp) != 0)
				ok = FALSE;
			ok = ok && winpr_MoveFileEx(tmp, path, MOVEFILE_REPLACE_EXISTING);
			if (!ok)
				(void)winpr_DeleteFile(tmp);
		}
	}
	free(path);
	free(tmp);
	return ok;
}

static BOOL wtcerts_save(const char* dir, const wtCert* c)
{
	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "wt-%" PRId64 ".pem", c->notBefore);
	BIO* bio = BIO_new(BIO_s_mem());
	char* data = nullptr;
	BOOL ok = bio &&
	          (PEM_write_bio_PrivateKey(bio, c->key, nullptr, nullptr, 0, nullptr, nullptr) == 1) &&
	          (PEM_write_bio_X509(bio, c->cert) == 1);
	const long len = ok ? BIO_get_mem_data(bio, &data) : 0;
	ok = ok && (len > 0) && wtcerts_write_file(dir, name, data, (size_t)len);
	BIO_free(bio);
	return ok;
}

/* hashes.json: the list in order, each with its life, for tools; no key, nothing secret */
static BOOL wtcerts_save_list(const char* dir, const wtCertChain* chain)
{
	const size_t size = 64 + chain->n * 140;
	char* s = calloc(1, size);
	if (!s)
		return FALSE;
	size_t at =
	    (size_t)_snprintf(s, size, "{\"version\": 1, \"validUntil\": %" PRId64 ", \"hashes\": [",
	                      chain->n ? chain->c[chain->n - 1].notAfter : 0);
	for (size_t x = 0; (x < chain->n) && (at < size); x++)
	{
		char hex[65] = WINPR_C_ARRAY_INIT;
		for (size_t y = 0; y < sizeof(chain->c[x].hash); y++)
			(void)_snprintf(&hex[2 * y], 3, "%02x", chain->c[x].hash[y]);
		at += (size_t)_snprintf(&s[at], size - at,
		                        "%s\n  {\"sha256\": \"%s\", \"notBefore\": %" PRId64
		                        ", \"notAfter\": %" PRId64 "}",
		                        x ? "," : "", hex, chain->c[x].notBefore, chain->c[x].notAfter);
	}
	if (at < size)
		at += (size_t)_snprintf(&s[at], size - at, "\n]}\n");
	const BOOL ok = (at < size) && wtcerts_write_file(dir, WTCERTS_HASHES_FILE, s, at);
	free(s);
	return ok;
}

static int wtcerts_order(const void* a, const void* b)
{
	const INT64 x = ((const wtCert*)a)->notBefore;
	const INT64 y = ((const wtCert*)b)->notBefore;
	return (x > y) - (x < y);
}

static BOOL wtcerts_folder(const char* dir)
{
	if (!winpr_PathFileExists(dir) && !winpr_PathMakePath(dir, nullptr))
		return FALSE;
#if !defined(_WIN32)
	if (chmod(dir, 0700) != 0)
		WLog_WARN(TAG, "WebTransport certificates: %s cannot be made private (%s)", dir,
		          strerror(errno));
#endif
	return TRUE;
}

/* one renewal at a time in a process: the QUIC listener and the server telling its clients
 * may look at once, and their temporary files have the process's id in their names */
static INIT_ONCE wtcertsOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION wtcertsLock;

static BOOL CALLBACK wtcerts_once(WINPR_ATTR_UNUSED PINIT_ONCE once, WINPR_ATTR_UNUSED PVOID param,
                                  WINPR_ATTR_UNUSED PVOID* context)
{
	return InitializeCriticalSectionAndSpinCount(&wtcertsLock, 4000);
}

static BOOL wtcerts_ensure_locked(const char* dir, INT64 now, wtCertChain* chain);
static BOOL wtcerts_read(const char* dir, INT64 now, BOOL drop, wtCertChain* chain);

BOOL wtcerts_look(const char* dir, INT64 now, wtCertChain* chain)
{
	WINPR_ASSERT(chain);
	wtcerts_free(chain);
	if (!dir || !*dir || !InitOnceExecuteOnce(&wtcertsOnce, wtcerts_once, nullptr, nullptr))
		return FALSE;
	EnterCriticalSection(&wtcertsLock);
	(void)wtcerts_read(dir, now, FALSE, chain);
	LeaveCriticalSection(&wtcertsLock);
	return wtcerts_current(chain, now) != nullptr;
}

BOOL wtcerts_ensure(const char* dir, INT64 now, wtCertChain* chain)
{
	WINPR_ASSERT(chain);
	wtcerts_free(chain);
	if (!InitOnceExecuteOnce(&wtcertsOnce, wtcerts_once, nullptr, nullptr))
		return FALSE;
	EnterCriticalSection(&wtcertsLock);
	const BOOL ok = wtcerts_ensure_locked(dir, now, chain);
	LeaveCriticalSection(&wtcertsLock);
	return ok;
}

size_t freerdp_webtransport_hashes(const char* dir, BYTE (*hashes)[32], size_t max)
{
	if (!hashes || (max == 0))
		return 0;
	wtCertChain* chain = calloc(1, sizeof(*chain));
	size_t n = 0;
	if (chain && wtcerts_ensure(dir, (INT64)time(nullptr), chain))
	{
		for (; (n < chain->n) && (n < max); n++)
			memcpy(hashes[n], chain->c[n].hash, sizeof(hashes[n]));
	}
	wtcerts_free(chain);
	free(chain);
	return n;
}

/* the folder's certificates that have not ended, by their start; drop: the files of those that have
 * are deleted. TRUE when there was one that has ended */
static BOOL wtcerts_read(const char* dir, INT64 now, BOOL drop, wtCertChain* chain)
{
	BOOL ended = FALSE;
	char* pattern = GetCombinedPath(dir, WTCERTS_PATTERN);
	WIN32_FIND_DATAA fd = WINPR_C_ARRAY_INIT;
	HANDLE h = pattern ? FindFirstFileA(pattern, &fd) : INVALID_HANDLE_VALUE;
	free(pattern);
	if (h != INVALID_HANDLE_VALUE)
	{
		do
		{
			char* path = GetCombinedPath(dir, fd.cFileName);
			wtCert c = WINPR_C_ARRAY_INIT;
			if (!path)
				continue;
			if (!wtcerts_load(path, &c))
				WLog_WARN(TAG, "WebTransport certificates: %s is not one of ours, not used", path);
			else if (c.notAfter <= now)
			{
				ended = TRUE; /* no page needs it any more */
				if (drop && !winpr_DeleteFile(path))
					WLog_WARN(TAG, "WebTransport certificates: %s ended but stays", path);
				wtcerts_clear(&c);
			}
			else if (chain->n < WTCERTS_MAX)
				chain->c[chain->n++] = c;
			else
				wtcerts_clear(&c);
			free(path);
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}
	qsort(chain->c, chain->n, sizeof(chain->c[0]), wtcerts_order);
	return ended;
}

static BOOL wtcerts_ensure_locked(const char* dir, INT64 now, wtCertChain* chain)
{
	if (!dir || !*dir || !wtcerts_folder(dir))
		return FALSE;

	BOOL changed = wtcerts_read(dir, now, TRUE, chain);

	/* a year ahead: the next starts a day before the last ends; none left, one from now */
	while ((chain->n < WTCERTS_MAX) &&
	       ((chain->n == 0) || (chain->c[chain->n - 1].notAfter < now + WTCERTS_AHEAD_S)))
	{
		wtCert* c = &chain->c[chain->n];
		const INT64 from = chain->n ? chain->c[chain->n - 1].notBefore + WTCERTS_STEP_S : now - 60;
		if (!wtcerts_make(from, &c->cert, &c->key) || !wtcerts_fill(c) || !wtcerts_save(dir, c))
		{
			wtcerts_clear(c);
			WLog_ERR(TAG, "WebTransport certificates: cannot write in %s", dir);
			break;
		}
		chain->n++;
		changed = TRUE;
	}

	/* a hole at now (a file removed by hand): one from now, so a browser always has one */
	if (!wtcerts_current(chain, now) && (chain->n < WTCERTS_MAX))
	{
		wtCert* c = &chain->c[chain->n];
		if (wtcerts_make(now - 60, &c->cert, &c->key) && wtcerts_fill(c) && wtcerts_save(dir, c))
		{
			chain->n++;
			changed = TRUE;
			qsort(chain->c, chain->n, sizeof(chain->c[0]), wtcerts_order);
		}
		else
			wtcerts_clear(c);
	}

	char* list = GetCombinedPath(dir, WTCERTS_HASHES_FILE);
	const BOOL listed = list && winpr_PathFileExists(list);
	free(list);
	if ((changed || !listed) && !wtcerts_save_list(dir, chain))
		WLog_WARN(TAG, "WebTransport certificates: cannot write %s in %s", WTCERTS_HASHES_FILE,
		          dir);
	return wtcerts_current(chain, now) != nullptr;
}

const wtCert* wtcerts_current(const wtCertChain* chain, INT64 now)
{
	if (!chain)
		return nullptr;
	const wtCert* best = nullptr;
	for (size_t x = 0; x < chain->n; x++)
	{
		const wtCert* c = &chain->c[x];
		if ((c->notBefore <= now) && (now < c->notAfter) &&
		    (!best || (c->notBefore > best->notBefore)))
			best = c;
	}
	return best;
}
