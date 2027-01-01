/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: tests of the frames of a WebSocket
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../gw_frame.h"

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

/* what the page sent, in the form of a C string with its length */
#define B(x) (const uint8_t*)(x), sizeof(x) - 1
#define M "\x37\xfa\x21\x3d"         /* the mask of the RFC's examples */
#define HELLO "\x7f\x9f\x4d\x51\x58" /* "Hello" under it */

typedef struct
{
	const uint8_t* in;
	size_t inLen;
	const char* out; /* for the server */
	uint16_t end;
	const char* ping; /* NULL: none */
} sample;

static const sample samples[] = {
	/* RFC 6455, 5.7, as binary: "Hello", in one frame and in two; a ping; an empty frame */
	{ B("\x82\x85" M HELLO), "Hello", 0, NULL },
	{ B("\x02\x83" M "\x7f\x9f\x4d\x80\x82" M "\x5b\x95"), "Hello", 0, NULL },
	{ B("\x89\x85" M HELLO), "", 0, "Hello" },
	{ B("\x82\x80" M), "", 0, NULL },
	{ B("\x82\x85" M HELLO "\x82\x85" M HELLO), "HelloHello", 0, NULL },
	/* an answer to nothing is fine, a ping inside a message too; the newest ping counts */
	{ B("\x8a\x85" M HELLO), "", 0, NULL },
	{ B("\x02\x83" M "\x7f\x9f\x4d\x89\x80" M "\x80\x82" M "\x5b\x95"), "Hello", 0, "" },
	{ B("\x89\x80" M "\x89\x85" M HELLO "\x82\x85" M HELLO), "Hello", 0, "Hello" },

	/* kinds */
	{ B("\x81\x85" M HELLO), "", 1003, NULL },
	{ B("\x01\x85" M HELLO), "", 1003, NULL },
	{ B("\x80\x85" M HELLO), "", 1002, NULL },
	{ B("\x02\x85" M HELLO "\x82\x85" M HELLO), "Hello", 1002, NULL },
	{ B("\x02\x85" M HELLO "\x80\x85" M HELLO "\x80\x85" M HELLO), "HelloHello", 1002, NULL },
	{ B("\x83\x85" M HELLO), "", 1002, NULL },
	{ B("\x87\x85" M HELLO), "", 1002, NULL },
	{ B("\x8b\x85" M HELLO), "", 1002, NULL },
	{ B("\x8f\x85" M HELLO), "", 1002, NULL },
	/* the reserved bits */
	{ B("\xc2\x85" M HELLO), "", 1002, NULL },
	{ B("\xa2\x85" M HELLO), "", 1002, NULL },
	{ B("\x92\x85" M HELLO), "", 1002, NULL },
	{ B("\xc9\x80" M), "", 1002, NULL },
	/* no mask */
	{ B("\x82\x05Hello"), "", 1002, NULL },
	{ B("\x89\x00"), "", 1002, NULL },
	{ B("\x88\x00"), "", 1002, NULL },
	/* control frames: whole, and short */
	{ B("\x09\x80" M), "", 1002, NULL },
	{ B("\x08\x80" M), "", 1002, NULL },
	{ B("\x89\xfe\x00\x7e" M), "", 1002, NULL },
	{ B("\x88\xff\x00\x00\x00\x00\x00\x01\x00\x00" M), "", 1002, NULL },
	/* lengths: as short as can be, and the top bit 0 */
	{ B("\x82\xfe\x00\x7d" M), "", 1002, NULL },
	{ B("\x82\xfe\x00\x00" M), "", 1002, NULL },
	{ B("\x82\xff\x00\x00\x00\x00\x00\x00\xff\xff" M), "", 1002, NULL },
	{ B("\x82\xff\x80\x00\x00\x00\x00\x00\x00\x00" M), "", 1002, NULL },
	{ B("\x82\xff\xff\xff\xff\xff\xff\xff\xff\xff" M), "", 1002, NULL },
	/* the longest there can be: it begins, and its bytes go on */
	{ B("\x82\xff\x7f\xff\xff\xff\xff\xff\xff\xff" M HELLO), "Hello", 0, NULL },

	/* a close: nothing behind it is read */
	{ B("\x88\x80" M), "", 1005, NULL },
	{ B("\x88\x82\0\0\0\0\x03\xe8\x82\x85" M HELLO), "", 1000, NULL },
	{ B("\x82\x85" M HELLO "\x88\x85\0\0\0\0\x03\xe9"
	    "bye"),
	  "Hello", 1001, NULL },
	{ B("\x88\x82\0\0\0\0\x0b\xb8"), "", 3000, NULL },
	{ B("\x88\x82\0\0\0\0\x13\x87"), "", 4999, NULL },
	{ B("\x88\x81\0\0\0\0\x03"), "", 1002, NULL },
	{ B("\x88\x82\0\0\0\0\x00\x00"), "", 1002, NULL },
	{ B("\x88\x82\0\0\0\0\x03\xe7"), "", 1002, NULL },
	{ B("\x88\x82\0\0\0\0\x03\xec"), "", 1002, NULL }, /* 1004 to 1006 are never sent */
	{ B("\x88\x82\0\0\0\0\x03\xed"), "", 1002, NULL },
	{ B("\x88\x82\0\0\0\0\x03\xee"), "", 1002, NULL },
	{ B("\x88\x82\0\0\0\0\x03\xf7"), "", 1002, NULL },
	{ B("\x88\x82\0\0\0\0\x0b\xb7"), "", 1002, NULL },
	{ B("\x88\x82\0\0\0\0\x13\x88"), "", 1002, NULL },
};

