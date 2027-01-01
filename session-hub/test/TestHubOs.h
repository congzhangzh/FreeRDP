/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: what the tests need that Windows doesn't have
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

#ifndef FREERDP_SESSION_HUB_TEST_OS_H
#define FREERDP_SESSION_HUB_TEST_OS_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../hub_os.h"

#if defined(_WIN32)
#include <fcntl.h>
#define SHUT_RDWR SD_BOTH
#define TEST_REMOVE "rmdir /s /q "
#define TEST_FOLDER(name) name ".XXXXXX" /* where the test runs */

/** a test's own clock runs ahead of the real one, and two sockets need a little of that here */
static inline void test_breath(void)
{
	Sleep(3);
}

static inline int test_ends(int ends[2])
{
	return _pipe(ends, 256, _O_BINARY);
}

static inline int rand_r(unsigned* seed)
{
	*seed = *seed * 1103515245U + 12345U;
	return (int)(*seed >> 16 & 0x7fff);
}

static inline void* memmem(const void* in, size_t size, const void* what, size_t len)
{
	for (size_t x = 0; x + len <= size; x++)
	{
		if (memcmp((const char*)in + x, what, len) == 0)
			return (char*)in + x;
	}
	return NULL;
}

/** Windows: the rights are the folder's, the user's own profile; there is no mode to ask for */
static inline int test_mode(const char* name, int want)
{
	return GetFileAttributesA(name) != INVALID_FILE_ATTRIBUTES ? want : -1;
}

/** two connected TCP sockets that don't block */
static inline int test_pair(int s[2])
{
	struct sockaddr_in at = { .sin_family = AF_INET };
	struct sockaddr_storage from;
	socklen_t len = sizeof(at);
	(void)hub_os_start();
	at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	const int l = hub_socket(AF_INET, SOCK_STREAM);
	s[0] = hub_socket(AF_INET, SOCK_STREAM);
	s[1] = -1;
	if ((bind((SOCKET)l, (struct sockaddr*)&at, len) == 0) && (listen((SOCKET)l, 1) == 0) &&
	    (getsockname((SOCKET)l, (struct sockaddr*)&at, &len) == 0))
	{
		struct pollfd one = { .fd = (SOCKET)l, .events = POLLIN };
		(void)hub_connect(s[0], (struct sockaddr*)&at, len);
		(void)hub_os_wait(&one, 1, 1000000000ULL);
		len = sizeof(from);
		s[1] = hub_accept(l, &from, &len);
	}
	hub_close(l);
	return s[1] >= 0 ? 0 : -1;
}

static HANDLE testPipe;

static inline int test_parent(char* name, size_t size, int* own)
{
	HANDLE end = NULL;
	*own = 0;
	if (!CreatePipe(&end, &testPipe, NULL, 0))
		return -1;
	(void)snprintf(name, size, "%llu", (unsigned long long)(uintptr_t)end);
	return 0;
}

static inline void test_parent_end(int own)
{
	(void)own;
	(void)CloseHandle(testPipe);
}
#else
#include <fcntl.h>

static inline int test_ends(int ends[2])
{
	return pipe(ends);
}

static inline void test_breath(void)
{
}

#define TEST_REMOVE "rm -rf "
#define TEST_FOLDER(name) "/tmp/" name ".XXXXXX"

static inline int test_mode(const char* name, int want)
{
	struct stat st;
	(void)want;
	return stat(name, &st) == 0 ? (int)(st.st_mode & 0777) : -1;
}

static inline int test_pair(int s[2])
{
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, s) != 0)
		return -1;
#if defined(SO_NOSIGPIPE)
	(void)hub_set(s[0], SOL_SOCKET, SO_NOSIGPIPE, 1); /* as hub_socket() does */
	(void)hub_set(s[1], SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
	return (fcntl(s[0], F_SETFL, O_NONBLOCK) == 0) && (fcntl(s[1], F_SETFL, O_NONBLOCK) == 0) ? 0
	                                                                                          : -1;
}

static inline int test_parent(char* name, size_t size, int* own)
{
	int fd[2];
	if (pipe(fd) != 0)
		return -1;
	(void)snprintf(name, size, "%d", fd[0]);
	*own = fd[1];
	return 0;
}

static inline void test_parent_end(int own)
{
	(void)close(own);
}
#endif

#endif /* FREERDP_SESSION_HUB_TEST_OS_H */
