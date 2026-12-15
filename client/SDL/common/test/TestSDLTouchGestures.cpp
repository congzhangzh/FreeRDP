#include <cstdio>
#include <tuple>
#include <vector>

#include "../../SDL3/sdl_touch_gestures.hpp"

using sdl::touch::Action;
using sdl::touch::Config;
using sdl::touch::Gestures;
using Kind = sdl::touch::Action::Kind;

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

static Action act(Kind kind, float x = 0.0F, float y = 0.0F, int32_t delta = 0)
{
	Action a;
	a.kind = kind;
	a.x = x;
	a.y = y;
	a.delta = delta;
	return a;
}

static void append(std::vector<Action>& all, const std::vector<Action>& more)
{
	all.insert(all.end(), more.begin(), more.end());
}

static int32_t sum(const std::vector<Action>& all, Kind kind)
{
	int32_t total = 0;
	for (const auto& a : all)
	{
		if (a.kind == kind)
			total += a.delta;
	}
	return total;
}

static size_t count(const std::vector<Action>& all, Kind kind)
{
	size_t n = 0;
	for (const auto& a : all)
	{
		if (a.kind == kind)
			n++;
	}
	return n;
}

static int checkTapAndPress()
{
	Gestures g;
	/* a tap clicks where the finger went down */
	CHECK(g.down(1, 100.0F, 100.0F, 0).empty());
	CHECK(g.up(1, 101.0F, 100.0F, 120) ==
	      (std::vector<Action>{ act(Kind::Move, 100, 100), act(Kind::LeftDown, 100, 100),
	                            act(Kind::LeftUp, 100, 100) }));
	CHECK(g.idle());

	/* a finger that trembles less than the slop is still a tap */
	CHECK(g.down(1, 50.0F, 60.0F, 1000).empty());
	CHECK(g.motion(1, 55.0F, 63.0F, 1050).empty());
	CHECK(g.up(1, 55.0F, 63.0F, 1100).size() == 3);

	/* held still: a right click */
	CHECK(g.down(1, 10.0F, 20.0F, 2000).empty());
	CHECK(g.up(1, 10.0F, 20.0F, 2600) ==
	      (std::vector<Action>{ act(Kind::Move, 10, 20), act(Kind::RightClick, 10, 20) }));
	return 0;
}

static int checkDrag()
{
	Gestures g;
	CHECK(g.down(7, 100.0F, 100.0F, 0).empty());
	/* moved: the left button goes down where the finger started */
	CHECK(g.motion(7, 130.0F, 100.0F, 50) ==
	      (std::vector<Action>{ act(Kind::Move, 100, 100), act(Kind::LeftDown, 100, 100),
	                            act(Kind::Move, 130, 100) }));
	CHECK(g.motion(7, 150.0F, 120.0F, 80) == (std::vector<Action>{ act(Kind::Move, 150, 120) }));
	/* a second finger during a drag changes nothing */
	CHECK(g.down(8, 300.0F, 300.0F, 90).empty());
	CHECK(g.motion(8, 320.0F, 300.0F, 95).empty());
	CHECK(g.up(8, 320.0F, 300.0F, 97).empty());
	CHECK(g.up(7, 160.0F, 120.0F, 100) ==
	      (std::vector<Action>{ act(Kind::Move, 160, 120), act(Kind::LeftUp, 160, 120) }));
	CHECK(g.idle());

	/* taken by the system during a drag: the button is let go */
	CHECK(g.down(1, 0.0F, 0.0F, 200).empty());
	CHECK(g.motion(1, 40.0F, 0.0F, 210).size() == 3);
	CHECK(g.cancel() == (std::vector<Action>{ act(Kind::LeftUp, 40, 0) }));
	CHECK(g.idle());
	return 0;
}

