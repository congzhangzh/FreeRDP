#include <algorithm>
#include <cmath>
#include <cstdio>
#include <tuple>
#include <vector>

#include "../../SDL3/sdl_hidpi.hpp"
#include "../../SDL3/sdl_touch_gestures.hpp"
#include "../../SDL3/sdl_view_zoom.hpp"

using sdl::hidpi::Fit;
using sdl::view::Point;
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

/* an iPhone 16 Pro's screen, as the app has it */
static constexpr Size landscape{ 2622, 1206 };
static constexpr Size portrait{ 1206, 2622 };

static Fit whole(Size session, Size window)
{
	return sdl::hidpi::fit(session.width, session.height, window.width, window.height, true);
}

static bool near(float a, float b, float within)
{
	return std::fabs(a - b) <= within;
}

static bool same(const Fit& a, const Fit& b)
{
	return (a.scaleX == b.scaleX) && (a.scaleY == b.scaleY) && (a.offsetX == b.offsetX) &&
	       (a.offsetY == b.offsetY);
}

/* no gap at an edge the picture can fill, centred on the axis it cannot, on whole pixels */
static bool placed(const Fit& f, Size session, Size window)
{
	const auto axis = [](float offset, float picture, float size)
	{
		if (offset != std::round(offset))
			return false;
		if (picture <= size)
			return near(offset, (size - picture) / 2.0F, 1.0F);
		return (offset <= 0.0F) && (offset + picture >= size - 1.0F);
	};
	return axis(f.offsetX, static_cast<float>(session.width) * f.scaleX,
	            static_cast<float>(window.width)) &&
	       axis(f.offsetY, static_cast<float>(session.height) * f.scaleY,
	            static_cast<float>(window.height));
}

static int checkPinch(Size session, Size window)
{
	const auto base = whole(session, window);
	Zoom zoom;
	CHECK(!zoom.enlarged(base, session));
	CHECK(same(zoom.apply(base, session, window), base));

	/* around the fingers: the session's pixel between them stays there at every step */
	const Point fingers{ static_cast<float>(window.width) * 0.5F,
		                 static_cast<float>(window.height) * 0.5F };
	const auto under = sdl::view::toSession(base, fingers);
	for (int i = 0; i < 20; i++)
	{
		CHECK(zoom.move(base, session, window, fingers, fingers, 1.05F));
		const auto f = zoom.apply(base, session, window);
		CHECK(placed(f, session, window));
		CHECK(near(f.scaleX / base.scaleX, std::pow(1.05F, static_cast<float>(i + 1)), 0.001F));
		CHECK(f.scaleX == f.scaleY);
		const auto now = sdl::view::toSession(f, fingers);
		/* half a window pixel of rounding, here and in the whole picture's fit: no drift */
		CHECK(near(now.x, under.x, (0.6F / f.scaleX) + (0.6F / base.scaleX)));
		CHECK(near(now.y, under.y, (0.6F / f.scaleY) + (0.6F / base.scaleY)));
	}
	CHECK(zoom.enlarged(base, session));

	/* it ends somewhere, and a pinch out at the end changes nothing */
	for (int i = 0; i < 50; i++)
		(void)zoom.move(base, session, window, fingers, fingers, 1.2F);
	const auto most = zoom.apply(base, session, window);
	CHECK(most.scaleX >= base.scaleX * 4.99F);
	CHECK(most.scaleX >= 3.99F);
	CHECK(!zoom.move(base, session, window, fingers, fingers, 1.2F));

	/* pinched in it stops at the whole picture, exactly the fit of before */
	for (int i = 0; i < 60; i++)
		(void)zoom.move(base, session, window, fingers, fingers, 0.9F);
	CHECK(!zoom.enlarged(base, session));
	CHECK(same(zoom.apply(base, session, window), base));
	CHECK(!zoom.move(base, session, window, fingers, fingers, 0.9F));
	return 0;
}

