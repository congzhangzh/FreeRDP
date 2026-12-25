/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Whether this computer still has the address a connection uses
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

#include <winpr/crt.h>
#include <winpr/winsock.h>

#include "../tcp.h"

#if defined(__linux__)
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <sys/socket.h>
#include <unistd.h>

#define TEST(cond)                                                                  \
	do                                                                              \
	{                                                                               \
		if (!(cond))                                                                \
		{                                                                           \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			goto fail;                                                              \
		}                                                                           \
	} while (0)

static struct sockaddr_storage place(const char* text, UINT32 scope)
{
	struct sockaddr_storage rc = WINPR_C_ARRAY_INIT;
	struct sockaddr_in in = WINPR_C_ARRAY_INIT;
	struct sockaddr_in6 in6 = WINPR_C_ARRAY_INIT;
	if (inet_pton(AF_INET, text, &in.sin_addr) == 1)
	{
		in.sin_family = AF_INET;
		memcpy(&rc, &in, sizeof(in));
	}
	else if (inet_pton(AF_INET6, text, &in6.sin6_addr) == 1)
	{
		in6.sin6_family = AF_INET6;
		in6.sin6_scope_id = scope;
		memcpy(&rc, &in6, sizeof(in6));
	}
	return rc;
}

static BOOL test_list(void)
{
	BOOL rc = FALSE;
	static const char* const mine[] = { "127.0.0.1", "192.0.2.5", "2001:db8::5", "fe80::1" };
	struct sockaddr_storage addresses[ARRAYSIZE(mine)] = WINPR_C_ARRAY_INIT;
	/* the first entry has no address, as an interface without one */
	struct ifaddrs list[ARRAYSIZE(mine) + 1] = WINPR_C_ARRAY_INIT;
	for (size_t x = 0; x < ARRAYSIZE(mine); x++)
	{
		addresses[x] = place(mine[x], 2);
		list[x].ifa_next = &list[x + 1];
		list[x + 1].ifa_addr = (struct sockaddr*)&addresses[x];
	}

	static const struct
	{
		const char* text;
		UINT32 scope;
		int found;
	} tests[] = {
		{ "192.0.2.5", 0, 1 },         { "192.0.2.6", 0, 0 },   { "::ffff:192.0.2.5", 0, 1 },
		{ "::ffff:192.0.2.6", 0, 0 },  { "2001:db8::5", 0, 1 }, { "2001:db8::6", 0, 0 },
		{ "2001:db8::5", 7, 1 },       { "fe80::1", 2, 1 },     { "fe80::1", 3, 0 },
		{ "127.0.0.1", 0, -1 },        { "127.0.0.9", 0, -1 },  { "::1", 0, -1 },
		{ "::ffff:127.0.0.9", 0, -1 }, { "0.0.0.0", 0, -1 },    { "::", 0, -1 },
	};
	for (size_t x = 0; x < ARRAYSIZE(tests); x++)
	{
		const struct sockaddr_storage own = place(tests[x].text, tests[x].scope);
		const int found = freerdp_tcp_find_address(list, (const struct sockaddr*)&own);
		if (found != tests[x].found)
			(void)fprintf(stderr, "%s: %d, want %d\n", tests[x].text, found, tests[x].found);
		TEST(found == tests[x].found);
	}

	/* no list, or one without a single address */
	const struct sockaddr_storage own = place("192.0.2.5", 0);
	TEST(freerdp_tcp_find_address(nullptr, (const struct sockaddr*)&own) == -1);
	list[0].ifa_next = nullptr;
	TEST(freerdp_tcp_find_address(list, (const struct sockaddr*)&own) == -1);
	rc = TRUE;
fail:
	return rc;
}

/* sockets of which nothing can be said, whatever was seen before */
static BOOL test_sockets(void)
{
	BOOL rc = FALSE;
	int pair[2] = { -1, -1 };
	rdpTcpLife life = WINPR_C_ARRAY_INIT;
	life.addressSeen = TRUE;
	const int fd = socket(AF_INET, SOCK_STREAM, 0);
	TEST(fd >= 0);
	TEST(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
	TEST(!freerdp_tcp_is_address_gone(-1, &life));
	TEST(!freerdp_tcp_is_address_gone(pair[0], &life));
	TEST(!freerdp_tcp_is_address_gone(fd, &life));
	const struct sockaddr_storage own = place("127.0.0.1", 0);
	TEST(bind(fd, (const struct sockaddr*)&own, sizeof(struct sockaddr_in)) == 0);
	TEST(!freerdp_tcp_is_address_gone(fd, &life));
	rc = TRUE;
fail:
	if (fd >= 0)
		close(fd);
	for (size_t x = 0; x < ARRAYSIZE(pair); x++)
	{
		if (pair[x] >= 0)
			close(pair[x]);
	}
	return rc;
}

int TestTcpAddress(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	return (test_list() && test_sockets()) ? 0 : -1;
}
#else
int TestTcpAddress(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	return 0;
}
#endif
