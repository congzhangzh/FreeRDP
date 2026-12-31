/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: the register: who is in the circle, and the codes that let a device in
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
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include "hub_file.h"
#include "hub_register.h"

#define HUB_LETTERS "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"

typedef struct
{
	char hash[65];
	hubKind kind;
	long long until;
	int used;
	int browser;
} hubCode;

typedef struct
{
	hubCode list[HUB_CODES];
	size_t count;
} hubCodes;

const char* hub_join_words(hubJoin answer)
{
	switch (answer)
	{
		case HUB_JOINED:
			return "Joined.";
		case HUB_CODE_UNKNOWN:
			return "The hub doesn't know this code. Ask for a new one (hub invite).";
		case HUB_CODE_USED:
			return "This code has been used already. Each device needs its own (hub invite).";
		case HUB_CODE_OLD:
			return "This code is too old: it was good for 10 minutes. Ask for a new one (hub "
			       "invite).";
		case HUB_CODE_KIND:
			return "This code is for the other kind of device: a computer to be reached and an app "
			       "each need their own (hub invite app, hub invite computer).";
		case HUB_NAME_BAD:
			return "A name has 1 to 32 letters, digits, - _ or . and begins with a letter, a digit "
			       "or _. At least one of them is a letter.";
		case HUB_NAME_TAKEN:
			return "Another device of this hub has this name already. Choose another; the code is "
			       "still good.";
		case HUB_FULL:
			return "The hub's list is full.";
		case HUB_JOINED_BARE:
			return "Joined without a name: another device of this hub has this host name already.";
		default:
			return "The hub could not write its list. Its owner finds the reason in its folder.";
	}
}

const char* hub_kind_word(hubKind kind)
{
	return kind == HUB_APP ? "app" : kind == HUB_COMPUTER ? "computer" : "none";
}

const char* hub_device_word(const hubDevice* dev)
{
	return dev->browser ? "browser" : hub_kind_word(dev->kind);
}

hubKind hub_kind(const char* word)
{
	if (strcmp(word, "app") == 0)
		return HUB_APP;
	return strcmp(word, "computer") == 0 ? HUB_COMPUTER : HUB_NONE;
}

int hub_name_ok(const char* name)
{
	const size_t n = strlen(name);
	return (n > 0) && (n <= HUB_NAME_MAX) && (name[0] != '-') && (name[0] != '.') &&
	       (strspn(name, HUB_LETTERS "0123456789-_.") == n) && (strcspn(name, HUB_LETTERS) < n);
}

int hub_id_read(const char* text, char id[HUB_ID])
{
	size_t n = 0;
	for (; *text; text++)
	{
		if ((*text == ' ') || (*text == '-'))
			continue;
		if ((*text < '0') || (*text > '9') || (n >= HUB_ID - 1))
			return -1;
		id[n++] = *text;
	}
	id[n] = '\0';
	return (n == HUB_ID - 1) && (id[0] != '0') ? 0 : -1;
}

const char* hub_label(const char* id, const char* name, char out[HUB_LABEL_MAX])
{
	if (name[0])
		(void)snprintf(out, HUB_LABEL_MAX, "%.32s (%.3s %.3s %.3s)", name, id, &id[3], &id[6]);
	else
		(void)snprintf(out, HUB_LABEL_MAX, "%.3s %.3s %.3s", id, &id[3], &id[6]);
	return out;
}

static int hub_hex(const char* text, size_t len)
{
	return (strlen(text) == len) && (strspn(text, "0123456789abcdef") == len);
}

/* ---- the files ---- */

int hub_devices_read(const char* folder, hubDevices* devices)
{
	char name[HUB_FILE_MAX];
	devices->count = 0;
	if (hub_file(name, sizeof(name), folder, "devices") != 0)
		return -1;
	FILE* f = hub_open(name, "r");
	if (!f)
		return errno == ENOENT ? 0 : -1;
	char text[256];
	int bad = 0;
	while (!bad && fgets(text, sizeof(text), f))
	{
		char kind[16];
		if ((text[0] == '#') || (text[0] == '\n'))
			continue;
		bad = devices->count >= HUB_DEVICES;
		if (bad)
			break;
		hubDevice* d = &devices->list[devices->count];
		char id[16];
		char more[16] = "";
		bad = (sscanf(text, "%64s %15s %15s %32s %15s", d->fingerprint, kind, id, d->name, more) <
		       4) ||
		      !hub_hex(d->fingerprint, HUB_FINGERPRINT - 1) || (hub_id_read(id, d->id) != 0);
		if (strcmp(d->name, "-") == 0)
			d->name[0] = '\0';
		else
			bad |= !hub_name_ok(d->name);
		d->kind = bad ? HUB_NONE : hub_kind(kind);
		bad |= d->kind == HUB_NONE;
		d->browser = (d->kind == HUB_APP) && (strcmp(more, "browser") == 0);
		devices->count += !bad;
	}
	bad |= ferror(f) != 0;
	(void)fclose(f);
	return bad ? -1 : 0;
}