static int checkTwoFingers()
{
	Gestures g;
	/* a two-finger tap: a right click where the first finger went down */
	CHECK(g.down(1, 100.0F, 100.0F, 0).empty());
	CHECK(g.down(2, 200.0F, 100.0F, 20).empty());
	CHECK(g.up(1, 100.0F, 100.0F, 150) ==
	      (std::vector<Action>{ act(Kind::Move, 100, 100), act(Kind::RightClick, 100, 100) }));
	CHECK(g.up(2, 200.0F, 100.0F, 160).empty());
	CHECK(g.idle());

	/* too slow for a tap: nothing */
	CHECK(g.down(1, 100.0F, 100.0F, 1000).empty());
	CHECK(g.down(2, 200.0F, 100.0F, 1010).empty());
	CHECK(g.up(1, 100.0F, 100.0F, 1900).empty());
	CHECK(g.up(2, 200.0F, 100.0F, 1910).empty());

	/* both fingers down by 40 pixels: the centre moves 40, the picture follows (scrolls up) */
	std::vector<Action> all;
	append(all, g.down(1, 100.0F, 100.0F, 2000));
	append(all, g.down(2, 200.0F, 100.0F, 2010));
	append(all, g.motion(1, 100.0F, 140.0F, 2050));
	append(all, g.motion(2, 200.0F, 140.0F, 2060));
	append(all, g.up(1, 100.0F, 140.0F, 2100));
	append(all, g.up(2, 200.0F, 140.0F, 2110));
	CHECK(sum(all, Kind::Wheel) == 160); /* 40 points * 4 */
	CHECK(count(all, Kind::HWheel) == 0);
	CHECK(count(all, Kind::RightClick) == 0); /* a scroll is no tap */
	CHECK(count(all, Kind::LeftDown) == 0);

	/* both fingers left by 30: scrolls right */
	all.clear();
	append(all, g.down(1, 300.0F, 100.0F, 3000));
	append(all, g.down(2, 300.0F, 200.0F, 3010));
	append(all, g.motion(1, 270.0F, 100.0F, 3050));
	append(all, g.motion(2, 270.0F, 200.0F, 3060));
	append(all, g.up(1, 270.0F, 100.0F, 3100));
	append(all, g.up(2, 270.0F, 200.0F, 3110));
	CHECK(sum(all, Kind::HWheel) == 120);
	CHECK(sum(all, Kind::Wheel) == 0);

	/* slow: many small steps add up, none lost */
	all.clear();
	append(all, g.down(1, 0.0F, 0.0F, 4000));
	append(all, g.down(2, 50.0F, 0.0F, 4001));
	append(all, g.motion(1, 0.0F, -20.0F, 4010));
	append(all, g.motion(2, 50.0F, -20.0F, 4011)); /* past the slop: 20 points up */
	for (int i = 1; i <= 40; i++)
	{
		append(all, g.motion(1, 0.0F, -20.0F - (0.1F * static_cast<float>(i)), 4100 + i));
		append(all, g.motion(2, 50.0F, -20.0F - (0.1F * static_cast<float>(i)), 4100 + i));
	}
	CHECK(sum(all, Kind::Wheel) <= -95);
	CHECK(sum(all, Kind::Wheel) >= -96); /* 24 points up: -96, less a rest under one unit */
	return 0;
}

static int checkThreeFingers()
{
	Gestures g;
	std::vector<Action> all;
	append(all, g.down(1, 100.0F, 100.0F, 0));
	append(all, g.down(2, 150.0F, 100.0F, 10));
	append(all, g.down(3, 200.0F, 100.0F, 20));
	/* three fingers do not scroll */
	append(all, g.motion(1, 100.0F, 103.0F, 50));
	append(all, g.up(1, 100.0F, 103.0F, 200));
	append(all, g.up(2, 150.0F, 100.0F, 210));
	append(all, g.up(3, 200.0F, 100.0F, 220));
	CHECK(all == (std::vector<Action>{ act(Kind::Keyboard) }));
	return 0;
}

