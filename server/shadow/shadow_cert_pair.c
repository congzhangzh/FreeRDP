/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The server's TLS certificate and its key: made together, used only when they belong together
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/crypto.h>
#include <winpr/debug.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/string.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if !defined(__sun)
#include <sys/file.h>
#endif
#endif

#include "shadow_cert_files.h"
#include "shadow_cert_pair.h"

#define PEM_MAX (1024 * 1024) /* a certificate with its whole chain is far below */
#define RETRY_MS 100

typedef enum
{
	PLACE_DONE = 0,
	PLACE_TAKEN, /* a file is there: left as it is */
	PLACE_FAILED
} PLACE_RESULT;

static void why_errno(SHADOW_CERT_PAIR* pair, int err)
{
	if (!winpr_strerror(err, pair->why, sizeof(pair->why)))
		pair->why[0] = '\0';
}

/* "missing" only when the system says that no such file is there: one that can't be looked at
 * counts as there, so it is never taken for a first start */
WINPR_ATTR_NODISCARD
static BOOL is_missing(const char* path)
{
#if defined(_WIN32)
	if (winpr_PathFileExists(path))
		return FALSE;
	const DWORD err = GetLastError();
	return (err == ERROR_FILE_NOT_FOUND) || (err == ERROR_PATH_NOT_FOUND);
#else
	struct stat st = WINPR_C_ARRAY_INIT;
	return (lstat(path, &st) != 0) && (errno == ENOENT);
#endif
}

/* the whole file as a string, nullptr with errno's word in pair->why */
WINPR_ATTR_NODISCARD
static char* read_text(const char* path, SHADOW_CERT_PAIR* pair)
{
	errno = 0;
	FILE* fp = winpr_fopen(path, "rb");
	if (!fp)
	{
		why_errno(pair, errno ? errno : EACCES);
		return nullptr;
	}

	char* text = calloc(1, PEM_MAX + 1);
	if (text)
	{
		(void)fread(text, 1, PEM_MAX, fp);
		if (ferror(fp))
		{
			why_errno(pair, errno ? errno : EIO); /* a folder: EISDIR */
			free(text);
			text = nullptr;
		}
	}
	else
		why_errno(pair, ENOMEM);
	(void)fclose(fp);
	return text;
}

static void check_files(const char* crt, const char* key, SHADOW_CERT_PAIR* pair)
{
	char* crtText = nullptr;
	char* keyText = nullptr;
	rdpCertificate* cert = nullptr;
	rdpPrivateKey* priv = nullptr;
	const BOOL noCrt = is_missing(crt);
	const BOOL noKey = is_missing(key);

	pair->why[0] = '\0';
	if (noCrt || noKey)
	{
		pair->code = !noKey   ? SHADOW_CERT_PAIR_NO_CRT
		             : !noCrt ? SHADOW_CERT_PAIR_NO_KEY
		                      : SHADOW_CERT_PAIR_NONE;
		return;
	}

	pair->code = SHADOW_CERT_PAIR_CRT_CLOSED;
	crtText = read_text(crt, pair);
	if (!crtText)
		goto out;
	pair->code = SHADOW_CERT_PAIR_KEY_CLOSED;
	keyText = read_text(key, pair);
	if (!keyText)
		goto out;

	pair->code = SHADOW_CERT_PAIR_CRT_INVALID;
	cert = freerdp_certificate_new_from_pem(crtText);
	if (!cert)
		goto out;

	/* no password is ever asked for: "BEGIN ENCRYPTED PRIVATE KEY" (PKCS#8) or the header
	 * "Proc-Type: 4,ENCRYPTED" (the older form) says that it needs one */
	pair->code =
	    strstr(keyText, "ENCRYPTED") ? SHADOW_CERT_PAIR_KEY_PASSWORD : SHADOW_CERT_PAIR_KEY_INVALID;
	if (pair->code == SHADOW_CERT_PAIR_KEY_PASSWORD)
		goto out;
	priv = freerdp_key_new_from_pem(keyText);
	if (!priv)
		goto out;

	pair->code = freerdp_certificate_matches_key(cert, priv) ? SHADOW_CERT_PAIR_OK
	                                                         : SHADOW_CERT_PAIR_MISMATCH;
out:
	freerdp_key_free(priv);
	freerdp_certificate_free(cert);
	free(keyText);
	free(crtText);
}

/* ---------------------------------------------------------------------- */
/* the lock                                                                 */
/* ---------------------------------------------------------------------- */

#if defined(_WIN32)
typedef HANDLE LOCK_FILE;
#define LOCK_NONE INVALID_HANDLE_VALUE
#else
typedef int LOCK_FILE;
#define LOCK_NONE (-1)
#endif

