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
#include <winpr/crt.h>
#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include <freerdp/log.h>
#include <freerdp/channels/wtsvc.h>

#include "shadow_screens.h"

#define TAG SERVER_TAG("shadow")

struct rdp_shadow_screen_pick
{
	CRITICAL_SECTION lock;
	SHADOW_MONITORS_CHOICE adminChoice;
	UINT32 adminSelected;
	BOOL pending; /* a request waits for the subsystem */
	UINT32 mask;
	BOOL all;
	UINT64 requested; /* the last request's number */
	UINT64 applied;   /* the last applied */
	BOOL appliedOk;
	BOOL picked;  /* a client's pick changed what is shared */
	BOOL restore; /* the last client left: back to the admin's choice */
	/* "Screens on the server": the client that made the screens, only ever compared, and when it
	 * was heard last */
	const void* owner;
	UINT64 ownerHeard;
};

size_t shadow_screens_list(const MONITOR_DEF* monitors, UINT32 count, UINT32 shared,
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
		if ((index < 32) && ((shared & (1u << index)) != 0))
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
                                UINT32* picked_mask, BOOL* all)
{
	WINPR_ASSERT(pick);
	WINPR_ASSERT(limits);
	WINPR_ASSERT(picked_mask);
	WINPR_ASSERT(all);

	if (pick->list != limits->list)
		return ASTATS_PICK_STALE;

	UINT32 mask = 0;
	for (size_t x = 0; x < MIN(pick->count, ASTATS_MAX_SCREENS); x++)
	{
		const BYTE id = pick->ids[x];
		if (id >= MIN(limits->screens, ASTATS_MAX_SCREENS))
			return ASTATS_PICK_UNKNOWN_ID;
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
	else if ((picked == limits->screens) && ((limits->live & SHADOW_LIVE_PICK_ALL) != 0) &&
	         limits->allPossible)
		every = TRUE;
	else if ((limits->live & SHADOW_LIVE_PICK_SOME) == 0)
		return ASTATS_PICK_NOT_LIVE; /* several, not all */

	if (limits->clients > 1)
		return ASTATS_PICK_OTHER_CLIENT;

	*picked_mask = mask;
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

UINT64 shadow_screens_pick_request(rdpShadowServer* server, UINT32 mask, BOOL all)
{
	WINPR_ASSERT(server);
	struct rdp_shadow_screen_pick* pick = server->screenPick;
	if (!pick)
		return 0;
	EnterCriticalSection(&pick->lock);
	pick->pending = TRUE;
	pick->mask = mask;
	pick->all = all;
	const UINT64 request = ++pick->requested;
	LeaveCriticalSection(&pick->lock);
	return request;
}

void shadow_screens_pick_client_gone(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	struct rdp_shadow_screen_pick* pick = server->screenPick;
	if (!pick || !server->clients || (ArrayList_Count(server->clients) > 0))
		return;
	EnterCriticalSection(&pick->lock);
	if (pick->picked)
		pick->restore = TRUE;
	LeaveCriticalSection(&pick->lock);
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

/* what the server shares, kept to go back to */
typedef struct
{
	SHADOW_MONITORS_CHOICE choice;
	UINT32 selected;
	UINT32 mask;
} SHADOW_SHARED;

static void shadow_screens_share(rdpShadowServer* server, const SHADOW_SHARED* shared)
{
	server->monitorsChoice = shared->choice;
	server->selectedMonitor = shared->selected;
	server->subsystem->selectedMonitor = shared->selected;
	server->monitorsMask = shared->mask;
}

/* Shares now (before kept to go back to): the subsystem's hook (Mutter records the monitors),
 * then the screen's new size, and the whole new picture to the clients. FALSE: what was shared
 * before is back. */
static BOOL shadow_screens_switch(rdpShadowSubsystem* subsystem, const SHADOW_SHARED* before,
                                  const SHADOW_SHARED* now, BOOL all)
{
	rdpShadowServer* server = subsystem->server;
	shadow_screens_share(server, now);

	BOOL ok = TRUE;
	if (subsystem->PickScreens && !subsystem->PickScreens(subsystem, now->selected, all))
	{
		ok = FALSE;
		shadow_screens_share(server, before);
		WLog_WARN(TAG, "the subsystem kept what it shared");
	}
	else if (!shadow_screen_resize(server->screen))
	{
		ok = FALSE;
		/* back to what was shared: the screen did not take the new one */
		shadow_screens_share(server, before);
		if (!shadow_screen_resize(server->screen))
			WLog_ERR(TAG, "the screen did not take back what it shared before");
		WLog_WARN(TAG, "the screen kept its size");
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
	return ok;
}

/* The last client left after a pick: what the admin chose at start (/monitors, or the
 * subsystem's default) is shared again, so the next client sees what it would have seen without
 * any pick (PO check of 20261203.1, M1: a pick outlived its client) */
static void shadow_screens_restore(rdpShadowSubsystem* subsystem,
                                   struct rdp_shadow_screen_pick* pick)
{
	rdpShadowServer* server = subsystem->server;
	shadow_subsystem_frame_wait(subsystem);
	const SHADOW_SHARED before = { server->monitorsChoice, subsystem->selectedMonitor,
		                           server->monitorsMask };
	const SHADOW_SHARED now = { pick->adminChoice, pick->adminSelected, 0 };
	const BOOL ok = shadow_screens_switch(subsystem, &before, &now, FALSE);
	if (ok)
	{
		if (now.choice == SHADOW_MONITORS_CHOICE_ONE)
			WLog_INFO(TAG,
			          "the last client left: back to the screens shared at start (screen %" PRIu32
			          ")",
			          now.selected + 1u);
		else
			WLog_INFO(TAG, "the last client left: back to the screens shared at start (%s)",
			          (now.choice == SHADOW_MONITORS_CHOICE_ALL) ? "all" : "the default");
	}
	else
		WLog_WARN(TAG, "the last client left, and the screens shared at start did not come back");
	EnterCriticalSection(&pick->lock);
	pick->picked = !ok;
	LeaveCriticalSection(&pick->lock);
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
	const BOOL restore = pick->restore;
	const BOOL pending = pick->pending;
	const UINT32 mask = pick->mask;
	const BOOL all = pick->all;
	const UINT64 request = pick->requested;
	pick->restore = FALSE;
	pick->pending = FALSE;
	LeaveCriticalSection(&pick->lock);
	/* a client that connected after the last one left picks from the start again */
	if (restore)
		shadow_screens_restore(subsystem, pick);
	if (!pending || (mask == 0))
		return;

	UINT32 first = 0;
	while ((first < 31) && ((mask & (1u << first)) == 0))
		first++;
	const BOOL one = (mask & (mask - 1)) == 0;

	/* the clients must be done with the frame before the surface changes size */
	shadow_subsystem_frame_wait(subsystem);
	const SHADOW_SHARED before = { server->monitorsChoice, subsystem->selectedMonitor,
		                           server->monitorsMask };
	SHADOW_SHARED now = { SHADOW_MONITORS_CHOICE_ONE, first, 0 };
	if (all)
		now = (SHADOW_SHARED){ SHADOW_MONITORS_CHOICE_ALL, before.selected, 0 };
	else if (!one)
		now = (SHADOW_SHARED){ SHADOW_MONITORS_CHOICE_SOME, first, mask };
	/* the selected monitor stays the primary's place when it is shared: Reset Graphics flags it */
	if (!one && (before.selected < 32) && ((mask & (1u << before.selected)) != 0))
		now.selected = before.selected;
	const BOOL ok = shadow_screens_switch(subsystem, &before, &now, all);
	if (!ok)
		WLog_WARN(TAG, "a client's pick of screens failed: what was shared stays");

	if (ok && all)
		WLog_INFO(TAG, "a client picked the screens shared: all");
	else if (ok && one)
		WLog_INFO(TAG, "a client picked the screens shared: screen %" PRIu32, first + 1u);
	else if (ok)
	{
		char list[128] = WINPR_C_ARRAY_INIT;
		size_t used = 0;
		for (UINT32 index = 0; (index < 32) && (used < sizeof(list)); index++)
		{
			if ((mask & (1u << index)) == 0)
				continue;
			const int n = _snprintf(&list[used], sizeof(list) - used, "%s%" PRIu32,
			                        (used > 0) ? ", " : "", index + 1u);
			if ((n < 0) || ((size_t)n >= sizeof(list) - used))
				break;
			used += (size_t)n;
		}
		WLog_INFO(TAG, "a client picked the screens shared: screens %s", list);
	}

	EnterCriticalSection(&pick->lock);
	pick->applied = request;
	pick->appliedOk = ok;
	if (ok)
		pick->picked = TRUE;
	LeaveCriticalSection(&pick->lock);
}

/* ---- who may change the session's screens ---- */

SHADOW_SCREENS_ACT shadow_screens_decide(const SHADOW_SCREENS_ASK* ask, BYTE* result)
{
	WINPR_ASSERT(ask);
	WINPR_ASSERT(result);

	const BOOL make = (ask->wish == ASTATS_SCREENS_MAKE);
	*result = ASTATS_DID_KEPT;
	if (ask->wish == ASTATS_SCREENS_KEEP)
		return SHADOW_SCREENS_ACT_KEEP;
	if (!ask->makes)
	{
		if (make)
			*result = ASTATS_DID_REAL;
		return SHADOW_SCREENS_ACT_KEEP;
	}
	if (!ask->mayInteract)
	{
		if (make && !ask->same)
			*result = ASTATS_DID_VIEW_ONLY;
		return SHADOW_SCREENS_ACT_KEEP;
	}
	/* auto: a session that had a client keeps its screens, unless this client made them */
	if ((ask->wish == ASTATS_SCREENS_AUTO) && ask->hadClient && !ask->mine)
		return SHADOW_SCREENS_ACT_KEEP;
	if (ask->others)
	{
		if (!ask->same && (make || !ask->keeps))
			*result = ASTATS_DID_OTHER_DEVICE;
		return SHADOW_SCREENS_ACT_KEEP;
	}
	if ((ask->wish == ASTATS_SCREENS_UNSET) && ask->keeps)
		return SHADOW_SCREENS_ACT_KEEP;
	*result = ASTATS_DID_MADE;
	return make ? SHADOW_SCREENS_ACT_MAKE : SHADOW_SCREENS_ACT_FOLLOW;
}

BOOL shadow_screens_same_places(const MONITOR_DEF* session, UINT32 sessionCount,
                                const rdpMonitor* monitors, UINT32 count)
{
	if (!session || !monitors || (count == 0) || (count != sessionCount) ||
	    (count > ASTATS_MAX_SCREENS))
		return FALSE;

	INT32 left = session[0].left;
	INT32 top = session[0].top;
	INT32 x0 = monitors[0].x;
	INT32 y0 = monitors[0].y;
	for (UINT32 i = 1; i < count; i++)
	{
		left = MIN(left, session[i].left);
		top = MIN(top, session[i].top);
		x0 = MIN(x0, monitors[i].x);
		y0 = MIN(y0, monitors[i].y);
	}
	for (UINT32 i = 0; i < count; i++)
	{
		const rdpMonitor* m = &monitors[i];
		BOOL found = FALSE;
		for (UINT32 k = 0; !found && (k < count); k++)
		{
			const MONITOR_DEF* s = &session[k];
			/* the server's screens have even sizes */
			found = ((INT64)s->left - left == (INT64)m->x - x0) &&
			        ((INT64)s->top - top == (INT64)m->y - y0) &&
			        ((INT64)s->right - s->left + 1 == (m->width & ~1)) &&
			        ((INT64)s->bottom - s->top + 1 == (m->height & ~1));
		}
		if (!found)
			return FALSE;
	}
	return TRUE;
}

BOOL shadow_screens_silent(UINT64 nowMs, UINT64 heardMs)
{
	return (nowMs > heardMs) && (nowMs - heardMs >= SHADOW_SCREENS_SILENT_MS);
}

void shadow_screens_heard(rdpShadowClient* client, UINT64 heardMs)
{
	WINPR_ASSERT(client);
	struct rdp_shadow_screen_pick* pick = client->server ? client->server->screenPick : nullptr;
	if (!pick)
		return;
	EnterCriticalSection(&pick->lock);
	if (pick->owner == client)
		pick->ownerHeard = MAX(pick->ownerHeard, heardMs);
	LeaveCriticalSection(&pick->lock);
}

void shadow_screens_owner_gone(rdpShadowServer* server, const rdpShadowClient* client)
{
	struct rdp_shadow_screen_pick* pick = server ? server->screenPick : nullptr;
	if (!pick)
		return;
	EnterCriticalSection(&pick->lock);
	if (pick->owner == client)
		pick->owner = nullptr;
	LeaveCriticalSection(&pick->lock);
}

/* the wish in the client's connect request: the name of a static channel that carries nothing */
static BYTE shadow_screens_wish(const rdpShadowClient* client)
{
	if (WTSVirtualChannelManagerIsChannelJoined(client->vcm, ASTATS_SCREENS_CHANNEL_KEEP))
		return ASTATS_SCREENS_KEEP;
	if (WTSVirtualChannelManagerIsChannelJoined(client->vcm, ASTATS_SCREENS_CHANNEL_MAKE))
		return ASTATS_SCREENS_MAKE;
	if (WTSVirtualChannelManagerIsChannelJoined(client->vcm, ASTATS_SCREENS_CHANNEL_AUTO))
		return ASTATS_SCREENS_AUTO;
	return ASTATS_SCREENS_UNSET;
}

/* rdpShadowClient::screensDid: an answer in one value, so that the client's loop takes it whole */
#define SCREENS_DID_PENDING 0x40000000

static LONG shadow_screens_did_pack(const ASTATS_SCREENS_DID* did)
{
	return SCREENS_DID_PENDING | (LONG)(did->wish & 0x0Fu) | ((LONG)(did->result & 0x0Fu) << 4) |
	       ((LONG)did->before << 8) | ((LONG)did->now << 16);
}

ASTATS_SCREENS_DID shadow_screens_did_unpack(LONG packed)
{
	const ASTATS_SCREENS_DID did = { .wish = (BYTE)(packed & 0x0F),
		                             .result = (BYTE)((packed >> 4) & 0x0F),
		                             .before = (BYTE)((packed >> 8) & 0xFF),
		                             .now = (BYTE)((packed >> 16) & 0xFF) };
	return did;
}

BOOL shadow_subsystem_newest_makes_screens(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                           BOOL makes, BOOL connecting)
{
	WINPR_ASSERT(subsystem);
	WINPR_ASSERT(client);

	const SHADOW_SCREENS_ASK ask = { .wish = shadow_screens_wish(client),
		                             .makes = makes,
		                             .mayInteract = client->mayInteract };
	ASTATS_SCREENS_DID did = { .wish = ask.wish };
	const BOOL may = (shadow_screens_decide(&ask, &did.result) != SHADOW_SCREENS_ACT_KEEP);
	if (!connecting || (ask.wish == ASTATS_SCREENS_UNSET))
		return may;

	const UINT32 before = MIN(subsystem->numMonitors, ASTATS_MAX_SCREENS);
	const UINT32 count =
	    freerdp_settings_get_uint32(client->context.settings, FreeRDP_MonitorCount);
	did.before = (BYTE)before;
	did.now = (BYTE)(may ? MIN(MAX(count, 1), ASTATS_MAX_SCREENS) : before);
	const LONG last = InterlockedExchange(&client->screensDid, shadow_screens_did_pack(&did));
	WINPR_UNUSED(last);
	WLog_INFO(TAG,
	          "screens for a client with %" PRIu32 " (wish %" PRIu8
	          ": 1 auto, 2 make, 3 keep): result %" PRIu8
	          " (0 made, 1 kept, 3 real ones, 4 view only), the session had %" PRIu32,
	          count, did.wish, did.result, before);
	return may;
}

SHADOW_SCREENS_ACT shadow_subsystem_ask_screens(rdpShadowSubsystem* subsystem,
                                                rdpShadowClient* client, const rdpMonitor* monitors,
                                                UINT32 count, BOOL hadClient, BOOL keeps,
                                                BOOL connecting)
{
	WINPR_ASSERT(subsystem);
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);

	const UINT32 before = MIN(subsystem->numMonitors, ARRAYSIZE(subsystem->monitors));
	SHADOW_SCREENS_ASK ask = { .wish = shadow_screens_wish(client),
		                       .makes = monitors && (count > 0),
		                       .mayInteract = client->mayInteract,
		                       .hadClient = hadClient,
		                       .keeps = keeps };
	ask.same = shadow_screens_same_places(subsystem->monitors, before, monitors, count);

	/* decided and taken in one step: of two clients that ask at once, one is the owner */
	struct rdp_shadow_screen_pick* pick = client->server->screenPick;
	const UINT64 now = GetTickCount64();
	BOOL silent = FALSE;
	if (pick)
	{
		EnterCriticalSection(&pick->lock);
		ask.mine = (pick->owner == client);
		silent = pick->owner && !ask.mine && shadow_screens_silent(now, pick->ownerHeard);
		ask.others = pick->owner && !ask.mine && !silent;
	}
	ASTATS_SCREENS_DID did = { .wish = ask.wish };
	const SHADOW_SCREENS_ACT act = shadow_screens_decide(&ask, &did.result);
	if (pick)
	{
		if (act != SHADOW_SCREENS_ACT_KEEP)
		{
			pick->owner = client;
			pick->ownerHeard = now;
		}
		LeaveCriticalSection(&pick->lock);
	}

	const BOOL refused = (did.result == ASTATS_DID_OTHER_DEVICE);
	did.before = (BYTE)before;
	did.now = (BYTE)((act == SHADOW_SCREENS_ACT_KEEP) ? before : MIN(count, ASTATS_MAX_SCREENS));
	const BOOL tell = connecting ? ((ask.wish != ASTATS_SCREENS_UNSET) || refused)
	                             : (refused && !client->screensRefusalSaid);
	if (refused)
		client->screensRefusalSaid = TRUE;
	if (tell)
	{
		const LONG last = InterlockedExchange(&client->screensDid, shadow_screens_did_pack(&did));
		WINPR_UNUSED(last);
	}
	if (tell || (connecting && ask.makes))
		WLog_INFO(TAG,
		          "screens for a client with %" PRIu32 " (wish %" PRIu8
		          ": 0 none, 1 auto, 2 make, 3 keep): result %" PRIu8
		          " (0 made, 1 kept, 2 another device's, 3 real ones, 4 view only), the session "
		          "had %" PRIu32 "%s",
		          count, did.wish, did.result, before,
		          (silent && (act != SHADOW_SCREENS_ACT_KEEP))
		              ? "; the device that made them was silent"
		              : "");
	return act;
}
