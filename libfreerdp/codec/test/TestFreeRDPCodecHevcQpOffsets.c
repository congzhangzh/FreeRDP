/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC QP offsets: a picture coarser or finer than the stream's QP, without a key frame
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

#include <winpr/environment.h>

#include <freerdp/config.h>
#include <freerdp/codec/color.h>
#include <freerdp/codec/hevc.h>

#define W 512u
#define H 256u
#define COLS (W / 64u)
#define ROWS (H / 64u)

static int failures = 0;

static void check(const char* what, BOOL ok)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* a desktop to the encoder: lines of "text" (8x16 cells of random strokes) on a flat
 * background, a coloured bar every 64 rows; the same for every run of a seed */
static void fill(BYTE* data, UINT32 seed)
{
	UINT32 r = seed * 2654435761u + 1u;
	BYTE glyph[W / 8][16] = WINPR_C_ARRAY_INIT;
	for (UINT32 y = 0; y < H; y++)
	{
		if ((y % 16) == 0)
		{
			for (UINT32 c = 0; c < W / 8; c++)
			{
				for (UINT32 row = 0; row < 16; row++)
				{
					r = r * 1664525u + 1013904223u;
					/* rows 3-12 hold strokes, a cell in four is blank (a space) */
					glyph[c][row] =
					    ((row >= 3) && (row <= 12) && ((c + seed) % 4 != 0)) ? (BYTE)(r >> 24) : 0;
				}
			}
		}
		const BOOL bar = (y % 64) < 6;
		for (UINT32 x = 0; x < W; x++)
		{
			const BOOL ink = (glyph[x / 8][y % 16] >> (x % 8)) & 1;
			BYTE cr = 250;
			BYTE cg = 250;
			BYTE cb = 245;
			if (bar)
			{
				cr = (BYTE)(40 + 30 * seed);
				cg = 90;
				cb = 160;
			}
			else if (ink)
				cr = cg = cb = 20;
			(void)FreeRDPWriteColor(&data[(1ull * y * W + x) * 4ull], PIXEL_FORMAT_BGRX32,
			                        FreeRDPGetColor(PIXEL_FORMAT_BGRX32, cr, cg, cb, 0xFF));
		}
	}
}

typedef struct
{
	FREERDP_HEVC_CONTEXT* enc;
	FILE* dump;
} STREAM;

static BOOL stream_open(STREAM* s, BOOL i444, UINT32 depth, BOOL offsets, const char* dumpPath)
{
	memset(s, 0, sizeof(*s));
	s->enc = freerdp_hevc_context_new(TRUE);
	if (!s->enc ||
	    !freerdp_hevc_context_set_option(s->enc, FREERDP_HEVC_CONTEXT_OPTION_SOFTWARE_ENCODER, 1) ||
	    !freerdp_hevc_context_set_option(s->enc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE,
	                                     i444 ? 1 : 0) ||
	    !freerdp_hevc_context_set_option(s->enc, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH, depth) ||
	    !freerdp_hevc_context_reset(s->enc, W, H) ||
	    !freerdp_hevc_context_set_option(s->enc, FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL,
	                                     FREERDP_HEVC_Q) ||
	    !freerdp_hevc_context_set_option(s->enc, FREERDP_HEVC_CONTEXT_OPTION_QP, 22) ||
	    !freerdp_hevc_context_set_option(s->enc, FREERDP_HEVC_CONTEXT_OPTION_QP_OFFSETS,
	                                     offsets ? 1 : 0))
		return FALSE;
	if (dumpPath)
		s->dump = fopen(dumpPath, "wb");
	return TRUE;
}

static void stream_close(STREAM* s)
{
	freerdp_hevc_context_free(s->enc);
	if (s->dump)
		(void)fclose(s->dump);
}

/* the picture's size in bytes, 0 on failure */
static UINT32 encode(STREAM* s, const BYTE* src, const INT8* map)
{
	if (map && !freerdp_hevc_context_set_qp_offsets(s->enc, map, COLS, ROWS))
		return 0;
	const RECTANGLE_16 rect = { 0, 0, W, H };
	BYTE* coded = nullptr;
	UINT32 size = 0;
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	const INT32 rc = freerdp_hevc_compress(s->enc, src, PIXEL_FORMAT_BGRX32, W * 4u, W, H, &rect,
	                                       &coded, &size, &meta);
	free_h264_metablock(&meta);
	if (rc <= 0)
		return 0;
	if (s->dump)
		(void)fwrite(coded, 1, size, s->dump);
	return size;
}

