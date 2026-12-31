/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Quality within the form on a slow link: the offsets, the capacity, the refine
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
#include <string.h>

#include "../shadow_quality.h"

#define MS 1000000ull
#define SEC 1000000000ull

static int failures = 0;

static void check(const char* what, BOOL ok)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

static void test_scale(void)
{
	check("scale 0", shadow_quality_scale(1000, 0) == 1000);
	check("scale 16 halves", shadow_quality_scale(1000, 16) == 500);
	check("scale 32 quarters", shadow_quality_scale(1000, 32) == 250);
	check("scale -16 doubles", shadow_quality_scale(1000, -16) == 2000);
	check("scale -8 ~1.41",
	      (shadow_quality_scale(1000, -8) >= 1413) && (shadow_quality_scale(1000, -8) <= 1415));
	UINT64 last = UINT64_MAX;
	BOOL down = TRUE;
	for (INT32 o = 0; o <= SHADOW_QUALITY_MAX_OFFSET; o++)
	{
		const UINT64 v = shadow_quality_scale(100000, o);
		down = down && (v < last);
		last = v;
	}
	check("scale falls with every step", down);
}

static void test_env(void)
{
	check("env unset", shadow_quality_frame_ms_env(nullptr) == SHADOW_QUALITY_FRAME_MS_DEFAULT);
	check("env 0 = off", shadow_quality_frame_ms_env("0") == 0);
	check("env 750", shadow_quality_frame_ms_env("750") == 750);
	check("env junk", shadow_quality_frame_ms_env("fast") == SHADOW_QUALITY_FRAME_MS_DEFAULT);
	check("env too big", shadow_quality_frame_ms_env("70000") == SHADOW_QUALITY_FRAME_MS_DEFAULT);
}

/* his session's shape: 5120x1600 = 80 x 25 blocks */
#define TOTAL 2000u

