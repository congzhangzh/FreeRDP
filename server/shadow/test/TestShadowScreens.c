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
#include <string.h>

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

int TestShadowScreens(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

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
