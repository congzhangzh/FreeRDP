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

#ifndef FREERDP_SESSION_HUB_STREAM_H
#define FREERDP_SESSION_HUB_STREAM_H

#include <stddef.h>
#include <stdint.h>

/* Where a network lets no UDP through, the very same line travels in a TCP connection: each of its
 * packets with two bytes of length in front. Nothing is protected here and nothing needs to be:
 * the line inside is QUIC with both keys shown, as over UDP. */

#define HUB_STREAM_PACKET 1500 /* longer ones no line sends: whoever does is no device of ours */
/** What may wait here for a slow connection. More is thrown away, as a full road does it: the line
 * notices and slows down. */
#define HUB_STREAM_PILE (256 * 1024)

typedef struct
{
	int sock; /* not blocking */
	int connecting;
	uint8_t in[2 * (2 + HUB_STREAM_PACKET)];
	size_t inAt;
	size_t inLen;
	uint8_t* out;
	size_t outAt;
	size_t outLen;
	uint64_t dropped;
} hubStream;

/** Takes the socket: it is closed by hub_stream_free(), or here when there is no memory. */
hubStream* hub_stream_new(int sock, int connecting);
void hub_stream_free(hubStream* stream);

/** @return 0 (sent, waiting, or thrown away), or -1: the connection is over */
int hub_stream_send(hubStream* stream, const uint8_t* data, size_t len);

/** What to wait for at the socket. */
short hub_stream_events(const hubStream* stream);

/** The socket takes something, or the connection has come up. @return as hub_stream_send() */
int hub_stream_flush(hubStream* stream);

/** Reads once. Then ask hub_stream_next() until it has nothing more.
 * @return 1: something came, 0: nothing now, -1: the connection is over */
int hub_stream_fill(hubStream* stream);

/** @return the next whole packet, valid until the next call; NULL: none (yet). *len is then 0, or
 * 1 when what came is no packet of a line: end the connection */
const uint8_t* hub_stream_next(hubStream* stream, size_t* len);

#endif /* FREERDP_SESSION_HUB_STREAM_H */
