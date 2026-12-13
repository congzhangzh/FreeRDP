#include <cstdio>
#include <vector>

#include "../../SDL3/sdl_touch_gestures.hpp"

using sdl::touch::Action;
using sdl::touch::Config;
using sdl::touch::Gestures;
using Kind = sdl::touch::Action::Kind;

#define CHECK(cond)                                                       \
	do                                                                    \
	{                                                                     \
		if (!(cond))                                                      \
		{                                                                 \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                    \
		}                                                                 \
	} while (0)

static Action act(Kind kind, int32_t x = 0, int32_t y = 0, int32_t delta = 0)
{
	return Action{ kind, x, y, delta };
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
	/* a session shown at half its size: a finger's 10 points are 20 of its pixels */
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
	return 0;
}
