/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC: the hosts where QUIC got no answer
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <winpr/assert.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/string.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/log.h>

#include "quic.h"
#include "quicmemory.h"

#define TAG FREERDP_TAG("core.quic")

#define QUIC_MEMORY_LIFE (QUIC_MEMORY_DAYS * 24ull * 3600ull)

typedef struct
{
	char host[256];
	UINT16 port;
	UINT64 when;
} quicMemoryEntry;

typedef struct
{
	size_t count;
	quicMemoryEntry entries[QUIC_MEMORY_HOSTS];
} quicMemory;

/* one word of printable ASCII: a name or an address, nothing that could break a line */
static BOOL quic_memory_host_ok(const char* host)
{
	const size_t len = host ? strnlen(host, sizeof(((quicMemoryEntry*)nullptr)->host)) : 0;
	if ((len == 0) || (len >= sizeof(((quicMemoryEntry*)nullptr)->host)))
		return FALSE;
	for (size_t x = 0; x < len; x++)
	{
		if ((host[x] <= ' ') || (host[x] > '~'))
			return FALSE;
	}
	return TRUE;
}

static BOOL quic_memory_is(const quicMemoryEntry* entry, const char* host, UINT16 port)
{
	return (entry->port == port) && (_stricmp(entry->host, host) == 0);
}

/* the file's entries that still count at now; a line that is none is skipped */
static void quic_memory_load(quicMemory* memory, const char* path, UINT64 now)
{
	memory->count = 0;
	FILE* fp = winpr_fopen(path, "r");
	if (!fp)
		return;
	char line[320] = WINPR_C_ARRAY_INIT;
	while ((memory->count < QUIC_MEMORY_HOSTS) && fgets(line, sizeof(line), fp))
	{
		quicMemoryEntry entry = WINPR_C_ARRAY_INIT;
		unsigned port = 0;
		unsigned long long when = 0;
		if (sscanf(line, "%255s %5u %20llu", entry.host, &port, &when) != 3)
			continue;
		if ((port == 0) || (port > UINT16_MAX) || !quic_memory_host_ok(entry.host))
			continue;
		/* too old, or from a clock that was far ahead */
		const UINT64 age = (now > when) ? now - when : when - now;
		if (age > QUIC_MEMORY_LIFE)
			continue;
		entry.port = (UINT16)port;
		entry.when = when;
		memory->entries[memory->count++] = entry;
	}
	(void)fclose(fp);
}

/* a new file in the old one's place: another client reads the one or the other, never half */
static BOOL quic_memory_save(const quicMemory* memory, const char* dir, const char* path)
{
	BOOL rc = FALSE;
	char* tmp = nullptr;
	size_t size = 0;
	if (!winpr_PathFileExists(dir) && !winpr_PathMakePath(dir, nullptr))
		return FALSE;
	if (winpr_asprintf(&tmp, &size, "%s.%" PRIu32 "-%" PRIu32, path, GetCurrentProcessId(),
	                   GetCurrentThreadId()) <= 0)
		return FALSE;
	FILE* fp = winpr_fopen(tmp, "w");
	if (fp)
	{
		rc = TRUE;
		for (size_t x = 0; x < memory->count; x++)
		{
			const quicMemoryEntry* entry = &memory->entries[x];
			if (fprintf(fp, "%s %" PRIu16 " %" PRIu64 "\n", entry->host, entry->port, entry->when) <
			    0)
				rc = FALSE;
		}
		if (fclose(fp) != 0)
			rc = FALSE;
		if (rc)
			rc = winpr_MoveFileEx(tmp, path, MOVEFILE_REPLACE_EXISTING);
		if (!rc)
			(void)winpr_DeleteFile(tmp);
	}
	free(tmp);
	return rc;
}

static void quic_memory_drop(quicMemory* memory, size_t index)
{
	memory->count--;
	memmove(&memory->entries[index], &memory->entries[index + 1],
	        (memory->count - index) * sizeof(memory->entries[0]));
}

static BOOL quic_memory_take(quicMemory* memory, const char* host, UINT16 port)
{
	BOOL found = FALSE;
	for (size_t x = memory->count; x > 0; x--)
	{
		if (!quic_memory_is(&memory->entries[x - 1], host, port))
			continue;
		quic_memory_drop(memory, x - 1);
		found = TRUE;
	}
	return found;
}

static char* quic_memory_path(const char* dir, const char* host)
{
	if (!dir || (dir[0] == '\0') || !quic_memory_host_ok(host))
		return nullptr;
	return GetCombinedPath(dir, QUIC_MEMORY_FILE);
}

