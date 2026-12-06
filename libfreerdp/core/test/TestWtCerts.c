/* The browsers' certificates for WebTransport, a year ahead (libfreerdp/core/wtcerts.c): what a
 * page pins stays right across restarts; the chain renews itself; files only the server's user
 * reads; a file that is not ours is never used. All on a clock the test sets. */
#include <stdio.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#include <openssl/pem.h>
#include <openssl/x509v3.h>

#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/sysinfo.h>

#include "../wtcerts.h"

#define DAY (24LL * 3600)
#define CHECK(x)                                                                  \
	do                                                                            \
	{                                                                             \
		if (!(x))                                                                 \
		{                                                                         \
			(void)fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #x); \
			goto fail;                                                            \
		}                                                                         \
	} while (0)

static size_t count_files(const char* dir, const char* pattern)
{
	char* p = GetCombinedPath(dir, pattern);
	WIN32_FIND_DATAA fd = { 0 };
	HANDLE h = p ? FindFirstFileA(p, &fd) : INVALID_HANDLE_VALUE;
	free(p);
	size_t n = 0;
	if (h == INVALID_HANDLE_VALUE)
		return 0;
	do
		n++;
	while (FindNextFileA(h, &fd));
	FindClose(h);
	return n;
}

static void remove_all(const char* dir)
{
	char* p = GetCombinedPath(dir, "*");
	WIN32_FIND_DATAA fd = { 0 };
	HANDLE h = p ? FindFirstFileA(p, &fd) : INVALID_HANDLE_VALUE;
	free(p);
	if (h != INVALID_HANDLE_VALUE)
	{
		do
		{
			if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, ".."))
			{
				char* f = GetCombinedPath(dir, fd.cFileName);
				if (f)
					(void)winpr_DeleteFile(f);
				free(f);
			}
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}
	(void)winpr_RemoveDirectory(dir);
}

static BOOL has_hash(const wtCertChain* chain, const BYTE* hash)
{
	for (size_t x = 0; x < chain->n; x++)
		if (memcmp(chain->c[x].hash, hash, 32) == 0)
			return TRUE;
	return FALSE;
}

int TestWtCerts(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	int rc = -1;
	wtCertChain a = { 0 };
	wtCertChain b = { 0 };
	char* tmp = GetKnownPath(KNOWN_PATH_TEMP);
	char* dir = tmp ? GetCombinedPathV(tmp, "TestWtCerts-%" PRIu32 "-%" PRIu64,
	                                   GetCurrentProcessId(), winpr_GetTickCount64NS())
	                : nullptr;
	CHECK(dir);
	const INT64 t0 = 1800000000; /* 2027-01-15 */

	/* a new folder: a year ahead, the current one valid now, each 13 days, steps of 12 */
	CHECK(wtcerts_ensure(dir, t0, &a));
	CHECK(a.n >= 31 && a.n <= WTCERTS_MAX);
	CHECK(a.c[a.n - 1].notAfter >= t0 + WTCERTS_AHEAD_S);
	CHECK(count_files(dir, "wt-*.pem") == a.n);
	CHECK(count_files(dir, WTCERTS_HASHES_FILE) == 1);
	for (size_t x = 0; x < a.n; x++)
	{
		CHECK(a.c[x].notAfter - a.c[x].notBefore == WTCERTS_VALID_S);
		CHECK((x == 0) || (a.c[x].notBefore - a.c[x - 1].notBefore == WTCERTS_STEP_S));
		CHECK(EVP_PKEY_is_a(a.c[x].key, "EC"));
		CHECK(X509_get_ext_by_NID(a.c[x].cert, NID_subject_alt_name, -1) >= 0); /* Chrome */
	}
	const wtCert* cur = wtcerts_current(&a, t0);
	CHECK(cur && (cur == &a.c[0]));
#if !defined(_WIN32)
	{
		struct stat st = { 0 };
		CHECK(stat(dir, &st) == 0 && ((st.st_mode & 0777) == 0700));
		char* f = GetCombinedPathV(dir, "wt-%" PRId64 ".pem", a.c[0].notBefore);
		CHECK(f && (stat(f, &st) == 0) && ((st.st_mode & 0777) == 0600));
		free(f);
	}
#endif

	/* a restart an hour later: the very same list */
	CHECK(wtcerts_ensure(dir, t0 + 3600, &b));
	CHECK(b.n == a.n);
	for (size_t x = 0; x < a.n; x++)
		CHECK(memcmp(a.c[x].hash, b.c[x].hash, 32) == 0);

	/* day 12.5: the second one is newest valid; day 13: the first ended, its file is gone, one
	 * more at the end; every hash a page saved at t0 but the first still in the list */
	cur = wtcerts_current(&b, t0 + 12 * DAY + DAY / 2);
	CHECK(cur && (memcmp(cur->hash, a.c[1].hash, 32) == 0));
	CHECK(wtcerts_ensure(dir, t0 + 13 * DAY, &b));
	CHECK(!has_hash(&b, a.c[0].hash));
	for (size_t x = 1; x < a.n; x++)
		CHECK(has_hash(&b, a.c[x].hash));
	CHECK(b.c[b.n - 1].notAfter >= t0 + 13 * DAY + WTCERTS_AHEAD_S);
	CHECK(count_files(dir, "wt-*.pem") == b.n);

	/* a file that is not ours (a certificate with no key) is left alone and not used */
	{
		char* f = GetCombinedPath(dir, "wt-1.pem");
		BIO* bio = BIO_new(BIO_s_mem());
		char* pem = nullptr;
		CHECK(f && bio && PEM_write_bio_X509(bio, a.c[0].cert));
		const long len = BIO_get_mem_data(bio, &pem);
		FILE* fp = winpr_fopen(f, "wb");
		const BOOL written = fp && (len > 0) && (fwrite(pem, 1, (size_t)len, fp) == (size_t)len);
		if (fp)
			(void)fclose(fp);
		BIO_free(bio);
		CHECK(written);
		const size_t before = b.n;
		CHECK(wtcerts_ensure(dir, t0 + 13 * DAY, &b));
		CHECK(b.n == before);
		CHECK(winpr_PathFileExists(f));
		(void)winpr_DeleteFile(f);
		free(f);
	}

	/* the server off for two years: all ended, a new year from now */
	CHECK(wtcerts_ensure(dir, t0 + 730 * DAY, &b));
	CHECK(b.c[0].notBefore <= t0 + 730 * DAY && wtcerts_current(&b, t0 + 730 * DAY));
	CHECK(count_files(dir, "wt-*.pem") == b.n);

	/* a hole at now (a file removed by hand): one from now fills it */
	{
		const INT64 now = b.c[1].notBefore + DAY; /* inside the second's life, after the first's */
		char* f = GetCombinedPathV(dir, "wt-%" PRId64 ".pem", b.c[1].notBefore);
		CHECK(f && winpr_DeleteFile(f));
		free(f);
		CHECK(wtcerts_ensure(dir, now, &b));
		CHECK(wtcerts_current(&b, now));
	}

	/* no folder possible: refused, nothing half done */
	CHECK(!wtcerts_ensure("", t0, &b) && (b.n == 0));
	rc = 0;
fail:
	wtcerts_free(&a);
	wtcerts_free(&b);
	if (dir)
		remove_all(dir);
	free(dir);
	free(tmp);
	return rc;
}
