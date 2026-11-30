/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The monitors a client's Reset Graphics lists: from the virtual monitors made for its
 * monitors (Mutter, shadow_layout_output_monitors) to the PDU (shadow_layout_gfx_monitors), and
 * which virtual monitor each of a new layout's monitors keeps (shadow_layout_match_slots)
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

#include <freerdp/settings_types.h>

#include "../shadow_layout.h"

static int failures = 0;

static MONITOR_DEF mon(INT32 x, INT32 y, INT32 width, INT32 height, UINT32 flags)
{
	const MONITOR_DEF m = {
		.left = x, .top = y, .right = x + width - 1, .bottom = y + height - 1, .flags = flags
	};
	return m;
}

/* the list a client gets: the outputs as the subsystem has them, then the PDU's monitors; all
 * monitors are shared once there are several (the virtual mode's SHADOW_ALL_MONITORS_DEFAULT,
 * unless /monitors:<index>) */
static UINT32 reset_list(const SHADOW_LAYOUT_OUTPUT* outputs, UINT32 count, BOOL oneOnly,
                         UINT32 width, UINT32 height, MONITOR_DEF* out, UINT32 max)
{
	MONITOR_DEF monitors[16] = WINPR_C_ARRAY_INIT;
	const UINT32 n = shadow_layout_output_monitors(outputs, count, oneOnly, width, height, monitors,
	                                               ARRAYSIZE(monitors));
	const BOOL all = (n >= 2) && !oneOnly;
	return shadow_layout_gfx_monitors(monitors, n, 0, all, width, height, out, max);
}

static void expect_list(const char* what, const SHADOW_LAYOUT_OUTPUT* outputs, UINT32 count,
                        BOOL oneOnly, UINT32 width, UINT32 height, const MONITOR_DEF* want,
                        UINT32 wantCount)
{
	MONITOR_DEF got[16] = WINPR_C_ARRAY_INIT;
	const UINT32 n = reset_list(outputs, count, oneOnly, width, height, got, ARRAYSIZE(got));
	BOOL same = (n == wantCount);
	for (UINT32 i = 0; same && (i < n); i++)
		same = (got[i].left == want[i].left) && (got[i].top == want[i].top) &&
		       (got[i].right == want[i].right) && (got[i].bottom == want[i].bottom) &&
		       (got[i].flags == want[i].flags);
	(void)printf("%s  %-52s ->", same ? "PASS" : "FAIL", what);
	for (UINT32 i = 0; i < n; i++)
		(void)printf(" [%" PRId32 ",%" PRId32 " %" PRId32 "x%" PRId32 "%s]", got[i].left,
		             got[i].top, got[i].right - got[i].left + 1, got[i].bottom - got[i].top + 1,
		             (got[i].flags & MONITOR_PRIMARY) ? " primary" : "");
	(void)printf("\n");
	if (!same)
		failures++;
}

static SHADOW_LAYOUT_SLOT slot(INT32 x, INT32 y, UINT32 width, UINT32 height)
{
	const SHADOW_LAYOUT_SLOT s = { .x = x, .y = y, .width = width, .height = height, .used = TRUE };
	return s;
}

/* which output each of the client's new monitors takes; UINT32_MAX in want: the match fails */
static void expect_match(const char* what, const SHADOW_LAYOUT_SLOT* slots, UINT32 nslots,
                         UINT32 oldPrimary, const SHADOW_LAYOUT_SLOT* monitors, UINT32 count,
                         UINT32 primary, const UINT32* want)
{
	UINT32 got[16] = WINPR_C_ARRAY_INIT;
	const BOOL ok =
	    shadow_layout_match_slots(slots, nslots, oldPrimary, monitors, count, primary, got);
	const BOOL wantFail = (want[0] == UINT32_MAX);
	BOOL same = wantFail ? !ok : ok;
	for (UINT32 i = 0; same && ok && (i < count); i++)
		same = (got[i] == want[i]);
	(void)printf("%s  %-52s ->", same ? "PASS" : "FAIL", what);
	if (!ok)
		(void)printf(" no match");
	for (UINT32 i = 0; ok && (i < count); i++)
		(void)printf(" %" PRIu32 "->output %" PRIu32, i, got[i]);
	(void)printf("\n");
	if (!same)
		failures++;
}

