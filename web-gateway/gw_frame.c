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

#include <string.h>

#include "gw_frame.h"

static void frames_end(gwFrames* f, uint16_t code, const char* why)
{
	f->end = code;
	f->why = why;
}

static gwKind frame_kind(const gwFrames* f)
{
	return (gwKind)(f->head[0] & 0x0f);
}

static bool frame_is_control(const gwFrames* f)
{
	return (f->head[0] & 0x08) != 0;
}

static void first_byte(gwFrames* f)
{
	const bool last = (f->head[0] & 0x80) != 0;
	if (f->head[0] & 0x70)
	{
		frames_end(f, GW_END_WRONG, "a frame with a reserved bit: no extension was agreed on");
		return;
	}
	switch (frame_kind(f))
	{
		case GW_BINARY:
			if (f->message)
				frames_end(f, GW_END_WRONG, "a new message inside another one");
			f->message = !last;
			break;
		case GW_CONTINUED:
			if (!f->message)
				frames_end(f, GW_END_WRONG, "a continued message that never began");
			f->message = !last;
			break;
		case GW_TEXT:
			frames_end(f, GW_END_TEXT, "a text frame");
			break;
		case GW_CLOSE:
		case GW_PING:
		case GW_PONG:
			if (!last)
				frames_end(f, GW_END_WRONG, "a control frame in pieces");
			break;
		default:
			frames_end(f, GW_END_WRONG, "a frame of an unknown kind");
			break;
	}
}

/* @return how long the whole head is, as far as its first two bytes tell */
static size_t head_size(const gwFrames* f)
{
	const uint8_t len = f->headLen < 2 ? 0 : f->head[1] & 0x7f;
	return 6U + (len == 126 ? 2U : 0U) + (len == 127 ? 8U : 0U);
}

/* the head is complete */
static void frame_begin(gwFrames* f)
{
	const uint8_t len = f->head[1] & 0x7f;
	const size_t more = f->headLen - 6;
	f->left = more ? 0 : len;
	for (size_t x = 0; x < more; x++)
		f->left = (f->left << 8) | f->head[2 + x];
	if (((len == 126) && (f->left < 126)) || ((len == 127) && (f->left <= 0xffff)))
		frames_end(f, GW_END_WRONG, "a length that is written too long");
	if (f->left >> 63)
		frames_end(f, GW_END_WRONG, "a length with its top bit set");
	f->at = 0;
	f->inside = true;
}

/* The reason in words is neither shown nor sent back, so nobody looks whether it is UTF-8 */
static void page_closes(gwFrames* f)
{
	const uint16_t code = f->at < 2 ? 0 : (uint16_t)((f->control[0] << 8) | f->control[1]);
	if (f->at == 0)
		frames_end(f, GW_END_NO_CODE, "the page closed");
	else if (((code >= 1000) && (code <= 1003)) || ((code >= 1007) && (code <= 1014)) ||
	         ((code >= 3000) && (code <= 4999)))
		frames_end(f, code, "the page closed");
	else
		frames_end(f, GW_END_WRONG, "a close with a wrong code");
}

/* the payload is complete */
static void frame_done(gwFrames* f)
{
	if (frame_kind(f) == GW_CLOSE)
		page_closes(f);
	else if (frame_kind(f) == GW_PING)
	{
		memcpy(f->ping, f->control, f->at);
		f->pingLen = f->at;
		f->pinged = true;
	}
	f->inside = false;
	f->headLen = 0;
}

size_t gw_frames_read(gwFrames* f, uint8_t* data, size_t len)
{
	size_t kept = 0;
	size_t x = 0;
	while ((x < len) && (f->end == 0))
	{
		if (!f->inside)
		{
			/* byte by byte: a wrong one is refused before the next one is there */
			f->head[f->headLen++] = data[x++];
			if (f->headLen == 1)
				first_byte(f);
			else if ((f->headLen == 2) && !(f->head[1] & 0x80))
				frames_end(f, GW_END_WRONG, "a frame without a mask");
			else if ((f->headLen == 2) && frame_is_control(f) &&
			         ((f->head[1] & 0x7f) > GW_CONTROL_MAX))
				frames_end(f, GW_END_WRONG, "a control frame that is too long");
			if ((f->end == 0) && (f->headLen == head_size(f)))
				frame_begin(f);
		}
		else
		{
			const uint8_t* mask = &f->head[f->headLen - 4];
			const size_t piece = (len - x) < f->left ? len - x : (size_t)f->left;
			uint8_t* to = frame_is_control(f) ? &f->control[f->at] : &data[kept];
			for (size_t y = 0; y < piece; y++)
				to[y] = data[x + y] ^ mask[(f->at + y) % 4];
			if (!frame_is_control(f))
				kept += piece;
			x += piece;
			f->at += piece;
			f->left -= piece;
		}
		if ((f->end == 0) && f->inside && (f->left == 0))
			frame_done(f);
	}
	return kept;
}

size_t gw_frame_head(uint8_t out[GW_HEAD_MAX], gwKind kind, size_t len)
{
	out[0] = (uint8_t)(0x80 | kind);
	out[1] = (uint8_t)(len < 126 ? len : 126);
	if (len < 126)
		return 2;
	out[2] = (uint8_t)(len >> 8);
	out[3] = (uint8_t)len;
	return 4;
}
