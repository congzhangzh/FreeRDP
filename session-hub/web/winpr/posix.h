/* The little of WinPR that wtcerts.c needs, for a program with one thread that has no WinPR */
#ifndef SESSION_HUB_WEB_POSIX_H
#define SESSION_HUB_WEB_POSIX_H

#include <errno.h>
#if !defined(_WIN32)
#include <glob.h>
#endif
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <winpr/wtypes.h>

#define WINPR_ATTR_UNUSED __attribute__((unused))
#if defined(_WIN32)
#define winpr_DeleteFile DeleteFileA
#define winpr_MoveFileEx MoveFileExA
#define winpr_PathFileExists(name) (GetFileAttributesA(name) != INVALID_FILE_ATTRIBUTES)
#define winpr_PathMakePath CreateDirectoryA
#else
#define CALLBACK
#define MOVEFILE_REPLACE_EXISTING 1
#define INIT_ONCE_STATIC_INIT 0
#define INVALID_HANDLE_VALUE NULL

typedef void* PVOID;
typedef int INIT_ONCE;
typedef int* PINIT_ONCE;
typedef int CRITICAL_SECTION;

typedef struct
{
	glob_t found;
	size_t next;
}* HANDLE;

typedef struct
{
	char cFileName[NAME_MAX + 1];
} WIN32_FIND_DATAA;

#define InitializeCriticalSectionAndSpinCount(lock, count) ((void)(lock), TRUE)
#define EnterCriticalSection(lock) ((void)(lock))
#define LeaveCriticalSection(lock) ((void)(lock))
#define InitOnceExecuteOnce(once, call, param, context) (call)((once), (param), (context))
#define GetCurrentProcessId() ((UINT32)getpid())
#define winpr_DeleteFile(name) (unlink(name) == 0)
#define winpr_MoveFileEx(from, to, how) (rename((from), (to)) == 0)
#define winpr_PathFileExists(name) (access((name), F_OK) == 0)
#define winpr_PathMakePath(name, attributes) (mkdir((name), 0700) == 0)
#endif
#define winpr_fopen fopen

__attribute__((format(printf, 2, 3))) static inline char* GetCombinedPathV(const char* dir,
                                                                           const char* format, ...)
{
	char name[256];
	const size_t size = strlen(dir) + sizeof(name) + 1;
	char* path = malloc(size);
	va_list ap;
	va_start(ap, format);
	(void)vsnprintf(name, sizeof(name), format, ap);
	va_end(ap);
	if (path)
		(void)snprintf(path, size, "%s/%s", dir, name);
	return path;
}

static inline char* GetCombinedPath(const char* dir, const char* name)
{
	return GetCombinedPathV(dir, "%s", name);
}

#if !defined(_WIN32)
static inline BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA* file)
{
	if (h->next >= h->found.gl_pathc)
		return FALSE;
	const char* path = h->found.gl_pathv[h->next++];
	const char* name = strrchr(path, '/');
	(void)snprintf(file->cFileName, sizeof(file->cFileName), "%s", name ? &name[1] : path);
	return TRUE;
}

static inline void FindClose(HANDLE h)
{
	globfree(&h->found);
	free(h);
}

static inline HANDLE FindFirstFileA(const char* pattern, WIN32_FIND_DATAA* file)
{
	HANDLE h = calloc(1, sizeof(*h));
	if (!h)
		return NULL;
	if ((glob(pattern, 0, NULL, &h->found) == 0) && FindNextFileA(h, file))
		return h;
	FindClose(h);
	return NULL;
}
#endif

#endif
