/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The layout the shadow server shares: its monitors and the surface over them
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

#ifndef FREERDP_SERVER_SHADOW_LAYOUT_H
#define FREERDP_SERVER_SHADOW_LAYOUT_H

#include <stdlib.h>

#include <winpr/assert.h>
#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/settings_types.h>

/* What a client's graphics depend on besides the size: the monitors (in the server's form, the
 * primary flagged), the part of them the surface covers, and whether every monitor is shared.
 * Two layouts with the same size may differ: a monitor moved, another primary, one more. */
typedef struct
{
	UINT32 count;
	MONITOR_DEF monitors[16];
	INT32 x;
	INT32 y;
	UINT32 width;
	UINT32 height;
	BOOL allMonitors;
} SHADOW_LAYOUT;

#ifdef __cplusplus
extern "C"
{
#endif

	/** Fills a layout; at most 16 monitors are kept */
	void shadow_layout_set(SHADOW_LAYOUT* layout, const MONITOR_DEF* monitors, UINT32 count,
	                       INT32 x, INT32 y, UINT32 width, UINT32 height, BOOL allMonitors);

	/** Whether two layouts are the same: count, every monitor's rectangle and flags, the
	 *  surface's place and size, and the sharing mode */
	WINPR_ATTR_NODISCARD BOOL shadow_layout_equal(const SHADOW_LAYOUT* a, const SHADOW_LAYOUT* b);

	/** Takes the new layout when it differs from the stored one, and then counts a new
	 *  version (never 0, which stands for none). Returns TRUE when it changed. */
	WINPR_ATTR_NODISCARD BOOL shadow_layout_update(SHADOW_LAYOUT* stored, UINT32* version,
	                                               const SHADOW_LAYOUT* now);

	/**
	 * The monitors of the Reset Graphics PDU ([MS-RDPEGFX] 2.2.2.14, TS_MONITOR_DEF): with all
	 * monitors shared (@a all), every one of @a monitors, the primary's top left at 0,0 as in
	 * [MS-RDPBCGR] 2.2.1.3.6.1 (others may be left of or above it; with none flagged, the
	 * @a selected one); else one, the whole width x height desktop.
	 * @return how many are in @a out (at most @a max, at least 1)
	 */
	WINPR_ATTR_NODISCARD UINT32 shadow_layout_gfx_monitors(const MONITOR_DEF* monitors,
	                                                       UINT32 count, UINT32 selected, BOOL all,
	                                                       UINT32 width, UINT32 height,
	                                                       MONITOR_DEF* out, UINT32 max);

	/** One output of a subsystem that makes a virtual monitor for each of a client's monitors
	 *  (Mutter): its place in the desktop, its size, whether it is the client's primary and
	 *  whether it has a picture yet */
	typedef struct
	{
		INT32 x;
		INT32 y;
		UINT32 width;
		UINT32 height;
		BOOL primary;
		BOOL ready;
	} SHADOW_LAYOUT_OUTPUT;

	/**
	 * The monitors of such a subsystem: each output with a picture when there are several
	 * (and @a oneOnly is FALSE: /monitors:<index>), else one, the whole width x height desktop.
	 * Several are shared all (allMonitors), so a client's Reset Graphics lists its own layout.
	 * @return how many are in @a out (at most @a max, at least 1)
	 */
	/* inline: the Mutter subsystem is a library of its own */
	WINPR_ATTR_NODISCARD static inline UINT32
	shadow_layout_output_monitors(const SHADOW_LAYOUT_OUTPUT* outputs, UINT32 count, BOOL oneOnly,
	                              UINT32 width, UINT32 height, MONITOR_DEF* out, UINT32 max)
	{
		WINPR_ASSERT(out);
		WINPR_ASSERT(max > 0);

		UINT32 n = 0;
		if (outputs && (count > 1) && !oneOnly)
		{
			for (UINT32 i = 0; (i < count) && (n < max); i++)
			{
				const SHADOW_LAYOUT_OUTPUT* output = &outputs[i];
				if (!output->ready)
					continue;
				out[n++] = (MONITOR_DEF){ .left = output->x,
					                      .top = output->y,
					                      .right = output->x + (INT32)output->width - 1,
					                      .bottom = output->y + (INT32)output->height - 1,
					                      .flags = output->primary ? MONITOR_PRIMARY : 0 };
			}
		}
		if (n > 1)
			return n;

		/* one output (or one with a picture yet): the whole desktop */
		out[0] = (MONITOR_DEF){ .left = 0,
			                    .top = 0,
			                    .right = (INT32)width - 1,
			                    .bottom = (INT32)height - 1,
			                    .flags = MONITOR_PRIMARY };
		return 1;
	}

	/** A place for a client's monitor: an output that has a virtual monitor (@a used: its place
	 *  in the desktop and its size), or a free one; or one of the client's monitors */
	typedef struct
	{
		INT32 x;
		INT32 y;
		UINT32 width;
		UINT32 height;
		BOOL used;
	} SHADOW_LAYOUT_SLOT;

	/* one pass of shadow_layout_match_slots in one frame: places in the desktop (frame 0) or
	 * from the primary (frame 1); @a exact counts the monitors at the same place and size */
	static inline BOOL shadow_layout_match_frame(const SHADOW_LAYOUT_SLOT* slots, UINT32 nslots,
	                                             UINT32 oldPrimary,
	                                             const SHADOW_LAYOUT_SLOT* monitors, UINT32 count,
	                                             UINT32 primary, int frame, UINT32* slotOf,
	                                             UINT32* exact)
	{
		BOOL taken[64] = { 0 };
		*exact = 0;
		for (UINT32 i = 0; i < count; i++)
			slotOf[i] = UINT32_MAX;

		const BOOL fromPrimary = (frame == 1) && (count > 0) && (oldPrimary < nslots);
		const INT64 px = fromPrimary ? monitors[primary].x : 0;
		const INT64 py = fromPrimary ? monitors[primary].y : 0;
		const INT64 spx = fromPrimary ? slots[oldPrimary].x : 0;
		const INT64 spy = fromPrimary ? slots[oldPrimary].y : 0;

		for (int pass = 1; pass <= 4; pass++)
		{
			for (UINT32 i = 0; i < count; i++)
			{
				if (slotOf[i] != UINT32_MAX)
					continue;
				const SHADOW_LAYOUT_SLOT* m = &monitors[i];
				UINT32 best = UINT32_MAX;
				INT64 bestDistance = INT64_MAX;
				for (UINT32 k = 0; k < nslots; k++)
				{
					const SHADOW_LAYOUT_SLOT* s = &slots[k];
					if (taken[k] || (s->used != (pass < 4)))
						continue;
					if (pass == 4)
					{
						best = k; /* the first free one */
						break;
					}
					const BOOL sameSize = (s->width == m->width) && (s->height == m->height);
					if ((pass <= 2) && !sameSize)
						continue;
					const INT64 distance = llabs(((INT64)m->x - px) - ((INT64)s->x - spx)) +
					                       llabs(((INT64)m->y - py) - ((INT64)s->y - spy));
					if ((pass == 1) && (distance != 0))
						continue;
					if (distance < bestDistance)
					{
						bestDistance = distance;
						best = k;
					}
				}
				if (best != UINT32_MAX)
				{
					taken[best] = TRUE;
					slotOf[i] = best;
					if (pass == 1)
						(*exact)++;
				}
			}
		}
		for (UINT32 i = 0; i < count; i++)
		{
			if (slotOf[i] == UINT32_MAX)
				return FALSE;
		}
		return TRUE;
	}

	/**
	 * Which output takes each of a client's new monitors, so that a monitor that stays keeps
	 * its virtual monitor (its windows, its stream) and one that went away is the one stopped.
	 * The client's layout PDU names no monitor ([MS-RDPEDISP] 2.2.2.2.1): a monitor is told by
	 * its size and place. In this order, each pass over the monitors in the client's order:
	 * 1. an output of the same size at the same place;
	 * 2. an output of the same size, the nearest;
	 * 3. any output still left, the nearest (it is resized);
	 * 4. a free one (a new virtual monitor).
	 * Outputs no monitor took are stopped. Places are compared in the desktop (its top left at
	 * 0,0) and, apart, from the primary: a monitor that went away left of the others moves the
	 * desktop's origin but not the places from the primary, a new primary moves those but not
	 * the desktop's; the frame where more monitors stay at their place wins, the desktop on a
	 * tie. Monitors of the same size are told by place only.
	 * @param oldPrimary the output that had the client's primary, or @a nslots for none
	 * @param monitors the client's monitors: their places in the desktop (its top left at 0,0),
	 *        their sizes as the outputs will have them
	 * @param primary the client's primary among them
	 * @param slotOf the output for each monitor
	 * @return FALSE when there are more monitors than outputs
	 */
	WINPR_ATTR_NODISCARD static inline BOOL
	shadow_layout_match_slots(const SHADOW_LAYOUT_SLOT* slots, UINT32 nslots, UINT32 oldPrimary,
	                          const SHADOW_LAYOUT_SLOT* monitors, UINT32 count, UINT32 primary,
	                          UINT32* slotOf)
	{
		WINPR_ASSERT(slots);
		WINPR_ASSERT(monitors || (count == 0));
		WINPR_ASSERT(slotOf);
		WINPR_ASSERT((count == 0) || (primary < count));

		if ((count > nslots) || (nslots > 64))
			return FALSE;
		UINT32 fromPrimary[64] = { 0 };
		UINT32 exactDesktop = 0;
		UINT32 exactPrimary = 0;
		if (!shadow_layout_match_frame(slots, nslots, oldPrimary, monitors, count, primary, 0,
		                               slotOf, &exactDesktop))
			return FALSE;
		if (shadow_layout_match_frame(slots, nslots, oldPrimary, monitors, count, primary, 1,
		                              fromPrimary, &exactPrimary) &&
		    (exactPrimary > exactDesktop))
		{
			for (UINT32 i = 0; i < count; i++)
				slotOf[i] = fromPrimary[i];
		}
		return TRUE;
	}

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_LAYOUT_H */