static int checkScale()
{
	/* a screen of two pixels a point: a finger's 10 points are 20 of its pixels */
	Config config;
	config.pixelsPerPoint = 2.0F;
	Gestures g(config);
	CHECK(g.down(1, 100.0F, 100.0F, 0).empty());
	CHECK(g.motion(1, 115.0F, 100.0F, 10).empty()); /* 7.5 points: still a tap */
	CHECK(g.up(1, 115.0F, 100.0F, 50).size() == 3);
	CHECK(g.down(1, 100.0F, 100.0F, 100).empty());
	CHECK(g.motion(1, 125.0F, 100.0F, 110).size() == 3); /* 12.5 points: a drag */

	/* and two fingers 40 pixels are 20 points: 80 wheel units */
	Gestures s(config);
	std::vector<Action> all;
	append(all, s.down(1, 0.0F, 0.0F, 0));
	append(all, s.down(2, 100.0F, 0.0F, 1));
	append(all, s.motion(1, 0.0F, 40.0F, 10));
	append(all, s.motion(2, 100.0F, 40.0F, 11));
	CHECK(sum(all, Kind::Wheel) == 80);
	return 0;
}

static Config phone(bool enlarged = false)
{
	Config config;
	config.zoom = true;
	config.enlarged = enlarged;
	return config;
}

/* what the fingers did to the picture, all View actions together */
static float zoomed(const std::vector<Action>& all)
{
	float factor = 1.0F;
	for (const auto& a : all)
	{
		if (a.kind == Kind::View)
			factor *= a.factor;
	}
	return factor;
}

static bool only(const std::vector<Action>& all, Kind kind)
{
	return !all.empty() && (count(all, kind) == all.size());
}

static int checkPinch()
{
	/* apart, one finger's event after the other's: the picture grows, nothing else is sent */
	Gestures g(phone());
	std::vector<Action> all;
	append(all, g.down(1, 200.0F, 200.0F, 0));
	append(all, g.down(2, 300.0F, 200.0F, 5));
	for (int i = 1; i <= 20; i++)
	{
		const auto d = static_cast<float>(i) * 5.0F;
		append(all, g.motion(1, 200.0F - d, 200.0F, 10 + i));
		append(all, g.motion(2, 300.0F + d, 200.0F, 10 + i));
	}
	append(all, g.up(1, 100.0F, 200.0F, 100));
	append(all, g.up(2, 400.0F, 200.0F, 101));
	CHECK(only(all, Kind::View));
	/* 100 to 300, less the first two steps (the slop): from 110 or 120 on */
	CHECK(zoomed(all) > 2.4F);
	CHECK(zoomed(all) < 2.8F);
	/* the middle of the fingers stayed, and so does the picture under it */
	for (const auto& a : all)
	{
		CHECK(a.x == 250.0F);
		CHECK(a.fromX == 250.0F);
	}
	CHECK(g.idle());

	/* together: smaller */
	all.clear();
	append(all, g.down(1, 100.0F, 100.0F, 1000));
	append(all, g.down(2, 100.0F, 300.0F, 1001));
	for (int i = 1; i <= 10; i++)
	{
		const auto d = static_cast<float>(i) * 5.0F;
		append(all, g.motion(1, 100.0F, 100.0F + d, 1010 + i));
		append(all, g.motion(2, 100.0F, 300.0F - d, 1010 + i));
	}
	append(all, g.up(2, 100.0F, 250.0F, 1100));
	append(all, g.up(1, 100.0F, 150.0F, 1101));
	CHECK(only(all, Kind::View));
	CHECK(zoomed(all) < 0.6F);
	CHECK(zoomed(all) > 0.45F);

	/* one finger rests, the other goes: a pinch too */
	all.clear();
	append(all, g.down(1, 100.0F, 100.0F, 2000));
	append(all, g.down(2, 200.0F, 100.0F, 2001));
	for (int i = 1; i <= 20; i++)
		append(all, g.motion(2, 200.0F + (static_cast<float>(i) * 5.0F), 100.0F, 2010 + i));
	append(all, g.up(1, 100.0F, 100.0F, 2100));
	append(all, g.up(2, 300.0F, 100.0F, 2101));
	CHECK(only(all, Kind::View));
	CHECK(zoomed(all) > 1.6F);

	/* a pinch is no scroll on a server's desktop without the phone's zoom */
	Gestures desktop;
	all.clear();
	append(all, desktop.down(1, 200.0F, 200.0F, 0));
	append(all, desktop.down(2, 300.0F, 200.0F, 5));
	append(all, desktop.motion(1, 100.0F, 200.0F, 10));
	append(all, desktop.motion(2, 400.0F, 200.0F, 11));
	append(all, desktop.up(1, 100.0F, 200.0F, 20));
	append(all, desktop.up(2, 400.0F, 200.0F, 21));
	CHECK(count(all, Kind::View) == 0);
	CHECK(sum(all, Kind::Wheel) == 0);
	return 0;
}

