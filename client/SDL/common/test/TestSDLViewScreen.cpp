/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: one of the server's screens, picked for this device alone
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

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <tuple>
#include <vector>

#include "../../SDL3/sdl_hidpi.hpp"
#include "../../SDL3/sdl_overlay_model.hpp"
#include "../../SDL3/sdl_view_screen.hpp"
#include "../../SDL3/sdl_view_zoom.hpp"

using sdl::hidpi::Fit;
using sdl::overlay::parseScreens;
using sdl::view::Part;
using sdl::view::Point;
using sdl::view::ScreenPick;
using sdl::view::shownScreen;
using sdl::view::Size;
using sdl::view::Zoom;

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

/* an iPhone 16 Pro's screen, as the app has it, and a desktop window */
static const std::vector<Size> windows = { { 2622, 1206 }, { 1206, 2622 }, { 1600, 900 } };

static bool near(float a, float b, float within)
{
	return std::fabs(a - b) <= within;
}

static int checkWords()
{
	CHECK(sdl::view::parseScreen("all") == 0U);
	CHECK(sdl::view::parseScreen("1") == 1U);
	CHECK(sdl::view::parseScreen("16") == 16U);
	for (const char* bad : { "", "0", "17", "1,2", "All", "-1", " 1", "windows" })
		CHECK(!sdl::view::parseScreen(bad));
	CHECK(sdl::view::screenWord(0) == "all");
	CHECK(sdl::view::screenWord(2) == "2");
	return 0;
}

static int checkParts()
{
	/* a server with two screens, as it tells every client */
	const auto two =
	    parseScreens("1: 2560x1600 at 0,0 (primary, shared); 2: 2560x1600 at 2560,0 (shared)");
	const Size session{ 5120, 1600 };
	CHECK(!shownScreen(two, 0, session).part);
	CHECK(shownScreen(two, 0, session).missing.empty());
	const auto one = shownScreen(two, 1, session);
	CHECK((one.number == 1) && one.part && (*one.part == Part{ 0, 0, { 2560, 1600 } }));
	const auto second = shownScreen(two, 2, session);
	CHECK((second.number == 2) && second.part && (*second.part == Part{ 2560, 0, { 2560, 1600 } }));

	/* the primary is not the leftmost: places are negative, the picture starts at the smallest */
	const auto left =
	    parseScreens("1: 1920x1080 at 0,0 (primary, shared); 2: 1280x1024 at -1280,-200 (shared)");
	const Size mixed{ 3200, 1280 };
	CHECK(*shownScreen(left, 1, mixed).part == (Part{ 1280, 200, { 1920, 1080 } }));
	CHECK(*shownScreen(left, 2, mixed).part == (Part{ 0, 0, { 1280, 1024 } }));

	/* a screen the server doesn't share is not in the picture, nor counted in it */
	const auto some = parseScreens("1: 1920x1080 at 0,0 (primary); 2: 1280x720 at 1920,0 (shared); "
	                               "3: 800x600 at 3200,0 (shared)");
	const Size shared{ 2080, 720 };
	CHECK(*shownScreen(some, 3, shared).part == (Part{ 1280, 0, { 800, 600 } }));
	const auto hidden = shownScreen(some, 1, shared);
	CHECK((hidden.number == 0) && !hidden.part && (hidden.missing == "not shared by the server"));

	/* unplugged, or never told: the whole picture, and why */
	CHECK(!shownScreen(two, 3, session).part && !shownScreen(two, 3, session).missing.empty());
	CHECK(!shownScreen({}, 1, session).part && !shownScreen({}, 1, session).missing.empty());
	/* the new picture is there, the new list is not: never a wrong part */
	CHECK(!shownScreen(two, 2, { 2560, 1600 }).part);
	CHECK(!shownScreen(two, 2, { 0, 0 }).part);
	/* numbers no server has */
	const auto wild = parseScreens("1: 4294967295x1 at 2147483647,0 (shared); 2: 10x10 at "
	                               "-2147483648,0 (shared)");
	CHECK(wild.size() == 2);
	CHECK(!shownScreen(wild, 1, session).part && !shownScreen(wild, 2, session).part);
	return 0;
}

