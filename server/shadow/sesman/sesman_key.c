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

/* the label keeps this use of the master key apart from any other */
static const char key_label[] = "freerdp-shadow-sesman QUIC stateless reset 1";

typedef struct
{
	uint8_t master[SESMAN_KEY_LEN];
	uint8_t ready;
} KeyPage;

static KeyPage* g_page = NULL;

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

static bool key_transfer(int fd, uint8_t* data, size_t length, bool out)
{
	size_t done = 0;
	while (done < length)
	{
		const ssize_t rc =
		    out ? write(fd, data + done, length - done) : read(fd, data + done, length - done);
		if ((rc < 0) && (errno == EINTR))
			continue;
		if (rc <= 0)
			return false;
		done += (size_t)rc;
	}
	return true;
}

/* 1: read; 0: there is no file; -1: not one to use (damaged, unreadable, or open to others) */
static int key_read(int dir, uint8_t master[SESMAN_KEY_LEN])
{
	const int fd = openat(dir, SESMAN_KEY_FILE, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0)
		return (errno == ENOENT) ? 0 : -1;
	struct stat st;
	const bool good = (fstat(fd, &st) == 0) && S_ISREG(st.st_mode) && (st.st_uid == geteuid()) &&
	                  ((st.st_mode & (S_IRWXG | S_IRWXO)) == 0) && (st.st_size == SESMAN_KEY_LEN) &&
	                  key_transfer(fd, master, SESMAN_KEY_LEN, false);
	close(fd);
	return good ? 1 : -1;
}

/* a new file, 0600 from its first moment, then in the old one's place in one step */
static bool key_save(int dir, uint8_t master[SESMAN_KEY_LEN])
{
	static const char fresh[] = SESMAN_KEY_FILE ".new";
	if ((unlinkat(dir, fresh, 0) != 0) && (errno != ENOENT))
		return false;
	const int fd =
	    openat(dir, fresh, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, S_IRUSR | S_IWUSR);
	if (fd < 0)
		return false;
	bool saved = key_transfer(fd, master, SESMAN_KEY_LEN, true) && (fsync(fd) == 0);
	if (close(fd) != 0)
		saved = false;
	if (saved && (renameat(dir, fresh, dir, SESMAN_KEY_FILE) == 0))
	{
		(void)fsync(dir);
		return true;
	}
	(void)unlinkat(dir, fresh, 0);
	return false;
}

SesmanKeyState sesman_key_init(const char* path)
{
	KeyPage* page = key_page();
	if (!page)
		return SESMAN_KEY_NONE;
	page->ready = 0;

	const int dir = key_open_dir(path);
	const int found = (dir >= 0) ? key_read(dir, page->master) : 0;
	SesmanKeyState state = SESMAN_KEY_READ;
	if (found != 1)
	{
		if (RAND_bytes(page->master, SESMAN_KEY_LEN) != 1)
			state = SESMAN_KEY_NONE;
		else if ((dir < 0) || !key_save(dir, page->master))
			state = SESMAN_KEY_UNSAVED;
		else
			state = (found == 0) ? SESMAN_KEY_CREATED : SESMAN_KEY_REPLACED;
	}
	if (dir >= 0)
		close(dir);
	page->ready = (state != SESMAN_KEY_NONE) ? 1 : 0;
	return state;
}

bool sesman_key_for_user(uid_t uid, uint8_t key[SESMAN_KEY_LEN])
{
	const KeyPage* page = g_page;
	if (!page || !page->ready)
		return false;
	uint8_t input[sizeof(key_label) + 4]; /* the label with its zero, then the number */
	memcpy(input, key_label, sizeof(key_label));
	const uint32_t number = (uint32_t)uid;
	for (size_t x = 0; x < 4; x++)
		input[sizeof(key_label) + x] = (uint8_t)(number >> (24 - 8 * x));
	unsigned int length = 0;
	return (HMAC(EVP_sha256(), page->master, SESMAN_KEY_LEN, input, sizeof(input), key, &length) !=
	        NULL) &&
	       (length == SESMAN_KEY_LEN);
}
