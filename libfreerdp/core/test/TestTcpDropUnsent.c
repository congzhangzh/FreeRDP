/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A connection that is given up delivers nothing any more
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
#include <freerdp/config.h>

#include <stdio.h>

#include <winpr/crt.h>
#include <winpr/winsock.h>

#include "../tcp.h"

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <fcntl.h>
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

/* The peer reads nothing until the connection is closed with data that is still to be sent.
 * @return how much was sent, and what the peer got of it, or -1 */
static ssize_t close_full(BOOL drop, ssize_t* got)
{
	ssize_t rc = -1;
	ssize_t sent = 0;
	char data[4096] = WINPR_C_ARRAY_INIT;
	int client = -1;
	int peer = -1;
	const int listener = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in place = WINPR_C_ARRAY_INIT;
	socklen_t len = sizeof(place);
	place.sin_family = AF_INET;
	place.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	*got = 0;

	TEST(listener >= 0);
	TEST(bind(listener, (const struct sockaddr*)&place, sizeof(place)) == 0);
	TEST(listen(listener, 1) == 0);
	TEST(getsockname(listener, (struct sockaddr*)&place, &len) == 0);
	client = socket(AF_INET, SOCK_STREAM, 0);
	TEST(client >= 0);
	TEST(connect(client, (const struct sockaddr*)&place, sizeof(place)) == 0);
	peer = accept(listener, nullptr, nullptr);
	TEST(peer >= 0);

	TEST(fcntl(client, F_SETFL, O_NONBLOCK) == 0);
	for (ssize_t x = 0; (x = send(client, data, sizeof(data), 0)) > 0;)
		sent += x;
	TEST(sent > 0);

	if (drop)
		freerdp_tcp_drop_unsent(client);
	TEST(close(client) == 0);
	client = -1;

	for (ssize_t x = 0; (x = recv(peer, data, sizeof(data), 0)) > 0;)
		*got += x;
	rc = sent;
fail:
	if (client >= 0)
		close(client);
	if (peer >= 0)
		close(peer);
	if (listener >= 0)
		close(listener);
	return rc;
}

int TestTcpDropUnsent(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	int rc = -1;
	ssize_t got = 0;

	freerdp_tcp_drop_unsent(-1);

	/* what the system does by itself: all of it arrives, after the close */
	ssize_t sent = close_full(FALSE, &got);
	TEST((sent > 0) && (got == sent));

	sent = close_full(TRUE, &got);
	TEST((sent > 0) && (got < sent));
	rc = 0;
fail:
	return rc;
}
#else
int TestTcpDropUnsent(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	return 0;
}
#endif
