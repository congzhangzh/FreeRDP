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

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

	/** A client's desktop scale factor ([MS-RDPBCGR] 2.2.1.3.2 and [MS-RDPEDISP] 2.2.2.2.1:
	 *  100 to 500 percent, else none) as a scale; 1.0 for none */
	WINPR_ATTR_NODISCARD static inline double shadow_layout_client_scale(UINT32 desktopScaleFactor)
	{
		if ((desktopScaleFactor < 100) || (desktopScaleFactor > 500))
			return 1.0;
		return desktopScaleFactor / 100.0;
	}

	/** The scale of @a supported nearest to @a want (the smaller on a tie); 1.0 when there is
	 *  none, or when @a want is 1.0 */
	WINPR_ATTR_NODISCARD static inline double
	shadow_layout_closest_scale(double want, const double* supported, size_t count)
	{
		if ((want == 1.0) || !supported || (count == 0))
			return 1.0;
		double best = 1.0;
		double bestError = -1.0;
		for (size_t i = 0; i < count; i++)
		{
			if (supported[i] <= 0.0)
				continue;
			const double error = (supported[i] > want) ? supported[i] - want : want - supported[i];
			if ((bestError < 0.0) || (error < bestError) ||
			    (!(error > bestError) && (supported[i] < best)))
			{
				best = supported[i];
				bestError = error;
			}
		}
		return best;
	}

	/* a side divided by a scale, as Mutter's logical layout has it */
	static inline INT64 shadow_layout_logical_side(INT64 side, double scale)
	{
		return (INT64)((double)side / scale + 0.5);
	}

	/* one axis of shadow_layout_logical_places: along x (@a vertical FALSE) or y */
	static inline void shadow_layout_logical_axis(const SHADOW_LAYOUT_SLOT* rects,
	                                              const double* scales, UINT32 count, BOOL vertical,
	                                              INT32* out)
	{
		BOOL done[64] = { 0 };
		for (UINT32 n = 0; n < count; n++)
		{
			/* the next one along the axis: the ones before it are placed */
			UINT32 a = UINT32_MAX;
			for (UINT32 i = 0; i < count; i++)
			{
				const INT32 pos = vertical ? rects[i].y : rects[i].x;
				if (!done[i] && ((a == UINT32_MAX) || (pos < (vertical ? rects[a].y : rects[a].x))))
					a = i;
			}
			const SHADOW_LAYOUT_SLOT* ra = &rects[a];
			const INT64 pos = vertical ? ra->y : ra->x;
			const INT64 cross = vertical ? ra->x : ra->y;
			const INT64 crossSide = vertical ? ra->width : ra->height;
			INT64 place = shadow_layout_logical_side(pos, scales[a]);
			BOOL found = FALSE;
			for (UINT32 b = 0; (b < count) && !found; b++)
			{
				const SHADOW_LAYOUT_SLOT* rb = &rects[b];
				const INT64 bPos = vertical ? rb->y : rb->x;
				const INT64 bSide = vertical ? rb->height : rb->width;
				const INT64 bCross = vertical ? rb->x : rb->y;
				const INT64 bCrossSide = vertical ? rb->width : rb->height;
				/* b ends where a starts, side by side: a starts at b's logical end */
				if (done[b] && (bPos + bSide == pos) && (cross < bCross + bCrossSide) &&
				    (bCross < cross + crossSide))
				{
					place = out[b] + shadow_layout_logical_side(bSide, scales[b]);
					found = TRUE;
				}
			}
			for (UINT32 b = 0; (b < count) && !found; b++)
			{
				const SHADOW_LAYOUT_SLOT* rb = &rects[b];
				const INT64 bPos = vertical ? rb->y : rb->x;
				const INT64 bSide = vertical ? rb->height : rb->width;
				/* a starts inside b along the axis (above or below it): as far into b */
				if (done[b] && (bPos <= pos) && (pos < bPos + bSide))
				{
					place = out[b] + shadow_layout_logical_side(pos - bPos, scales[b]);
					found = TRUE;
				}
			}
			out[a] = (INT32)place;
			done[a] = TRUE;
		}
	}

	/**
	 * The places of monitors in a logical layout (Mutter's, where a monitor's size is its mode
	 * divided by its scale), from their places in pixels (the desktop's top left at 0,0): a
	 * monitor that starts where another ends, side by side, starts at that one's logical end;
	 * one that starts inside another along an axis (stacked) as far into it as that one's scale
	 * makes it; else at its place divided by its own scale. With one scale for all, each place
	 * is its place divided by the scale.
	 */
	static inline BOOL shadow_layout_logical_places(const SHADOW_LAYOUT_SLOT* rects,
	                                                const double* scales, UINT32 count, INT32* x,
	                                                INT32* y)
	{
		WINPR_ASSERT(rects || (count == 0));
		WINPR_ASSERT(scales || (count == 0));
		WINPR_ASSERT(x);
		WINPR_ASSERT(y);
		if (count > 64)
			return FALSE;
		for (UINT32 i = 0; i < count; i++)
		{
			if (scales[i] <= 0.0)
				return FALSE;
		}
		shadow_layout_logical_axis(rects, scales, count, FALSE, x);
		shadow_layout_logical_axis(rects, scales, count, TRUE, y);
		return TRUE;
	}

	/** How a layout went to the session (shadow_layout_apply_config) */
	typedef enum
	{
		SHADOW_LAYOUT_CONFIG_FAILED = 0,
		SHADOW_LAYOUT_CONFIG_PLAIN,    /* every scale 1.0: the places in pixels */
		SHADOW_LAYOUT_CONFIG_SCALED,   /* the scales, the logical places */
		SHADOW_LAYOUT_CONFIG_FALLBACK, /* the scaled one refused: as PLAIN */
	} SHADOW_LAYOUT_CONFIG_RESULT;

	/** Sends a layout: @a method 0 verifies it, 1 applies it (DisplayConfig.ApplyMonitorsConfig
	 *  of Mutter); each monitor at @a x, @a y with @a scales */
	typedef BOOL (*SHADOW_LAYOUT_CONFIG_FN)(void* context, UINT32 method, const INT32* x,
	                                        const INT32* y, const double* scales, UINT32 count);

	/**
	 * Gives the session a layout with its monitors' scales, never worse than with none: a layout
	 * with a scale other than 1.0 is verified first and applied with the logical places; when
	 * the session refuses it (or the places cannot be found), the layout every monitor at
	 * scale 1.0 at its place in pixels is applied, as when no client sent a scale.
	 * @param rects the monitors' places in pixels (the desktop's top left at 0,0) and sizes
	 */
	WINPR_ATTR_NODISCARD static inline SHADOW_LAYOUT_CONFIG_RESULT
	shadow_layout_apply_config(SHADOW_LAYOUT_CONFIG_FN fn, void* context,
	                           const SHADOW_LAYOUT_SLOT* rects, const double* scales, UINT32 count)
	{
		WINPR_ASSERT(fn);
		WINPR_ASSERT(rects || (count == 0));
		WINPR_ASSERT(scales || (count == 0));
		if ((count == 0) || (count > 64))
			return SHADOW_LAYOUT_CONFIG_FAILED;

		BOOL scaled = FALSE;
		for (UINT32 i = 0; i < count; i++)
			scaled |= (scales[i] != 1.0);

		INT32 x[64] = { 0 };
		INT32 y[64] = { 0 };
		if (scaled && shadow_layout_logical_places(rects, scales, count, x, y) &&
		    fn(context, 0, x, y, scales, count) && fn(context, 1, x, y, scales, count))
			return SHADOW_LAYOUT_CONFIG_SCALED;

		double ones[64] = { 0 };
		for (UINT32 i = 0; i < count; i++)
		{
			x[i] = rects[i].x;
			y[i] = rects[i].y;
			ones[i] = 1.0;
		}
		if (!fn(context, 1, x, y, ones, count))
			return SHADOW_LAYOUT_CONFIG_FAILED;
		return scaled ? SHADOW_LAYOUT_CONFIG_FALLBACK : SHADOW_LAYOUT_CONFIG_PLAIN;
	}

	/** A monitor of a session's layout (Mutter's logical monitors, by their first monitor's
	 *  connector): its logical place, its scale, its transform and whether it is the primary */
	typedef struct
	{
		const char* connector;
		INT32 x;
		INT32 y;
		double scale;
		UINT32 transform;
		BOOL primary;
	} SHADOW_LAYOUT_LOGICAL;

	/**
	 * Whether the session already has the layout it would be given: the same monitors, each at
	 * the same place with the same scale (within 0.001), untransformed, and the same primary.
	 * Giving GNOME its own layout again is not free: each ApplyMonitorsConfig rebuilds the
	 * logical monitors and swaps the input devices.
	 */
	WINPR_ATTR_NODISCARD static inline BOOL
	shadow_layout_config_same(const SHADOW_LAYOUT_LOGICAL* current, UINT32 ncurrent,
	                          const SHADOW_LAYOUT_LOGICAL* wanted, UINT32 nwanted)
	{
		WINPR_ASSERT(current || (ncurrent == 0));
		WINPR_ASSERT(wanted || (nwanted == 0));
		if ((nwanted == 0) || (ncurrent != nwanted))
			return FALSE;
		for (UINT32 i = 0; i < nwanted; i++)
		{
			const SHADOW_LAYOUT_LOGICAL* w = &wanted[i];
			if (!w->connector || !w->connector[0])
				return FALSE;
			const SHADOW_LAYOUT_LOGICAL* c = nullptr;
			for (UINT32 k = 0; (k < ncurrent) && !c; k++)
			{
				if (current[k].connector && (strcmp(current[k].connector, w->connector) == 0))
					c = &current[k];
			}
			if (!c)
				return FALSE;
			const double diff =
			    (c->scale > w->scale) ? (c->scale - w->scale) : (w->scale - c->scale);
			if ((c->x != w->x) || (c->y != w->y) || (diff > 0.001) ||
			    (c->transform != w->transform) || (!c->primary != !w->primary))
				return FALSE;
		}
		return TRUE;
	}

