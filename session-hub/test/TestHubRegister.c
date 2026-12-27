/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: tests of the register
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
#include <sys/stat.h>
#include <unistd.h>

#include "../hub_register.h"

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

#define NOW ((time_t)1800000000)

static char folder[] = "/tmp/TestHubRegister.XXXXXX";

/* a made-up key: the register only compares fingerprints */
static const char* key(unsigned n)
{
	static char out[4][HUB_FINGERPRINT];
	static unsigned turn = 0;
	turn = (turn + 1) % 4;
	(void)snprintf(out[turn], sizeof(out[turn]), "%064x", n);
	return out[turn];
}

static hubJoin join(unsigned k, hubKind kind, const char* name, const char* code, time_t now)
{
	char secret[HUB_SECRET_MAX] = "";
	char hub[HUB_FINGERPRINT];
	hubDevice dev = { .kind = kind };
	(void)snprintf(dev.fingerprint, sizeof(dev.fingerprint), "%s", key(k));
	(void)snprintf(dev.name, sizeof(dev.name), "%s", name);
	return hub_code_split(code, secret, hub) == 0 ? hub_join(folder, &dev, 0, secret, now)
	                                              : HUB_FAILED;
}

/* with a fresh code, and with its host name; @return the ID it has now, or "" */
static const char* joins(unsigned k, const char* host, hubJoin want)
{
	static char out[4][HUB_ID];
	static unsigned turn = 0;
	char code[HUB_CODE_MAX];
	char secret[HUB_SECRET_MAX];
	char hub[HUB_FINGERPRINT];
	hubDevice dev = { .kind = HUB_COMPUTER };
	turn = (turn + 1) % 4;
	out[turn][0] = '\0';
	(void)snprintf(dev.fingerprint, sizeof(dev.fingerprint), "%s", key(k));
	(void)snprintf(dev.name, sizeof(dev.name), "%s", host);
	if ((hub_invite(folder, HUB_COMPUTER, NOW, code) == 0) &&
	    (hub_code_split(code, secret, hub) == 0) &&
	    (hub_join(folder, &dev, 1, secret, NOW) == want))
		memcpy(out[turn], dev.id, sizeof(dev.id));
	return out[turn];
}

static void path(char* out, size_t size, const char* name)
{
	(void)snprintf(out, size, "%s/%s", folder, name);
}

static int mode(const char* name)
{
	char file[128];
	struct stat st;
	path(file, sizeof(file), name);
	return stat(file, &st) == 0 ? (int)(st.st_mode & 0777) : -1;
}

static int test_join(void)
{
	char code[HUB_CODE_MAX];
	char secret[HUB_SECRET_MAX];
	char hub[HUB_FINGERPRINT];
	char mine[HUB_FINGERPRINT];
	char crt[128];
	hubDevices d;
	path(crt, sizeof(crt), "line.crt");
	CHECK(hub_key_read(crt, mine) == 0);
	CHECK(!hub_invited(folder, NOW));
	CHECK(hub_invite(folder, HUB_COMPUTER, NOW, code) == 0);
	CHECK(hub_invited(folder, NOW));
	CHECK((hub_code_split(code, secret, hub) == 0) && (strcmp(hub, mine) == 0));

	CHECK(join(1, HUB_APP, "office", code, NOW) == HUB_CODE_KIND);
	CHECK(join(1, HUB_COMPUTER, "off/ice", code, NOW) == HUB_NAME_BAD);
	CHECK(join(1, HUB_COMPUTER, "-office", code, NOW) == HUB_NAME_BAD);
	CHECK(join(1, HUB_COMPUTER, "office", code, NOW + HUB_CODE_TIME - 1) == HUB_JOINED);
	CHECK((hub_devices_read(folder, &d) == 0) && (d.count == 1));
	CHECK((d.list[0].kind == HUB_COMPUTER) && (strcmp(d.list[0].name, "office") == 0));
	CHECK(hub_devices_key(&d, key(1)) && !hub_devices_key(&d, key(2)));

	/* one code, one device; the same device may ask twice and keeps its name */
	CHECK(join(2, HUB_COMPUTER, "home", code, NOW + 5) == HUB_CODE_USED);
	CHECK(join(1, HUB_COMPUTER, "other", code, NOW + 5) == HUB_JOINED);
	CHECK((hub_devices_read(folder, &d) == 0) && (d.count == 1));
	CHECK(hub_devices_name(&d, "OFFICE") && !hub_devices_name(&d, "other"));
	return 0;
}