static int hub_devices_write(const char* folder, const hubDevices* devices)
{
	char name[HUB_FILE_MAX];
	FILE* f = hub_write_begin(folder, "devices.new", name, sizeof(name));
	if (!f)
		return -1;
	for (size_t x = 0; x < devices->count; x++)
	{
		const hubDevice* d = &devices->list[x];
		(void)fprintf(f, "%s %s %s %s%s\n", d->fingerprint, hub_kind_word(d->kind), d->id,
		              d->name[0] ? d->name : "-", d->browser ? " browser" : "");
	}
	return hub_write_end(f, name, folder, "devices");
}

/* those of the last day; older ones are forgotten */
static int hub_codes_read(const char* folder, hubCodes* codes, time_t now)
{
	char name[HUB_FILE_MAX];
	codes->count = 0;
	if (hub_file(name, sizeof(name), folder, "codes") != 0)
		return -1;
	FILE* f = hub_open(name, "r");
	if (!f)
		return errno == ENOENT ? 0 : -1;
	char text[256];
	int bad = 0;
	while (!bad && (codes->count < HUB_CODES) && fgets(text, sizeof(text), f))
	{
		char kind[16];
		char state[8];
		char more[16] = "";
		hubCode* c = &codes->list[codes->count];
		bad =
		    (sscanf(text, "%64s %15s %lld %7s %15s", c->hash, kind, &c->until, state, more) < 4) ||
		    !hub_hex(c->hash, 64);
		if (bad)
			break;
		c->kind = hub_kind(kind);
		c->used = strcmp(state, "open") != 0;
		c->browser = strcmp(more, "browser") == 0;
		codes->count += c->until + HUB_CODE_KEPT > (long long)now;
	}
	bad |= ferror(f) != 0;
	(void)fclose(f);
	return bad ? -1 : 0;
}

static int hub_codes_write(const char* folder, const hubCodes* codes)
{
	char name[HUB_FILE_MAX];
	FILE* f = hub_write_begin(folder, "codes.new", name, sizeof(name));
	if (!f)
		return -1;
	for (size_t x = 0; x < codes->count; x++)
		(void)fprintf(f, "%s %s %lld %s%s\n", codes->list[x].hash,
		              hub_kind_word(codes->list[x].kind), codes->list[x].until,
		              codes->list[x].used ? "used" : "open",
		              codes->list[x].browser ? " browser" : "");
	return hub_write_end(f, name, folder, "codes");
}

/* ---- who is in ---- */

const hubDevice* hub_devices_key(const hubDevices* devices, const char* fingerprint)
{
	for (size_t x = 0; x < devices->count; x++)
	{
		if (strcmp(devices->list[x].fingerprint, fingerprint) == 0)
			return &devices->list[x];
	}
	return NULL;
}

const hubDevice* hub_devices_name(const hubDevices* devices, const char* name)
{
	for (size_t x = 0; x < devices->count; x++)
	{
		if (name[0] && (strcasecmp(devices->list[x].name, name) == 0))
			return &devices->list[x];
	}
	return NULL;
}

const hubDevice* hub_devices_find(const hubDevices* devices, const char* text)
{
	char id[HUB_ID];
	if (hub_id_read(text, id) != 0)
		return hub_devices_name(devices, text);
	for (size_t x = 0; x < devices->count; x++)
	{
		if (strcmp(devices->list[x].id, id) == 0)
			return &devices->list[x];
	}
	return NULL;
}

/* ---- the IDs ---- */

/* One look through the file of all IDs ever given. id: is it given? fingerprint: which is its?
 * @return 1: found (and id filled in); 0: no; -1: the file can't be read */
static int hub_ids_look(const char* folder, char id[HUB_ID], const char* fingerprint, FILE* copy)
{
	char name[HUB_FILE_MAX];
	char text[256];
	int rc = 0;
	if (hub_file(name, sizeof(name), folder, "ids") != 0)
		return -1;
	FILE* f = hub_open(name, "r");
	if (!f)
		return errno == ENOENT ? 0 : -1;
	while ((rc == 0) && fgets(text, sizeof(text), f))
	{
		char given[HUB_ID];
		char word[16];
		char key[HUB_FINGERPRINT];
		if ((sscanf(text, "%15s %64s", word, key) != 2) || (hub_id_read(word, given) != 0) ||
		    !hub_hex(key, HUB_FINGERPRINT - 1))
			rc = -1;
		else if (copy)
			(void)fprintf(copy, "%s %s\n", given, key);
		else if (fingerprint ? strcmp(key, fingerprint) == 0 : strcmp(given, id) == 0)
		{
			memcpy(id, given, sizeof(given));
			rc = 1;
		}
	}
	if (ferror(f))
		rc = -1;
	(void)fclose(f);
	return rc;
}

