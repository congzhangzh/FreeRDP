/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: tests of what an app remembers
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
#include <stdlib.h>
#include <string.h>

#include "../hub_known.h"
#include "TestHubOs.h"

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

static char folder[] = TEST_FOLDER("TestHubKnown");

static const char* key(unsigned n)
{
	static char out[2][HUB_FINGERPRINT];
	static unsigned turn = 0;
	turn = (turn + 1) % 2;
	(void)snprintf(out[turn], sizeof(out[turn]), "%064x", n);
	return out[turn];
}

static int test_keys(void)
{
	char got[HUB_FINGERPRINT];
	CHECK((hub_known_key(folder, "482913007", got) == 0) && !got[0]);
	CHECK(hub_known_key_add(folder, "482913007", key(1)) == 0);
	CHECK(hub_known_key_add(folder, "615204388", key(2)) == 0);
	CHECK((hub_known_key(folder, "482913007", got) == 0) && (strcmp(got, key(1)) == 0));
	CHECK((hub_known_key(folder, "615204388", got) == 0) && (strcmp(got, key(2)) == 0));
	CHECK((hub_known_key(folder, "615204389", got) == 0) && !got[0]);
	return 0;
}

static int test_names(void)
{
	char id[HUB_ID];
	CHECK((hub_known_name(folder, "office", id) == 0) && !id[0]);
	CHECK(hub_known_name_set(folder, "office", "482913007") == 0);
	CHECK(hub_known_name_set(folder, "home", "615204388") == 0);
	CHECK((hub_known_name(folder, "OFFICE", id) == 0) && (strcmp(id, "482913007") == 0));
	CHECK(hub_known_name_set(folder, "Office", "700000001") == 0);
	CHECK((hub_known_name(folder, "office", id) == 0) && (strcmp(id, "700000001") == 0));
	CHECK((hub_known_name(folder, "home", id) == 0) && (strcmp(id, "615204388") == 0));
	return 0;
}

/* a file that can't be read is said, never taken for an empty one, and not written over */
static int test_broken(void)
{
	char file[128];
	char id[HUB_ID];
	(void)snprintf(file, sizeof(file), "%s/names", folder);
	FILE* f = fopen(file, "a");
	CHECK(f);
	(void)fprintf(f, "half\n");
	CHECK(fclose(f) == 0);
	CHECK(hub_known_name(folder, "home", id) != 0);
	CHECK(hub_known_name_set(folder, "home", "482913007") != 0);
	return 0;
}

int main(void)
{
	int bad = 0;
	if (!mkdtemp(folder))
		return 1;
#define RUN(x)                                             \
	do                                                     \
	{                                                      \
		const int rc = (x);                                \
		(void)printf("%s %s\n", rc ? "FAIL" : "ok  ", #x); \
		bad += rc != 0;                                    \
	} while (0)
	RUN(test_keys());
	RUN(test_names());
	RUN(test_broken());
	const char* const files[] = { "known", "names", "lock" };
	for (size_t x = 0; x < sizeof(files) / sizeof(files[0]); x++)
	{
		char file[128];
		(void)snprintf(file, sizeof(file), "%s/%s", folder, files[x]);
		(void)unlink(file);
	}
	(void)rmdir(folder);
	return bad ? 1 : 0;
}