/* a client's new layout: the outputs that stay keep theirs */
static void test_match(void)
{
	SHADOW_LAYOUT_SLOT free16[16] = WINPR_C_ARRAY_INIT;

	/* the same two again (a layout PDU that changed nothing) */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(0, 0, 2560, 1600), slot(2560, 0, 2560, 1440) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 2560, 1600), slot(2560, 0, 2560, 1440) };
		const UINT32 want[] = { 0, 1 };
		expect_match("the same two again", slots, 16, 0, m, 2, 0, want);
	}
	/* three: L 1920x1080, P 1920x1080 in the middle, R 1280x1024; output 0 the primary, 1 left,
	 * 2 right. R unplugged: P and L keep theirs (output 2 stopped) */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(1920, 0, 1920, 1080), slot(0, 0, 1920, 1080),
			                             slot(3840, 0, 1280, 1024) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(1920, 0, 1920, 1080), slot(0, 0, 1920, 1080) };
		const UINT32 want[] = { 0, 1 };
		expect_match("three, the right one unplugged", slots, 16, 0, m, 2, 0, want);
	}
	/* the left one unplugged: the desktop's origin moves (P at 0 now), R keeps output 2 */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(1920, 0, 1920, 1080), slot(0, 0, 1920, 1080),
			                             slot(3840, 0, 1280, 1024) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 1920, 1080), slot(1920, 0, 1280, 1024) };
		const UINT32 want[] = { 0, 2 };
		expect_match("three, the left one unplugged", slots, 16, 0, m, 2, 0, want);
	}
	/* the primary unplugged (output 0): the other keeps output 1, now the primary */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(0, 0, 2560, 1600), slot(2560, 0, 2560, 1440) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 2560, 1440) };
		const UINT32 want[] = { 1 };
		expect_match("two, the primary unplugged", slots, 16, 0, m, 1, 0, want);
	}
	/* plugged in again: a new virtual monitor in the first free output */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(0, 0, 2560, 1600) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 2560, 1600), slot(2560, 0, 2560, 1440) };
		const UINT32 want[] = { 0, 1 };
		expect_match("one, a second plugged in", slots, 16, 0, m, 2, 0, want);
	}
	/* a hole: output 0 was stopped, output 1 holds the one left; a new one takes output 0 */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(0, 0, 2560, 1600), slot(0, 0, 2560, 1440) };
		slots[0].used = FALSE;
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 2560, 1440), slot(2560, 0, 1920, 1080) };
		const UINT32 want[] = { 1, 0 };
		expect_match("output 0 stopped before, a new one takes it", slots, 16, 1, m, 2, 0, want);
	}
	/* another primary, the same monitors: each keeps its output (only the flag moves) */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(0, 0, 2560, 1600), slot(2560, 0, 2560, 1440) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 2560, 1600), slot(2560, 0, 2560, 1440) };
		const UINT32 want[] = { 0, 1 };
		expect_match("the primary moved to the right one", slots, 16, 0, m, 2, 1, want);
	}
	/* two of one size, the primary moves to the right one: each keeps its output (from the
	 * primary, the right one would take the left one's) */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(0, 0, 1920, 1080), slot(1920, 0, 1920, 1080) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 1920, 1080), slot(1920, 0, 1920, 1080) };
		const UINT32 want[] = { 0, 1 };
		expect_match("two of one size, the primary moved", slots, 16, 0, m, 2, 1, want);
	}
	/* the primary listed second by the client */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(2560, 0, 2560, 1440), slot(0, 0, 2560, 1600) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 2560, 1600), slot(2560, 0, 2560, 1440) };
		const UINT32 want[] = { 1, 0 };
		expect_match("the primary listed second", slots, 16, 0, m, 2, 1, want);
	}
	/* one monitor changed its mode: it keeps its output (resized), the other is untouched */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(0, 0, 2560, 1600), slot(2560, 0, 2560, 1440) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 2560, 1600), slot(2560, 0, 1920, 1080) };
		const UINT32 want[] = { 0, 1 };
		expect_match("the right one changed its mode", slots, 16, 0, m, 2, 0, want);
	}
	/* three of one size, the middle one unplugged: told by place only, the one now at 1920 keeps
	 * the output at 1920 (the layout PDU names no monitor) */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(0, 0, 1920, 1080), slot(1920, 0, 1920, 1080),
			                             slot(3840, 0, 1920, 1080) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 1920, 1080), slot(1920, 0, 1920, 1080) };
		const UINT32 want[] = { 0, 1 };
		expect_match("three of one size, the middle one unplugged", slots, 16, 0, m, 2, 0, want);
	}
	/* from the first one to three (a connection's first layout) */
	{
		SHADOW_LAYOUT_SLOT slots[16] = { slot(0, 0, 1024, 768) };
		const SHADOW_LAYOUT_SLOT m[] = { slot(1920, 0, 1920, 1080), slot(0, 0, 1920, 1080),
			                             slot(3840, 0, 1280, 1024) };
		const UINT32 want[] = { 0, 1, 2 };
		expect_match("the first one to three", slots, 16, 16, m, 3, 0, want);
	}
	/* more monitors than outputs */
	{
		const SHADOW_LAYOUT_SLOT m[] = { slot(0, 0, 800, 600), slot(800, 0, 800, 600),
			                             slot(1600, 0, 800, 600) };
		const UINT32 want[] = { UINT32_MAX };
		expect_match("three monitors, two outputs", free16, 2, 2, m, 3, 0, want);
	}
}

