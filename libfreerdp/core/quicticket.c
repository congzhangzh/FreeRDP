/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC: a client's tickets for its next connections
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

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <winpr/assert.h>
#include <winpr/crypto.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/string.h>
#include <winpr/thread.h>

#include <freerdp/log.h>

#include "quicticket.h"

#define TAG FREERDP_TAG("core.quic")

#define QUICTICKET_LIFE (QUICTICKET_DAYS * 24ull * 3600ull)
#define QUICTICKET_DIR "server" /* where the known certificates are */

/* the file: these, oldest first; the time big endian */
#define QUICTICKET_ENTRY (8 + QUICTICKET_LEN)

typedef struct
{
	size_t count;
	BYTE entries[QUICTICKET_KEEP][QUICTICKET_ENTRY];
} quicTickets;

static UINT64 quicticket_time(const BYTE* entry)
{
	UINT64 when = 0;
	for (size_t x = 0; x < 8; x++)
		when = (when << 8) | entry[x];
	return when;
}

static void quicticket_load(quicTickets* tickets, const char* path, UINT64 now)
{
	BYTE entry[QUICTICKET_ENTRY] = WINPR_C_ARRAY_INIT;
	tickets->count = 0;
	FILE* fp = winpr_fopen(path, "rb");
	if (!fp)
		return;
	while ((tickets->count < QUICTICKET_KEEP) && (fread(entry, sizeof(entry), 1, fp) == 1))
	{
		/* too old, or from a clock that was far ahead */
		const UINT64 when = quicticket_time(entry);
		const UINT64 age = (now > when) ? now - when : when - now;
		if ((age <= QUICTICKET_LIFE) && quicticket_is(&entry[8], QUICTICKET_LEN))
			memcpy(tickets->entries[tickets->count++], entry, sizeof(entry));
	}
	(void)fclose(fp);
}

/* a new file that only this user can read, from its first moment (Windows: by the profile's own
 * rights) */
static FILE* quicticket_create(const char* path)
{
#if defined(_WIN32)
	return winpr_fopen(path, "wb");
#else
	(void)unlink(path);
	const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, S_IRUSR | S_IWUSR);
	if (fd < 0)
		return nullptr;
	FILE* fp = fdopen(fd, "wb");
	if (!fp)
		(void)close(fd);
	return fp;
#endif
}

/* in the old one's place: another client reads the one or the other, never half */
static BOOL quicticket_save(const quicTickets* tickets, const char* path)
{
	if (tickets->count == 0)
		return winpr_DeleteFile(path);

	char* tmp = nullptr;
	size_t size = 0;
	if (winpr_asprintf(&tmp, &size, "%s.%" PRIu32 "-%" PRIu32, path, GetCurrentProcessId(),
	                   GetCurrentThreadId()) <= 0)
		return FALSE;
	BOOL rc = FALSE;
	FILE* fp = quicticket_create(tmp);
	if (fp)
	{
		rc = fwrite(tickets->entries, QUICTICKET_ENTRY, tickets->count, fp) == tickets->count;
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

char* quicticket_path(const rdpSettings* settings, const char* host, UINT16 port)
{
	const char* config =
	    settings ? freerdp_settings_get_string(settings, FreeRDP_ConfigPath) : nullptr;
	const char* user = settings ? freerdp_settings_get_string(settings, FreeRDP_Username) : nullptr;
	const char* domain = settings ? freerdp_settings_get_string(settings, FreeRDP_Domain) : nullptr;
	if (!config || !config[0] || !user || !user[0] || !host || !host[0])
		return nullptr;

	/* one name for a file, whatever is in the three; "DOM\user" is the same whole or in two parts
	 */
	char* text = nullptr;
	size_t length = 0;
	const BOOL two = domain && domain[0];
	if (winpr_asprintf(&text, &length, "%s\n%" PRIu16 "\n%s%s%s", host, port, two ? domain : "",
	                   two ? "\\" : "", user) <= 0)
		return nullptr;
	for (char* at = text; *at && (*at != '\n'); at++)
		*at = (char)tolower((unsigned char)*at);
	BYTE hash[WINPR_SHA256_DIGEST_LENGTH] = WINPR_C_ARRAY_INIT;
	const BOOL hashed = winpr_Digest(WINPR_MD_SHA256, text, strlen(text), hash, sizeof(hash));
	free(text);
	if (!hashed)
		return nullptr;

	char name[64] = "quic-";
	for (size_t x = 0; x < 16; x++)
		(void)_snprintf(&name[5 + 2 * x], sizeof(name) - 5 - 2 * x, "%02x", hash[x]);
	(void)_snprintf(&name[37], sizeof(name) - 37, ".tickets");

	char* dir = GetCombinedPath(config, QUICTICKET_DIR);
	char* path = nullptr;
	if (dir && (winpr_PathFileExists(dir) || winpr_PathMakePath(dir, nullptr)))
		path = GetCombinedPath(dir, name);
	free(dir);
	return path;
}

BOOL quicticket_add(const char* path, const BYTE ticket[QUICTICKET_LEN], UINT64 now)
{
	WINPR_ASSERT(path);
	quicTickets tickets = WINPR_C_ARRAY_INIT;
	quicticket_load(&tickets, path, now);
	if (tickets.count == QUICTICKET_KEEP)
	{
		tickets.count--;
		memmove(tickets.entries[0], tickets.entries[1], tickets.count * QUICTICKET_ENTRY);
	}
	BYTE* entry = tickets.entries[tickets.count++];
	for (size_t x = 0; x < 8; x++)
		entry[x] = (BYTE)(now >> (56 - 8 * x));
	memcpy(&entry[8], ticket, QUICTICKET_LEN);
	const BOOL rc = quicticket_save(&tickets, path);
	if (!rc)
		WLog_WARN(TAG, "cannot keep the server's ticket for the next QUIC connection");
	return rc;
}

BOOL quicticket_take(const char* path, BYTE ticket[QUICTICKET_LEN], UINT64 now)
{
	WINPR_ASSERT(path);
	quicTickets tickets = WINPR_C_ARRAY_INIT;
	quicticket_load(&tickets, path, now);
	if (tickets.count == 0)
		return FALSE;
	/* the newest: the session manager forgets the oldest first */
	const BYTE* entry = tickets.entries[--tickets.count];
	memcpy(ticket, &entry[8], QUICTICKET_LEN);
	return quicticket_save(&tickets, path);
}
