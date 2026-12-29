/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: a line's packets over a TCP connection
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

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "hub_stream.h"

hubStream* hub_stream_new(int sock, int connecting)
{
	hubStream* stream = calloc(1, sizeof(hubStream));
	if (!stream)
	{
		(void)close(sock);
		return NULL;
	}
	stream->sock = sock;
	stream->connecting = connecting;
	return stream;
}

void hub_stream_free(hubStream* stream)
{
	if (!stream)
		return;
	(void)close(stream->sock);
	free(stream->out);
	free(stream);
}

static int stream_later(int error)
{
	return (error == EAGAIN) || (error == EWOULDBLOCK) || (error == EINTR);
}

int hub_stream_send(hubStream* stream, const uint8_t* data, size_t len)
{
	if ((len == 0) || (len > HUB_STREAM_PACKET))
		return -1;
	/* whole or not at all: half a packet would spoil all that follow */
	if (stream->outLen + 2 + len > HUB_STREAM_PILE)
	{
		stream->dropped++;
		return 0;
	}
	if (!stream->out)
		stream->out = malloc(HUB_STREAM_PILE);
	if (!stream->out)
		return -1;
	if (stream->outAt + stream->outLen + 2 + len > HUB_STREAM_PILE)
	{
		memmove(stream->out, &stream->out[stream->outAt], stream->outLen);
		stream->outAt = 0;
	}
	uint8_t* to = &stream->out[stream->outAt + stream->outLen];
	to[0] = (uint8_t)(len >> 8);
	to[1] = (uint8_t)len;
	memcpy(&to[2], data, len);
	stream->outLen += 2 + len;
	return stream->connecting ? 0 : hub_stream_flush(stream);
}

short hub_stream_events(const hubStream* stream)
{
	if (stream->connecting)
		return POLLOUT;
	return (short)(POLLIN | (stream->outLen > 0 ? POLLOUT : 0));
}

int hub_stream_flush(hubStream* stream)
{
	if (stream->connecting)
	{
		int error = 0;
		socklen_t len = sizeof(error);
		if ((getsockopt(stream->sock, SOL_SOCKET, SO_ERROR, &error, &len) != 0) || (error != 0))
			return -1;
		stream->connecting = 0;
	}
	while (stream->outLen > 0)
	{
		const ssize_t n =
		    send(stream->sock, &stream->out[stream->outAt], stream->outLen, MSG_NOSIGNAL);
		if (n <= 0)
			return (n < 0) && stream_later(errno) ? 0 : -1;
		stream->outAt += (size_t)n;
		stream->outLen -= (size_t)n;
	}
	stream->outAt = 0;
	return 0;
}

int hub_stream_fill(hubStream* stream)
{
	if (stream->inAt > 0)
	{
		memmove(stream->in, &stream->in[stream->inAt], stream->inLen);
		stream->inAt = 0;
	}
	const ssize_t n =
	    recv(stream->sock, &stream->in[stream->inLen], sizeof(stream->in) - stream->inLen, 0);
	if (n <= 0)
		return (n < 0) && stream_later(errno) ? 0 : -1;
	stream->inLen += (size_t)n;
	return 1;
}

const uint8_t* hub_stream_next(hubStream* stream, size_t* len)
{
	const uint8_t* at = &stream->in[stream->inAt];
	*len = 0;
	if (stream->inLen < 2)
		return NULL;
	const size_t size = ((size_t)at[0] << 8) | at[1];
	if ((size == 0) || (size > HUB_STREAM_PACKET))
	{
		*len = 1;
		return NULL;
	}
	if (stream->inLen < 2 + size)
		return NULL;
	stream->inAt += 2 + size;
	stream->inLen -= 2 + size;
	*len = size;
	return &at[2];
}