static int test_words(void)
{
	char code[HUB_CODE_MAX];
	char half[HUB_CODE_MAX];
	char secret[HUB_SECRET_MAX];
	char hub[HUB_FINGERPRINT];
	CHECK(hub_invite(folder, HUB_COMPUTER, NOW, code) == 0);
	CHECK(join(2, HUB_COMPUTER, "home", code, NOW + HUB_CODE_TIME) == HUB_CODE_OLD);
	CHECK(join(2, HUB_COMPUTER, "home", code, NOW + HUB_CODE_TIME + HUB_CODE_KEPT) ==
	      HUB_CODE_UNKNOWN);
	CHECK(!hub_invited(folder, NOW + HUB_CODE_TIME + HUB_CODE_KEPT));
	(void)snprintf(half, sizeof(half), "%.50s", code);
	CHECK(hub_code_split(half, secret, hub) != 0);

	/* a taken name doesn't cost the code */
	CHECK(join(2, HUB_COMPUTER, "Office", code, NOW) == HUB_NAME_TAKEN);
	CHECK(join(2, HUB_COMPUTER, "home", code, NOW) == HUB_JOINED);
	for (int x = HUB_JOINED; x <= HUB_FAILED; x++)
		CHECK(strlen(hub_join_words((hubJoin)x)) > 5);
	return 0;
}

static int test_remove(void)
{
	char code[HUB_CODE_MAX];
	hubDevices d;
	CHECK(hub_remove(folder, "nobody") == 1);
	CHECK(hub_remove(folder, "office") == 0);
	CHECK((hub_devices_read(folder, &d) == 0) && (d.count == 1));
	CHECK(!hub_devices_key(&d, key(1)) && hub_devices_key(&d, key(2)));
	/* its name is free again, and it needs a new code */
	CHECK(hub_invite(folder, HUB_COMPUTER, NOW, code) == 0);
	CHECK(join(3, HUB_COMPUTER, "office", code, NOW) == HUB_JOINED);
	return 0;
}

static int test_files(void)
{
	char code[HUB_CODE_MAX];
	char secret[HUB_SECRET_MAX];
	char hub[HUB_FINGERPRINT];
	char file[128];
	char text[8192] = "";
	CHECK(hub_invite(folder, HUB_APP, NOW, code) == 0);
	CHECK(hub_code_split(code, secret, hub) == 0);
	CHECK((mode("devices") == 0600) && (mode("codes") == 0600));
	path(file, sizeof(file), "codes");
	FILE* f = fopen(file, "r");
	CHECK(f);
	const size_t n = fread(text, 1, sizeof(text) - 1, f);
	(void)fclose(f);
	CHECK((n > 0) && !strstr(text, secret));
	return 0;
}

static int test_id(void)
{
	char id[HUB_ID];
	char label[HUB_LABEL_MAX];
	const char* const good[] = { "482913007", "482 913 007", "482-913-007", " 48 2913-007 " };
	const char* const bad[] = { "",           "48291300", "4829130071", "082913007", "482.913.007",
		                        "482913007x", "office",   "- -" };
	for (size_t x = 0; x < sizeof(good) / sizeof(good[0]); x++)
		CHECK((hub_id_read(good[x], id) == 0) && (strcmp(id, "482913007") == 0));
	for (size_t x = 0; x < sizeof(bad) / sizeof(bad[0]); x++)
		CHECK(hub_id_read(bad[x], id) != 0);
	CHECK(strcmp(hub_label("482913007", "office", label), "office (482 913 007)") == 0);
	CHECK(strcmp(hub_label("482913007", "", label), "482 913 007") == 0);
	/* a name never looks like an ID */
	CHECK(!hub_name_ok("482913007") && !hub_name_ok("482-913-007") && !hub_name_ok("1"));
	CHECK(hub_name_ok("482913007a") && hub_name_ok("pc-1"));
	return 0;
}