static int checkPinchOrScroll()
{
	/* the whole picture shown: two fingers down together scroll, though a fast finger's event
	 * comes 40 points ahead of the other's, and one is above the other */
	Gestures g(phone());
	std::vector<Action> all;
	append(all, g.down(1, 100.0F, 100.0F, 0));
	append(all, g.down(2, 100.0F, 160.0F, 1));
	for (int i = 1; i <= 4; i++)
	{
		const auto d = static_cast<float>(i) * 40.0F;
		append(all, g.motion(1, 100.0F, 100.0F + d, 10 * i));
		append(all, g.motion(2, 100.0F, 160.0F + d, 10 * i));
	}
	append(all, g.up(1, 100.0F, 260.0F, 60));
	append(all, g.up(2, 100.0F, 320.0F, 61));
	CHECK(only(all, Kind::Wheel));
	CHECK(sum(all, Kind::Wheel) == 640); /* 160 points * 4, as without the zoom */

	/* enlarged: the same drag moves the picture, and a small tremble does not zoom */
	g.setConfig(phone(true));
	all.clear();
	append(all, g.down(1, 100.0F, 100.0F, 1000));
	append(all, g.down(2, 200.0F, 100.0F, 1001));
	for (int i = 1; i <= 20; i++)
	{
		const auto d = static_cast<float>(i) * 5.0F;
		const float tremble = ((i % 2) == 0) ? 3.0F : -3.0F;
		append(all, g.motion(1, 100.0F, 100.0F + d, 1010 + i));
		append(all, g.motion(2, 200.0F + tremble, 100.0F + d, 1010 + i));
	}
	append(all, g.up(1, 100.0F, 200.0F, 1100));
	append(all, g.up(2, 203.0F, 200.0F, 1101));
	CHECK(only(all, Kind::View));
	CHECK(zoomed(all) == 1.0F);
	float moved = 0.0F;
	for (const auto& a : all)
		moved += a.y - a.fromY;
	CHECK(moved >= 85.0F); /* 100 less the slop */
	CHECK(moved <= 100.0F);

	/* a scroll that clearly becomes a pinch */
	g.setConfig(phone());
	all.clear();
	append(all, g.down(1, 100.0F, 100.0F, 2000));
	append(all, g.down(2, 200.0F, 100.0F, 2001));
	append(all, g.motion(1, 100.0F, 120.0F, 2010));
	append(all, g.motion(2, 200.0F, 120.0F, 2010));
	CHECK(only(all, Kind::Wheel));
	append(all, g.motion(1, 60.0F, 120.0F, 2020));
	append(all, g.motion(2, 240.0F, 120.0F, 2020));
	append(all, g.motion(1, 10.0F, 120.0F, 2030));
	append(all, g.motion(2, 290.0F, 120.0F, 2030));
	CHECK(zoomed(all) > 1.5F);
	append(all, g.up(1, 10.0F, 120.0F, 2040));
	append(all, g.up(2, 290.0F, 120.0F, 2041));
	CHECK(count(all, Kind::LeftDown) == 0);
	CHECK(count(all, Kind::RightClick) == 0);
	return 0;
}

