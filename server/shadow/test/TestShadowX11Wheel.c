/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The X11 shadow turns the wheel the way the client turned it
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

#include "../X11/x11_shadow_wheel.h"

static int failures = 0;

static void check(const char* what, UINT16 flags, unsigned int expected)
{
	const unsigned int got = x11_shadow_wheel_button(flags);
	if (got != expected)
	{
		(void)fprintf(stderr, "FAIL: %s: flags 0x%04" PRIx16 " gave X button %u, expected %u\n",
		              what, flags, got, expected);
		failures++;
	}
}

int TestShadowX11Wheel(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	/* what the X11 client sends for X buttons 4-7 (client/X11/xf_client.c) */
	check("up", PTR_FLAGS_WHEEL | 0x78, 4);
	check("down", PTR_FLAGS_WHEEL | PTR_FLAGS_WHEEL_NEGATIVE | (0x100 - 0x78), 5);
	check("left", PTR_FLAGS_HWHEEL | PTR_FLAGS_WHEEL_NEGATIVE | (0x100 - 0x78), 6);
	check("right", PTR_FLAGS_HWHEEL | 0x78, 7);

	/* a small turn, as touchpads send it */
	check("right, small", PTR_FLAGS_HWHEEL | 0x01, 7);
	check("left, small", PTR_FLAGS_HWHEEL | PTR_FLAGS_WHEEL_NEGATIVE | 0xFF, 6);

	/* no wheel: no wheel button */
	check("move", PTR_FLAGS_MOVE, 0);
	check("click", PTR_FLAGS_BUTTON1 | PTR_FLAGS_DOWN, 0);

	if (failures)
		return -1;
	printf("x11 shadow wheel: 8/8 cases\n");
	return 0;
}
