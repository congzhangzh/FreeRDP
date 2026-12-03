/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#include <winpr/assert.h>

#include <freerdp/log.h>

#include "shadow_surface.h"

#include "shadow_screen.h"
#include "shadow_lobby.h"

#define TAG SERVER_TAG("shadow")

/* the bits of the subsystem's monitors */
static UINT32 shadow_screen_valid_mask(const rdpShadowSubsystem* subsystem)
{
	const UINT32 count = MIN(subsystem->numMonitors, (UINT32)ARRAYSIZE(subsystem->monitors));
	return (count >= 32) ? UINT32_MAX : ((1u << count) - 1u);
}

static UINT32 shadow_screen_bits(UINT32 mask)
{
	UINT32 bits = 0;
	for (; mask != 0; mask &= mask - 1)
		bits++;
	return bits;
}

BOOL shadow_screen_all_monitors(const rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	const rdpShadowSubsystem* subsystem = server->subsystem;
	WINPR_ASSERT(subsystem);

	if ((subsystem->numMonitors < 2) || server->shareSubRect)
		return FALSE;
	switch (server->monitorsChoice)
	{
		case SHADOW_MONITORS_CHOICE_SOME:
			return shadow_screen_bits(server->monitorsMask & shadow_screen_valid_mask(subsystem)) >=
			       2;
		case SHADOW_MONITORS_CHOICE_ONE:
			return FALSE;
		case SHADOW_MONITORS_CHOICE_ALL:
			return subsystem->allMonitors != SHADOW_ALL_MONITORS_NONE;
		case SHADOW_MONITORS_CHOICE_DEFAULT:
		default:
			return subsystem->allMonitors == SHADOW_ALL_MONITORS_DEFAULT;
	}
}

UINT32 shadow_screen_shared_mask(const rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	const rdpShadowSubsystem* subsystem = server->subsystem;
	WINPR_ASSERT(subsystem);

	const UINT32 valid = shadow_screen_valid_mask(subsystem);
	if (valid == 0)
		return 0;
	if (!server->shareSubRect && (server->monitorsChoice == SHADOW_MONITORS_CHOICE_SOME) &&
	    ((server->monitorsMask & valid) != 0))
		return server->monitorsMask & valid;
	if (shadow_screen_all_monitors(server))
		return valid;
	const UINT32 selected = subsystem->selectedMonitor;
	return (selected < 32) && (((1u << selected) & valid) != 0) ? (1u << selected) : 1u;
}

UINT32 shadow_screen_shared_monitors(const rdpShadowServer* server, MONITOR_DEF* out, UINT32 max,
                                     UINT32* selected)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(out || (max == 0));
	const rdpShadowSubsystem* subsystem = server->subsystem;
	WINPR_ASSERT(subsystem);

	const UINT32 mask = shadow_screen_shared_mask(server);
	UINT32 count = 0;
	if (selected)
		*selected = 0;
	for (UINT32 index = 0; (index < MIN(subsystem->numMonitors, ARRAYSIZE(subsystem->monitors))) &&
	                       (index < 32) && (count < max);
	     index++)
	{
		if ((mask & (1u << index)) == 0)
			continue;
		if (selected && (index == subsystem->selectedMonitor))
			*selected = count;
		out[count++] = subsystem->monitors[index];
	}
	return count;
}

/* The part of the desktop the screen shares, in the subsystem's coordinates: the bounding box of
 * the shared monitors (one, some or all) */
WINPR_ATTR_NODISCARD
static BOOL shadow_screen_shared_rect(const rdpShadowServer* server, UINT16* x, UINT16* y,
                                      UINT16* width, UINT16* height)
{
	const rdpShadowSubsystem* subsystem = server->subsystem;
	WINPR_ASSERT(subsystem);
	WINPR_ASSERT(subsystem->selectedMonitor < ARRAYSIZE(subsystem->monitors));

	MONITOR_DEF shared[ARRAYSIZE(subsystem->monitors)] = WINPR_C_ARRAY_INIT;
	const UINT32 count = shadow_screen_shared_monitors(server, shared, ARRAYSIZE(shared), nullptr);
	/* none (a subsystem without monitors yet): the selected one, as before */
	const MONITOR_DEF* first =
	    (count > 0) ? &shared[0] : &subsystem->monitors[subsystem->selectedMonitor];
	INT64 left = first->left;
	INT64 top = first->top;
	INT64 right = first->right;
	INT64 bottom = first->bottom;
	for (UINT32 index = 1; index < count; index++)
	{
		const MONITOR_DEF* monitor = &shared[index];
		left = MIN(left, monitor->left);
		top = MIN(top, monitor->top);
		right = MAX(right, monitor->right);
		bottom = MAX(bottom, monitor->bottom);
	}

	const INT64 w = right - left + 1;
	const INT64 h = bottom - top + 1;
	if ((left < 0) || (left > UINT16_MAX) || (top < 0) || (top > UINT16_MAX) || (w < 0) ||
	    (w > UINT16_MAX) || (h < 0) || (h > UINT16_MAX))
	{
		WLog_ERR(TAG,
		         "the shared part of the desktop %" PRId64 ",%" PRId64 " %" PRId64 "x%" PRId64
		         " does not fit a surface",
		         left, top, w, h);
		return FALSE;
	}
	*x = (UINT16)left;
	*y = (UINT16)top;
	*width = (UINT16)w;
	*height = (UINT16)h;
	return TRUE;
}