static int run(BOOL i444, UINT32 depth, const char* dumpPath)
{
	const char* name = i444 ? "4:4:4" : "4:2:0";
	BYTE* p0 = calloc(1ull * W * H, 4);
	BYTE* p1 = calloc(1ull * W * H, 4);
	if (!p0 || !p1)
	{
		free(p0);
		free(p1);
		return -1;
	}
	fill(p0, 1);
	fill(p1, 7);

	INT8 coarse[COLS * ROWS];
	INT8 half[COLS * ROWS];
	INT8 zero[COLS * ROWS];
	for (UINT32 i = 0; i < COLS * ROWS; i++)
	{
		coarse[i] = 12;
		half[i] = ((i % COLS) < COLS / 2) ? 12 : 0;
		zero[i] = 0;
	}

	STREAM a = WINPR_C_ARRAY_INIT;
	STREAM b = WINPR_C_ARRAY_INIT;
	STREAM c = WINPR_C_ARRAY_INIT;
	STREAM d = WINPR_C_ARRAY_INIT;
	int rc = 0;
	if (!stream_open(&a, i444, depth, TRUE, dumpPath) ||
	    !stream_open(&b, i444, depth, TRUE, nullptr) ||
	    !stream_open(&c, i444, depth, TRUE, nullptr) ||
	    !stream_open(&d, i444, depth, FALSE, nullptr))
	{
		(void)fprintf(stderr, "HEVC %s %" PRIu32 "-bit: no software encoder here\n", name, depth);
		goto out;
	}

	/* the first picture opens the encoder: then the option says whether it is honoured */
	const UINT32 a0 = encode(&a, p0, nullptr);
	const UINT32 b0 = encode(&b, p0, nullptr);
	const UINT32 c0 = encode(&c, p0, nullptr);
	const UINT32 d0 = encode(&d, p0, nullptr);
	check("key frames", (a0 > 0) && (b0 > 0) && (c0 > 0) && (d0 > 0));
	if (!freerdp_hevc_context_get_option(a.enc, FREERDP_HEVC_CONTEXT_OPTION_QP_OFFSETS))
	{
		(void)fprintf(stderr, "HEVC %s %" PRIu32 "-bit: the encoder has no QP offsets\n", name,
		              depth);
		goto out;
	}
	check("off says off",
	      !freerdp_hevc_context_get_option(d.enc, FREERDP_HEVC_CONTEXT_OPTION_QP_OFFSETS));

	/* the same change: +12 everywhere (about 1/4 of the bits), half of it, none, and none
	 * without the option */
	const UINT32 a1 = encode(&a, p1, coarse);
	const UINT32 c1 = encode(&c, p1, half);
	const UINT32 b1 = encode(&b, p1, nullptr);
	const UINT32 d1 = encode(&d, p1, nullptr);
	/* the coarse picture sharpened: the same pixels again with a map at the stream's QP (the
	 * shadow's refine), then once more; without a map an unchanged 4:2:0 picture is no picture */
	const UINT32 a2 = encode(&a, p1, zero);
	const UINT32 a3 = encode(&a, p1, zero);
	const UINT32 a4 = encode(&a, p1, nullptr);

	(void)printf("HEVC %s %" PRIu32 "-bit: key %" PRIu32 " B; change: +12 %" PRIu32
	             " B, half %" PRIu32 " B, 0 %" PRIu32 " B, option off %" PRIu32
	             " B; refine %" PRIu32 " B, then %" PRIu32 " B, no map %" PRIu32 " B\n",
	             name, depth, a0, a1, c1, b1, d1, a2, a3, a4);
	check("+12 clearly smaller than 0", (a1 > 0) && (4ull * a1 < 3ull * b1));
	check("half in between", (c1 > a1) && (c1 < b1));
	check("an all-zero map costs under 3 %", (b1 > 0) && (d1 > 0) && (100ull * b1 < 103ull * d1));
	check("the key frame costs the same with the map", 100ull * a0 < 103ull * d0);
	check("refine spends bytes", a2 > 4ull * a3);
	check("then nothing much is left", 10ull * a3 < b1);
	check("no map, no change: 4:2:0 sends nothing", i444 || (a4 == 0));
	rc = 1;
out:
	stream_close(&a);
	stream_close(&b);
	stream_close(&c);
	stream_close(&d);
	free(p0);
	free(p1);
	return rc;
}

int TestFreeRDPCodecHevcQpOffsets(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	/* TEST_HEVC_QP_DUMP=<file>: the 4:4:4 10-bit stream, to check with a decoder by hand */
	char dump[1024] = WINPR_C_ARRAY_INIT;
	const DWORD n = GetEnvironmentVariableA("TEST_HEVC_QP_DUMP", dump, sizeof(dump));
	const int r1 = run(TRUE, 10, ((n > 0) && (n < sizeof(dump))) ? dump : nullptr);
	const int r2 = run(FALSE, 8, nullptr);
	if ((r1 < 0) || (r2 < 0) || failures)
		return -1;
	if ((r1 == 0) && (r2 == 0))
		(void)printf("no HEVC encoder with QP offsets in this build: nothing to check\n");
	return 0;
}