/* reads in pieces of "step" bytes, the first one of "first".
 * @return the bytes for the server, all together */
static size_t feed(gwFrames* f, const uint8_t* in, size_t len, size_t first, size_t step,
                   uint8_t* out)
{
	size_t got = 0;
	memset(f, 0, sizeof(*f));
	for (size_t at = 0, piece = first; at < len; at += piece, piece = step)
	{
		if (piece == 0)
			piece = step;
		if (piece > len - at)
			piece = len - at;
		/* of its own size: a read beyond it is seen by the sanitizer */
		uint8_t* data = malloc(piece);
		if (!data)
			abort();
		memcpy(data, &in[at], piece);
		const size_t kept = gw_frames_read(f, data, piece);
		if (kept > piece)
			abort();
		memcpy(&out[got], data, kept);
		got += kept;
		free(data);
	}
	return got;
}

static int sample_right(const sample* s, size_t first, size_t step)
{
	static gwFrames f;
	uint8_t out[256];
	const size_t got = feed(&f, s->in, s->inLen, first, step, out);
	CHECK((got == strlen(s->out)) && (memcmp(out, s->out, got) == 0));
	CHECK(f.end == s->end);
	CHECK((f.end == 0) == (f.why == NULL));
	CHECK(f.pinged == (s->ping != NULL));
	CHECK(!s->ping || ((f.pingLen == strlen(s->ping)) && !memcmp(f.ping, s->ping, f.pingLen)));
	return 0;
}

static int test_samples(void)
{
	for (size_t x = 0; x < sizeof(samples) / sizeof(samples[0]); x++)
	{
		int wrong = sample_right(&samples[x], 1, 1);
		for (size_t cut = 1; cut <= samples[x].inLen; cut++)
			wrong += sample_right(&samples[x], cut, samples[x].inLen);
		if (wrong != 0)
			(void)printf("     sample %zu\n", x);
		CHECK(wrong == 0);
	}
	return 0;
}

/* a wrong byte ends it at once: nobody waits for the rest of the frame */
static int test_early(void)
{
	static gwFrames f;
	uint8_t out[8];
	(void)feed(&f, B("\x81"), 1, 1, out);
	CHECK(f.end == GW_END_TEXT);
	(void)feed(&f, B("\x82\x05"), 1, 1, out);
	CHECK(f.end == GW_END_WRONG);
	uint8_t more[] = { 0x82, 0x80, 0, 0, 0, 0 };
	CHECK((gw_frames_read(&f, more, sizeof(more)) == 0) && (f.end == GW_END_WRONG));
	return 0;
}

