/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The session manager's UDP relay: what sesman and the shadow server say to each other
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
#define _GNU_SOURCE /* explicit_bzero */
#endif

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "sesman_door.h"
#include "sesman_fd.h"
#include "sesman_udp.h"

static const uint8_t preamble[SESMAN_UDP_PREAMBLE_LEN] = {
	SESMAN_UDP_MAGIC, 'S', 'M', 'U', 'D', 'P', 0x00, SESMAN_UDP_VERSION
};

bool sesman_udp_send_preamble(int stream, int ctl)
{
	return sesman_fd_send(stream, preamble, sizeof(preamble), ctl);
}

static bool sesman_udp_send_version(int stream, int ctl, uint8_t version)
{
	uint8_t control[SESMAN_UDP_PREAMBLE_LEN];
	memcpy(control, preamble, sizeof(control));
	control[SESMAN_UDP_PREAMBLE_LEN - 1] = version;
	return sesman_fd_send(stream, control, sizeof(control), ctl);
}

bool sesman_udp_send_control_preamble(int stream, int ctl)
{
	return sesman_udp_send_version(stream, ctl, SESMAN_UDP_VERSION_CONTROL_ONLY);
}

bool sesman_udp_send_door_preamble(int stream, int ctl)
{
	return sesman_udp_send_version(stream, ctl, SESMAN_UDP_VERSION_DOOR);
}

int sesman_udp_read_preamble(int stream, int timeoutMs, int* ctl)
{
	*ctl = -1;
	if (!sesman_fd_readable(stream, timeoutMs))
		return 0;
	uint8_t first = 0;
	ssize_t rc = 0;
	do
		rc = recv(stream, &first, 1, MSG_PEEK);
	while ((rc < 0) && (errno == EINTR));
	if ((rc != 1) || (first != SESMAN_UDP_MAGIC))
		return 0;

	/* The descriptor comes with the first byte; the rest of the preamble may come in later
	 * pieces on a stream, and nothing beyond it is read. */
	uint8_t got[SESMAN_UDP_PREAMBLE_LEN] = { 0 };
	int fd = -1;
	size_t fds = 0;
	int flags = 0;
	rc = sesman_fd_receive(stream, got, sizeof(got), 0, &fd, &fds, &flags, NULL);
	size_t have = (rc > 0) ? (size_t)rc : 0;
	while ((rc > 0) && (have < sizeof(got)) && sesman_fd_readable(stream, timeoutMs))
	{
		do
			rc = recv(stream, got + have, sizeof(got) - have, 0);
		while ((rc < 0) && (errno == EINTR));
		if (rc > 0)
			have += (size_t)rc;
	}
	const uint8_t version = got[SESMAN_UDP_PREAMBLE_LEN - 1];
	if ((have != sizeof(got)) || (memcmp(got, preamble, sizeof(got) - 1) != 0) ||
	    (version < SESMAN_UDP_VERSION) || (version > SESMAN_UDP_VERSION_DOOR) || (fds != 1) ||
	    (flags & MSG_CTRUNC))
	{
		if (fd >= 0)
			(void)close(fd);
		return -1;
	}
	*ctl = fd;
	return version;
}

static bool udp_send(int ctl, const void* data, size_t length)
{
	ssize_t rc = 0;
	do
		rc = send(ctl, data, length, MSG_NOSIGNAL | MSG_DONTWAIT);
	while ((rc < 0) && (errno == EINTR));
	return rc == (ssize_t)length;
}

/* one message with fd, then the session manager's answer: how many bytes came, 0 for none */
static size_t sesman_udp_offer_message(int ctl, const void* data, size_t length, int fd,
                                       int timeoutMs, uint8_t* answer, size_t size)
{
	if (!sesman_fd_send(ctl, data, length, fd))
		return 0;
	if (!sesman_fd_readable(ctl, timeoutMs))
		return 0;
	ssize_t rc = 0;
	do
		rc = recv(ctl, answer, size, 0);
	while ((rc < 0) && (errno == EINTR));
	return (rc > 0) ? (size_t)rc : 0;
}

bool sesman_udp_offer(int ctl, const uint8_t hash[SESMAN_UDP_HASH_LEN], int fd, int timeoutMs)
{
	uint8_t answer = 0;
	return (sesman_udp_offer_message(ctl, hash, SESMAN_UDP_HASH_LEN, fd, timeoutMs, &answer, 1) ==
	        1) &&
	       (answer == 1);
}