/* nine digits at random, the first not 0, each number as likely as the others */
static int hub_id_random(char id[HUB_ID])
{
	const uint32_t all = 900000000U;
	uint32_t number = 0;
	do
	{
		if (RAND_bytes((uint8_t*)&number, sizeof(number)) != 1)
			return -1;
	} while (number >= UINT32_MAX - UINT32_MAX % all);
	(void)snprintf(id, HUB_ID, "%u", 100000000U + number % all);
	return 0;
}

/* the ID of this key: the one it had before, or a new one that nobody ever had */
static int hub_id_give(const char* folder, const char* fingerprint, char id[HUB_ID])
{
	char name[HUB_FILE_MAX];
	int rc = hub_ids_look(folder, id, fingerprint, NULL);
	if (rc != 0)
		return rc > 0 ? 0 : -1;
	do
	{
		if (hub_id_random(id) != 0)
			return -1;
		rc = hub_ids_look(folder, id, NULL, NULL);
	} while (rc > 0);
	if (rc != 0)
		return -1;
	FILE* f = hub_write_begin(folder, "ids.new", name, sizeof(name));
	if (!f)
		return -1;
	rc = hub_ids_look(folder, id, NULL, f);
	(void)fprintf(f, "%s %s\n", id, fingerprint);
	if (rc == 0)
		return hub_write_end(f, name, folder, "ids");
	(void)fclose(f);
	(void)unlink(name);
	return -1;
}

int hub_remove(const char* folder, const char* text)
{
	hubDevices devices;
	int rc = -1;
	const int lock = hub_lock(folder);
	if (lock < 0)
		return -1;
	if (hub_devices_read(folder, &devices) == 0)
	{
		const hubDevice* found = hub_devices_find(&devices, text);
		rc = found ? 0 : 1;
		if (found)
		{
			const size_t at = (size_t)(found - devices.list);
			devices.count--;
			memmove(&devices.list[at], &devices.list[at + 1],
			        (devices.count - at) * sizeof(devices.list[0]));
			rc = hub_devices_write(folder, &devices);
		}
	}
	(void)close(lock);
	return rc;
}

hubJoin hub_rename(const char* folder, const char* fingerprint, const char* name)
{
	hubDevices devices;
	hubJoin rc = HUB_FAILED;
	if (name[0] && !hub_name_ok(name))
		return HUB_NAME_BAD;
	const int lock = hub_lock(folder);
	if (lock < 0)
		return HUB_FAILED;
	if (hub_devices_read(folder, &devices) == 0)
	{
		const hubDevice* mine = hub_devices_key(&devices, fingerprint);
		const hubDevice* other = hub_devices_name(&devices, name);
		if (mine && other && (other != mine))
			rc = HUB_NAME_TAKEN;
		else if (mine)
		{
			hubDevice* d = &devices.list[mine - devices.list];
			(void)snprintf(d->name, sizeof(d->name), "%s", name);
			rc = hub_devices_write(folder, &devices) == 0 ? HUB_JOINED : HUB_FAILED;
		}
	}
	(void)close(lock);
	return rc;
}

/* ---- the codes ---- */

/* the file holds no code, only what is needed to know one again */
static int hub_code_hash(const char* secret, char out[65])
{
	uint8_t hash[EVP_MAX_MD_SIZE];
	unsigned int n = 0;
	if ((EVP_Digest(secret, strlen(secret), hash, &n, EVP_sha256(), NULL) != 1) || (n != 32))
		return -1;
	for (size_t x = 0; x < n; x++)
		(void)snprintf(&out[2 * x], 3, "%02x", hash[x]);
	return 0;
}