typedef enum
{
	LOCK_HELD = 0,
	LOCK_BUSY,
	LOCK_IMPOSSIBLE
} LOCK_RESULT;

/* The kernel holds it and gives it back when the process ends, however it ends. The file stays:
 * removing it would let two starts lock two different files. */
WINPR_ATTR_NODISCARD
static LOCK_RESULT lock_take(const char* path, UINT32 waitMs, LOCK_FILE* lock)
{
	const UINT64 start = GetTickCount64();
	*lock = LOCK_NONE;
#if defined(_WIN32)
	WCHAR* pathW = ConvertUtf8ToWCharAlloc(path, nullptr);
	if (!pathW)
		return LOCK_IMPOSSIBLE;
	HANDLE file =
	    CreateFileW(pathW, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
	                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	free(pathW);
	if (file == INVALID_HANDLE_VALUE)
		return LOCK_IMPOSSIBLE;
	while (TRUE)
	{
		OVERLAPPED overlapped = WINPR_C_ARRAY_INIT;
		if (LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
		               &overlapped))
		{
			*lock = file;
			return LOCK_HELD;
		}
		const DWORD err = GetLastError();
		const BOOL busy = (err == ERROR_LOCK_VIOLATION) || (err == ERROR_IO_PENDING);
		if (!busy || (GetTickCount64() - start >= waitMs))
		{
			(void)CloseHandle(file);
			return busy ? LOCK_BUSY : LOCK_IMPOSSIBLE;
		}
		Sleep(RETRY_MS);
	}
#elif defined(__sun)
	WINPR_UNUSED(path);
	WINPR_UNUSED(waitMs);
	WINPR_UNUSED(start);
	return LOCK_IMPOSSIBLE; /* no flock() */
#else
	/* close-on-exec: a program this process starts must not keep the lock */
	const int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return LOCK_IMPOSSIBLE;
	while (flock(fd, LOCK_EX | LOCK_NB) != 0)
	{
		const BOOL busy = (errno == EWOULDBLOCK) || (errno == EINTR);
		if (!busy || (GetTickCount64() - start >= waitMs))
		{
			(void)close(fd);
			return busy ? LOCK_BUSY : LOCK_IMPOSSIBLE;
		}
		Sleep(RETRY_MS);
	}
	*lock = fd;
	return LOCK_HELD;
#endif
}

static void lock_release(LOCK_FILE lock)
{
	if (lock == LOCK_NONE)
		return;
#if defined(_WIN32)
	(void)CloseHandle(lock);
#else
	(void)close(lock);
#endif
}

/* ---------------------------------------------------------------------- */
/* a new pair                                                               */
/* ---------------------------------------------------------------------- */

/* from gets the name to, unless something has it already: that is left as it is, whoever put it
 * there and whenever */
WINPR_ATTR_NODISCARD
static PLACE_RESULT place(const char* from, const char* to, BOOL locked, SHADOW_CERT_PAIR* pair)
{
#if defined(_WIN32)
	WINPR_UNUSED(locked);
	if (winpr_MoveFileEx(from, to, 0))
		return PLACE_DONE;
	const DWORD err = GetLastError();
	if ((err == ERROR_ALREADY_EXISTS) || (err == ERROR_FILE_EXISTS))
		return PLACE_TAKEN;
	(void)_snprintf(pair->why, sizeof(pair->why), "error %" PRIu32, (UINT32)err);
	return PLACE_FAILED;
#else
	if (link(from, to) == 0)
	{
		(void)unlink(from);
		return PLACE_DONE;
	}
	if (errno == EEXIST)
		return PLACE_TAKEN;

	/* a file system without hard links: rename() writes over what is there, so only with the
	 * lock, and after a look */
	int err = errno;
	if (locked)
	{
		if (!is_missing(to))
			return PLACE_TAKEN;
		if (rename(from, to) == 0)
			return PLACE_DONE;
		err = errno;
	}
	why_errno(pair, err);
	return PLACE_FAILED;
#endif
}