bool sesman_udp_claim_quic(int ctl, int fd, int timeoutMs, uint8_t key[SESMAN_UDP_KEY_LEN],
                           bool* keyed, bool* tell)
{
	uint8_t answer[1 + SESMAN_UDP_KEY_LEN] = { 0 };
	const size_t length =
	    sesman_udp_offer_message(ctl, SESMAN_UDP_QUIC_CLAIM, SESMAN_UDP_QUIC_CLAIM_LEN, fd,
	                             timeoutMs, answer, sizeof(answer));
	const bool claimed = (length > 0) && (answer[0] == 1);
	*keyed = claimed && (length == sizeof(answer));
	*tell = (length == 2) && (answer[0] == 0) && (answer[1] == 1);
	if (*keyed)
		memcpy(key, &answer[1], SESMAN_UDP_KEY_LEN);
	explicit_bzero(answer, sizeof(answer));
	return claimed;
}

bool sesman_udp_logged_in(int ctl)
{
	return udp_send(ctl, SESMAN_UDP_LOGGED_IN, SESMAN_UDP_LOGGED_IN_LEN);
}

bool sesman_udp_name_senders(int ctl)
{
	const int on = 1;
	return setsockopt(ctl, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on)) == 0;
}

int sesman_udp_read_offer(int ctl, uint8_t hash[SESMAN_UDP_HASH_LEN], int* fd, int64_t* uid)
{
	/* one byte more than a hash: a longer message is cut short, and MSG_TRUNC says so */
	uint8_t got[SESMAN_UDP_HASH_LEN + 1] = { 0 };
	size_t fds = 0;
	int flags = 0;
	const ssize_t rc = sesman_fd_receive(ctl, got, sizeof(got), 0, fd, &fds, &flags, uid);
	if (rc == 0)
	{
		if (*fd >= 0)
			(void)close(*fd);
		*fd = -1;
		return 0;
	}
	if ((rc == SESMAN_DOOR_ASK_LEN) && (fds == 0) && ((flags & (MSG_TRUNC | MSG_CTRUNC)) == 0) &&
	    (memcmp(got, SESMAN_DOOR_ASK, SESMAN_DOOR_ASK_LEN) == 0))
		return 3;
	if ((rc == SESMAN_UDP_LOGGED_IN_LEN) && (fds == 0) &&
	    ((flags & (MSG_TRUNC | MSG_CTRUNC)) == 0) &&
	    (memcmp(got, SESMAN_UDP_LOGGED_IN, SESMAN_UDP_LOGGED_IN_LEN) == 0))
		return 4;
	int type = 0;
	socklen_t typeLen = sizeof(type);
	const bool message = (*fd >= 0) &&
	                     (getsockopt(*fd, SOL_SOCKET, SO_TYPE, &type, &typeLen) == 0) &&
	                     ((type == SOCK_SEQPACKET) || (type == SOCK_DGRAM));
	const bool claim = (rc == SESMAN_UDP_QUIC_CLAIM_LEN) &&
	                   (memcmp(got, SESMAN_UDP_QUIC_CLAIM, SESMAN_UDP_QUIC_CLAIM_LEN) == 0);
	if (((rc != SESMAN_UDP_HASH_LEN) && !claim) || (flags & (MSG_TRUNC | MSG_CTRUNC)) ||
	    (fds != 1) || !message)
	{
		if (*fd >= 0)
			(void)close(*fd);
		*fd = -1;
		return -1;
	}
	if (claim)
		return 2;
	memcpy(hash, got, SESMAN_UDP_HASH_LEN);
	return 1;
}

bool sesman_udp_answer(int ctl, bool relayed)
{
	const uint8_t answer = relayed ? 1 : 0;
	return udp_send(ctl, &answer, 1);
}

bool sesman_udp_answer_tell(int ctl)
{
	static const uint8_t answer[2] = { 0, 1 };
	return udp_send(ctl, answer, sizeof(answer));
}

bool sesman_udp_answer_key(int ctl, const uint8_t key[SESMAN_UDP_KEY_LEN])
{
	uint8_t answer[1 + SESMAN_UDP_KEY_LEN];
	answer[0] = 1;
	memcpy(&answer[1], key, SESMAN_UDP_KEY_LEN);
	ssize_t rc = 0;
	do
		rc = send(ctl, answer, sizeof(answer), MSG_NOSIGNAL | MSG_DONTWAIT);
	while ((rc < 0) && (errno == EINTR));
	explicit_bzero(answer, sizeof(answer));
	return rc == (ssize_t)sizeof(answer);
}
