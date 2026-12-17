/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the enlarged picture of a small screen (two-finger zoom)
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

#include "sdl_view_zoom.hpp"

#include <algorithm>
#include <cmath>

namespace sdl::view
{
	/* less than that over the whole picture is the whole picture */
	static constexpr double wholeSlack = 1.001;

	bool Size::operator==(const Size& other) const
	{
		return (width == other.width) && (height == other.height);
	}

	bool Part::operator==(const Part& other) const
	{
		return (x == other.x) && (y == other.y) && (size == other.size);
	}

	sdl::hidpi::Fit ofPart(const sdl::hidpi::Fit& fit, const Part& part)
	{
		auto f = fit;
		f.offsetX -= static_cast<float>(part.x) * fit.scaleX;
		f.offsetY -= static_cast<float>(part.y) * fit.scaleY;
		return f;
	}

	Part shownAt(const sdl::hidpi::Fit& fit, const Part& part, Size window)
	{
		/* each edge rounded and kept in the window */
		const auto edge = [](double at, int32_t size)
		{ return std::clamp(static_cast<int32_t>(std::lround(at)), 0, std::max(size, 0)); };
		const double scaleX = fit.scaleX;
		const double scaleY = fit.scaleY;
		const auto left = edge((part.x * scaleX) + fit.offsetX, window.width);
		const auto top = edge((part.y * scaleY) + fit.offsetY, window.height);
		const auto right =
		    edge(((1.0 * part.x + part.size.width) * scaleX) + fit.offsetX, window.width);
		const auto bottom =
		    edge(((1.0 * part.y + part.size.height) * scaleY) + fit.offsetY, window.height);
		return { left, top, { right - left, bottom - top } };
	}

	Point inPart(const Part& part, Point p)
	{
		const auto keep = [](float at, int32_t from, int32_t size)
		{
			const auto first = static_cast<float>(from);
			return std::clamp(at, first, first + static_cast<float>(std::max(size, 1) - 1));
		};
		return { keep(p.x, part.x, part.size.width), keep(p.y, part.y, part.size.height) };
	}

	Point toSession(const sdl::hidpi::Fit& fit, Point p)
	{
		return Point{ (p.x - fit.offsetX) / fit.scaleX, (p.y - fit.offsetY) / fit.scaleY };
	}

	Point toWindow(const sdl::hidpi::Fit& fit, Point p)
	{
		return Point{ (p.x * fit.scaleX) + fit.offsetX, (p.y * fit.scaleY) + fit.offsetY };
	}

	static bool usable(const sdl::hidpi::Fit& whole, Size session, Size window)
	{
		return (whole.scaleX > 0.0F) && (whole.scaleY > 0.0F) && (session.width > 0) &&
		       (session.height > 0) && (window.width > 0) && (window.height > 0);
	}

	/* the picture's start on one axis: centred when it is smaller than the window, else it covers
	 * the window from edge to edge */
	static double inside(double start, double picture, double window)
	{
		if (picture <= window)
			return (window - picture) / 2.0;
		return std::clamp(start, window - picture, 0.0);
	}

	Cursor cursorIn(const std::function<Point(Point)>& toWindow, Point spot, Point size)
	{
		const auto origin = toWindow({});
		const auto s = toWindow(spot);
		const auto corner = toWindow(size);
		return { { s.x - origin.x, s.y - origin.y }, { corner.x - origin.x, corner.y - origin.y } };
	}

	sdl::hidpi::Fit lifted(sdl::hidpi::Fit fit, Size session, Size window, float strip)
	{
		if (!(strip > 0.0F))
			return fit;
		const float bottom = fit.offsetY + (static_cast<float>(session.height) * fit.scaleY);
		const float over = bottom - (static_cast<float>(window.height) - strip);
		fit.offsetY -= std::round(std::clamp(over, 0.0F, strip));
		return fit;
	}

	float coveredBy(const Keyboard& keyboard, float width, float height, float row)
	{
		/* a key is about 40 points high, the lowest keyboard has four rows of them */
		constexpr float leastKeys = 100.0F;
		constexpr float slack = 1.0F;
		if ((width <= 0.0F) || (height <= 0.0F))
			return 0.0F;
		/* docked: from side to side (an iPhone on its side has bars beside it), down to the edge */
		if ((keyboard.right - keyboard.left) < (width * 0.75F))
			return 0.0F;
		if ((keyboard.bottom + slack) < height)
			return 0.0F;
		const float covers = std::clamp(height - keyboard.top, 0.0F, height);
		return ((covers - row) < leastKeys) ? 0.0F : covers;
	}

	void Zoom::reset()
	{
		_on = false;
		_before.reset();
	}

	double Zoom::highest(double y, double picture, Size window) const
	{
		if (!(_covered > 0.0))
			return 0.0;
		return std::max(0.0, y + picture - (window.height - _covered));
	}