/* an empty folder of this call's own inside folder */
WINPR_ATTR_NODISCARD
static char* aside_new(const char* folder, SHADOW_CERT_PAIR* pair)
{
	BYTE random[8] = WINPR_C_ARRAY_INIT;
	if (winpr_RAND(random, sizeof(random)) < 0)
		return nullptr;
	char name[32] = "new-";
	for (size_t x = 0; x < sizeof(random); x++)
		(void)_snprintf(&name[4 + 2 * x], 3, "%02x", random[x]);

	char* aside = GetCombinedPath(folder, name);
	if (!aside)
		return nullptr;
#if defined(_WIN32)
	const BOOL ok = winpr_PathMakePath(aside, nullptr);
	if (!ok)
		(void)_snprintf(pair->why, sizeof(pair->why), "error %" PRIu32, (UINT32)GetLastError());
#else
	const BOOL ok = mkdir(aside, 0700) == 0;
	if (!ok)
		why_errno(pair, errno);
#endif
	if (ok)
		return aside;
	free(aside);
	return nullptr;
}

/* neither file is there: both made aside, looked at, then put in their places, the key first */
static void make_pair(const char* folder, const char* crt, const char* key,
                      const SHADOW_CERT_PAIR_MAKER* maker, BOOL locked, SHADOW_CERT_PAIR* pair)
{
	char* newCrt = nullptr;
	char* newKey = nullptr;

	pair->code = SHADOW_CERT_PAIR_FAILED;
	char* aside = aside_new(folder, pair);
	if (!aside)
		return;
	newCrt = GetCombinedPath(aside, SHADOW_CERT_PAIR_CRT);
	newKey = GetCombinedPath(aside, SHADOW_CERT_PAIR_KEY);
	if (!newCrt || !newKey)
		goto out;

	if (!maker->make(aside, maker->arg))
		goto out;
	if (shadow_cert_file_private(newKey, FALSE) == SHADOW_CERT_FILE_FAILED)
		goto out; /* a key that others could read is never put in its place */
	check_files(newCrt, newKey, pair);
	if (pair->code != SHADOW_CERT_PAIR_OK)
	{
		pair->code = SHADOW_CERT_PAIR_FAILED;
		goto out;
	}

	pair->code = SHADOW_CERT_PAIR_FAILED;
	PLACE_RESULT rc = place(newKey, key, locked, pair);
	if (rc == PLACE_DONE)
	{
		if (maker->between)
			maker->between(maker->arg);
		rc = place(newCrt, crt, locked, pair);
		if (rc == PLACE_DONE)
		{
			pair->code = SHADOW_CERT_PAIR_OK;
			pair->made = TRUE;
		}
		else
			(void)winpr_DeleteFile(key); /* this call put it there a moment ago */
	}
	/* another start was first (a folder that can't be locked): its pair is the one */
	if (rc == PLACE_TAKEN)
		check_files(crt, key, pair);

out:
	if (newCrt)
		(void)winpr_DeleteFile(newCrt);
	if (newKey)
		(void)winpr_DeleteFile(newKey);
	(void)winpr_RemoveDirectory(aside);
	free(newCrt);
	free(newKey);
	free(aside);
}

WINPR_ATTR_NODISCARD
static BOOL is_half(const SHADOW_CERT_PAIR* pair)
{
	return (pair->code == SHADOW_CERT_PAIR_NO_CRT) || (pair->code == SHADOW_CERT_PAIR_NO_KEY);
}

void shadow_cert_pair_check(const char* folder, SHADOW_CERT_PAIR* pair)
{
	shadow_cert_pair_ensure(folder, nullptr, pair);
}

void shadow_cert_pair_ensure(const char* folder, const SHADOW_CERT_PAIR_MAKER* maker,
                             SHADOW_CERT_PAIR* pair)
{
	const SHADOW_CERT_PAIR empty = WINPR_C_ARRAY_INIT;
	*pair = empty;
	pair->code = SHADOW_CERT_PAIR_FAILED;

	LOCK_FILE lock = LOCK_NONE;
	char* lockFile = GetCombinedPath(folder, ".lock");
	char* crt = GetCombinedPath(folder, SHADOW_CERT_PAIR_CRT);
	char* key = GetCombinedPath(folder, SHADOW_CERT_PAIR_KEY);
	if (!lockFile || !crt || !key)
		goto out;

	/* both are there (every start but the first): no lock, nothing written */
	check_files(crt, key, pair);
	if (!maker || !maker->make || !(is_half(pair) || (pair->code == SHADOW_CERT_PAIR_NONE)))
		goto out;

	/* one is missing: maybe another start is between the two. Only what is seen under the lock
	 * counts. */
	const LOCK_RESULT rc =
	    maker->noLock ? LOCK_IMPOSSIBLE : lock_take(lockFile, maker->waitMs, &lock);
	if (rc == LOCK_BUSY)
	{
		check_files(crt, key, pair);
		if (is_half(pair) || (pair->code == SHADOW_CERT_PAIR_NONE))
			pair->code = SHADOW_CERT_PAIR_BUSY;
		goto out;
	}
	pair->unlocked = (rc == LOCK_IMPOSSIBLE);

	check_files(crt, key, pair);
	if (pair->code == SHADOW_CERT_PAIR_NONE)
		make_pair(folder, crt, key, maker, rc == LOCK_HELD, pair);

	/* without a lock the other half may still come */
	const UINT64 start = GetTickCount64();
	while (pair->unlocked && is_half(pair) && (GetTickCount64() - start < maker->waitMs))
	{
		Sleep(RETRY_MS);
		check_files(crt, key, pair);
	}

out:
	lock_release(lock);
	free(lockFile);
	free(crt);
	free(key);
}