/* two computers with one host name both get in; an ID stays with its key and goes to no other */
static int test_ids(void)
{
	hubDevices d;
	char first[HUB_ID];
	char second[HUB_ID];
	char id[HUB_ID];
	(void)snprintf(first, sizeof(first), "%s", joins(20, "debian", HUB_JOINED));
	(void)snprintf(second, sizeof(second), "%s", joins(21, "Debian", HUB_JOINED_BARE));
	CHECK((hub_id_read(first, id) == 0) && (hub_id_read(second, id) == 0));
	CHECK(strcmp(first, second) != 0);
	CHECK(hub_devices_read(folder, &d) == 0);
	CHECK(hub_devices_find(&d, first) == hub_devices_find(&d, "DEBIAN"));
	const hubDevice* bare = hub_devices_find(&d, second);
	CHECK(bare && (bare->name[0] == '\0') && !hub_devices_name(&d, ""));

	/* another name, none, and the refusals; the ID stays */
	CHECK(hub_rename(folder, key(21), "debian") == HUB_NAME_TAKEN);
	CHECK(hub_rename(folder, key(21), "12345") == HUB_NAME_BAD);
	CHECK(hub_rename(folder, key(21), "attic") == HUB_JOINED);
	CHECK(hub_rename(folder, key(21), "Attic") == HUB_JOINED);
	CHECK(hub_rename(folder, key(20), "") == HUB_JOINED);
	CHECK(hub_rename(folder, key(99), "nobody") == HUB_FAILED);
	CHECK(hub_devices_read(folder, &d) == 0);
	CHECK(!hub_devices_find(&d, "debian") && !hub_devices_find(&d, first)->name[0]);
	CHECK(strcmp(hub_devices_find(&d, "attic")->id, second) == 0);

	/* removed by its ID as typed; joined again it has the same one; a new key has a new one */
	(void)snprintf(id, sizeof(id), "%s", first);
	char typed[HUB_LABEL_MAX];
	CHECK(hub_remove(folder, hub_label(first, "", typed)) == 0);
	CHECK(hub_remove(folder, first) == 1);
	const char* other = joins(22, "debian", HUB_JOINED);
	CHECK(other[0] && (strcmp(other, first) != 0) && (strcmp(other, second) != 0));
	CHECK(strcmp(joins(20, "cellar", HUB_JOINED), id) == 0);

	/* every ID given stands in the file once */
	char file[128];
	char line[256];
	int lines = 0;
	int mine = 0;
	path(file, sizeof(file), "ids");
	FILE* f = fopen(file, "r");
	CHECK(f);
	while (fgets(line, sizeof(line), f))
	{
		lines++;
		mine += strstr(line, id) != NULL;
	}
	(void)fclose(f);
	CHECK((mine == 1) && (lines >= 3) && (mode("ids") == 0600));
	CHECK((hub_remove(folder, "attic") == 0) && (hub_remove(folder, "cellar") == 0));
	return 0;
}

/* the places: the last one is given, the next is refused in words, a known device stays */
static int test_full(void)
{
	char code[HUB_CODE_MAX];
	char file[128];
	hubDevices d;
	path(file, sizeof(file), "devices");
	FILE* f = fopen(file, "w");
	CHECK(f);
	for (unsigned x = 0; x < HUB_DEVICES - 1; x++)
		(void)fprintf(f, "%s app %u a%u\n", key(1000 + x), 100000000 + x, x);
	CHECK(fclose(f) == 0);
	CHECK(hub_invite(folder, HUB_APP, NOW, code) == 0);
	CHECK(join(5, HUB_APP, "last", code, NOW) == HUB_JOINED);
	CHECK(hub_invite(folder, HUB_APP, NOW, code) == 0);
	CHECK(join(6, HUB_APP, "more", code, NOW) == HUB_FULL);
	CHECK(join(5, HUB_APP, "last", code, NOW) == HUB_JOINED);
	CHECK((hub_devices_read(folder, &d) == 0) && (d.count == HUB_DEVICES));

	int made = 0;
	while ((made <= HUB_CODES) && (hub_invite(folder, HUB_APP, NOW, code) == 0))
		made++;
	CHECK((made > 0) && (made < HUB_CODES));
	CHECK(hub_invite(folder, HUB_APP, NOW + HUB_CODE_TIME + HUB_CODE_KEPT, code) == 0);

	/* a list that can't be read is said, never taken for an empty one */
	f = fopen(file, "a");
	CHECK(f);
	(void)fprintf(f, "half a line\n");
	CHECK(fclose(f) == 0);
	CHECK(hub_devices_read(folder, &d) != 0);
	CHECK(join(7, HUB_APP, "late", code, NOW) == HUB_FAILED);
	return 0;
}

int main(void)
{
	char key_[128];
	char crt[128];
	char fingerprint[HUB_FINGERPRINT];
	int bad = 0;
	if (!mkdtemp(folder))
		return 1;
	path(key_, sizeof(key_), "line.key");
	path(crt, sizeof(crt), "line.crt");
	if (hub_key_make(key_, crt, fingerprint) != 0)
		return 1;
#define RUN(x)                                             \
	do                                                     \
	{                                                      \
		const int rc = (x);                                \
		(void)printf("%s %s\n", rc ? "FAIL" : "ok  ", #x); \
		bad += rc != 0;                                    \
	} while (0)
	RUN(test_join());
	RUN(test_words());
	RUN(test_remove());
	RUN(test_files());
	RUN(test_id());
	RUN(test_ids());
	RUN(test_full());
	const char* const files[] = { "line.key", "line.crt", "devices", "ids", "codes", "lock" };
	for (size_t x = 0; x < sizeof(files) / sizeof(files[0]); x++)
	{
		path(key_, sizeof(key_), files[x]);
		(void)unlink(key_);
	}
	(void)rmdir(folder);
	return bad ? 1 : 0;
}
