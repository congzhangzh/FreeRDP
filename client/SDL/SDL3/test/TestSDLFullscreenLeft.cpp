/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client test: how the session is drawn once the user has left full screen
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

#include <cstdint>
#include <cstdio>
#include <utility>

#include "../sdl_hidpi.hpp"

static int fails = 0;

static void check(bool ok, const char* what)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s\n", what);
		fails++;
	}
}

/* the window's size when full screen is left for the first time. Points of the display; with
 * /dynamic-resolution a server that follows is asked for this size in pixels. */
static void test_size()
{
	using sdl::hidpi::windowedSize;
	using Size = std::pair<int32_t, int32_t>;

	check(windowedSize(1280, 800, 1280, 800) == Size{ 1024, 640 }, "a display without panels");
	/* GNOME's top bar (32) and a title bar of 37: 32 + 37 + 614 < 800 */
	check(windowedSize(1280, 768, 1280, 800) == Size{ 983, 614 }, "a panel takes its part");
	check(windowedSize(1920, 1080, 1280, 1024) == Size{ 1080, 864 }, "a session of another shape");
	check(windowedSize(960, 600, 1920, 1200) == Size{ 768, 480 }, "a display at 200 %");
	check(windowedSize(3440, 1440, 800, 600) == Size{ 1536, 1152 }, "a small session is enlarged");
	check(windowedSize(1280, 800, 0, 0) == Size{ 0, 0 }, "no session yet: no size");
	check(windowedSize(0, 0, 1280, 800) == Size{ 0, 0 }, "no display: no size");
}

/* The user drags the window after full screen: the session stays whole and in its shape. */
static void test_drag()
{
	using sdl::hidpi::draggable;

	check(!draggable(false, false), "a window of a fixed size stays fixed");
	check(draggable(false, true), "after full screen the user may drag it");
	check(draggable(true, false), "/dynamic-resolution or /smart-sizing: as before");

	struct Size
	{
		int32_t w, h;
	};
	for (const auto& window : { Size{ 1024, 640 }, Size{ 1500, 700 }, Size{ 500, 900 } })
	{
		const auto f = sdl::hidpi::fit(1280, 800, window.w, window.h, true);
		const auto w = f.offsetX * 2 + 1280 * f.scaleX;
		const auto h = f.offsetY * 2 + 800 * f.scaleY;
		check(f.scaleX == f.scaleY, "dragged: the session keeps its shape");
		check((f.offsetX >= 0) && (f.offsetY >= 0), "dragged: no edge is cut at the left or top");
		check((w <= window.w + 1) && (h <= window.h + 1), "dragged: nor at the right or bottom");
		/* placed on whole pixels: the edges beside it may differ by one, and its size by half */
		check((w > window.w - 2) && (h > window.h - 2), "dragged: it is in the middle");
		check((f.offsetX == 0) || (f.offsetY == 0), "dragged: as large as the window allows");
	}
}

int main()
{
	using sdl::hidpi::Draw;
	using sdl::hidpi::draw;
	using sdl::hidpi::View;

	test_size();
	test_drag();

	/* /f on a 1280x800 display, a server that gives just that */
	sdl::hidpi::DrawInput in;
	in.fullscreen = true;
	in.sessionWidth = in.askedWidth = 1280;
	in.sessionHeight = in.askedHeight = 800;
	check(draw(in) == Draw::Mapped, "in full screen: 1:1");
	in.sessionHeight = 792;
	check(draw(in) == Draw::Mapped, "in full screen, rounded down by the server: 1:1, not blurred");
	in.sessionHeight = 800;

	in.leftFullscreen = true;
	check(draw(in) == Draw::Fit, "out of full screen: the whole session, nothing cut");
	in.sessionHeight = 792;
	check(draw(in) == Draw::Fit, "out of full screen, rounded down: the whole session");
	in.sessionHeight = 800;
	in.view = View::Actual;
	check(draw(in) == Draw::Mapped, "out of full screen, actual size: 1:1");
	in.view = View::Fit;

	/* /dynamic-resolution: only a server with display control follows the window */
	in.dynamicResolution = true;
	check(draw(in) == Draw::Mapped, "the server follows the window: 1:1");
	in.displayControl = false;
	check(draw(in) == Draw::Fit, "/dynamic-resolution, no display control: the whole session");
	in.leftFullscreen = false;
	check(draw(in) == Draw::Mapped, "/dynamic-resolution, no display control, in full screen: 1:1");
	in.dynamicResolution = false;
	in.displayControl = true;

	/* the others decide as before */
	in.leftFullscreen = true;
	in.multimon = true;
	check(draw(in) == Draw::Mapped, "/multimon: as before");
	in.multimon = false;
	in.remoteApp = true;
	check(draw(in) == Draw::Mapped, "RemoteApp: as before");
	in.remoteApp = false;
	in.smartSizing = true;
	check(draw(in) == Draw::Stretch, "/smart-sizing: as before");
	in.smartSizing = false;
	check(!sdl::hidpi::fixedSize(in), "the window keeps the size it has out of full screen");

	/* started in a window, then full screen: scaled to it, as before */
	in.fullscreen = false;
	in.leftFullscreen = false;
	check(draw(in) == Draw::Fit, "started in a window: scaled to it");

	if (fails == 0)
		(void)printf("TestSDLFullscreenLeft: OK\n");
	return fails == 0 ? 0 : -1;
}