/* ---------------------------------------------------------------------- */
/* the words                                                                */
/* ---------------------------------------------------------------------- */

#define THEN_NEW \
	"; the next start then makes a new pair, and the apps ask about the new certificate."

BOOL shadow_cert_pair_text(const char* folder, const SHADOW_CERT_PAIR* pair, char* text,
                           size_t size)
{
	char* crt = GetCombinedPath(folder, SHADOW_CERT_PAIR_CRT);
	char* key = GetCombinedPath(folder, SHADOW_CERT_PAIR_KEY);
	const char* c = crt ? crt : SHADOW_CERT_PAIR_CRT;
	const char* k = key ? key : SHADOW_CERT_PAIR_KEY;
	const char* why = pair->why[0] ? pair->why : "no reason given";
	BOOL rc = TRUE;

	switch (pair->code)
	{
		case SHADOW_CERT_PAIR_MISMATCH:
			(void)_snprintf(text, size,
			                "The certificate %s and the key %s don't belong together, so "
			                "the server doesn't start: no app could connect securely. Put "
			                "the right file back, or move both files away" THEN_NEW,
			                c, k);
			break;
		case SHADOW_CERT_PAIR_NO_CRT:
			(void)_snprintf(text, size,
			                "The certificate %s is missing, but its key %s is there, so "
			                "the server doesn't start. Put the certificate back, or move "
			                "the key away too" THEN_NEW,
			                c, k);
			break;
		case SHADOW_CERT_PAIR_NO_KEY:
			(void)_snprintf(text, size,
			                "The key %s is missing, but its certificate %s is there, so "
			                "the server doesn't start. Put the key back, or move the "
			                "certificate away too" THEN_NEW,
			                k, c);
			break;
		case SHADOW_CERT_PAIR_CRT_CLOSED:
			(void)_snprintf(text, size,
			                "The certificate %s is there, but the server can't read it "
			                "(%s), so it doesn't start. Make the file readable for the "
			                "user who runs the server, then start it again.",
			                c, why);
			break;
		case SHADOW_CERT_PAIR_KEY_CLOSED:
			(void)_snprintf(text, size,
			                "The key %s is there, but the server can't read it (%s), so it "
			                "doesn't start. Make the file readable for the user who runs "
			                "the server, and for nobody else, then start it again.",
			                k, why);
			break;
		case SHADOW_CERT_PAIR_CRT_INVALID:
			(void)_snprintf(text, size,
			                "There is no certificate the server can use in %s, so it "
			                "doesn't start. Put the right file back, or move it and the "
			                "key %s away" THEN_NEW,
			                c, k);
			break;
		case SHADOW_CERT_PAIR_KEY_INVALID:
			(void)_snprintf(text, size,
			                "There is no key the server can use in %s, so it doesn't "
			                "start. Put the right file back, or move it and the "
			                "certificate %s away" THEN_NEW,
			                k, c);
			break;
		case SHADOW_CERT_PAIR_KEY_PASSWORD:
			(void)_snprintf(text, size,
			                "The key %s needs a password, which the server can't ask for, "
			                "so it doesn't start. Put the same key there without a "
			                "password, readable only for the user who runs the server.",
			                k);
			break;
		case SHADOW_CERT_PAIR_BUSY:
			(void)_snprintf(text, size,
			                "Another start of the server is still making the certificate "
			                "and the key in %s, so this one doesn't start. Wait a moment "
			                "and start it again.",
			                folder);
			break;
		case SHADOW_CERT_PAIR_NONE:
		case SHADOW_CERT_PAIR_FAILED:
			(void)_snprintf(text, size,
			                "The server can't make its certificate and key in %s (%s), so "
			                "it doesn't start. Check that the folder can be written to and "
			                "that the disk isn't full, then start it again.",
			                folder, why);
			break;
		case SHADOW_CERT_PAIR_OK:
		default:
			rc = FALSE;
			break;
	}
	free(crt);
	free(key);
	return rc;
}
