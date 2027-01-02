/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The server's screens: listed from the subsystem's monitors, compared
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
#include <stdlib.h>
#include <string.h>

#include <winpr/sysinfo.h>

#include "../shadow_screens.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

/* who may change the screens: one line per case of the PO's rule (screens-semantics.v5, B and B1)
 */
static int test_decide(void)
{
	enum
	{
		U = ASTATS_SCREENS_UNSET,
		A = ASTATS_SCREENS_AUTO,
		M = ASTATS_SCREENS_MAKE,
		K = ASTATS_SCREENS_KEEP
	};
	static const struct
	{
		const char* what;
		SHADOW_SCREENS_ASK ask; /* wish, makes, mayInteract, hadClient, keeps, mine, others, same */
		SHADOW_SCREENS_ACT act;
		BYTE result;
	} cases[] = {
		/* nobody's screens */
		{ "no wish", { U, 1, 1, 1, 0, 0, 0, 0 }, SHADOW_SCREENS_ACT_FOLLOW, ASTATS_DID_MADE },
		{ "no wish, fewer", { U, 1, 1, 1, 1, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		{ "auto, new", { A, 1, 1, 0, 0, 0, 0, 0 }, SHADOW_SCREENS_ACT_FOLLOW, ASTATS_DID_MADE },
		{ "auto, session", { A, 1, 1, 1, 0, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		{ "make", { M, 1, 1, 1, 0, 0, 0, 0 }, SHADOW_SCREENS_ACT_MAKE, ASTATS_DID_MADE },
		{ "make, fewer", { M, 1, 1, 1, 1, 0, 0, 0 }, SHADOW_SCREENS_ACT_MAKE, ASTATS_DID_MADE },
		{ "keep", { K, 1, 1, 1, 0, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		{ "keep, new", { K, 1, 1, 0, 0, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		/* this client's own */
		{ "no wish, mine", { U, 1, 1, 1, 0, 1, 0, 0 }, SHADOW_SCREENS_ACT_FOLLOW, ASTATS_DID_MADE },
		{ "auto, mine", { A, 1, 1, 1, 0, 1, 0, 0 }, SHADOW_SCREENS_ACT_FOLLOW, ASTATS_DID_MADE },
		{ "make, mine", { M, 1, 1, 1, 0, 1, 0, 0 }, SHADOW_SCREENS_ACT_MAKE, ASTATS_DID_MADE },
		/* another device's: nothing changes, refused only when something would */
		{ "no wish, theirs",
		  { U, 1, 1, 1, 0, 0, 1, 0 },
		  SHADOW_SCREENS_ACT_KEEP,
		  ASTATS_DID_OTHER_DEVICE },
		{ "no wish, theirs, fewer",
		  { U, 1, 1, 1, 1, 0, 1, 0 },
		  SHADOW_SCREENS_ACT_KEEP,
		  ASTATS_DID_KEPT },
		{ "no wish, theirs, same",
		  { U, 1, 1, 1, 0, 0, 1, 1 },
		  SHADOW_SCREENS_ACT_KEEP,
		  ASTATS_DID_KEPT },
		{ "auto, theirs", { A, 1, 1, 1, 0, 0, 1, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		{ "make, theirs",
		  { M, 1, 1, 1, 0, 0, 1, 0 },
		  SHADOW_SCREENS_ACT_KEEP,
		  ASTATS_DID_OTHER_DEVICE },
		{ "make, theirs, fewer",
		  { M, 1, 1, 1, 1, 0, 1, 0 },
		  SHADOW_SCREENS_ACT_KEEP,
		  ASTATS_DID_OTHER_DEVICE },
		{ "make, theirs, same",
		  { M, 1, 1, 1, 0, 0, 1, 1 },
		  SHADOW_SCREENS_ACT_KEEP,
		  ASTATS_DID_KEPT },
		{ "keep, theirs", { K, 1, 1, 1, 0, 0, 1, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		/* view only: never, whoever's they are */
		{ "no wish, view", { U, 1, 0, 1, 0, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		{ "auto, new, view", { A, 1, 0, 0, 0, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		{ "make, view", { M, 1, 0, 1, 0, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_VIEW_ONLY },
		{ "make, view, same",
		  { M, 1, 0, 1, 0, 0, 0, 1 },
		  SHADOW_SCREENS_ACT_KEEP,
		  ASTATS_DID_KEPT },
		/* real screens */
		{ "no wish, real", { U, 0, 1, 1, 1, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		{ "auto, real", { A, 0, 1, 1, 1, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT },
		{ "make, real", { M, 0, 1, 1, 1, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_REAL },
		{ "keep, real", { K, 0, 1, 1, 1, 0, 0, 0 }, SHADOW_SCREENS_ACT_KEEP, ASTATS_DID_KEPT }
	};
	int rc = 0;
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		BYTE result = 99;
		const SHADOW_SCREENS_ACT act = shadow_screens_decide(&cases[x].ask, &result);
		if ((act != cases[x].act) || (result != cases[x].result))
		{
			(void)fprintf(stderr, "%s: act %d result %d, want %d and %d\n", cases[x].what, (int)act,
			              result, (int)cases[x].act, cases[x].result);
			rc = -1;
		}
	}
	return rc;
}

static int test_same_places(void)
{
	/* the session: 2560x1440 at 0,0 and 1920x1080 right of it, lower */
	const MONITOR_DEF session[] = { { 0, 0, 2559, 1439, MONITOR_PRIMARY },
		                            { 2560, 180, 4479, 1259, 0 } };
	/* the client's, its primary the right one (so the left is at negative places), listed the other
	 * way round */
	rdpMonitor m[2] = { { .x = 0, .y = 0, .width = 1920, .height = 1080 },
		                { .x = -2560, .y = -180, .width = 2560, .height = 1440 } };
	CHECK(shadow_screens_same_places(session, 2, m, 2));
	/* an odd size: the server's is even */
	m[0].width = 1921;
	CHECK(shadow_screens_same_places(session, 2, m, 2));
	m[0].width = 1922;
	CHECK(!shadow_screens_same_places(session, 2, m, 2));
	m[0].width = 1920;
	/* moved, one fewer, none */
	m[0].y = 1;
	CHECK(!shadow_screens_same_places(session, 2, m, 2));
	m[0].y = 0;
	CHECK(!shadow_screens_same_places(session, 2, m, 1));
	CHECK(!shadow_screens_same_places(session, 2, nullptr, 0));
	CHECK(!shadow_screens_same_places(nullptr, 0, m, 1));
	CHECK(shadow_screens_same_places(&session[0], 1, &m[1], 1));
	return 0;
}

/* a server without a subsystem's work: who owns the screens as clients come, go and fall silent */
static int test_owner(void)
{
	int rc = -1;
	rdpShadowServer* server = calloc(1, sizeof(rdpShadowServer));
	rdpShadowSubsystem* subsystem = calloc(1, sizeof(rdpShadowSubsystem));
	rdpShadowClient* laptop = calloc(1, sizeof(rdpShadowClient));
	rdpShadowClient* phone = calloc(1, sizeof(rdpShadowClient));
	const rdpMonitor big = { .width = 1600, .height = 900, .is_primary = 1 };
	const rdpMonitor small = { .width = 1024, .height = 768, .is_primary = 1 };
	if (!server || !subsystem || !laptop || !phone || !shadow_screens_pick_new(server))
		goto out;
	laptop->server = phone->server = server;
	laptop->mayInteract = phone->mayInteract = TRUE;
	subsystem->numMonitors = 1;
	subsystem->monitors[0] = (MONITOR_DEF){ 0, 0, 1279, 719, MONITOR_PRIMARY };

#define ASK(client, monitor, connecting) \
	shadow_subsystem_ask_screens(subsystem, client, monitor, 1, TRUE, FALSE, connecting)
#define EXPECT(cond)                                                         \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			goto out;                                                        \
		}                                                                    \
	} while (0)

	/* the laptop makes them; without a wish it is told nothing */
	EXPECT(ASK(laptop, &big, TRUE) == SHADOW_SCREENS_ACT_FOLLOW);
	EXPECT(laptop->screensDid == 0);
	subsystem->monitors[0] = (MONITOR_DEF){ 0, 0, 1599, 899, MONITOR_PRIMARY };

	/* the phone changes nothing and is told why, at its connect and once more at most */
	EXPECT(ASK(phone, &small, TRUE) == SHADOW_SCREENS_ACT_KEEP);
	ASTATS_SCREENS_DID did = shadow_screens_did_unpack(phone->screensDid);
	EXPECT((did.wish == ASTATS_SCREENS_UNSET) && (did.result == ASTATS_DID_OTHER_DEVICE));
	EXPECT((did.before == 1) && (did.now == 1));
	phone->screensDid = 0;
	EXPECT(ASK(phone, &small, FALSE) == SHADOW_SCREENS_ACT_KEEP);
	EXPECT(phone->screensDid == 0);

	/* the laptop may go on changing its own with the phone connected */
	EXPECT(ASK(laptop, &small, FALSE) == SHADOW_SCREENS_ACT_FOLLOW);

	/* it leaves: nobody's, the phone's next resize counts; a stranger leaving changes nothing */
	shadow_screens_owner_gone(server, phone);
	EXPECT(ASK(phone, &big, FALSE) == SHADOW_SCREENS_ACT_KEEP);
	shadow_screens_owner_gone(server, laptop);
	EXPECT(ASK(phone, &big, FALSE) == SHADOW_SCREENS_ACT_FOLLOW);
	EXPECT(ASK(laptop, &small, TRUE) == SHADOW_SCREENS_ACT_KEEP);

	/* where the newest client decides: one without a wish does and is told nothing, one that may
	 * only look does not, and a real desktop's screens stay */
	phone->screensDid = 0;
	EXPECT(shadow_subsystem_newest_makes_screens(subsystem, phone, TRUE, TRUE));
	EXPECT(shadow_subsystem_newest_makes_screens(subsystem, phone, TRUE, FALSE));
	EXPECT(!shadow_subsystem_newest_makes_screens(subsystem, phone, FALSE, TRUE));
	phone->mayInteract = FALSE;
	EXPECT(!shadow_subsystem_newest_makes_screens(subsystem, phone, TRUE, TRUE));
	EXPECT(phone->screensDid == 0);

	/* silent for 10 s: not an owner any more */
	const UINT64 now = GetTickCount64();
	EXPECT(!shadow_screens_silent(now, now));
	EXPECT(!shadow_screens_silent(now, now + 5)); /* heard meanwhile */
	EXPECT(!shadow_screens_silent(now + SHADOW_SCREENS_SILENT_MS - 1, now));
	EXPECT(shadow_screens_silent(now + SHADOW_SCREENS_SILENT_MS, now));
	rc = 0;
out:
	shadow_screens_pick_free(server);
	free(phone);
	free(laptop);
	free(subsystem);
	free(server);
	return rc;
}

int TestShadowScreens(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	if ((test_decide() != 0) || (test_same_places() != 0) || (test_owner() != 0))
		return -1;

	/* two screens: a primary 2560x1440 at 0,0, a 1920x1080 left of it and lower */
	const MONITOR_DEF monitors[] = { { 0, 0, 2559, 1439, MONITOR_PRIMARY },
		                             { -1920, 180, -1, 1259, 0 } };
	ASTATS_SCREEN a[ASTATS_MAX_SCREENS] = { 0 };
	ASTATS_SCREEN b[ASTATS_MAX_SCREENS] = { 0 };

	/* all shared */
	size_t n = shadow_screens_list(monitors, 2, 0x3, a, ARRAYSIZE(a));
	CHECK(n == 2);
	CHECK((a[0].id == 0) && (a[0].left == 0) && (a[0].top == 0));
	CHECK((a[0].width == 2560) && (a[0].height == 1440));
	CHECK(a[0].flags == (ASTATS_SCREEN_PRIMARY | ASTATS_SCREEN_SHARED));
	CHECK((a[1].id == 1) && (a[1].left == -1920) && (a[1].top == 180));
	CHECK((a[1].width == 1920) && (a[1].height == 1080));
	CHECK(a[1].flags == ASTATS_SCREEN_SHARED);

	/* /monitors:1 (the second shared): both listed, one shared */
	size_t m = shadow_screens_list(monitors, 2, 0x2, b, ARRAYSIZE(b));
	CHECK(m == 2);
	CHECK(b[0].flags == ASTATS_SCREEN_PRIMARY);
	CHECK(b[1].flags == ASTATS_SCREEN_SHARED);
	CHECK(!shadow_screens_same(a, n, b, m));

	/* the same list again: same; a screen moved: not */
	m = shadow_screens_list(monitors, 2, 0x3, b, ARRAYSIZE(b));
	CHECK(shadow_screens_same(a, n, b, m));
	b[1].top = 0;
	CHECK(!shadow_screens_same(a, n, b, m));

	/* unplugged: one left */
	m = shadow_screens_list(monitors, 1, 0x3, b, ARRAYSIZE(b));
	CHECK((m == 1) && !shadow_screens_same(a, n, b, m));

	/* bounded by max, and by the list's size */
	CHECK(shadow_screens_list(monitors, 2, 0x3, b, 1) == 1);
	MONITOR_DEF many[ASTATS_MAX_SCREENS + 2] = { 0 };
	ASTATS_SCREEN out[ASTATS_MAX_SCREENS + 2] = { 0 };
	CHECK(shadow_screens_list(many, ARRAYSIZE(many), UINT32_MAX, out, ARRAYSIZE(out)) ==
	      ASTATS_MAX_SCREENS);

	/* none */
	CHECK(shadow_screens_list(nullptr, 0, 0x3, b, ARRAYSIZE(b)) == 0);

	/* a client's pick of screens: list 3 told, 3 screens, X11-like (one or all, live) */
	{
		SHADOW_PICK_LIMITS limits = { 0 };
		limits.list = 3;
		limits.screens = 3;
		limits.adminChoice = SHADOW_MONITORS_CHOICE_DEFAULT;
		limits.live = SHADOW_LIVE_PICK_ONE | SHADOW_LIVE_PICK_ALL | SHADOW_LIVE_PICK_SOME;
		limits.allPossible = TRUE;
		limits.clients = 1;
		ASTATS_PICK pick = { 0 };
		pick.list = 3;
		pick.count = 1;
		pick.ids[0] = 1;
		UINT32 mask = 99;
		BOOL all = TRUE;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_DONE);
		CHECK((mask == 0x2) && !all);

		/* the same id twice is one screen */
		pick.count = 2;
		pick.ids[1] = 1;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_DONE);
		CHECK((mask == 0x2) && !all);

		/* every screen, in any order */
		pick.count = 3;
		pick.ids[0] = 2;
		pick.ids[1] = 0;
		pick.ids[2] = 1;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_DONE);
		CHECK(all && (mask == 0x7));

		/* several, not all: those two (ids 2 and 0), each its own surface */
		pick.count = 2;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_DONE);
		CHECK((mask == 0x5) && !all);
		limits.live = SHADOW_LIVE_PICK_ONE | SHADOW_LIVE_PICK_ALL;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_NOT_LIVE);
		limits.live = SHADOW_LIVE_PICK_ONE | SHADOW_LIVE_PICK_ALL | SHADOW_LIVE_PICK_SOME;

		/* a list told before: stale, before anything else */
		pick.list = 2;
		pick.ids[0] = 9;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_STALE);
		pick.list = 3;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_UNKNOWN_ID);
		pick.ids[0] = 3;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_UNKNOWN_ID);

		/* the admin's /monitors:2 is the limit: that screen only */
		pick.count = 1;
		pick.ids[0] = 0;
		limits.adminChoice = SHADOW_MONITORS_CHOICE_ONE;
		limits.adminSelected = 2;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_OVER_LIMIT);
		pick.ids[0] = 2;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_DONE);
		CHECK(mask == 0x4);
		limits.adminChoice = SHADOW_MONITORS_CHOICE_ALL;
		limits.subRect = TRUE;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_OVER_LIMIT);
		limits.subRect = FALSE;

		/* a subsystem that cannot change live, or cannot share all */
		limits.live = 0;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_NOT_LIVE);
		limits.live = SHADOW_LIVE_PICK_ONE;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_DONE);
		pick.count = 3;
		pick.ids[0] = 0;
		pick.ids[1] = 1;
		pick.ids[2] = 2;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_NOT_LIVE);
		limits.live = SHADOW_LIVE_PICK_ONE | SHADOW_LIVE_PICK_ALL;
		limits.allPossible = FALSE;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_NOT_LIVE);
		/* every screen without "all" (Mutter's own monitors): as several, one stream each */
		limits.live = SHADOW_LIVE_PICK_ONE | SHADOW_LIVE_PICK_SOME;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_DONE);
		CHECK((mask == 0x7) && !all);
		limits.live = SHADOW_LIVE_PICK_ONE | SHADOW_LIVE_PICK_ALL | SHADOW_LIVE_PICK_SOME;
		limits.allPossible = TRUE;

		/* another client sees the same picture: refused */
		limits.clients = 2;
		CHECK(shadow_screens_pick_decide(&pick, &limits, &mask, &all) == ASTATS_PICK_OTHER_CLIENT);
	}
	return 0;
}