static int checkPick()
{
	const auto two =
	    parseScreens("1: 1280x800 at 0,0 (primary, shared); 2: 1280x800 at 1280,0 (shared)");
	const auto alone = parseScreens("1: 1280x800 at 0,0 (primary, shared)");
	const Size both{ 2560, 800 };
	const Size single{ 1280, 800 };

	/* off: a pick shows nothing here */
	ScreenPick off;
	off.pick(2);
	CHECK(!off.update(two, both) && !off.shown().part && off.news().empty());

	/* /sdl-screen:2, kept from the last session: the list is told later */
	ScreenPick pick;
	pick.enable(2);
	CHECK(pick.enabled() && (pick.picked() == 2));
	CHECK(!pick.update({}, both));
	CHECK(pick.update(two, both));
	CHECK(pick.news() == "screen view: shows 2 (1280x800 at 1280,0)");
	CHECK(pick.news().empty());
	CHECK(!pick.update(two, both) && pick.news().empty());

	/* the server loses the screen, then has it again: the pick stays the user's */
	CHECK(pick.update(alone, single));
	CHECK(pick.news() == "screen view: shows all (screen 2: the server has no such screen)");
	CHECK(pick.picked() == 2);
	CHECK(!pick.update(alone, both)); /* a new picture before its list */
	CHECK(pick.update(two, both) && (pick.shown().number == 2));

	pick.pick(0);
	CHECK(pick.update(two, both) && !pick.shown().part);
	CHECK(pick.news() == "screen view: shows all");
	pick.pick(1);
	CHECK(pick.update(two, both) && (pick.news() == "screen view: shows 1 (1280x800 at 0,0)"));
	return 0;
}

/* when the window's size is kept from the server: it would take it for this device's wish, and
 * change the screens every other device sees */
static int checkSize()
{
	const auto two =
	    parseScreens("1: 1280x800 at 0,0 (primary, shared); 2: 1280x800 at 1280,0 (shared)");
	const auto alone = parseScreens("1: 1280x800 at 0,0 (primary, shared)");
	const Size both{ 2560, 800 };
	const Size single{ 1280, 800 };

	/* all the screens, or no view of its own: as before */
	ScreenPick pick;
	CHECK(!pick.holdsSize());
	pick.enable(0);
	CHECK(!pick.holdsSize());
	std::ignore = pick.update(two, both);
	CHECK(!pick.holdsSize());

	pick.pick(2);
	std::ignore = pick.update(two, both);
	CHECK(pick.holdsSize());
	std::ignore = pick.update(two, single); /* the server's screens are changing */
	CHECK(pick.holdsSize());
	/* the screen it looked at is gone: the one left is another device's, not to be resized */
	std::ignore = pick.update(alone, single);
	CHECK(!pick.shown().part && pick.holdsSize());
	pick.pick(0);
	std::ignore = pick.update(alone, single);
	CHECK(!pick.holdsSize());

	/* a kept pick, from the connect on: held until the list tells there is no such screen */
	ScreenPick kept;
	kept.enable(2);
	CHECK(kept.holdsSize());
	std::ignore = kept.update({}, both);
	CHECK(kept.holdsSize());
	std::ignore = kept.update(alone, single);
	CHECK(!kept.holdsSize());
	std::ignore = kept.update(two, both); /* another device brought it */
	CHECK(kept.holdsSize());

	/* an old server never tells a list: the window's size is told, as without the pick */
	ScreenPick old;
	old.enable(2);
	std::ignore = old.update({}, single, true);
	CHECK(!old.holdsSize());
	return 0;
}

static int checkText()
{
	const auto two =
	    parseScreens("1: 1280x800 at 0,0 (primary, shared); 2: 1280x800 at 1280,0 (shared)");
	const Size both{ 2560, 800 };
	using sdl::view::shownText;
	CHECK(shownText(shownScreen(two, 2, both), 2) == "2 (1280x800 at 1280,0)");
	CHECK(shownText(shownScreen(two, 0, both), 0) == "all");
	CHECK(shownText(shownScreen(two, 3, both), 3) ==
	      "all (screen 3: the server has no such screen)");
	return 0;
}

/* a picked part in a window, at some zoom: fitted, its own pixels under the finger, nothing of its
 * neighbour drawn or reached */