static void test_offsets(void)
{
	SHADOW_QUALITY q;
	const UINT64 t = 100 * SEC;

	/* off: never an offset */
	shadow_quality_init(&q, 0);
	shadow_quality_start_rate(&q, 23750);
	check("off: no offset", shadow_quality_offset(&q, t, 0, TOTAL, TOTAL) == 0);
	check("off: no target", shadow_quality_target(&q, t, 0) == 0);

	/* nothing known of the link (no autodetect, no large frame yet): the picture as before */
	shadow_quality_init(&q, 500);
	check("unknown link: no offset", shadow_quality_offset(&q, t, 0, TOTAL, TOTAL) == 0);
	/* small frames on a LAN say nothing of its capacity */
	shadow_quality_acked(&q, 2000, 5 * MS, t);
	check("small frames: still unknown", shadow_quality_capacity(&q, t) == 0);

	/* 190 kbit/s at the connection: a full-screen change at the most, typing at none */
	shadow_quality_start_rate(&q, 23750);
	check("slow: target 500 ms of it", shadow_quality_target(&q, t, 0) == 11875);
	check("slow: full screen coarsest",
	      shadow_quality_offset(&q, t, 0, TOTAL, TOTAL) == SHADOW_QUALITY_MAX_OFFSET);
	check("slow: typing sharp", shadow_quality_offset(&q, t, 0, 2, TOTAL) == 0);
	/* a window of 640x480 (10 x 8 blocks): 12 KB at the prior, about the target: a small step */
	const INT8 win = shadow_quality_offset(&q, t, 0, 80, TOTAL);
	check("slow: a window a little coarser", (win >= 0) && (win <= 2));
	/* bytes not acknowledged yet: less room, never under a quarter */
	check("unacked lowers the target", shadow_quality_target(&q, t, 6000) == 5875);
	check("a quarter at least", shadow_quality_target(&q, t, 20000) == 11875 / 4);

	/* learned: a full-screen change at offset 16 took 200 KB = 200 B a block at 0 */
	shadow_quality_learn(&q, 200000, TOTAL, TOTAL, 16);
	check("learned large", q.learned[1] && (q.blockBytes[1] == 200));
	/* 400 KB at 0, target 11875: 16 log2(33.7) = 81 > 29 */
	check("learned: still coarsest",
	      shadow_quality_offset(&q, t, 0, TOTAL, TOTAL) == SHADOW_QUALITY_MAX_OFFSET);
	/* an eighth: 50 KB, 16 log2(4.2) = 33.2 -> 29; with 47500 B/s, 23750: 17.2 -> 18 */
	shadow_quality_start_rate(&q, 47500);
	const INT8 eighth = shadow_quality_offset(&q, t, 0, TOTAL / 8, TOTAL);
	check("learned: an eighth of the screen 17-18", (eighth >= 17) && (eighth <= 18));
	check("the frame fits the target",
	      shadow_quality_scale(200ull * (TOTAL / 8), eighth) <= shadow_quality_target(&q, t, 0));
	shadow_quality_init(&q, 500);
	shadow_quality_start_rate(&q, 23750);
	shadow_quality_learn(&q, 50000, TOTAL, TOTAL, 16); /* 50 */
	/* up at once, down slowly */
	shadow_quality_learn(&q, 80000, TOTAL, TOTAL, 0); /* 40 */
	check("down slowly (47)", q.blockBytes[1] == (3 * 50 + 40) / 4);
	shadow_quality_learn(&q, 200000, TOTAL, TOTAL, 0);
	check("up at once (100)", q.blockBytes[1] == 100);
	shadow_quality_learn(&q, 20000, TOTAL, TOTAL, 0);
	check("down slowly (77)", q.blockBytes[1] == (3 * 100 + 10) / 4);
	/* the small class learns apart; unknown, it takes the larger of the prior and the other */
	/* 100 blocks x max(prior 150, large 77) = 15 KB over 11875: 16 log2(1.26) = 5.4 -> 6 */
	check("small: the prior", shadow_quality_offset(&q, t, 0, 100, TOTAL) == 6);
	shadow_quality_learn(&q, 1000, 100, TOTAL, 0); /* typing-like: 10 B a block */
	check("small: learned apart", q.learned[0] && (q.blockBytes[0] == 10) &&
	                                  (shadow_quality_offset(&q, t, 0, 100, TOTAL) == 0));

	/* a black screen first (2 B a block), then text all over it: as coarse as with nothing seen,
	 * at 190 kbit/s and at 2 Mbit/s */
	const UINT32 rates[] = { 23750, 250000 };
	for (size_t x = 0; x < ARRAYSIZE(rates); x++)
	{
		shadow_quality_init(&q, 500);
		shadow_quality_start_rate(&q, rates[x]);
		const INT8 unseen = shadow_quality_offset(&q, t, 0, TOTAL, TOTAL);
		shadow_quality_learn(&q, 4000, TOTAL, TOTAL, 0);
		check("flat first: learned", q.learned[1] && (q.blockBytes[1] == 2));
		check("flat first: text all over not sharp",
		      (unseen > 0) && (shadow_quality_offset(&q, t, 0, TOTAL, TOTAL) == unseen));
	}

	/* a fast link: one large frame acknowledged in 40 ms of which 10 the round trip */
	shadow_quality_init(&q, 500);
	shadow_quality_start_rate(&q, 23750); /* a bad measure at the connection */
	shadow_quality_base_rtt(&q, 10 * MS);
	shadow_quality_acked(&q, 177000, 40 * MS, t);
	check("fast: 5.9 MB/s", shadow_quality_capacity(&q, t) == 5900000);
	check("fast: full screen sharp", shadow_quality_offset(&q, t, 0, TOTAL, TOTAL) == 0);
}

