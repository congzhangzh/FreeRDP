/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: what an app remembers of the computers it has been connected to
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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "hub_file.h"
#include "hub_known.h"

/* Two words a line: the last line with this first word counts, large and small letters are the
 * same. copy: gets the other lines. */
static int hub_known_look(const char* folder, const char* what, const char* first, char* second,
                          size_t size, FILE* copy)
{
	char name[HUB_FILE_MAX];
	char text[256];
	int bad = 0;
	second[0] = '\0';
	if (hub_file(name, sizeof(name), folder, what) != 0)
		return -1;
	FILE* f = hub_open(name, "r");
	if (!f)
		return errno == ENOENT ? 0 : -1;
	while (!bad && fgets(text, sizeof(text), f))
	{
		char a[HUB_NAME_MAX + 1];
		char b[HUB_FINGERPRINT];
		bad = (sscanf(text, "%32s %64s", a, b) != 2) || (strlen(b) != size - 1);
		if (!bad && (strcasecmp(a, first) == 0))
			memcpy(second, b, size);
		else if (!bad && copy)
			(void)fprintf(copy, "%s %s\n", a, b);
	}
	bad |= ferror(f) != 0;
	(void)fclose(f);
	return bad ? -1 : 0;
}

/* puts this line in the place of the one with the same first word */
static int hub_known_set(const char* folder, const char* what, const char* first,
                         const char* second)
{
	char name[HUB_FILE_MAX];
	char fresh[32];
	char old[HUB_FINGERPRINT];
	int rc = -1;
	(void)snprintf(fresh, sizeof(fresh), "%s.new", what);
	const int lock = hub_lock(folder);
	if (lock < 0)
		return -1;
	FILE* f = hub_write_begin(folder, fresh, name, sizeof(name));
	if (f && (hub_known_look(folder, what, first, old, strlen(second) + 1, f) == 0))
	{
		(void)fprintf(f, "%s %s\n", first, second);
		rc = hub_write_end(f, name, folder, what);
	}
	else if (f)
	{
		(void)fclose(f);
		(void)unlink(name);
	}
	(void)close(lock);
	return rc;
}

int hub_known_key(const char* folder, const char* id, char key[HUB_FINGERPRINT])
{
	return hub_known_look(folder, "known", id, key, HUB_FINGERPRINT, NULL);
}

int hub_known_key_add(const char* folder, const char* id, const char* key)
{
	return hub_known_set(folder, "known", id, key);
}

int hub_known_name(const char* folder, const char* name, char id[HUB_ID])
{
	return hub_known_look(folder, "names", name, id, HUB_ID, NULL);
}

int hub_known_name_set(const char* folder, const char* name, const char* id)
{
	return hub_known_set(folder, "names", name, id);
}