static int checkView(const Part& part, Size window, bool enlarge)
{
	const auto whole =
	    sdl::hidpi::fit(part.size.width, part.size.height, window.width, window.height, true);
	Zoom zoom;
	const Point middle{ static_cast<float>(window.width) / 2.0F,
		                static_cast<float>(window.height) / 2.0F };
	if (enlarge)
	{
		CHECK(zoom.move(whole, part.size, window, middle, middle, 2.5F));
		/* pushed far past its right bottom corner: it stops at the part's edge */
		std::ignore = zoom.move(whole, part.size, window, middle, { -90000.0F, -90000.0F }, 1.0F);
	}
	const auto fit = sdl::view::ofPart(zoom.apply(whole, part.size, window), part);
	const auto shown = sdl::view::shownAt(fit, part, window);
	CHECK((shown.x >= 0) && (shown.y >= 0) && (shown.size.width > 0) && (shown.size.height > 0));
	CHECK(shown.x + shown.size.width <= window.width);
	CHECK(shown.y + shown.size.height <= window.height);
	/* it fills at least one axis */
	CHECK((shown.size.width >= window.width - 1) || (shown.size.height >= window.height - 1));

	const auto pixel = 1.0F / fit.scaleX;
	const auto x0 = static_cast<float>(shown.x);
	const auto y0 = static_cast<float>(shown.y);
	const auto x1 = static_cast<float>(shown.x + shown.size.width);
	const auto y1 = static_cast<float>(shown.y + shown.size.height);
	const auto first = sdl::view::toSession(fit, { x0, y0 });
	const auto last = sdl::view::toSession(fit, { x1, y1 });
	CHECK(first.x >= static_cast<float>(part.x) - pixel);
	CHECK(first.y >= static_cast<float>(part.y) - pixel);
	CHECK(last.x <= static_cast<float>(part.x + part.size.width) + pixel);
	CHECK(last.y <= static_cast<float>(part.y + part.size.height) + pixel);
	if (enlarge)
	{
		CHECK(near(last.x, static_cast<float>(part.x + part.size.width), 2.0F * pixel));
		CHECK(near(last.y, static_cast<float>(part.y + part.size.height), 2.0F * pixel));
	}

	/* what is drawn at a place is what a tap there reaches */
	const Point target{ static_cast<float>(part.x) + static_cast<float>(part.size.width) * 0.75F,
		                static_cast<float>(part.y) + static_cast<float>(part.size.height) * 0.75F };
	const auto tap = sdl::view::toSession(fit, sdl::view::toWindow(fit, target));
	CHECK(near(tap.x, target.x, 0.01F) && near(tap.y, target.y, 0.01F));

	/* a tap in the bars stays in the part */
	for (const auto& p : { Point{ -50.0F, -50.0F }, Point{ 90000.0F, 90000.0F } })
	{
		const auto in = sdl::view::inPart(part, sdl::view::toSession(fit, p));
		CHECK((in.x >= static_cast<float>(part.x)) &&
		      (in.x <= static_cast<float>(part.x + part.size.width - 1)));
		CHECK((in.y >= static_cast<float>(part.y)) &&
		      (in.y <= static_cast<float>(part.y + part.size.height - 1)));
	}
	return 0;
}

/* a cursor's hot spot stays in the cursor, whichever screen is shown and whatever stands beside it
 */
static int checkCursor()
{
	const Size session{ 2560, 800 };
	const Part screens[] = { { 0, 0, session },
		                     { 0, 0, { 1280, 800 } },
		                     { 1280, 0, { 1280, 800 } } };
	for (const auto& window : windows)
	{
		for (const auto& part : screens)
		{
			const auto whole = sdl::hidpi::fit(part.size.width, part.size.height, window.width,
			                                   window.height, true);
			const auto fit = sdl::view::ofPart(whole, part);
			const auto c = sdl::view::cursorIn([&](Point p) { return sdl::view::toWindow(fit, p); },
			                                   { 8.0F, 7.0F }, { 32.0F, 24.0F });
			CHECK(near(c.spot.x, 8.0F * fit.scaleX, 0.01F));
			CHECK(near(c.spot.y, 7.0F * fit.scaleY, 0.01F));
			CHECK(near(c.size.x, 32.0F * fit.scaleX, 0.01F));
			CHECK(near(c.size.y, 24.0F * fit.scaleY, 0.01F));
		}
	}
	return 0;
}

int TestSDLViewScreen(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if (checkWords() != 0)
		return -1;
	if (checkParts() != 0)
		return -1;
	if (checkPick() != 0)
		return -1;
	if ((checkSize() != 0) || (checkText() != 0) || (checkCursor() != 0))
		return -1;
	for (const auto& window : windows)
	{
		for (const auto& part : { Part{ 0, 0, { 2560, 1600 } }, Part{ 2560, 0, { 2560, 1600 } },
		                          Part{ 1280, 200, { 1920, 1080 } }, Part{ 0, 0, { 1080, 1920 } } })
		{
			if ((checkView(part, window, false) != 0) || (checkView(part, window, true) != 0))
				return -1;
		}
	}
	return 0;
}