/* every form of the length at its borders, out as in */
static int test_lengths(void)
{
	static const size_t lengths[] = { 0, 1, 125, 126, 127, 65535, 65536, 200000 };
	static gwFrames f;
	static uint8_t in[200100];
	static uint8_t out[200100];
	for (size_t x = 0; x < sizeof(lengths) / sizeof(lengths[0]); x++)
	{
		const size_t len = lengths[x];
		size_t at = 2;
		in[0] = 0x82;
		in[1] = (uint8_t)(0x80 | (len < 126 ? len : (len <= 65535 ? 126 : 127)));
		for (int shift = len < 126 ? -8 : (len <= 65535 ? 8 : 56); shift >= 0; shift -= 8)
			in[at++] = (uint8_t)((uint64_t)len >> shift);
		const uint8_t* mask = &in[at];
		memcpy(&in[at], "\x01\x80\xfe\x55", 4);
		at += 4;
		for (size_t y = 0; y < len; y++)
			in[at + y] = (uint8_t)(y * 7 + y / 256) ^ mask[y % 4];
		static const size_t steps[] = { 1, 3, 1000, 65535, 300000 };
		for (size_t y = 0; y < sizeof(steps) / sizeof(steps[0]); y++)
		{
			CHECK(feed(&f, in, at + len, 5, steps[y], out) == len);
			CHECK((f.end == 0) && !f.inside && (f.headLen == 0));
			for (size_t z = 0; z < len; z++)
				CHECK(out[z] == (uint8_t)(z * 7 + z / 256));
		}
	}
	/* a control frame of 125 is right */
	memset(in, 0, 6 + 125);
	in[0] = 0x89;
	in[1] = 0x80 | 125;
	CHECK((feed(&f, in, 6 + 125, 1, 1, out) == 0) && f.pinged && (f.pingLen == 125));
	return 0;
}

static int test_heads(void)
{
	uint8_t out[GW_HEAD_MAX];
	CHECK((gw_frame_head(out, GW_BINARY, 5) == 2) && (memcmp(out, "\x82\x05", 2) == 0));
	CHECK((gw_frame_head(out, GW_CLOSE, 2) == 2) && (memcmp(out, "\x88\x02", 2) == 0));
	CHECK((gw_frame_head(out, GW_PONG, 0) == 2) && (memcmp(out, "\x8a\x00", 2) == 0));
	CHECK((gw_frame_head(out, GW_BINARY, 125) == 2) && (out[1] == 125));
	CHECK((gw_frame_head(out, GW_BINARY, 126) == 4) && (memcmp(out, "\x82\x7e\x00\x7e", 4) == 0));
	CHECK((gw_frame_head(out, GW_BINARY, 256) == 4) && (memcmp(out, "\x82\x7e\x01\x00", 4) == 0));
	CHECK((gw_frame_head(out, GW_BINARY, 65535) == 4) && (memcmp(out, "\x82\x7e\xff\xff", 4) == 0));
	return 0;
}

int main(void)
{
	static const struct
	{
		const char* name;
		int (*run)(void);
	} tests[] = {
		{ "every rule, cut at every place and byte by byte", test_samples },
		{ "a wrong byte ends it at once", test_early },
		{ "every form of the length", test_lengths },
		{ "the heads of our own frames", test_heads },
	};
	int failed = 0;
	for (size_t x = 0; x < sizeof(tests) / sizeof(tests[0]); x++)
	{
		const int rc = tests[x].run();
		(void)printf("%s %s\n", rc == 0 ? "ok  " : "FAIL", tests[x].name);
		failed += rc != 0 ? 1 : 0;
	}
	return failed == 0 ? 0 : 1;
}
