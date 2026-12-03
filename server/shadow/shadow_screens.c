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
#include <winpr/synch.h>

#include <freerdp/log.h>

#include "shadow_screens.h"

#define TAG SERVER_TAG("shadow")

struct rdp_shadow_screen_pick
{
	CRITICAL_SECTION lock;
	SHADOW_MONITORS_CHOICE adminChoice;
	UINT32 adminSelected;
	BOOL pending; /* a request waits for the subsystem */
	UINT32 selected;
	BOOL all;
	UINT64 requested; /* the last request's number */
	UINT64 applied;   /* the last applied */
	BOOL appliedOk;
};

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

BYTE shadow_screens_pick_decide(const ASTATS_PICK* pick, const SHADOW_PICK_LIMITS* limits,
                                UINT32* selected, BOOL* all)
{
	WINPR_ASSERT(pick);
	WINPR_ASSERT(limits);
	WINPR_ASSERT(selected);
	WINPR_ASSERT(all);

	if (pick->list != limits->list)
		return ASTATS_PICK_STALE;

	UINT32 mask = 0;
	UINT32 first = 0;
	for (size_t x = 0; x < MIN(pick->count, ASTATS_MAX_SCREENS); x++)
	{
		const BYTE id = pick->ids[x];
		if (id >= MIN(limits->screens, ASTATS_MAX_SCREENS))
			return ASTATS_PICK_UNKNOWN_ID;
		if (mask == 0)
			first = id;
		mask |= 1u << id;
	}
	if (mask == 0)
		return ASTATS_PICK_UNKNOWN_ID;

	size_t picked = 0;
	for (UINT32 bits = mask; bits != 0; bits &= bits - 1)
		picked++;

	/* the admin's choice is the limit: /rect shares no screen, /monitors:<n> that one only */
	if (limits->subRect)
		return ASTATS_PICK_OVER_LIMIT;
	if ((limits->adminChoice == SHADOW_MONITORS_CHOICE_ONE) &&
	    (mask != (1u << MIN(limits->adminSelected, 31u))))
		return ASTATS_PICK_OVER_LIMIT;

	BOOL every = FALSE;
	if (picked == 1)
	{
		if ((limits->live & SHADOW_LIVE_PICK_ONE) == 0)
			return ASTATS_PICK_NOT_LIVE;
	}
	else if (picked == limits->screens)
	{
		if (((limits->live & SHADOW_LIVE_PICK_ALL) == 0) || !limits->allPossible)
			return ASTATS_PICK_NOT_LIVE;
		every = TRUE;
	}
	else
		return ASTATS_PICK_NOT_LIVE; /* several, not all: a picture of a part (to come) */

	if (limits->clients > 1)
		return ASTATS_PICK_OTHER_CLIENT;

	*selected = first;
	*all = every;
	return ASTATS_PICK_DONE;
}

BOOL shadow_screens_pick_new(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	if (server->screenPick)
		return TRUE;
	struct rdp_shadow_screen_pick* pick = calloc(1, sizeof(*pick));
	if (!pick)
		return FALSE;
	if (!InitializeCriticalSectionAndSpinCount(&pick->lock, 0))
	{
		free(pick);
		return FALSE;
	}
	pick->adminChoice = server->monitorsChoice;
	pick->adminSelected = server->selectedMonitor;
	server->screenPick = pick;
	return TRUE;
}

void shadow_screens_pick_free(rdpShadowServer* server)
{
	if (!server || !server->screenPick)
		return;
	DeleteCriticalSection(&server->screenPick->lock);
	free(server->screenPick);
	server->screenPick = nullptr;
}

void shadow_screens_pick_admin(const rdpShadowServer* server, SHADOW_MONITORS_CHOICE* choice,
                               UINT32* selected)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(choice);
	WINPR_ASSERT(selected);
	const struct rdp_shadow_screen_pick* pick = server->screenPick;
	*choice = pick ? pick->adminChoice : server->monitorsChoice;
	*selected = pick ? pick->adminSelected : server->selectedMonitor;
}