BOOL quic_memory_has(const char* dir, const char* host, UINT16 port, UINT64 now)
{
	BOOL rc = FALSE;
	char* path = quic_memory_path(dir, host);
	quicMemory* memory = calloc(1, sizeof(quicMemory));
	if (path && memory)
	{
		quic_memory_load(memory, path, now);
		for (size_t x = 0; x < memory->count; x++)
			rc = rc || quic_memory_is(&memory->entries[x], host, port);
	}
	free(memory);
	free(path);
	return rc;
}

BOOL quic_memory_add(const char* dir, const char* host, UINT16 port, UINT64 now)
{
	BOOL rc = FALSE;
	char* path = quic_memory_path(dir, host);
	quicMemory* memory = calloc(1, sizeof(quicMemory));
	if (path && memory)
	{
		quic_memory_load(memory, path, now);
		(void)quic_memory_take(memory, host, port);
		if (memory->count == QUIC_MEMORY_HOSTS)
		{
			size_t oldest = 0;
			for (size_t x = 1; x < memory->count; x++)
			{
				if (memory->entries[x].when < memory->entries[oldest].when)
					oldest = x;
			}
			quic_memory_drop(memory, oldest);
		}
		quicMemoryEntry* entry = &memory->entries[memory->count++];
		(void)_snprintf(entry->host, sizeof(entry->host), "%s", host);
		entry->port = port;
		entry->when = now;
		rc = quic_memory_save(memory, dir, path);
		if (!rc)
			WLog_WARN(TAG, "cannot remember that QUIC got no answer: %s is not writable",
			          QUIC_MEMORY_FILE);
	}
	free(memory);
	free(path);
	return rc;
}

void quic_memory_remove(const char* dir, const char* host, UINT16 port, UINT64 now)
{
	char* path = quic_memory_path(dir, host);
	quicMemory* memory = calloc(1, sizeof(quicMemory));
	if (path && memory)
	{
		quic_memory_load(memory, path, now);
		if (quic_memory_take(memory, host, port) && !quic_memory_save(memory, dir, path))
			WLog_WARN(TAG, "cannot forget that QUIC got no answer: %s is not writable",
			          QUIC_MEMORY_FILE);
	}
	free(memory);
	free(path);
}

struct quic_check
{
	HANDLE thread;
	HANDLE cancel;
	char* dir;
	char* host;
	UINT16 port;
	DWORD timeout;
};

static DWORD WINAPI quic_check_thread(LPVOID arg)
{
	rdpQuicCheck* check = arg;
	WINPR_ASSERT(check);

	const UINT64 began = GetTickCount64();
	const BOOL answered =
	    quic_client_answers(check->host, check->port, check->timeout, check->cancel, FALSE);
	const UINT64 took = GetTickCount64() - began;
	if (!answered && (WaitForSingleObject(check->cancel, 0) == WAIT_OBJECT_0))
		return 0; /* stopped early: it says nothing */

	const UINT64 now = (UINT64)time(nullptr);
	if (!answered && (took >= QUIC_MEMORY_SILENCE_MS))
	{
		WLog_INFO(TAG, "QUIC still gets no answer at %s:%" PRIu16 ": TCP next time too",
		          check->host, check->port);
		if (!quic_memory_add(check->dir, check->host, check->port, now))
			return 1; /* said there; the entry stays as it was */
	}
	else
	{
		WLog_INFO(TAG, "QUIC %s at %s:%" PRIu16 ": the next connection tries it again",
		          answered ? "answers" : "is refused at once, no longer silent", check->host,
		          check->port);
		quic_memory_remove(check->dir, check->host, check->port, now);
	}
	return 0;
}

rdpQuicCheck* quic_check_new(const char* dir, const char* host, UINT16 port, DWORD timeout)
{
	WINPR_ASSERT(dir);
	WINPR_ASSERT(host);
	rdpQuicCheck* check = calloc(1, sizeof(rdpQuicCheck));
	if (!check)
		return nullptr;
	check->port = port;
	check->timeout = timeout;
	check->dir = _strdup(dir);
	check->host = _strdup(host);
	check->cancel = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (check->dir && check->host && check->cancel)
		check->thread = CreateThread(nullptr, 0, quic_check_thread, check, 0, nullptr);
	if (!check->thread)
	{
		quic_check_free(check);
		return nullptr;
	}
	return check;
}

void quic_check_free(rdpQuicCheck* check)
{
	if (!check)
		return;
	if (check->thread)
	{
		(void)SetEvent(check->cancel);
		(void)WaitForSingleObject(check->thread, INFINITE);
		(void)CloseHandle(check->thread);
	}
	if (check->cancel)
		(void)CloseHandle(check->cancel);
	free(check->dir);
	free(check->host);
	free(check);
}