/** The first line of a remembered layout (shadow_layout_format) */
#define SHADOW_LAYOUT_FILE_MAGIC "freerdp-shadow-layout 1\n"
/** A remembered layout's monitors at most */
#define SHADOW_LAYOUT_FILE_MAX_MONITORS 16

	/** A client's monitors as text, for a server started later to begin with them: the magic
	 *  line, then one line per monitor, "x y width height scale primary" (scale in percent, 0 for
	 *  none). FALSE when @a count is 0 or above SHADOW_LAYOUT_FILE_MAX_MONITORS, or the text does
	 *  not fit @a size. */
	WINPR_ATTR_NODISCARD static inline BOOL
	shadow_layout_format(const rdpMonitor* monitors, UINT32 count, char* text, size_t size)
	{
		WINPR_ASSERT(monitors || (count == 0));
		WINPR_ASSERT(text);
		if ((count == 0) || (count > SHADOW_LAYOUT_FILE_MAX_MONITORS) || (size == 0))
			return FALSE;
		int n = snprintf(text, size, "%s", SHADOW_LAYOUT_FILE_MAGIC);
		if ((n < 0) || ((size_t)n >= size))
			return FALSE;
		size_t used = (size_t)n;
		for (UINT32 i = 0; i < count; i++)
		{
			const rdpMonitor* m = &monitors[i];
			n = snprintf(&text[used], size - used,
			             "%" PRId32 " %" PRId32 " %" PRId32 " %" PRId32 " %" PRIu32 " %d\n", m->x,
			             m->y, m->width, m->height, m->attributes.desktopScaleFactor,
			             m->is_primary ? 1 : 0);
			if ((n < 0) || ((size_t)n >= size - used))
				return FALSE;
			used += (size_t)n;
		}
		return TRUE;
	}

	/* one decimal number of a remembered layout's line (after spaces), within [min, max] */
	WINPR_ATTR_NODISCARD static inline BOOL
	shadow_layout_parse_number(const char** cursor, long min, long max, long* value)
	{
		WINPR_ASSERT(cursor);
		WINPR_ASSERT(*cursor);
		WINPR_ASSERT(value);
		const char* p = *cursor;
		while (*p == ' ')
			p++;
		const BOOL negative = (*p == '-');
		if (negative)
			p++;
		if ((*p < '0') || (*p > '9'))
			return FALSE;
		long v = 0;
		while ((*p >= '0') && (*p <= '9'))
		{
			if (v > 1000000)
				return FALSE;
			v = v * 10 + (*p - '0');
			p++;
		}
		if (negative)
			v = -v;
		if ((v < min) || (v > max))
			return FALSE;
		*cursor = p;
		*value = v;
		return TRUE;
	}

	/** A layout shadow_layout_format wrote. Every line is checked (sizes 64 to 8192, places
	 *  within +-65536, scale 0 or 100 to 500, exactly one primary, at most @a max monitors);
	 *  anything else refuses the whole text (FALSE), so a damaged file is never half used. */
	WINPR_ATTR_NODISCARD static inline BOOL
	shadow_layout_parse(const char* text, rdpMonitor* monitors, UINT32 max, UINT32* count)
	{
		WINPR_ASSERT(text);
		WINPR_ASSERT(monitors || (max == 0));
		WINPR_ASSERT(count);
		*count = 0;
		const size_t magic = strlen(SHADOW_LAYOUT_FILE_MAGIC);
		if (strncmp(text, SHADOW_LAYOUT_FILE_MAGIC, magic) != 0)
			return FALSE;
		const char* p = &text[magic];
		UINT32 n = 0;
		UINT32 primaries = 0;
		while (*p != '\0')
		{
			static const long lo[6] = { -65536, -65536, 64, 64, 0, 0 };
			static const long hi[6] = { 65536, 65536, 8192, 8192, 500, 1 };
			long v[6] = { 0 };
			for (size_t k = 0; k < 6; k++)
			{
				if (!shadow_layout_parse_number(&p, lo[k], hi[k], &v[k]))
					return FALSE;
			}
			if ((*p != '\n') || (n >= max) || ((v[4] != 0) && (v[4] < 100)))
				return FALSE;
			p++;
			monitors[n] = (rdpMonitor){ .x = (INT32)v[0],
				                        .y = (INT32)v[1],
				                        .width = (INT32)v[2],
				                        .height = (INT32)v[3],
				                        .is_primary = (UINT32)v[5],
				                        .attributes = { .desktopScaleFactor = (UINT32)v[4] } };
			primaries += (UINT32)v[5];
			n++;
		}
		if ((n == 0) || (primaries != 1))
			return FALSE;
		*count = n;
		return TRUE;
	}

