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
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include "hub_register.h"

typedef struct
{
	char hash[65];
	hubKind kind;
	long long until;
	int used;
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
			       "or _.";
		case HUB_NAME_TAKEN:
			return "Another device of this hub has this name already. Choose another; the code is "
			       "still good.";
		case HUB_FULL:
			return "The hub's list is full.";
		default:
			return "The hub could not write its list. Its owner finds the reason in its folder.";
	}
}

const char* hub_kind_word(hubKind kind)
{
	return kind == HUB_APP ? "app" : kind == HUB_COMPUTER ? "computer" : "none";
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
	       (strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == n);
}

static int hub_hex(const char* text, size_t len)
{
	return (strlen(text) == len) && (strspn(text, "0123456789abcdef") == len);
}

static int hub_file(char* out, size_t size, const char* folder, const char* name)
{
	const int len = snprintf(out, size, "%s/%s", folder, name);
	return (len > 0) && ((size_t)len < size) ? 0 : -1;
}

/* ---- the files ---- */

static int hub_lock(const char* folder)
{
	char name[512];
	if (hub_file(name, sizeof(name), folder, "lock") != 0)
		return -1;
	const int fd = open(name, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if ((fd >= 0) && (flock(fd, LOCK_EX) != 0))
	{
		(void)close(fd);
		return -1;
	}
	return fd;
}

/* a new file takes the old one's name only when all of it is on the disk */
static FILE* hub_write_begin(const char* folder, const char* what, char* name, size_t size)
{
	if (hub_file(name, size, folder, what) != 0)
		return NULL;
	(void)unlink(name);
	const int fd = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	FILE* f = fd >= 0 ? fdopen(fd, "w") : NULL;
	if (!f && (fd >= 0))
		(void)close(fd);
	return f;
}

static int hub_write_end(FILE* f, const char* from, const char* folder, const char* what)
{
	char to[512];
	int bad = (fflush(f) != 0) || ferror(f) || (fsync(fileno(f)) != 0);
	bad |= fclose(f) != 0;
	if (bad || (hub_file(to, sizeof(to), folder, what) != 0) || (rename(from, to) != 0))
	{
		(void)unlink(from);
		return -1;
	}
	return 0;
}

int hub_devices_read(const char* folder, hubDevices* devices)
{
	char name[512];
	devices->count = 0;
	if (hub_file(name, sizeof(name), folder, "devices") != 0)
		return -1;
	FILE* f = fopen(name, "re");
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
		bad = (sscanf(text, "%64s %15s %32s", d->fingerprint, kind, d->name) != 3) ||
		      !hub_hex(d->fingerprint, HUB_FINGERPRINT - 1) || !hub_name_ok(d->name);
		d->kind = bad ? HUB_NONE : hub_kind(kind);
		bad |= d->kind == HUB_NONE;
		devices->count += !bad;
	}
	bad |= ferror(f) != 0;
	(void)fclose(f);
	return bad ? -1 : 0;
}

static int hub_devices_write(const char* folder, const hubDevices* devices)
{
	char name[512];
	FILE* f = hub_write_begin(folder, "devices.new", name, sizeof(name));
	if (!f)
		return -1;
	for (size_t x = 0; x < devices->count; x++)
		(void)fprintf(f, "%s %s %s\n", devices->list[x].fingerprint,
		              hub_kind_word(devices->list[x].kind), devices->list[x].name);
	return hub_write_end(f, name, folder, "devices");
}

/* those of the last day; older ones are forgotten */
static int hub_codes_read(const char* folder, hubCodes* codes, time_t now)
{
	char name[512];
	codes->count = 0;
	if (hub_file(name, sizeof(name), folder, "codes") != 0)
		return -1;
	FILE* f = fopen(name, "re");
	if (!f)
		return errno == ENOENT ? 0 : -1;
	char text[256];
	int bad = 0;
	while (!bad && (codes->count < HUB_CODES) && fgets(text, sizeof(text), f))
	{
		char kind[16];
		char state[8];
		hubCode* c = &codes->list[codes->count];
		bad = (sscanf(text, "%64s %15s %lld %7s", c->hash, kind, &c->until, state) != 4) ||
		      !hub_hex(c->hash, 64);
		if (bad)
			break;
		c->kind = hub_kind(kind);
		c->used = strcmp(state, "open") != 0;
		codes->count += c->until + HUB_CODE_KEPT > (long long)now;
	}
	bad |= ferror(f) != 0;
	(void)fclose(f);
	return bad ? -1 : 0;
}

static int hub_codes_write(const char* folder, const hubCodes* codes)
{
	char name[512];
	FILE* f = hub_write_begin(folder, "codes.new", name, sizeof(name));
	if (!f)
		return -1;
	for (size_t x = 0; x < codes->count; x++)
		(void)fprintf(f, "%s %s %lld %s\n", codes->list[x].hash, hub_kind_word(codes->list[x].kind),
		              codes->list[x].until, codes->list[x].used ? "used" : "open");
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
		if (strcasecmp(devices->list[x].name, name) == 0)
			return &devices->list[x];
	}
	return NULL;
}

int hub_remove(const char* folder, const char* name)
{
	hubDevices devices;
	int rc = -1;
	const int lock = hub_lock(folder);
	if (lock < 0)
		return -1;
	if (hub_devices_read(folder, &devices) == 0)
	{
		const hubDevice* found = hub_devices_name(&devices, name);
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

int hub_invite(const char* folder, hubKind kind, time_t now, char code[HUB_CODE_MAX])
{
	char crt[512];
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
		*c = (hubCode){ .kind = kind, .until = (long long)now + HUB_CODE_TIME };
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

static hubJoin hub_join_locked(const char* folder, const char* fingerprint, hubKind kind,
                               char name[HUB_NAME_MAX + 1], const char* secret, time_t now)
{
	hubDevices devices;
	hubCodes codes;
	char hash[65];
	hubCode* code = NULL;
	if ((hub_devices_read(folder, &devices) != 0) || (hub_codes_read(folder, &codes, now) != 0) ||
	    (hub_code_hash(secret, hash) != 0))
		return HUB_FAILED;
	const hubDevice* old = hub_devices_key(&devices, fingerprint);
	if (old && (old->kind == kind))
	{
		memcpy(name, old->name, sizeof(old->name));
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
	if (old || (code->kind != kind))
		return HUB_CODE_KIND;
	if (!hub_name_ok(name))
		return HUB_NAME_BAD;
	if (hub_devices_name(&devices, name))
		return HUB_NAME_TAKEN;
	if (devices.count >= HUB_DEVICES)
		return HUB_FULL;
	/* used up first: a hub that dies in between lets nobody in twice */
	code->used = 1;
	if (hub_codes_write(folder, &codes) != 0)
		return HUB_FAILED;
	hubDevice* d = &devices.list[devices.count++];
	memset(d, 0, sizeof(*d));
	d->kind = kind;
	(void)snprintf(d->fingerprint, sizeof(d->fingerprint), "%s", fingerprint);
	(void)snprintf(d->name, sizeof(d->name), "%s", name);
	return hub_devices_write(folder, &devices) == 0 ? HUB_JOINED : HUB_FAILED;
}

hubJoin hub_join(const char* folder, const char* fingerprint, hubKind kind,
                 char name[HUB_NAME_MAX + 1], const char* secret, time_t now)
{
	const int lock = hub_lock(folder);
	if (lock < 0)
		return HUB_FAILED;
	const hubJoin rc = hub_join_locked(folder, fingerprint, kind, name, secret, now);
	(void)close(lock);
	return rc;
}