static int checkMove(Size session, Size window)
{
	const auto base = whole(session, window);
	const Point from{ 300.0F, 300.0F };

	/* the whole picture does not move */
	Zoom zoom;
	CHECK(!zoom.move(base, session, window, from, { 500.0F, 400.0F }, 1.0F));
	CHECK(same(zoom.apply(base, session, window), base));

	const Point middle{ static_cast<float>(window.width) / 2.0F,
		                static_cast<float>(window.height) / 2.0F };
	CHECK(zoom.move(base, session, window, middle, middle, 4.0F));
	const auto before = zoom.apply(base, session, window);
	CHECK(zoom.move(base, session, window, from, { 350.0F, 300.0F }, 1.0F));
	const auto after = zoom.apply(base, session, window);
	CHECK(after.offsetX == before.offsetX + 50.0F);
	CHECK(after.offsetY == before.offsetY);
	CHECK(after.scaleX == before.scaleX);

	/* far to the right: its left edge stops at the window's, then turning back moves at once */
	for (int i = 0; i < 20; i++)
		(void)zoom.move(base, session, window, from, { 1300.0F, 300.0F }, 1.0F);
	auto f = zoom.apply(base, session, window);
	CHECK(placed(f, session, window));
	CHECK(f.offsetX == 0.0F);
	CHECK(zoom.move(base, session, window, from, { 290.0F, 300.0F }, 1.0F));
	CHECK(zoom.apply(base, session, window).offsetX == -10.0F);
	/* and to the other corner */
	for (int i = 0; i < 40; i++)
		(void)zoom.move(base, session, window, from, { -700.0F, -700.0F }, 1.0F);
	f = zoom.apply(base, session, window);
	CHECK(placed(f, session, window));
	const auto last = sdl::view::toSession(
	    f, { static_cast<float>(window.width), static_cast<float>(window.height) / 2.0F });
	CHECK(near(last.x, static_cast<float>(session.width), 1.0F));

	zoom.reset();
	CHECK(same(zoom.apply(base, session, window), base));
	return 0;
}

static int checkTurn()
{
	const Size session{ 5120, 1600 };
	const auto wide = whole(session, landscape);
	const auto tall = whole(session, portrait);
	const Point at{ 800.0F, 500.0F };
	Zoom zoom;
	CHECK(zoom.move(wide, session, landscape, at, at, 3.0F));
	const auto was = zoom.apply(wide, session, landscape);
	const auto middle = sdl::view::toSession(was, { 1311.0F, 603.0F });

	/* turned: the text as large as before, the same place in the middle */
	const auto now = zoom.apply(tall, session, portrait);
	CHECK(placed(now, session, portrait));
	CHECK(near(now.scaleX, was.scaleX, 0.0001F));
	const auto still = sdl::view::toSession(now, { 603.0F, 1311.0F });
	CHECK(near(still.x, middle.x, 1.0F));
	/* and back */
	CHECK(same(zoom.apply(wide, session, landscape), was));

	/* a little larger in portrait is less than the whole in landscape: the whole, no gap */
	Zoom small;
	const Point centre{ 603.0F, 1311.0F };
	CHECK(small.move(tall, session, portrait, centre, centre, 1.5F));
	CHECK(small.enlarged(tall, session));
	CHECK(!small.enlarged(wide, session));
	CHECK(same(small.apply(wide, session, landscape), wide));

	/* the server's desktop has another size: the whole of it */
	const Size other{ 1920, 1080 };
	const auto fresh = whole(other, landscape);
	CHECK(same(zoom.apply(fresh, other, landscape), fresh));
	return 0;
}

/* The way of the app: fingers in the window's pixels, the gestures, the zoom, the drawn fit, and a
 * tap back to the session. Every target is tapped where it is drawn. */