static void test_capacity(void)
{
	SHADOW_QUALITY q;
	shadow_quality_init(&q, 500);
	const UINT64 t = 1000 * SEC;
	/* the best of the last 30 s */
	shadow_quality_paced_rate(&q, 20000, t);
	shadow_quality_base_rtt(&q, 180 * MS);
	shadow_quality_acked(&q, 30000, 1300 * MS, t + 1 * SEC); /* 26785 B/s */
	check("best of recent", shadow_quality_capacity(&q, t + 2 * SEC) == 26785);
	/* the link got slower: the old best ages out, the newer one counts */
	shadow_quality_paced_rate(&q, 15000, t + 25 * SEC);
	check("old best ages out", shadow_quality_capacity(&q, t + 40 * SEC) == 15000);
	/* nothing recent at all: the newest stays (slow stays slow while idle) */
	check("idle keeps the newest", shadow_quality_capacity(&q, t + 600 * SEC) == 15000);
	/* a delay at the round trip = 1 ms on the link */
	shadow_quality_init(&q, 500);
	shadow_quality_base_rtt(&q, 10 * MS);
	shadow_quality_acked(&q, 20000, 10 * MS, t);
	check("no time beyond the round trip: 1 ms", shadow_quality_capacity(&q, t) == 20000000);
	shadow_quality_acked(&q, 20000, 0, t);
	check("unknown delay: no sample", shadow_quality_capacity(&q, t) == 20000000);
	/* the trap of an acknowledgement-delay base: the first frames acknowledged were large (7.5 s
	 * each at 190 kbit/s); with the network's round trip the next large one still reads slow */
	shadow_quality_init(&q, 500);
	shadow_quality_base_rtt(&q, 180 * MS);
	shadow_quality_acked(&q, 177000, 7500 * MS, t);
	shadow_quality_acked(&q, 170000, 7300 * MS, t + 8 * SEC);
	check("large frames on a slow link read slow",
	      shadow_quality_capacity(&q, t + 8 * SEC) < 25000);
	check("and a full screen stays coarse",
	      shadow_quality_offset(&q, t + 8 * SEC, 0, TOTAL, TOTAL) > 16);
	/* a LAN: the client's decode makes every sample low (6 KB in 60 ms = 800 kbit/s) while the
	 * connection measured 131 Mbit/s and the pacer never held a frame: the link is fast */
	shadow_quality_init(&q, 500);
	shadow_quality_start_rate(&q, 16400000);
	shadow_quality_base_rtt(&q, 2 * MS);
	for (UINT32 i = 0; i < 20; i++)
		shadow_quality_acked(&q, 16000, 160 * MS, t + i * 100 * MS);
	check("lan, never held: the measured rate",
	      shadow_quality_capacity(&q, t + 2 * SEC) == 16400000);
	check("lan: no offset", shadow_quality_offset(&q, t + 2 * SEC, 0, TOTAL, TOTAL) == 0);
	/* the same link held a frame: the samples rule (30 s), down to half the measured rate (a
	 * browser's slow decode holds frames on a fast link: its acks read 161 kbit/s on 131 Mbit/s) */
	shadow_quality_held(&q, t + 2 * SEC);
	check("held: half the measured rate at least",
	      shadow_quality_capacity(&q, t + 2 * SEC) == 8200000);
	check("held long ago: the measured rate again",
	      shadow_quality_capacity(&q, t + 40 * SEC) == 16400000);
	/* a slow link (190 kbit/s, 180 measured): held, the samples rule above half of it... */
	shadow_quality_init(&q, 500);
	shadow_quality_start_rate(&q, 22500);
	shadow_quality_base_rtt(&q, 180 * MS);
	shadow_quality_held(&q, t);
	shadow_quality_paced_rate(&q, 12500, t);
	check("slow, held: the samples", shadow_quality_capacity(&q, t) == 12500);
	/* ...and below it, half of it */
	shadow_quality_init(&q, 500);
	shadow_quality_start_rate(&q, 22500);
	shadow_quality_held(&q, t);
	shadow_quality_paced_rate(&q, 8000, t);
	check("slow, held: half the measured rate", shadow_quality_capacity(&q, t) == 11250);
	/* the hold long ago: the measured rate again */
	check("slow, held long ago: the measured rate",
	      shadow_quality_capacity(&q, t + 600 * SEC) == 22500);
	/* a bad measure at the connection, one large frame, then typing for minutes (no samples): the
	 * line is as fast as it was */
	shadow_quality_init(&q, 500);
	shadow_quality_start_rate(&q, 50000);
	shadow_quality_base_rtt(&q, 222 * MS);
	shadow_quality_acked(&q, 140000, 362 * MS, t);
	check("fast after minutes of typing", shadow_quality_capacity(&q, t + 300 * SEC) == 1000000);
	/* the pacer saw the line full at far less: the line fell */
	shadow_quality_paced_rate(&q, 25000, t + 301 * SEC);
	shadow_quality_held(&q, t + 301 * SEC);
	check("a line that fell", shadow_quality_capacity(&q, t + 301 * SEC) == 25000);

	/* round trip unknown: the whole delay counts, still a lower bound */
	shadow_quality_init(&q, 500);
	shadow_quality_acked(&q, 177000, 40 * MS, t);
	check("no round trip: 4.4 MB/s", shadow_quality_capacity(&q, t) == 4425000);
}