/** The line before a remembered layout naming whose it is (shadow_layout_format_owned) */
#define SHADOW_LAYOUT_FILE_OWNER "owner "

	/** A remembered layout for one owner (the desktop session it was given to): "owner <owner>",
	 *  then shadow_layout_format's text. FALSE when @a owner is empty or holds a line break, or
	 *  for anything shadow_layout_format refuses. */
	WINPR_ATTR_NODISCARD static inline BOOL shadow_layout_format_owned(const char* owner,
	                                                                   const rdpMonitor* monitors,
	                                                                   UINT32 count, char* text,
	                                                                   size_t size)
	{
		WINPR_ASSERT(owner);
		WINPR_ASSERT(text);
		if ((owner[0] == '\0') || strpbrk(owner, "\r\n"))
			return FALSE;
		const int n = snprintf(text, size, SHADOW_LAYOUT_FILE_OWNER "%s\n", owner);
		if ((n < 0) || ((size_t)n >= size))
			return FALSE;
		return shadow_layout_format(monitors, count, &text[n], size - (size_t)n);
	}

	/** The layout's text in a remembered layout of @a owner (for shadow_layout_parse), or
	 *  nullptr when it is another owner's, or names none (a file of an older server) */
	WINPR_ATTR_NODISCARD static inline const char* shadow_layout_owned(const char* text,
	                                                                   const char* owner)
	{
		WINPR_ASSERT(text);
		WINPR_ASSERT(owner);
		const size_t tag = strlen(SHADOW_LAYOUT_FILE_OWNER);
		const size_t length = strlen(owner);
		if ((length == 0) || (strncmp(text, SHADOW_LAYOUT_FILE_OWNER, tag) != 0) ||
		    (strncmp(&text[tag], owner, length) != 0) || (text[tag + length] != '\n'))
			return nullptr;
		return &text[tag + length + 1];
	}

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_LAYOUT_H */
