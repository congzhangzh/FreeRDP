/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: the key of the stateless resets of RDP over QUIC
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
#define _GNU_SOURCE /* MADV_*, O_CLOEXEC */
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include "sesman_key.h"

/* the labels keep the uses of the master key apart */
static const char key_label[] = "freerdp-shadow-sesman QUIC stateless reset 1";
static const char last_label[] = "freerdp-shadow-sesman QUIC last user 1";

/* the last user's file: the number (4 bytes, big endian) and its seal */
#define LAST_LEN (4 + SESMAN_KEY_LEN)

typedef struct
{
	uint8_t master[SESMAN_KEY_LEN];
	uint8_t ready;
	/* under g_lastLock: the UDP listener's thread reads them */
	uint8_t last[SESMAN_KEY_LEN]; /* the last user's key */
	uint8_t lastReady;
	int64_t lastUid;
} KeyPage;

static KeyPage* g_page = NULL;
static char g_dir[PATH_MAX]; /* the state directory, "": none */
static pthread_mutex_t g_lastLock = PTHREAD_MUTEX_INITIALIZER;

static KeyPage* key_page(void)
{
	if (g_page)
		return g_page;
	void* page =
	    mmap(NULL, sizeof(KeyPage), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (page == MAP_FAILED)
		return NULL;
	/* without either the key still works, only less guarded (an old kernel) */
#if defined(MADV_DONTDUMP)
	(void)madvise(page, sizeof(KeyPage), MADV_DONTDUMP);
#endif
#if defined(MADV_WIPEONFORK)
	(void)madvise(page, sizeof(KeyPage), MADV_WIPEONFORK);
#endif
	g_page = page;
	return g_page;
}

/* the directory, when it is ours and nobody else may put a file there */
static int key_open_dir(const char* path)
{
	if (!path || !path[0])
		return -1;
	const int dir = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dir < 0)
		return -1;
	struct stat st;
	if ((fstat(dir, &st) != 0) || (st.st_uid != geteuid()) || (st.st_mode & (S_IWGRP | S_IWOTH)))
	{
		close(dir);
		return -1;
	}
	return dir;
}

/* one of the two: out is written, or in is read */
static bool key_transfer(int fd, uint8_t* in, const uint8_t* out, size_t length)
{
	size_t done = 0;
	while (done < length)
	{
		const ssize_t rc =
		    out ? write(fd, out + done, length - done) : read(fd, in + done, length - done);
		if ((rc < 0) && (errno == EINTR))
			continue;
		if (rc <= 0)
			return false;
		done += (size_t)rc;
	}
	return true;
}

/* 1: read; 0: there is no file; -1: not one to use (damaged, unreadable, or open to others) */
static int key_read(int dir, const char* name, uint8_t* data, size_t length)
{
	const int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0)
		return (errno == ENOENT) ? 0 : -1;
	struct stat st;
	const bool good = (fstat(fd, &st) == 0) && S_ISREG(st.st_mode) && (st.st_uid == geteuid()) &&
	                  ((st.st_mode & (S_IRWXG | S_IRWXO)) == 0) && (st.st_size == (off_t)length) &&
	                  key_transfer(fd, data, NULL, length);
	close(fd);
	return good ? 1 : -1;
}

/* a new file, 0600 from its first moment, then in the old one's place in one step */
static bool key_save(int dir, const char* name, const uint8_t* data, size_t length)
{
	char fresh[64];
	(void)snprintf(fresh, sizeof(fresh), "%s.new", name);
	if ((unlinkat(dir, fresh, 0) != 0) && (errno != ENOENT))
		return false;
	const int fd =
	    openat(dir, fresh, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, S_IRUSR | S_IWUSR);
	if (fd < 0)
		return false;
	bool saved = key_transfer(fd, NULL, data, length) && (fsync(fd) == 0);
	if (close(fd) != 0)
		saved = false;
	if (saved && (renameat(dir, fresh, dir, name) == 0))
	{
		(void)fsync(dir);
		return true;
	}
	(void)unlinkat(dir, fresh, 0);
	return false;
}

/* HMAC-SHA256 of a label with its zero and a user's number, under the master key */
static bool key_derive(const char* label, size_t labelSize, uint32_t number,
                       uint8_t out[SESMAN_KEY_LEN])
{
	const KeyPage* page = g_page;
	uint8_t input[64];
	if (!page || !page->ready || (labelSize + 4 > sizeof(input)))
		return false;
	memcpy(input, label, labelSize);
	for (size_t x = 0; x < 4; x++)
		input[labelSize + x] = (uint8_t)(number >> (24 - 8 * x));
	unsigned int length = 0;
	return (HMAC(EVP_sha256(), page->master, SESMAN_KEY_LEN, input, labelSize + 4, out, &length) !=
	        NULL) &&
	       (length == SESMAN_KEY_LEN);
}

