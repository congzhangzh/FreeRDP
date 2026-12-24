/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client test: the pointer has a place in the session only over a window of it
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
#include <optional>

#include "../sdl_pointer_place.hpp"

static int fails = 0;

static void check(bool ok, const char* what)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s\n", what);
		fails++;
	}
}

static bool is(const std::optional<SDL_FPoint>& place, float x, float y)
{
	return place && (place->x == x) && (place->y == y);
}

int main()
{
	using sdl::pointer::place;
	using sdl::pointer::Under;

	/* a window at 200 %: the renderer's places are twice the window's */
	const auto twice = [](const SDL_FPoint& window, SDL_FPoint& drawn)
	{
		drawn = { window.x * 2.0f, window.y * 2.0f };
		return true;
	};
	const auto cannot = [](const SDL_FPoint&, SDL_FPoint&) { return false; };

	/* SDL answers 0,0 when no window of ours has the pointer */
	check(!place(Under::Nothing, { 0.0f, 0.0f }, twice), "no window under the pointer: no place");
	check(!place(Under::Nothing, { 30.0f, 40.0f }, twice), "over a dialog of ours: no place");
	check(!place(Under::Session, { 30.0f, 40.0f }, cannot), "the renderer can't tell: no place");

	check(is(place(Under::Session, { 30.0f, 40.0f }, twice), 60.0f, 80.0f),
	      "over the session: the renderer's place");
	check(is(place(Under::Session, { 0.0f, 0.0f }, twice), 0.0f, 0.0f),
	      "really in the top left corner: a place like any other");

	/* as before */
	check(is(place(Under::RemoteApp, { 30.0f, 40.0f }, cannot), 30.0f, 40.0f), "RemoteApp: 1:1");
	check(is(place(Under::NoRenderer, { 30.0f, 40.0f }, cannot), 30.0f, 40.0f),
	      "no renderer: the window's place");

	if (fails == 0)
		(void)printf("TestSDLPointerPlace: OK\n");
	return fails == 0 ? 0 : -1;
}