/* Takes the layout the surface is now made for; a change counts a new version */
static void shadow_screen_take_layout(rdpShadowScreen* screen, UINT16 x, UINT16 y, UINT16 width,
                                      UINT16 height)
{
	WINPR_ASSERT(screen);
	WINPR_ASSERT(screen->server);
	const rdpShadowSubsystem* subsystem = screen->server->subsystem;
	WINPR_ASSERT(subsystem);

	/* with one monitor shared, a client sees that monitor alone (its Reset Graphics lists one):
	 * the others moving changes nothing for it, so only the surface counts */
	const BOOL all = shadow_screen_all_monitors(screen->server);
	MONITOR_DEF shared[ARRAYSIZE(subsystem->monitors)] = WINPR_C_ARRAY_INIT;
	const UINT32 count =
	    all ? shadow_screen_shared_monitors(screen->server, shared, ARRAYSIZE(shared), nullptr) : 0;
	SHADOW_LAYOUT now = WINPR_C_ARRAY_INIT;
	shadow_layout_set(&now, shared, count, x, y, width, height, all);
	if (shadow_layout_update(&screen->layout, &screen->layoutVersion, &now))
		WLog_DBG(TAG,
		         "layout %" PRIu32 ": %" PRIu32 " monitor(s), %" PRIu16 "x%" PRIu16 " at %" PRIu16
		         ",%" PRIu16 "%s",
		         screen->layoutVersion, now.count, width, height, x, y,
		         now.allMonitors ? ", all shared" : "");
}

rdpShadowScreen* shadow_screen_new(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(server->subsystem);

	rdpShadowScreen* screen = (rdpShadowScreen*)calloc(1, sizeof(rdpShadowScreen));

	if (!screen)
		goto fail;

	screen->server = server;

	{
		const rdpShadowSubsystem* subsystem = server->subsystem;
		if (!InitializeCriticalSectionAndSpinCount(&(screen->lock), 4000))
			goto fail;

		region16_init(&(screen->invalidRegion));

		{
			UINT16 x = 0;
			UINT16 y = 0;
			UINT16 width = 0;
			UINT16 height = 0;
			if (!shadow_screen_shared_rect(server, &x, &y, &width, &height))
				goto fail;
			if (shadow_screen_all_monitors(server))
				WLog_INFO(TAG,
				          "sharing %" PRIu32 " of %" PRIu32 " monitors: %" PRIu16 "x%" PRIu16
				          " at %" PRIu16 ",%" PRIu16,
				          shadow_screen_bits(shadow_screen_shared_mask(server)),
				          subsystem->numMonitors, width, height, x, y);

			screen->width = width;
			screen->height = height;
			shadow_screen_take_layout(screen, x, y, width, height);

			screen->primary = shadow_surface_new(server, x, y, width, height);

			if (!screen->primary)
				goto fail;

			server->surface = screen->primary;

			screen->lobby = shadow_surface_new(server, x, y, width, height);
		}
	}

	if (!screen->lobby)
		goto fail;

	server->lobby = screen->lobby;

	if (!shadow_client_init_lobby(server))
		goto fail;

	return screen;

fail:
	WINPR_PRAGMA_DIAG_PUSH
	WINPR_PRAGMA_DIAG_IGNORED_MISMATCHED_DEALLOC
	shadow_screen_free(screen);
	WINPR_PRAGMA_DIAG_POP

	return nullptr;
}

void shadow_screen_free(rdpShadowScreen* screen)
{
	if (!screen)
		return;

	DeleteCriticalSection(&(screen->lock));

	region16_uninit(&(screen->invalidRegion));

	if (screen->primary)
	{
		shadow_surface_free(screen->primary);
		screen->primary = nullptr;
	}

	if (screen->lobby)
	{
		shadow_surface_free(screen->lobby);
		screen->lobby = nullptr;
	}

	free(screen);
}

BOOL shadow_screen_resize(rdpShadowScreen* screen)
{
	if (!screen)
		return FALSE;

	WINPR_ASSERT(screen->server);
	WINPR_ASSERT(screen->server->subsystem);

	UINT16 x = 0;
	UINT16 y = 0;
	UINT16 width = 0;
	UINT16 height = 0;
	if (!shadow_screen_shared_rect(screen->server, &x, &y, &width, &height))
		return FALSE;

	if (shadow_surface_resize(screen->primary, x, y, width, height) &&
	    shadow_surface_resize(screen->lobby, x, y, width, height))
	{
		/* a GFX client sends Reset Graphics again for a new layout of the same size too
		 * (shadow_client.c) */
		shadow_screen_take_layout(screen, x, y, width, height);

		if (((UINT32)width != screen->width) || ((UINT32)height != screen->height))
		{
			/* screen size is changed. Store new size and reinit lobby */
			screen->width = (UINT32)width;
			screen->height = (UINT32)height;
			return shadow_client_init_lobby(screen->server);
		}
		return TRUE;
	}

	return FALSE;
}