static void test_grid(void)
{
	SHADOW_QUALITY_GRID g = WINPR_C_ARRAY_INIT;
	check("resize", shadow_quality_grid_resize(&g, 5120, 1600) && (g.cols == 80) && (g.rows == 25));
	const RECTANGLE_16 r[2] = { { 0, 0, 100, 70 }, { 60, 60, 70, 70 } }; /* overlapping */
	check("count", shadow_quality_grid_count(&g, r, 2) == 4);
	check("mark", shadow_quality_grid_mark(&g, r, 2, 20) == 4);
	check("marked", (g.next[0] == 20) && (g.next[1] == 20) && (g.next[80] == 20) &&
	                    (g.next[81] == 20) && (g.next[2] == 0));
	check("not yet a level", g.level[0] == 0);
	shadow_quality_grid_commit(&g);
	check("committed", (g.level[0] == 20) && (g.coarse == 4));
	/* the next change elsewhere keeps the coarse blocks as they are */
	const RECTANGLE_16 typing = { 1000, 1000, 1010, 1016 };
	check("count leaves next alone", shadow_quality_grid_count(&g, &typing, 1) == 1);
	check("typing", shadow_quality_grid_mark(&g, &typing, 1, 0) == 1);
	check("others stay", (g.next[0] == 20) && (g.next[1215] == 0));
	shadow_quality_grid_commit(&g);
	check("still 4 coarse", g.coarse == 4);
	/* edge blocks are clipped */
	SHADOW_QUALITY_GRID e = WINPR_C_ARRAY_INIT;
	check("resize 1000", shadow_quality_grid_resize(&e, 1000, 1000) && (e.cols == 16));
	const RECTANGLE_16 last = shadow_quality_grid_rect(&e, 16 * 16 - 1, 1000, 1000);
	check("edge clipped",
	      (last.left == 960) && (last.right == 1000) && (last.top == 960) && (last.bottom == 1000));
	const RECTANGLE_16 edge = { 990, 0, 1000, 10 };
	check("edge counted once", shadow_quality_grid_count(&e, &edge, 1) == 1);
	shadow_quality_grid_free(&g);
	shadow_quality_grid_free(&e);
}