	double Zoom::up(const Place& p, Size session, Size window) const
	{
		return std::min(_lift, highest(p.y, session.height * p.scaleY, window));
	}

	bool Zoom::keyboard() const
	{
		return _covered > 0.0;
	}

	bool Zoom::covered(const sdl::hidpi::Fit& whole, Size session, Size window) const
	{
		if (!usable(whole, session, window))
			return false;
		const auto p = place(whole, session, window);
		/* whole pixels are drawn: less than one is nothing */
		return highest(p.y, session.height * p.scaleY, window) >= 1.0;
	}

	bool Zoom::cover(const sdl::hidpi::Fit& whole, Size session, Size window, float pixels,
	                 std::optional<Point> place, float margin)
	{
		const auto before = apply(whole, session, window);
		const double most = std::max(window.height, 0);
		const double covers =
		    std::isfinite(pixels) ? std::clamp(static_cast<double>(pixels), 0.0, most) : 0.0;
		if (covers > 0.0)
		{
			if (!(_covered > 0.0))
			{
				_lift = 0.0;
				_before = View{ _on, _scale, _centerX, _centerY, _session };
			}
			_covered = covers;
			if (place)
				follow(whole, session, window, *place, margin);
		}
		else
		{
			_covered = 0.0;
			_lift = 0.0;
			if (_before)
			{
				_on = _before->on;
				_scale = _before->scale;
				_centerX = _before->centerX;
				_centerY = _before->centerY;
				_session = _before->session;
			}
			_before.reset();
		}
		const auto now = apply(whole, session, window);
		return (now.scaleX != before.scaleX) || (now.scaleY != before.scaleY) ||
		       (now.offsetX != before.offsetX) || (now.offsetY != before.offsetY);
	}

	bool Zoom::enlarged(const sdl::hidpi::Fit& whole, Size session) const
	{
		return _on && (session == _session) &&
		       (_scale > static_cast<double>(whole.scaleX) * wholeSlack);
	}

	Zoom::Place Zoom::place(const sdl::hidpi::Fit& whole, Size session, Size window) const
	{
		Place p;
		p.scaleX = whole.scaleX;
		p.scaleY = whole.scaleY;
		p.x = whole.offsetX;
		p.y = whole.offsetY;
		if (!usable(whole, session, window) || !enlarged(whole, session))
			return p;
		const double zoom = _scale / p.scaleX;
		p.scaleX *= zoom;
		p.scaleY *= zoom;
		p.x = inside((window.width / 2.0) - (_centerX * p.scaleX), session.width * p.scaleX,
		             window.width);
		p.y = inside((window.height / 2.0) - (_centerY * p.scaleY), session.height * p.scaleY,
		             window.height);
		return p;
	}

	sdl::hidpi::Fit Zoom::apply(const sdl::hidpi::Fit& whole, Size session, Size window) const
	{
		if (!usable(whole, session, window))
			return whole;
		const auto p = place(whole, session, window);
		const double lift = up(p, session, window);
		if (!enlarged(whole, session))
		{
			auto f = whole;
			f.offsetY -= static_cast<float>(std::round(lift));
			return f;
		}
		sdl::hidpi::Fit f;
		f.scaleX = static_cast<float>(p.scaleX);
		f.scaleY = static_cast<float>(p.scaleY);
		f.offsetX = static_cast<float>(std::round(p.x));
		f.offsetY = static_cast<float>(std::round(p.y - lift));
		return f;
	}

	/* the place with its start at x, y as far as the edges allow; the whole picture's is the fit's
	 * own, rounded: a rest of half a pixel would add up with every move */
	Zoom::Place Zoom::at(const sdl::hidpi::Fit& whole, Size session, Size window, double scale,
	                     double x, double y)
	{
		Place p;
		p.scaleX = scale;
		p.scaleY = scale * static_cast<double>(whole.scaleY) / static_cast<double>(whole.scaleX);
		const bool larger = scale > static_cast<double>(whole.scaleX) * wholeSlack;
		p.x = larger ? inside(x, session.width * p.scaleX, window.width) : whole.offsetX;
		p.y = larger ? inside(y, session.height * p.scaleY, window.height) : whole.offsetY;
		return p;
	}