UINT64 shadow_screens_pick_request(rdpShadowServer* server, UINT32 selected, BOOL all)
{
	WINPR_ASSERT(server);
	struct rdp_shadow_screen_pick* pick = server->screenPick;
	if (!pick)
		return 0;
	EnterCriticalSection(&pick->lock);
	pick->pending = TRUE;
	pick->selected = selected;
	pick->all = all;
	const UINT64 request = ++pick->requested;
	LeaveCriticalSection(&pick->lock);
	return request;
}

BOOL shadow_screens_pick_applied(rdpShadowServer* server, UINT64 request, BOOL* ok)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(ok);
	struct rdp_shadow_screen_pick* pick = server->screenPick;
	if (!pick)
		return FALSE;
	EnterCriticalSection(&pick->lock);
	const BOOL applied = pick->applied >= request;
	/* a later request may have replaced this one: it was applied as that one */
	*ok = pick->appliedOk;
	LeaveCriticalSection(&pick->lock);
	return applied;
}

void shadow_subsystem_apply_pick(rdpShadowSubsystem* subsystem)
{
	if (!subsystem || !subsystem->server)
		return;
	rdpShadowServer* server = subsystem->server;
	struct rdp_shadow_screen_pick* pick = server->screenPick;
	if (!pick)
		return;

	EnterCriticalSection(&pick->lock);
	const BOOL pending = pick->pending;
	const UINT32 selected = pick->selected;
	const BOOL all = pick->all;
	const UINT64 request = pick->requested;
	pick->pending = FALSE;
	LeaveCriticalSection(&pick->lock);
	if (!pending)
		return;

	/* the clients must be done with the frame before the surface changes size */
	shadow_subsystem_frame_wait(subsystem);
	const SHADOW_MONITORS_CHOICE choice = server->monitorsChoice;
	const UINT32 before = subsystem->selectedMonitor;
	if (all)
		server->monitorsChoice = SHADOW_MONITORS_CHOICE_ALL;
	else
	{
		server->monitorsChoice = SHADOW_MONITORS_CHOICE_ONE;
		server->selectedMonitor = selected;
		subsystem->selectedMonitor = selected;
	}
	BOOL ok = TRUE;
	if (subsystem->PickScreens && !subsystem->PickScreens(subsystem, selected, all))
	{
		ok = FALSE;
		server->monitorsChoice = choice;
		server->selectedMonitor = before;
		subsystem->selectedMonitor = before;
	}
	else
		ok = shadow_screen_resize(server->screen);
	if (!ok && subsystem->PickScreens)
		WLog_WARN(TAG, "the subsystem kept what it shared: the pick is refused");
	else if (!ok)
	{
		/* back to what was shared: the screen did not take the new one */
		server->monitorsChoice = choice;
		server->selectedMonitor = before;
		subsystem->selectedMonitor = before;
		if (!shadow_screen_resize(server->screen))
			WLog_ERR(TAG, "the screen did not take back what it shared before the pick");
	}
	/* The clients take a new size in a frame round, and a capture that sends only what changed
	 * brings none while the desktop is idle: the whole new picture goes out now, with it the
	 * Reset Graphics (kit round 47018339489: an idle Xvfb, "done" and no new size) */
	if (ok && server->surface)
	{
		rdpShadowSurface* surface = server->surface;
		const RECTANGLE_16 whole = { 0, 0, surface->width, surface->height };
		EnterCriticalSection(&surface->lock);
		const BOOL marked =
		    region16_union_rect(&surface->invalidRegion, &surface->invalidRegion, &whole);
		LeaveCriticalSection(&surface->lock);
		if (marked)
			shadow_subsystem_frame_publish(subsystem);
	}

	if (ok && all)
		WLog_INFO(TAG, "a client picked the screens shared: all");
	else if (ok)
		WLog_INFO(TAG, "a client picked the screens shared: screen %" PRIu32, selected + 1u);
	else
		WLog_WARN(TAG, "a client's pick of screens failed: the screen kept its size");

	EnterCriticalSection(&pick->lock);
	pick->applied = request;
	pick->appliedOk = ok;
	LeaveCriticalSection(&pick->lock);
}
