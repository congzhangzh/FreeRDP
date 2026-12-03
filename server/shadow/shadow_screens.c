/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The server's screens, told to each client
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

#include <freerdp/config.h>

#include <string.h>

#include <winpr/assert.h>

#include "shadow_screens.h"

size_t shadow_screens_list(const MONITOR_DEF* monitors, UINT32 count, UINT32 selected, BOOL all,
                           ASTATS_SCREEN* screens, size_t max)
{
	WINPR_ASSERT(screens);
	size_t written = 0;
	for (UINT32 index = 0;
	     monitors && (index < count) && (written < max) && (index < ASTATS_MAX_SCREENS); index++)
	{
		const MONITOR_DEF* monitor = &monitors[index];
		ASTATS_SCREEN* screen = &screens[written++];
		memset(screen, 0, sizeof(*screen));
		screen->id = (BYTE)index;
		screen->left = monitor->left;
		screen->top = monitor->top;
		/* right and bottom are the last pixel's; a monitor not yet sized (0 0 0 0, Mutter
		 * before its stream) is 1x1 */
		const INT64 width = (INT64)monitor->right - monitor->left + 1;
		const INT64 height = (INT64)monitor->bottom - monitor->top + 1;
		screen->width = (width > 0) ? (UINT32)width : 0;
		screen->height = (height > 0) ? (UINT32)height : 0;
		if ((monitor->flags & MONITOR_PRIMARY) != 0)
			screen->flags |= ASTATS_SCREEN_PRIMARY;
		if (all || (index == selected))
			screen->flags |= ASTATS_SCREEN_SHARED;
	}
	return written;
}

BOOL shadow_screens_same(const ASTATS_SCREEN* a, size_t countA, const ASTATS_SCREEN* b,
                         size_t countB)
{
	if (countA != countB)
		return FALSE;
	for (size_t x = 0; x < countA; x++)
	{
		const ASTATS_SCREEN* l = &a[x];
		const ASTATS_SCREEN* r = &b[x];
		if ((l->id != r->id) || (l->left != r->left) || (l->top != r->top) ||
		    (l->width != r->width) || (l->height != r->height) || (l->flags != r->flags) ||
		    (strcmp(l->name, r->name) != 0))
			return FALSE;
	}
	return TRUE;
}