	/* the picture's new place and how far it is up from there; what was one of the user's is now
	 * all in the place, what the keyboard did alone is in the lift */
	bool Zoom::put(const sdl::hidpi::Fit& whole, Size session, Size window, const Place& p,
	               double lift)
	{
		const auto old = place(whole, session, window);
		const double oldLift = up(old, session, window);
		const bool was = enlarged(whole, session);
		_on = true;
		_session = session;
		_scale = p.scaleX;
		_centerX = ((window.width / 2.0) - p.x) / p.scaleX;
		_centerY = ((window.height / 2.0) - p.y) / p.scaleY;
		_lift = lift;
		/* the place is kept by its middle: working it out again leaves a rest far under a pixel */
		const auto differs = [](double a, double b, double least)
		{ return std::fabs(a - b) > least; };
		const bool lifted = differs(lift, oldLift, 1e-3);
		if (!enlarged(whole, session))
		{
			_on = false;
			return was || lifted;
		}
		return !was || lifted || differs(p.scaleX, old.scaleX, p.scaleX * 1e-6) ||
		       differs(p.x, old.x, 1e-3) || differs(p.y, old.y, 1e-3);
	}

	bool Zoom::move(const sdl::hidpi::Fit& whole, Size session, Size window, Point from, Point to,
	                float factor)
	{
		if (!usable(whole, session, window) || !std::isfinite(factor) || !(factor > 0.0F))
			return false;
		const auto old = place(whole, session, window);
		const double least = whole.scaleX;
		const double most = std::max(least * maxZoom, maxPixels);
		const double scale = std::clamp(old.scaleX * static_cast<double>(factor), least, most);
		const double scaleY = scale * static_cast<double>(whole.scaleY) / least;

		/* the session's pixel under the fingers goes where they went */
		const double shown = old.y - up(old, session, window);
		const double sx = (static_cast<double>(from.x) - old.x) / old.scaleX;
		const double sy = (static_cast<double>(from.y) - shown) / old.scaleY;
		const double top = static_cast<double>(to.y) - (sy * scaleY);
		const auto p =
		    at(whole, session, window, scale, static_cast<double>(to.x) - (sx * scale), top);

		/* where the window's own edges stop it, it goes on above the keyboard */
		const double lift =
		    std::clamp(p.y - top, 0.0, highest(p.y, session.height * p.scaleY, window));
		const bool changed = put(whole, session, window, p, lift);
		if (changed)
			_before.reset();
		return changed;
	}

	bool Zoom::follow(const sdl::hidpi::Fit& whole, Size session, Size window, Point p,
	                  float margin)
	{
		if (!usable(whole, session, window) ||
		    (!enlarged(whole, session) && !covered(whole, session, window)))
			return false;
		const auto shown = toWindow(apply(whole, session, window), p);
		const auto into = [margin](float v, double size)
		{
			const auto end = static_cast<float>(size);
			const float m = std::min(margin, end / 4.0F);
			const float to = std::clamp(v, m, end - m);
			/* the shown place is rounded to whole pixels: a rest under one is not a move */
			return (std::fabs(to - v) <= 1.0F) ? v : to;
		};
		const double byX = into(shown.x, window.width) - shown.x;
		const double byY = into(shown.y, window.height - _covered) - shown.y;
		if ((byX == 0.0) && (byY == 0.0))
			return false;

		/* above a keyboard the lift does what it can: it is gone with the keyboard */
		const auto old = place(whole, session, window);
		const double was = up(old, session, window);
		const double lift =
		    std::clamp(was - byY, 0.0, highest(old.y, session.height * old.scaleY, window));
		return put(whole, session, window,
		           at(whole, session, window, old.scaleX, old.x + byX, old.y + byY - (was - lift)),
		           lift);
	}

	bool Zoom::edge(const sdl::hidpi::Fit& whole, Size session, Size window, Point was, Point now,
	                float band)
	{
		if (!usable(whole, session, window) || !(band > 0.0F) ||
		    (!enlarged(whole, session) && !covered(whole, session, window)))
			return false;
		const auto p = place(whole, session, window);
		/* what is beyond the edge comes in by the part of the rest of the band it went */
		const auto part = [band](float from, float to)
		{
			const float a = std::clamp(from, 0.0F, band);
			const float b = std::clamp(to, 0.0F, band);
			if (b <= 0.0F)
				return 0.0F;
			if (b >= band)
				return 1.0F;
			return (b > a) ? ((b - a) / (band - a)) : 0.0F;
		};
		const auto shift =
		    [&part, band](double at, double length, double size, float from, float to)
		{
			const auto end = static_cast<float>(size);
			const double before = std::max(0.0, -at);
			const double after = std::max(0.0, at + length - size);
			return static_cast<float>(
			    (before * static_cast<double>(part(band - from, band - to))) -
			    (after * static_cast<double>(part(from - (end - band), to - (end - band)))));
		};
		const Point by{ shift(p.x, session.width * p.scaleX, window.width, was.x, now.x),
			            shift(p.y - up(p, session, window), session.height * p.scaleY,
			                  window.height - _covered, was.y, now.y) };
		if ((by.x == 0.0F) && (by.y == 0.0F))
			return false;
		return move(whole, session, window, now, { now.x + by.x, now.y + by.y }, 1.0F);
	}
} // namespace sdl::view