static int checkTaps(Size session, Size window)
{
	const auto base = whole(session, window);
	Zoom zoom;
	sdl::touch::Gestures gestures;
	uint64_t now = 0;
	const auto config = [&]
	{
		sdl::touch::Config c;
		c.pixelsPerPoint = 3.0F;
		c.zoom = true;
		c.enlarged = zoom.enlarged(base, session);
		gestures.setConfig(c);
	};
	const auto run = [&](const std::vector<sdl::touch::Action>& actions)
	{
		for (const auto& a : actions)
		{
			if (a.kind == sdl::touch::Action::Kind::View)
				(void)zoom.move(base, session, window, { a.fromX, a.fromY }, { a.x, a.y },
				                a.factor);
		}
	};
	size_t tapped = 0;
	float largest = 0.0F;
	for (int round = 0; round < 8; round++)
	{
		const auto f = zoom.apply(base, session, window);
		largest = std::max(largest, f.scaleX);
		CHECK(placed(f, session, window));
		/* the middle of session pixels all over what is on the screen now, its corners too */
		for (int k = 0; k < 25; k++)
		{
			const auto at = sdl::view::toSession(
			    f, { static_cast<float>(window.width - 1) * static_cast<float>(k % 5) / 4.0F,
			         static_cast<float>(window.height - 1) * static_cast<float>(k / 5) / 4.0F });
			const Point t{ std::floor(at.x) + 0.5F, std::floor(at.y) + 0.5F };
			const auto p = sdl::view::toWindow(f, t);
			if ((t.x < 0.0F) || (t.y < 0.0F) || (t.x > static_cast<float>(session.width)) ||
			    (t.y > static_cast<float>(session.height)))
				continue; /* the bars beside the whole picture */
			now += 1000;
			config();
			CHECK(gestures.down(1, p.x, p.y, now).empty());
			const auto tap = gestures.up(1, p.x, p.y, now + 50);
			CHECK(tap.size() == 3);
			CHECK(tap[1].kind == sdl::touch::Action::Kind::LeftDown);
			const auto hit = sdl::view::toSession(f, { tap[1].x, tap[1].y });
			CHECK(std::floor(hit.x) == std::floor(t.x));
			CHECK(std::floor(hit.y) == std::floor(t.y));
			tapped++;
		}
		/* a pinch of 60 points more, off the middle, the hand moving a little */
		now += 1000;
		config();
		run(gestures.down(1, 500.0F, 500.0F, now));
		run(gestures.down(2, 800.0F, 500.0F, now + 5));
		for (int i = 1; i <= 20; i++)
		{
			const auto d = static_cast<float>(i) * 4.5F;
			const auto t = now + 10 + static_cast<uint64_t>(i);
			config();
			run(gestures.motion(1, 500.0F - d, 500.0F + (d / 3.0F), t));
			config();
			run(gestures.motion(2, 800.0F + d, 500.0F + (d / 3.0F), t));
		}
		run(gestures.up(1, 410.0F, 530.0F, now + 100));
		run(gestures.up(2, 890.0F, 530.0F, now + 101));
		CHECK(gestures.idle());
	}
	CHECK(tapped >= 100);
	CHECK(largest > base.scaleX * 3.0F);
	return 0;
}

/* an enlarged picture goes where the pointer goes, as far as it must and no further */
static int checkFollow(const Size& session, const Size& window)
{
	const auto whole =
	    sdl::hidpi::fit(session.width, session.height, window.width, window.height, true);
	const auto w = static_cast<float>(window.width);
	const auto h = static_cast<float>(window.height);
	constexpr float margin = 120.0F;
	Zoom zoom;
	CHECK(!zoom.follow(whole, session, window, { 0.0F, 0.0F }, margin)); /* not enlarged */
	CHECK(zoom.move(whole, session, window, { w / 2, h / 2 }, { w / 2, h / 2 }, 4.0F));
	const auto before = zoom.apply(whole, session, window);
	const auto middle = sdl::view::toSession(before, { w / 2, h / 2 });
	CHECK(!zoom.follow(whole, session, window, middle, margin));
	for (int i = 0; i <= 40; i++)
	{
		const float k = static_cast<float>(i) / 40.0F;
		const Point p{ k * static_cast<float>(session.width - 1),
			           (1.0F - k) * static_cast<float>(session.height - 1) };
		std::ignore = zoom.follow(whole, session, window, p, margin);
		const auto f = zoom.apply(whole, session, window);
		CHECK(f.scaleX == before.scaleX);
		const auto at = sdl::view::toWindow(f, p);
		CHECK((at.x >= -1.0F) && (at.x <= (w + 1.0F)) && (at.y >= -1.0F) && (at.y <= (h + 1.0F)));
		CHECK(!zoom.follow(whole, session, window, p, margin));
	}
	return 0;
}

