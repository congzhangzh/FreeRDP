/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: the frames of a WebSocket (RFC 6455, 5)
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

#ifndef FREERDP_WEB_GATEWAY_FRAME_H
#define FREERDP_WEB_GATEWAY_FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GW_CONTROL_MAX 125 /* what a ping, a pong or a close may carry */
#define GW_HEAD_MAX 4      /* the head of a frame we send */
#define GW_DATA_MAX 65535  /* the most one frame we send carries */

typedef enum
{
	GW_CONTINUED = 0x0,
	GW_TEXT = 0x1,
	GW_BINARY = 0x2,
	GW_CLOSE = 0x8,
	GW_PING = 0x9,
	GW_PONG = 0xa
} gwKind;

/* the codes a WebSocket ends with (RFC 6455, 7.4.1) */
enum
{
	GW_END_NORMAL = 1000,
	GW_END_AWAY = 1001,
	GW_END_WRONG = 1002,   /* against the protocol */
	GW_END_TEXT = 1003,    /* a kind of data we don't take */
	GW_END_NO_CODE = 1005, /* never sent: a close without a code */
	GW_END_BROKEN = 1011
};

/* What a page sends, all zero at the start. How long a frame is doesn't matter: nothing of it is
 * kept but its head, and what a ping or a close carries. */
typedef struct
{
	uint8_t head[14]; /* as far as it has come */
	size_t headLen;
	uint64_t left; /* of the payload, once the head is complete */
	size_t at;     /* in the payload, for its mask */
	bool inside;   /* the payload is being read */
	bool message;  /* a message has begun and not ended */
	uint8_t control[GW_CONTROL_MAX];

	uint8_t ping[GW_CONTROL_MAX]; /* the newest ping: the only one that needs an answer (5.5.3) */
	size_t pingLen;
	bool pinged; /* the caller answers it, and sets this back */

	uint16_t end;    /* 0: goes on; else the code to answer with, and nothing more is read */
	const char* why; /* in words, with end */
} gwFrames;

/** Reads what came from the page. What is for the server moves to the front of data, without its
 * mask; the rest of data is worth nothing afterwards.
 * @return how many bytes are for the server */
size_t gw_frames_read(gwFrames* f, uint8_t* data, size_t len);

/** Writes the head of one whole frame to the page.
 * @param len at most GW_DATA_MAX
 * @return its length */
size_t gw_frame_head(uint8_t out[GW_HEAD_MAX], gwKind kind, size_t len);

#endif /* FREERDP_WEB_GATEWAY_FRAME_H */