static int hub_invite_one(const char* folder, hubKind kind, int browser, time_t now,
                          char code[HUB_CODE_MAX])
{
	char crt[HUB_FILE_MAX];
	char fingerprint[HUB_FINGERPRINT];
	char secret[HUB_SECRET_MAX];
	uint8_t bytes[(HUB_SECRET_MAX - 1) / 2];
	hubCodes codes;
	int rc = -1;
	if ((hub_file(crt, sizeof(crt), folder, "line.crt") != 0) ||
	    (hub_key_read(crt, fingerprint) != 0) || (RAND_bytes(bytes, sizeof(bytes)) != 1))
		return -1;
	for (size_t x = 0; x < sizeof(bytes); x++)
		(void)snprintf(&secret[2 * x], 3, "%02x", bytes[x]);
	const int lock = hub_lock(folder);
	if (lock < 0)
		return -1;
	if ((hub_codes_read(folder, &codes, now) == 0) && (codes.count < HUB_CODES))
	{
		hubCode* c = &codes.list[codes.count++];
		*c = (hubCode){ .kind = kind, .until = (long long)now + HUB_CODE_TIME, .browser = browser };
		if ((hub_code_hash(secret, c->hash) == 0) && (hub_codes_write(folder, &codes) == 0))
		{
			(void)snprintf(code, HUB_CODE_MAX, "%s%s", secret, fingerprint);
			rc = 0;
		}
	}
	(void)close(lock);
	OPENSSL_cleanse(bytes, sizeof(bytes));
	OPENSSL_cleanse(secret, sizeof(secret));
	return rc;
}

int hub_invite(const char* folder, hubKind kind, time_t now, char code[HUB_CODE_MAX])
{
	return hub_invite_one(folder, kind, 0, now, code);
}

int hub_invite_browser(const char* folder, time_t now, char code[HUB_CODE_MAX])
{
	return hub_invite_one(folder, HUB_APP, 1, now, code);
}

int hub_browsers(const char* folder, const hubDevices* devices, time_t now)
{
	hubCodes codes;
	for (size_t x = 0; x < devices->count; x++)
	{
		if (devices->list[x].browser)
			return 1;
	}
	if (hub_codes_read(folder, &codes, now) != 0)
		return 0;
	for (size_t x = 0; x < codes.count; x++)
	{
		if (codes.list[x].browser)
			return 1;
	}
	return 0;
}

int hub_code_split(const char* code, char secret[HUB_SECRET_MAX], char fingerprint[HUB_FINGERPRINT])
{
	if (!hub_hex(code, HUB_CODE_MAX - 1))
		return -1;
	memcpy(secret, code, HUB_SECRET_MAX - 1);
	secret[HUB_SECRET_MAX - 1] = '\0';
	(void)snprintf(fingerprint, HUB_FINGERPRINT, "%s", &code[HUB_SECRET_MAX - 1]);
	return 0;
}

int hub_invited(const char* folder, time_t now)
{
	hubCodes codes;
	return (hub_codes_read(folder, &codes, now) == 0) && (codes.count > 0);
}

static hubJoin hub_join_locked(const char* folder, hubDevice* dev, int host, const char* secret,
                               time_t now)
{
	hubDevices devices;
	hubCodes codes;
	char hash[65];
	hubCode* code = NULL;
	hubJoin rc = HUB_JOINED;
	if ((hub_devices_read(folder, &devices) != 0) || (hub_codes_read(folder, &codes, now) != 0) ||
	    (hub_code_hash(secret, hash) != 0))
		return HUB_FAILED;
	const hubDevice* old = hub_devices_key(&devices, dev->fingerprint);
	if (old && (old->kind == dev->kind))
	{
		*dev = *old;
		return HUB_JOINED;
	}
	for (size_t x = 0; x < codes.count; x++)
	{
		if (CRYPTO_memcmp(codes.list[x].hash, hash, sizeof(hash)) == 0)
			code = &codes.list[x];
	}
	if (!code)
		return HUB_CODE_UNKNOWN;
	if (code->used)
		return HUB_CODE_USED;
	if (code->until <= (long long)now)
		return HUB_CODE_OLD;
	if (old || (code->kind != dev->kind) || (code->browser != dev->browser))
		return HUB_CODE_KIND;
	if (dev->name[0] && !hub_name_ok(dev->name))
		return HUB_NAME_BAD;
	if (hub_devices_name(&devices, dev->name))
	{
		if (!host)
			return HUB_NAME_TAKEN;
		dev->name[0] = '\0';
		rc = HUB_JOINED_BARE;
	}
	if (devices.count >= HUB_DEVICES)
		return HUB_FULL;
	/* The ID first: one that is given but not used is no harm, its key gets it the next time. Then
	 * the code is used up: a hub that dies in between lets nobody in twice. */
	if (hub_id_give(folder, dev->fingerprint, dev->id) != 0)
		return HUB_FAILED;
	code->used = 1;
	if (hub_codes_write(folder, &codes) != 0)
		return HUB_FAILED;
	devices.list[devices.count++] = *dev;
	return hub_devices_write(folder, &devices) == 0 ? rc : HUB_FAILED;
}

hubJoin hub_join(const char* folder, hubDevice* dev, int host, const char* secret, time_t now)
{
	const int lock = hub_lock(folder);
	if (lock < 0)
		return HUB_FAILED;
	const hubJoin rc = hub_join_locked(folder, dev, host, secret, now);
	(void)close(lock);
	return rc;
}
