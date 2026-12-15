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

#ifndef FREERDP_SERVER_SHADOW_SCREENS_H
#define FREERDP_SERVER_SHADOW_SCREENS_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/settings_types.h>
#include <freerdp/channels/astats.h>
#include <freerdp/server/shadow.h>

/* what was told, per connection (rdpShadowEncoder::screensTold) */
typedef struct
{
	BOOL told;   /* a list was told */
	UINT32 list; /* its number, from 1 */
	ASTATS_SCREEN screens[ASTATS_MAX_SCREENS];
	size_t count;
	/* this client's pick waiting for the subsystem: its number there, the PICK's list */
	UINT64 pickWaiting;
	UINT32 pickList;
} SHADOW_SCREENS_TOLD;

/* what decides a pick (shadow_screens_pick_decide) */
typedef struct
{
	UINT32 list;                        /* the list told to the picking client */
	size_t screens;                     /* its entries */
	SHADOW_MONITORS_CHOICE adminChoice; /* the server's /monitors when it started */
	UINT32 adminSelected;
	BOOL subRect;     /* /rect: a part of the desktop, no screens */
	UINT32 live;      /* the subsystem's LivePick */
	BOOL allPossible; /* the subsystem can share every screen */
	size_t clients;   /* connected now, the picking one too */
} SHADOW_PICK_LIMITS;

/* The client that made the session's screens owns them. One that was not heard for this long
 * (a phone put away, a closed laptop) counts no more: a live one answers the RTT Measure Requests
 * every 2 s, on an unchanged screen too. */
#define SHADOW_SCREENS_SILENT_MS 10000u

/* what decides who may change the screens (shadow_screens_decide) */
typedef struct
{
	BYTE wish;        /* ASTATS_SCREENS_* */
	BOOL makes;       /* the subsystem makes screens (not a real desktop's) */
	BOOL mayInteract; /* not view only */
	BOOL hadClient;   /* a client's screens were in the session before */
	BOOL keeps;       /* without a wish: the subsystem's own rule keeps them anyway */
	BOOL mine;        /* this client owns the screens */
	BOOL others;      /* another client owns them, and is heard */
	BOOL same;        /* the client's screens are the session's already */
} SHADOW_SCREENS_ASK;

#ifdef __cplusplus
extern "C"
{
#endif

	/** May this client change the screens, and what it is told (ASTATS_DID_*). Pure. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL SHADOW_SCREENS_ACT shadow_screens_decide(const SHADOW_SCREENS_ASK* ask,
	                                                       BYTE* result);

	/** TRUE when the client's monitors are the session's: the same places from the top left of
	 *  each and the same (even) sizes, in any order. Pure. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_screens_same_places(const MONITOR_DEF* session, UINT32 sessionCount,
	                                              const rdpMonitor* monitors, UINT32 count);

	/** TRUE when an owner last heard at heardMs counts no more. Pure. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_screens_silent(UINT64 nowMs, UINT64 heardMs);

	/** the answer in rdpShadowClient::screensDid */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL ASTATS_SCREENS_DID shadow_screens_did_unpack(LONG packed);

	/** the client was heard at heardMs (any client, at each pass of its loop) */
	FREERDP_LOCAL void shadow_screens_heard(rdpShadowClient* client, UINT64 heardMs);

	/** the client is gone: its screens are nobody's, and stay */
	FREERDP_LOCAL void shadow_screens_owner_gone(rdpShadowServer* server,
	                                             const rdpShadowClient* client);

	/** The server's screens as the subsystem lists them (monitors[], count of them; right and
	 *  bottom inclusive), shared those of the mask (bit N monitors[N]). Pure: tested alone.
	 *  @return the entries written to screens (at most max) */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL size_t shadow_screens_list(const MONITOR_DEF* monitors, UINT32 count,
	                                         UINT32 shared, ASTATS_SCREEN* screens, size_t max);

	/** TRUE when the lists are the same. Pure. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_screens_same(const ASTATS_SCREEN* a, size_t countA,
	                                       const ASTATS_SCREEN* b, size_t countB);

	/** The answer to pick under limits (ASTATS_PICK_*); on ASTATS_PICK_DONE the screens to
	 *  share (bit N the list's id N, the subsystem's monitors[N]) and whether that is all of
	 *  them. Checked in the order of the results: a stale list first, another client last.
	 *  Pure: tested alone. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BYTE shadow_screens_pick_decide(const ASTATS_PICK* pick,
	                                              const SHADOW_PICK_LIMITS* limits, UINT32* mask,
	                                              BOOL* all);

	/** the server's pick state, the admin's /monitors kept as the limit: at start, freed with
	 *  the server */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_screens_pick_new(rdpShadowServer* server);
	FREERDP_LOCAL void shadow_screens_pick_free(rdpShadowServer* server);

	/** the admin's /monitors, kept when the server started */
	FREERDP_LOCAL void shadow_screens_pick_admin(const rdpShadowServer* server,
	                                             SHADOW_MONITORS_CHOICE* choice, UINT32* selected);

	/** a client left (shadow_client_context_free, after it left server->clients): with no client
	 *  left and a pick in effect, asks the subsystem's thread to share again what the admin chose
	 *  at start (shadow_subsystem_apply_pick does it, before any new pick) */
	FREERDP_LOCAL void shadow_screens_pick_client_gone(rdpShadowServer* server);

	/** asks the subsystem's thread to share the screens of mask (all: every one): the
	 *  request's number, 0 none */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL UINT64 shadow_screens_pick_request(rdpShadowServer* server, UINT32 mask,
	                                                 BOOL all);

	/** TRUE once request number was applied, with ok whether the screen took it */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_screens_pick_applied(rdpShadowServer* server, UINT64 request,
	                                               BOOL* ok);

	/** At each pass of the client's loop, cheap: tells the client the server's screens over
	 *  FreeRDP::Advanced::Stats once its channel is open, and again when they changed. */
	FREERDP_LOCAL void shadow_screens_check(rdpShadowClient* client);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SCREENS_H */