/* a mouse at an edge brings in what lies beyond, the picture's end with the edge; on the way back
 * the picture stays. Above an iPhone's home bar the last line is lifted over it. */
static int checkEdge(Size session, Size window)
{
	const auto whole =
	    sdl::hidpi::fit(session.width, session.height, window.width, window.height, true);
	const auto w = static_cast<float>(window.width);
	const auto h = static_cast<float>(window.height);
	constexpr float band = 180.0F;
	Zoom zoom;
	const Point middle{ w / 2, h / 2 };
	CHECK(!zoom.edge(whole, session, window, middle, { w, h }, band)); /* not enlarged */
	CHECK(zoom.move(whole, session, window, middle, middle, 5.0F));
	const auto start = zoom.apply(whole, session, window);
	CHECK(!zoom.edge(whole, session, window, middle, { band, h - band }, band));
	Point was = middle;
	for (float d = band - 10.0F; d >= 0.0F; d -= 10.0F)
	{
		const Point now{ w - d, h - d };
		CHECK(zoom.edge(whole, session, window, was, now, band));
		const auto f = zoom.apply(whole, session, window);
		CHECK((f.scaleX == start.scaleX) && (f.offsetX <= start.offsetX));
		was = now;
	}
	const auto end = zoom.apply(whole, session, window);
	const auto corner = sdl::view::toWindow(
	    end, { static_cast<float>(session.width), static_cast<float>(session.height) });
	/* an enlarged picture can still be smaller than the window one way */
	const bool wide = static_cast<float>(session.width) * end.scaleX >= w;
	const bool high = static_cast<float>(session.height) * end.scaleY >= h;
	CHECK(!wide || (std::fabs(corner.x - w) <= 1.0F));
	CHECK(!high || (std::fabs(corner.y - h) <= 1.0F));
	CHECK(!zoom.edge(whole, session, window, was, middle, band));
	CHECK(zoom.edge(whole, session, window, middle, { 0.0F, 0.0F }, band));
	const auto first = sdl::view::toWindow(zoom.apply(whole, session, window), { 0.0F, 0.0F });
	CHECK(!wide || (std::fabs(first.x) <= 1.0F));
	CHECK(!high || (std::fabs(first.y) <= 1.0F));

	constexpr float strip = 63.0F;
	const auto up = sdl::view::lifted(end, session, window, strip);
	const auto last = sdl::view::toWindow(up, { 0.0F, static_cast<float>(session.height) });
	CHECK(!high || (std::fabs(last.y - (h - strip)) <= 1.0F));
	CHECK(sdl::view::lifted(end, session, window, 0.0F).offsetY == end.offsetY);
	/* a picture that ends above the bar stays where it is */
	const auto bottom = whole.offsetY + (static_cast<float>(session.height) * whole.scaleY);
	if (bottom <= (h - strip))
		CHECK(sdl::view::lifted(whole, session, window, strip).offsetY == whole.offsetY);
	return 0;
}

int TestSDLViewZoom(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	/* a two-monitor desktop, a common one, the phone's own size, a tall one */
	const std::vector<Size> sessions{
		{ 5120, 1600 }, { 1920, 1080 }, { 2622, 1206 }, { 1600, 2560 }
	};
	for (const auto& session : sessions)
	{
		for (const auto& window : { landscape, portrait })
		{
			if (checkPinch(session, window) != 0)
				return -1;
			if (checkMove(session, window) != 0)
				return -1;
			if (checkTaps(session, window) != 0)
				return -1;
			if (checkFollow(session, window) != 0)
				return -1;
			if (checkEdge(session, window) != 0)
				return -1;
		}
	}
	return checkTurn();
}
