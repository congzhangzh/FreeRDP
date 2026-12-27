/* The browsers' certificates only looked at (wtcerts_look, wtcerts.h): a server that waits without
 * a desktop shows what is there and changes nothing in the user's folder. */

#include <stdio.h>
#include <string.h>

#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/string.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include "../wtcerts.h"

#define DAY (24LL * 3600)
#define NAMES 8192

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			goto fail;                                                       \
		}                                                                    \
	} while (0)

/* every name in the folder with its size and time; empty without a folder */
static void listing(const char* dir, char out[NAMES])
{
	WIN32_FIND_DATAA fd = WINPR_C_ARRAY_INIT;
	size_t used = 0;
	out[0] = '\0';
	char* pattern = GetCombinedPath(dir, "*");
	HANDLE h = pattern ? FindFirstFileA(pattern, &fd) : INVALID_HANDLE_VALUE;
	free(pattern);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		const int n = _snprintf(&out[used], NAMES - used, "%s %" PRIu32 " %" PRIu32 "\n",
		                        fd.cFileName, fd.nFileSizeLow, fd.ftLastWriteTime.dwLowDateTime);
		if ((n < 0) || ((size_t)n >= NAMES - used))
			break;
		used += (size_t)n;
	} while (FindNextFileA(h, &fd));
	FindClose(h);
}

int TestWtCertsLook(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	int rc = -1;
	static char before[NAMES];
	static char after[NAMES];
	static wtCertChain a;
	static wtCertChain b;
	char* tmp = GetKnownPath(KNOWN_PATH_TEMP);
	char* dir = tmp ? GetCombinedPathV(tmp, "TestWtCertsLook-%" PRIu32 "-%" PRIu64,
	                                   GetCurrentProcessId(), winpr_GetTickCount64NS())
	                : nullptr;
	const INT64 t0 = 1800000000; /* 2027-01-15 */
	CHECK(dir);

	/* no folder: none is made */
	CHECK(!wtcerts_look(dir, t0, &b));
	CHECK(b.n == 0);
	CHECK(!winpr_PathFileExists(dir));
	CHECK(!wtcerts_look(nullptr, t0, &b));

	/* the same certificates as the server's own look */
	CHECK(wtcerts_ensure(dir, t0, &a));
	listing(dir, before);
	CHECK(strstr(before, WTCERTS_HASHES_FILE));
	CHECK(wtcerts_look(dir, t0 + 3600, &b));
	CHECK(b.n == a.n);
	CHECK(memcmp(wtcerts_current(&b, t0 + 3600)->hash, a.c[0].hash, sizeof(a.c[0].hash)) == 0);

	/* the first has ended: it is not shown, its file stays, no new one is added */
	CHECK(wtcerts_look(dir, t0 + 13 * DAY, &b));
	CHECK(b.n == a.n - 1);
	CHECK(memcmp(b.c[0].hash, a.c[1].hash, sizeof(b.c[0].hash)) == 0);

	/* all have ended: none to show, nothing is made */
	CHECK(!wtcerts_look(dir, t0 + 730 * DAY, &b));
	CHECK(b.n == 0);
	listing(dir, after);
	CHECK(strcmp(before, after) == 0);
	rc = 0;
fail:
	wtcerts_free(&a);
	wtcerts_free(&b);
	if (dir && winpr_PathFileExists(dir))
		(void)winpr_RemoveDirectory_RecursiveA(dir);
	free(dir);
	free(tmp);
	return rc;
}