int TestShadowMonitorList(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	/* one client monitor (also /span, which sends no monitor: one desktop): one virtual monitor,
	 * listed as one, the whole desktop */
	{
		const SHADOW_LAYOUT_OUTPUT one[] = { { 0, 0, 1920, 1080, TRUE, TRUE } };
		const MONITOR_DEF want[] = { mon(0, 0, 1920, 1080, MONITOR_PRIMARY) };
		expect_list("one monitor", one, 1, FALSE, 1920, 1080, want, 1);
		const SHADOW_LAYOUT_OUTPUT span[] = { { 0, 0, 5120, 1600, TRUE, TRUE } };
		const MONITOR_DEF wantSpan[] = { mon(0, 0, 5120, 1600, MONITOR_PRIMARY) };
		expect_list("/span over two (one desktop asked for)", span, 1, FALSE, 5120, 1600, wantSpan,
		            1);
	}
	/* /multimon, two side by side of mixed sizes (the owner's 2026-11-28 layout): both listed,
	 * as the client sent them */
	{
		const SHADOW_LAYOUT_OUTPUT two[] = { { 0, 0, 2560, 1600, TRUE, TRUE },
			                                 { 2560, 0, 2560, 1440, FALSE, TRUE } };
		const MONITOR_DEF want[] = { mon(0, 0, 2560, 1600, MONITOR_PRIMARY),
			                         mon(2560, 0, 2560, 1440, 0) };
		expect_list("/multimon two, mixed sizes", two, 2, FALSE, 5120, 1600, want, 2);
	}
	/* /multimon, the primary on the right (output 0 is the client's primary): its top left at
	 * 0,0, the other left of it */
	{
		const SHADOW_LAYOUT_OUTPUT two[] = { { 2560, 0, 2560, 1440, TRUE, TRUE },
			                                 { 0, 0, 2560, 1600, FALSE, TRUE } };
		const MONITOR_DEF want[] = { mon(0, 0, 2560, 1440, MONITOR_PRIMARY),
			                         mon(-2560, 0, 2560, 1600, 0) };
		expect_list("/multimon two, the primary on the right", two, 2, FALSE, 5120, 1600, want, 2);
	}
	/* /multimon, two of the same size, stacked */
	{
		const SHADOW_LAYOUT_OUTPUT two[] = { { 0, 0, 1920, 1080, TRUE, TRUE },
			                                 { 0, 1080, 1920, 1080, FALSE, TRUE } };
		const MONITOR_DEF want[] = { mon(0, 0, 1920, 1080, MONITOR_PRIMARY),
			                         mon(0, 1080, 1920, 1080, 0) };
		expect_list("/multimon two, stacked", two, 2, FALSE, 1920, 2160, want, 2);
	}
	/* /multimon three */
	{
		const SHADOW_LAYOUT_OUTPUT three[] = { { 1920, 0, 1920, 1080, TRUE, TRUE },
			                                   { 0, 0, 1920, 1080, FALSE, TRUE },
			                                   { 3840, 0, 1280, 1024, FALSE, TRUE } };
		const MONITOR_DEF want[] = { mon(0, 0, 1920, 1080, MONITOR_PRIMARY),
			                         mon(-1920, 0, 1920, 1080, 0), mon(1920, 0, 1280, 1024, 0) };
		expect_list("/multimon three", three, 3, FALSE, 5120, 1080, want, 3);
	}
	/* one monitor picked of two (/multimon /monitors:<id>: the client sends one): one */
	{
		const SHADOW_LAYOUT_OUTPUT one[] = { { 0, 0, 2560, 1440, TRUE, TRUE } };
		const MONITOR_DEF want[] = { mon(0, 0, 2560, 1440, MONITOR_PRIMARY) };
		expect_list("/multimon, one monitor picked", one, 1, FALSE, 2560, 1440, want, 1);
	}
	/* the second virtual monitor has no picture yet: one, the desktop so far (its stream's
	 * format comes, and a new Reset Graphics lists both) */
	{
		const SHADOW_LAYOUT_OUTPUT two[] = { { 0, 0, 2560, 1600, TRUE, TRUE },
			                                 { 2560, 0, 2560, 1440, FALSE, FALSE } };
		const MONITOR_DEF want[] = { mon(0, 0, 2560, 1600, MONITOR_PRIMARY) };
		expect_list("/multimon two, the second not ready yet", two, 2, FALSE, 2560, 1600, want, 1);
	}
	/* the server's /monitors:<index>: one, the whole desktop, as before */
	{
		const SHADOW_LAYOUT_OUTPUT two[] = { { 0, 0, 2560, 1600, TRUE, TRUE },
			                                 { 2560, 0, 2560, 1440, FALSE, TRUE } };
		const MONITOR_DEF want[] = { mon(0, 0, 5120, 1600, MONITOR_PRIMARY) };
		expect_list("server /monitors:<index> with two", two, 2, TRUE, 5120, 1600, want, 1);
	}
	/* shadow_layout_gfx_monitors alone: one monitor shared is the whole desktop; all shared with
	 * no primary flagged takes the selected one */
	{
		const MONITOR_DEF monitors[] = { mon(100, 0, 800, 600, 0), mon(900, 0, 800, 600, 0) };
		MONITOR_DEF out[4] = WINPR_C_ARRAY_INIT;
		UINT32 n = shadow_layout_gfx_monitors(monitors, 2, 0, FALSE, 1700, 600, out, 4);
		const BOOL one = (n == 1) && (out[0].left == 0) && (out[0].right == 1699) &&
		                 (out[0].flags == MONITOR_PRIMARY);
		n = shadow_layout_gfx_monitors(monitors, 2, 1, TRUE, 1700, 600, out, 4);
		const BOOL selected = (n == 2) && (out[1].left == 0) && (out[1].flags == MONITOR_PRIMARY) &&
		                      (out[0].left == -800) && (out[0].flags == 0);
		(void)printf("%s  gfx monitors: one shared, and all with the selected primary\n",
		             (one && selected) ? "PASS" : "FAIL");
		if (!one || !selected)
			failures++;
	}

	test_match();

	(void)printf("TestShadowMonitorList: %s\n", (failures == 0) ? "all passed" : "FAILED");
	return (failures == 0) ? 0 : -1;
}
