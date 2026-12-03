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
	size_t n = shadow_screens_list(monitors, 2, 0, TRUE, a, ARRAYSIZE(a));
	CHECK(n == 2);
	CHECK((a[0].id == 0) && (a[0].left == 0) && (a[0].top == 0));
	CHECK((a[0].width == 2560) && (a[0].height == 1440));
	CHECK(a[0].flags == (ASTATS_SCREEN_PRIMARY | ASTATS_SCREEN_SHARED));
	CHECK((a[1].id == 1) && (a[1].left == -1920) && (a[1].top == 180));
	CHECK((a[1].width == 1920) && (a[1].height == 1080));
	CHECK(a[1].flags == ASTATS_SCREEN_SHARED);

	/* /monitors:1 (the second shared): both listed, one shared */
	size_t m = shadow_screens_list(monitors, 2, 1, FALSE, b, ARRAYSIZE(b));
	CHECK(m == 2);
	CHECK(b[0].flags == ASTATS_SCREEN_PRIMARY);
	CHECK(b[1].flags == ASTATS_SCREEN_SHARED);
	CHECK(!shadow_screens_same(a, n, b, m));

	/* the same list again: same; a screen moved: not */
	m = shadow_screens_list(monitors, 2, 0, TRUE, b, ARRAYSIZE(b));
	CHECK(shadow_screens_same(a, n, b, m));
	b[1].top = 0;
	CHECK(!shadow_screens_same(a, n, b, m));

	/* unplugged: one left */
	m = shadow_screens_list(monitors, 1, 0, TRUE, b, ARRAYSIZE(b));
	CHECK((m == 1) && !shadow_screens_same(a, n, b, m));

	/* bounded by max, and by the list's size */
	CHECK(shadow_screens_list(monitors, 2, 0, TRUE, b, 1) == 1);
	MONITOR_DEF many[ASTATS_MAX_SCREENS + 2] = { 0 };
	ASTATS_SCREEN out[ASTATS_MAX_SCREENS + 2] = { 0 };
	CHECK(shadow_screens_list(many, ARRAYSIZE(many), 0, TRUE, out, ARRAYSIZE(out)) ==
	      ASTATS_MAX_SCREENS);

	/* none */
	CHECK(shadow_screens_list(nullptr, 0, 0, TRUE, b, ARRAYSIZE(b)) == 0);
	return 0;
}