/* in memory only */
static void last_remember(int64_t uid)
{
	KeyPage* page = g_page;
	if (!page)
		return;
	uint8_t key[SESMAN_KEY_LEN] = { 0 };
	const bool known = (uid >= 0) && sesman_key_for_user((uid_t)uid, key);
	pthread_mutex_lock(&g_lastLock);
	memcpy(page->last, key, sizeof(page->last));
	page->lastReady = known ? 1 : 0;
	page->lastUid = uid;
	pthread_mutex_unlock(&g_lastLock);
	OPENSSL_cleanse(key, sizeof(key));
}

/* the file's user, -1 without one that this master key sealed */
static int64_t last_read(int dir)
{
	uint8_t data[LAST_LEN];
	uint8_t seal[SESMAN_KEY_LEN];
	if (key_read(dir, SESMAN_KEY_LAST_FILE, data, sizeof(data)) != 1)
		return -1;
	const uint32_t number = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
	                        ((uint32_t)data[2] << 8) | (uint32_t)data[3];
	if (!key_derive(last_label, sizeof(last_label), number, seal) ||
	    (CRYPTO_memcmp(seal, &data[4], sizeof(seal)) != 0))
		return -1;
	return (int64_t)number;
}

void sesman_key_set_last(int64_t uid)
{
	if (uid == sesman_key_last())
		return;
	last_remember(uid);
	const int dir = key_open_dir(g_dir);
	if (dir < 0)
		return;
	uint8_t data[LAST_LEN];
	for (size_t x = 0; x < 4; x++)
		data[x] = (uint8_t)((uint64_t)uid >> (24 - 8 * x));
	/* a file that cannot be written must not go on naming the one before */
	if ((uid < 0) || !key_derive(last_label, sizeof(last_label), (uint32_t)uid, &data[4]) ||
	    !key_save(dir, SESMAN_KEY_LAST_FILE, data, sizeof(data)))
		(void)unlinkat(dir, SESMAN_KEY_LAST_FILE, 0);
	close(dir);
}

int64_t sesman_key_last(void)
{
	const KeyPage* page = g_page;
	if (!page)
		return -1;
	pthread_mutex_lock(&g_lastLock);
	const int64_t uid = page->lastReady ? page->lastUid : -1;
	pthread_mutex_unlock(&g_lastLock);
	return uid;
}

bool sesman_key_for_last(uint8_t key[SESMAN_KEY_LEN])
{
	const KeyPage* page = g_page;
	if (!page)
		return false;
	pthread_mutex_lock(&g_lastLock);
	const bool known = page->lastReady != 0;
	if (known)
		memcpy(key, page->last, SESMAN_KEY_LEN);
	pthread_mutex_unlock(&g_lastLock);
	return known;
}

SesmanKeyState sesman_key_init(const char* path)
{
	KeyPage* page = key_page();
	if (!page)
		return SESMAN_KEY_NONE;
	page->ready = 0;
	(void)snprintf(g_dir, sizeof(g_dir), "%s", path ? path : "");

	const int dir = key_open_dir(path);
	const int found = (dir >= 0) ? key_read(dir, SESMAN_KEY_FILE, page->master, SESMAN_KEY_LEN) : 0;
	SesmanKeyState state = SESMAN_KEY_READ;
	if (found != 1)
	{
		if (RAND_bytes(page->master, SESMAN_KEY_LEN) != 1)
			state = SESMAN_KEY_NONE;
		else if ((dir < 0) || !key_save(dir, SESMAN_KEY_FILE, page->master, SESMAN_KEY_LEN))
			state = SESMAN_KEY_UNSAVED;
		else
			state = (found == 0) ? SESMAN_KEY_CREATED : SESMAN_KEY_REPLACED;
	}
	page->ready = (state != SESMAN_KEY_NONE) ? 1 : 0;
	last_remember((dir >= 0) ? last_read(dir) : -1);
	if (dir >= 0)
		close(dir);
	return state;
}

bool sesman_key_for_user(uid_t uid, uint8_t key[SESMAN_KEY_LEN])
{
	return key_derive(key_label, sizeof(key_label), (uint32_t)uid, key);
}

bool sesman_key_load_file(const char* name, uint8_t* data, size_t length)
{
	const int dir = key_open_dir(g_dir);
	if (dir < 0)
		return false;
	const bool loaded = key_read(dir, name, data, length) == 1;
	close(dir);
	return loaded;
}

bool sesman_key_save_file(const char* name, const uint8_t* data, size_t length)
{
	const int dir = key_open_dir(g_dir);
	if (dir < 0)
		return false;
	const bool saved = key_save(dir, name, data, length);
	close(dir);
	return saved;
}

void sesman_key_remove_file(const char* name)
{
	const int dir = key_open_dir(g_dir);
	if (dir < 0)
		return;
	(void)unlinkat(dir, name, 0);
	close(dir);
}