static int checkPhoneFingers()
{
	/* the first finger already slides when the second lands: no button is pressed */
	Gestures g(phone());
	std::vector<Action> all;
	append(all, g.down(1, 100.0F, 100.0F, 0));
	append(all, g.motion(1, 88.0F, 100.0F, 16));
	append(all, g.motion(1, 84.0F, 100.0F, 32));
	append(all, g.down(2, 200.0F, 100.0F, 40));
	append(all, g.motion(1, 60.0F, 100.0F, 50));
	append(all, g.motion(2, 240.0F, 100.0F, 50));
	append(all, g.motion(1, 40.0F, 100.0F, 60));
	append(all, g.motion(2, 260.0F, 100.0F, 60));
	append(all, g.up(1, 40.0F, 100.0F, 70));
	CHECK(only(all, Kind::View));

	/* that finger stays away, the other never left: back down, it zooms on */
	append(all, g.down(3, 40.0F, 100.0F, 300));
	append(all, g.motion(3, 20.0F, 100.0F, 310));
	append(all, g.motion(2, 280.0F, 100.0F, 310));
	const float before = zoomed(all);
	append(all, g.motion(3, 0.0F, 100.0F, 320));
	append(all, g.motion(2, 300.0F, 100.0F, 320));
	CHECK(zoomed(all) > before);
	append(all, g.up(3, 0.0F, 100.0F, 330));
	append(all, g.up(2, 300.0F, 100.0F, 331));
	CHECK(only(all, Kind::View));
	CHECK(g.idle());

	/* one finger alone drags as ever, a moment later, from where it went down */
	all.clear();
	append(all, g.down(1, 100.0F, 100.0F, 1000));
	append(all, g.motion(1, 130.0F, 100.0F, 1020));
	CHECK(all.empty());
	append(all, g.motion(1, 150.0F, 100.0F, 1090));
	append(all, g.up(1, 160.0F, 100.0F, 1200));
	CHECK(all == (std::vector<Action>{
	                 act(Kind::Move, 100.0F, 100.0F), act(Kind::LeftDown, 100.0F, 100.0F),
	                 act(Kind::Move, 150.0F, 100.0F), act(Kind::Move, 160.0F, 100.0F),
	                 act(Kind::LeftUp, 160.0F, 100.0F) }));
	/* and a flick that is over before that is not lost, nor taken for a tap */
	all.clear();
	append(all, g.down(1, 100.0F, 100.0F, 2000));
	append(all, g.motion(1, 140.0F, 100.0F, 2020));
	append(all, g.up(1, 150.0F, 100.0F, 2040));
	CHECK(all == (std::vector<Action>{
	                 act(Kind::Move, 100.0F, 100.0F), act(Kind::LeftDown, 100.0F, 100.0F),
	                 act(Kind::Move, 150.0F, 100.0F), act(Kind::LeftUp, 150.0F, 100.0F) }));

	/* a two-finger tap is a right click still, three fingers the keyboard, enlarged or not */
	for (const bool enlarged : { false, true })
	{
		Gestures t(phone(enlarged));
		all.clear();
		append(all, t.down(1, 100.0F, 100.0F, 0));
		append(all, t.down(2, 200.0F, 100.0F, 20));
		append(all, t.motion(2, 203.0F, 102.0F, 60));
		append(all, t.up(1, 101.0F, 100.0F, 150));
		append(all, t.up(2, 203.0F, 102.0F, 160));
		CHECK(all == (std::vector<Action>{ act(Kind::Move, 100.0F, 100.0F),
		                                   act(Kind::RightClick, 100.0F, 100.0F) }));
		all.clear();
		append(all, t.down(1, 100.0F, 100.0F, 1000));
		append(all, t.down(2, 150.0F, 100.0F, 1010));
		append(all, t.down(3, 200.0F, 100.0F, 1020));
		append(all, t.up(1, 100.0F, 100.0F, 1200));
		append(all, t.up(2, 150.0F, 100.0F, 1210));
		append(all, t.up(3, 200.0F, 100.0F, 1220));
		CHECK(all == (std::vector<Action>{ act(Kind::Keyboard) }));
	}
	return 0;
}

