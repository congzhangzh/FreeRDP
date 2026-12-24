/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client test: when a window is asked for full screen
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

#include <cstdio>

#include "../sdl_fullscreen_ask.hpp"

static int fails = 0;

static void check(bool ok, const char* what)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s\n", what);
		fails++;
	}
}

int main()
{
	using sdl::fullscreen::ask;

	/* { Wayland, in full screen, has shown a picture } */
	check(!ask(true, { true, true, false }), "/f: the login does not ask again before the picture");
	check(ask(true, { true, true, true }), "after the first picture SDL drops the repeat itself");
	check(ask(true, { true, false, false }), "/multimon: its windows are not in full screen yet");
	check(ask(true, { true, false, true }), "a window goes to full screen");
	check(ask(false, { true, true, false }), "leaving is always passed on, before the picture too");
	check(ask(false, { true, true, true }), "a window leaves full screen");
	check(ask(true, { false, true, false }), "other systems keep their calls");

	if (fails == 0)
		(void)printf("TestSDLFullscreenAsk: OK\n");
	return fails == 0 ? 0 : -1;
}
