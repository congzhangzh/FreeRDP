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

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_LAYOUT_H */