/* Pointer mode: one finger is a laptop's touchpad */
static int checkPointer()
{
	Config c = phone();
	c.pointer = true;
	c.pixelsPerPoint = 3.0F;
	const auto down = act(Kind::LeftDown);
	const auto up = act(Kind::LeftUp);

	/* sliding moves the pointer and presses nothing, from the slop on without a jump */
	{
		Gestures g(c);
		std::vector<Action> all;
		append(all, g.down(1, 300.0F, 300.0F, 0));
		for (uint64_t i = 1; i <= 20; i++)
			append(all, g.motion(1, 300.0F + (6.0F * static_cast<float>(i)), 300.0F, i * 16));
		append(all, g.up(1, 420.0F, 300.0F, 336));
		CHECK(only(all, Kind::Slide));
		CHECK(!g.deadline());
		float x = 0.0F;
		for (const auto& a : all)
		{
			CHECK(a.y == 0.0F);
			x += a.x;
		}
		CHECK((x > 80.0F) && (x < 130.0F));
	}
	/* a fast finger takes the pointer further than a slow one */
	{
		const auto way = [&c](uint64_t ms)
		{
			Gestures g(c);
			std::vector<Action> all;
			append(all, g.down(1, 0.0F, 0.0F, 0));
			for (uint64_t i = 1; i <= 10; i++)
				append(all, g.motion(1, 30.0F * static_cast<float>(i), 0.0F, i * ms));
			float x = 0.0F;
			for (const auto& a : all)
				x += a.x;
			return x;
		};
		CHECK(way(5) > (1.5F * way(100)));
	}
	/* a tap presses at once and lets go when its time is over */
	{
		Gestures g(c);
		CHECK(g.down(1, 50.0F, 50.0F, 0).empty());
		CHECK(g.up(1, 51.0F, 50.0F, 80) == (std::vector<Action>{ down }));
		CHECK(g.deadline() && (*g.deadline() == (80 + c.tapHoldMs)));
		CHECK(g.tick(100).empty());
		CHECK(g.tick(80 + c.tapHoldMs) == (std::vector<Action>{ up }));
		CHECK(!g.deadline());
		CHECK(g.tick(5000).empty());
	}
	/* two taps: a double click */
	{
		Gestures g(c);
		std::vector<Action> all;
		append(all, g.down(1, 50.0F, 50.0F, 0));
		append(all, g.up(1, 50.0F, 50.0F, 60));
		append(all, g.down(2, 52.0F, 50.0F, 160));
		append(all, g.up(2, 52.0F, 50.0F, 220));
		append(all, g.tick(1000));
		CHECK(all == (std::vector<Action>{ down, up, down, up }));
	}
	/* a tap, then the finger is back and slides: a drag, with one press and nothing let go
	 * before the finger lifts, however long it rests */
	{
		Gestures g(c);
		std::vector<Action> all;
		append(all, g.down(1, 50.0F, 50.0F, 0));
		append(all, g.up(1, 50.0F, 50.0F, 60));
		append(all, g.down(2, 52.0F, 50.0F, 200));
		CHECK(!g.deadline());
		append(all, g.tick(900));
		for (uint64_t i = 1; i <= 10; i++)
			append(all, g.motion(2, 52.0F + (9.0F * static_cast<float>(i)), 50.0F, 900 + (i * 16)));
		CHECK((count(all, Kind::LeftDown) == 1) && (count(all, Kind::LeftUp) == 0));
		CHECK(all.front() == down);
		/* another finger does not end it */
		append(all, g.down(3, 400.0F, 400.0F, 1100));
		append(all, g.up(3, 400.0F, 400.0F, 1150));
		CHECK(count(all, Kind::LeftUp) == 0);
		append(all, g.up(2, 142.0F, 50.0F, 1200));
		CHECK((count(all, Kind::LeftDown) == 1) && (count(all, Kind::LeftUp) == 1));
		CHECK(all.back() == up);
		CHECK(count(all, Kind::Slide) >= 8);
	}
	/* the timer comes late: the old click ends before the new touch counts */
	{
		Gestures g(c);
		std::ignore = g.down(1, 50.0F, 50.0F, 0);
		std::ignore = g.up(1, 50.0F, 50.0F, 60);
		CHECK(g.down(1, 50.0F, 50.0F, 900) == (std::vector<Action>{ up }));
		CHECK(g.motion(1, 90.0F, 50.0F, 950).empty()); /* the slop: it starts to slide */
		CHECK(only(g.motion(1, 120.0F, 50.0F, 966), Kind::Slide));
	}
	/* held still: a right click at the pointer; two fingers tapped too, also right after a tap */
	{
		Gestures g(c);
		CHECK(g.down(1, 50.0F, 50.0F, 0).empty());
		CHECK(g.up(1, 50.0F, 50.0F, 700) == (std::vector<Action>{ act(Kind::RightClick) }));
		std::ignore = g.down(1, 50.0F, 50.0F, 2000);
		CHECK(g.up(1, 50.0F, 50.0F, 2050) == (std::vector<Action>{ down }));
		std::vector<Action> all;
		append(all, g.down(1, 50.0F, 50.0F, 2100));
		append(all, g.down(2, 150.0F, 50.0F, 2110));
		append(all, g.up(1, 50.0F, 50.0F, 2180));
		append(all, g.up(2, 150.0F, 50.0F, 2190));
		CHECK(count(all, Kind::RightClick) == 1);
		CHECK((count(all, Kind::LeftUp) == 1) && (count(all, Kind::LeftDown) == 0));
		CHECK(all.front() == up);
	}
	/* a second finger while the first slides: they scroll, nothing is pressed */
	{
		Gestures g(c);
		std::vector<Action> all;
		append(all, g.down(1, 300.0F, 300.0F, 0));
		append(all, g.motion(1, 320.0F, 300.0F, 30));
		append(all, g.down(2, 420.0F, 300.0F, 60));
		for (uint64_t i = 1; i <= 10; i++)
		{
			const float y = 300.0F + (15.0F * static_cast<float>(i));
			append(all, g.motion(1, 320.0F, y, 60 + (i * 16)));
			append(all, g.motion(2, 420.0F, y, 60 + (i * 16)));
		}
		append(all, g.up(1, 320.0F, 450.0F, 300));
		append(all, g.up(2, 420.0F, 450.0F, 310));
		CHECK(sum(all, Kind::Wheel) > 0);
		CHECK((count(all, Kind::LeftDown) == 0) && (count(all, Kind::RightClick) == 0));
	}
	/* the system takes the finger in a drag, or after a tap: the button is let go */
	{
		Gestures g(c);
		std::ignore = g.down(1, 50.0F, 50.0F, 0);
		std::ignore = g.up(1, 50.0F, 50.0F, 60);
		CHECK(g.cancel() == (std::vector<Action>{ up }));
		CHECK(g.cancel().empty() && !g.deadline());
	}
	return 0;
}

int TestSDLTouchGestures(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if (checkTapAndPress() != 0)
		return -1;
	if (checkDrag() != 0)
		return -1;
	if (checkTwoFingers() != 0)
		return -1;
	if (checkThreeFingers() != 0)
		return -1;
	if (checkScale() != 0)
		return -1;
	if (checkPinch() != 0)
		return -1;
	if (checkPinchOrScroll() != 0)
		return -1;
	if (checkPhoneFingers() != 0)
		return -1;
	if (checkPointer() != 0)
		return -1;
	return 0;
}