static void test_refine(void)
{
	SHADOW_QUALITY q;
	shadow_quality_init(&q, 500);
	shadow_quality_start_rate(&q, 23750);
	shadow_quality_learn(&q, 50000, TOTAL, TOTAL, 16); /* 50 B a block at 0 */
	SHADOW_QUALITY_GRID a = WINPR_C_ARRAY_INIT;
	SHADOW_QUALITY_GRID b = WINPR_C_ARRAY_INIT;
	check("grids",
	      shadow_quality_grid_resize(&a, 2560, 1440) && shadow_quality_grid_resize(&b, 2560, 1600));
	SHADOW_QUALITY_GRID* grids[2] = { &a, &b };
	const RECTANGLE_16 all = { 0, 0, 2560, 1600 };
	(void)shadow_quality_grid_mark(&a, &all, 1, SHADOW_QUALITY_MAX_OFFSET);
	(void)shadow_quality_grid_mark(&b, &all, 1, SHADOW_QUALITY_MAX_OFFSET);
	shadow_quality_grid_commit(&a);
	shadow_quality_grid_commit(&b);
	check("all coarse", (a.coarse == 40 * 23) && (b.coarse == 1000));

	const UINT64 t = 50 * SEC;
	shadow_quality_frame_out(&q, t);
	check("not while the screen moves", !shadow_quality_refine_due(&q, grids, 2, t + 100 * MS));
	check("when still", shadow_quality_refine_due(&q, grids, 2, t + 300 * MS));
	/* a clock ticking every 100 ms: never still, yet a refine every second */
	for (UINT64 ms = 100; ms <= 900; ms += 100)
		shadow_quality_frame_out(&q, t + ms * MS);
	check("busy, < 1 s: no refine", !shadow_quality_refine_due(&q, grids, 2, t + 950 * MS));
	shadow_quality_frame_out(&q, t + 1000 * MS);
	check("busy, 1 s: a refine", shadow_quality_refine_due(&q, grids, 2, t + 1050 * MS));
	shadow_quality_refine_out(&q, t + 1050 * MS);
	shadow_quality_frame_out(&q, t + 1100 * MS);
	check("just refined: not again", !shadow_quality_refine_due(&q, grids, 2, t + 1150 * MS));
	shadow_quality_frame_out(&q, t);

	/* 29 -> 13: 50 x 2^(-13/16) = 28 B a block; 11875 / 28 = 424 blocks a picture */
	UINT32 rounds = 0;
	UINT32 total = 0;
	while (shadow_quality_refine_due(&q, grids, 2, t + 1 * SEC) && (rounds < 100))
	{
		const UINT32 picked = shadow_quality_refine_pick(&q, grids, 2, t + 1 * SEC, 0);
		if (rounds == 0)
		{
			check("first refine ~424 blocks", (picked >= 400) && (picked <= 430));
			check("first refine to 13", a.next[0] == 13);
			check("grid b untouched yet", (b.next[0] == b.level[0]) && (b.next[999] == 29));
		}
		if (picked == 0)
			break;
		total += picked;
		shadow_quality_grid_commit(&a);
		shadow_quality_grid_commit(&b);
		rounds++;
	}
	check("all sharp in the end", (a.coarse == 0) && (b.coarse == 0));
	/* 1920 blocks twice (29 -> 13 -> 0) */
	check("every block twice", total == 2 * (40 * 23 + 1000));
	(void)printf("refine: %" PRIu32 " pictures for 5120x1600 from offset 29 at 190 kbit/s\n",
	             rounds);
	check("pictures for the whole screen", (rounds >= 8) && (rounds <= 20));

	/* off: nothing to refine ever */
	SHADOW_QUALITY off;
	shadow_quality_init(&off, 0);
	(void)shadow_quality_grid_mark(&a, &all, 1, 10);
	shadow_quality_grid_commit(&a);
	check("off: no refine", !shadow_quality_refine_due(&off, grids, 2, t + 10 * SEC));
	shadow_quality_grid_free(&a);
	shadow_quality_grid_free(&b);
}

int TestShadowQuality(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	test_scale();
	test_env();
	test_offsets();
	test_capacity();
	test_grid();
	test_refine();
	if (failures)
		return -1;
	printf("shadow quality: all cases\n");
	return 0;
}
