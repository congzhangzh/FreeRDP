/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the server's monitor layout, from a GFX Reset Graphics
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
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <freerdp/settings_types.h>

/* A server that sends Reset Graphics ([MS-RDPEGFX] 2.2.2.14) names its monitors in it. The PDU
 * arrives on the channel's (drdynvc) thread, the windows live on SDL's thread: the channel thread
 * copies the list into an Inbox and wakes SDL's thread with an event that carries no pointer, and
 * SDL's thread takes the newest copy. Nothing here calls SDL, so it is tested without a display. */
namespace sdl_server_layout
{
	/** The desktop and its monitors as the server sent them (inclusive right and bottom) */
	struct Layout
	{
		uint32_t width = 0;
		uint32_t height = 0;
		std::vector<MONITOR_DEF> monitors;
	};

	/** @return a copy of a Reset Graphics' desktop and monitors; none without a monitor array */
	[[nodiscard]] inline Layout copyOf(uint32_t width, uint32_t height, uint32_t count,
	                                   const MONITOR_DEF* monitors)
	{
		Layout layout;
		layout.width = width;
		layout.height = height;
		if (monitors)
			layout.monitors.assign(monitors, monitors + count);
		return layout;
	}

	/** One layout between two threads: the newest wins. A layout replaced before it was taken
	 * is freed by the replacement (value semantics); the event that woke the taker carries no
	 * pointer, so a late or extra event finds the inbox empty and does nothing. */
	class Inbox
	{
	  public:
		/** channel thread: keep @a layout in place of any not yet taken
		 * @return true if it replaced one (the older one is dropped) */
		bool post(Layout layout)
		{
			std::scoped_lock lock(_mux);
			const bool replaced = _pending.has_value();
			_pending = std::move(layout);
			_posted++;
			return replaced;
		}

		/** SDL's thread: the newest layout, once */
		[[nodiscard]] std::optional<Layout> take()
		{
			std::scoped_lock lock(_mux);
			auto layout = std::move(_pending);
			_pending.reset();
			return layout;
		}

		/** the session ended (the channel closed): drop what was not taken */
		void clear()
		{
			std::scoped_lock lock(_mux);
			_pending.reset();
		}

		/** @return how many layouts were posted since the start (for logs and tests) */
		[[nodiscard]] uint64_t posted() const
		{
			std::scoped_lock lock(_mux);
			return _posted;
		}

	  private:
		mutable std::mutex _mux;
		std::optional<Layout> _pending;
		uint64_t _posted = 0;
	};

	/** A rectangle in pixels, width and height exclusive */
	struct Rect
	{
		int32_t x = 0;
		int32_t y = 0;
		int32_t w = 0;
		int32_t h = 0;

		bool operator==(const Rect& o) const
		{
			return (x == o.x) && (y == o.y) && (w == o.w) && (h == o.h);
		}
		bool operator<(const Rect& o) const
		{
			return std::tie(x, y, w, h) < std::tie(o.x, o.y, o.w, o.h);
		}
	};

	/** @return a server monitor as a rectangle (its right and bottom are inclusive) */
	[[nodiscard]] inline Rect rectOf(const MONITOR_DEF& m)
	{
		return { m.left, m.top, m.right - m.left + 1, m.bottom - m.top + 1 };
	}

	/** @return the rectangles moved so that their common top left is 0,0, in one order: the
	 * same set of monitors gives the same list whatever origin and order it came in */
	[[nodiscard]] inline std::vector<Rect> normalized(std::vector<Rect> rects)
	{
		if (rects.empty())
			return rects;
		int32_t minX = rects.front().x;
		int32_t minY = rects.front().y;
		for (const auto& r : rects)
		{
			minX = std::min(minX, r.x);
			minY = std::min(minY, r.y);
		}
		for (auto& r : rects)
		{
			r.x -= minX;
			r.y -= minY;
		}
		std::sort(rects.begin(), rects.end());
		return rects;
	}

	/** @return true if the server's monitors are the layout the client sent: the same
	 * rectangles, in any order, with any origin (a server may put its primary first, or move
	 * the top left to 0,0). The primary flag is not compared: it places no window. */
	[[nodiscard]] inline bool sameLayout(const std::vector<MONITOR_DEF>& server,
	                                     const std::vector<Rect>& sent)
	{
		std::vector<Rect> rects;
		rects.reserve(server.size());
		for (const auto& m : server)
			rects.push_back(rectOf(m));
		return normalized(std::move(rects)) == normalized(sent);
	}

	/** A client screen a window can go to */
	struct Display
	{
		uint32_t id = 0; /* SDL_DisplayID */
		Rect bounds;     /* in the client's desktop, pixels */
		bool primary = false;
	};

	/** One window of a plan that follows the server */
	struct Window
	{
		size_t monitor = 0;   /* its index in the server's list */
		uint32_t display = 0; /* SDL_DisplayID */
		Rect source;          /* the part of the session it shows, session pixels */
		Rect target;          /* where that part is drawn, window pixels (letterboxed) */
		float scale = 1.0f;   /* window pixels per session pixel, the same both ways */
	};

	struct Plan
	{
		/** false: the windows stay as the client's own screens make them (as before) */
		bool follow = false;
		/** why, for the log */
		std::string reason;
		/** the server sent a list the client can't follow: log the reason as a warning */
		bool warn = false;
		std::vector<Window> windows;
	};

	/** @return the order windows take: the primary first, then left to right, top to bottom */
	template <typename T, typename Primary, typename Place>
	[[nodiscard]] std::vector<size_t> placeOrder(const std::vector<T>& items, Primary primary,
	                                             Place place)
	{
		std::vector<size_t> order(items.size());
		for (size_t x = 0; x < order.size(); x++)
			order[x] = x;
		std::stable_sort(order.begin(), order.end(),
		                 [&](size_t a, size_t b)
		                 {
			                 const bool pa = primary(items[a]);
			                 const bool pb = primary(items[b]);
			                 if (pa != pb)
				                 return pa;
			                 const Rect ra = place(items[a]);
			                 const Rect rb = place(items[b]);
			                 return std::tie(ra.x, ra.y) < std::tie(rb.x, rb.y);
		                 });
		return order;
	}

	/** @return @a source scaled to fit @a display's size, the aspect kept, centred (window
	 * pixels, the window covering the display) */
	[[nodiscard]] inline std::pair<Rect, float> letterbox(const Rect& source, const Rect& display)
	{
		const float sx = static_cast<float>(display.w) / static_cast<float>(source.w);
		const float sy = static_cast<float>(display.h) / static_cast<float>(source.h);
		const float scale = std::min(sx, sy);
		auto w = static_cast<int32_t>(static_cast<float>(source.w) * scale + 0.5f);
		auto h = static_cast<int32_t>(static_cast<float>(source.h) * scale + 0.5f);
		w = std::min(w, display.w);
		h = std::min(h, display.h);
		return { Rect{ (display.w - w) / 2, (display.h - h) / 2, w, h }, scale };
	}

	/** @return whether the windows may follow a server's list: with /multimon only. /span
	 * turns UseMultimon on too (client.c) but asks for one desktop and sends no monitors
	 * (gcc.c), so a server lists that desktop as one monitor; the windows show their parts of
	 * it, as with no list (following it put the whole desktop on the primary screen and left
	 * the others black). */
	[[nodiscard]] inline bool mayFollow(bool useMultimon, bool spanMonitors)
	{
		return useMultimon && !spanMonitors;
	}

	/** The widest and highest monitor a layout may ask for ([MS-RDPEDISP] 2.2.2.2.1) */
	inline constexpr int64_t maxMonitorSide = 8192;

	/** @return the monitors to ask the server for (the display control channel). /multimon: each
	 * of the client's. /span: one, as large as all of them together, as the connect asks for
	 * (gcc.c sends the size and no monitors); the list made two screens of the one big screen,
	 * seconds after the connect. The one takes the primary's scale and has no physical size.
	 * Empty: nothing to ask for, the desktop is larger than one monitor may be and keeps the
	 * size of the connect. */
	[[nodiscard]] inline std::vector<rdpMonitor> toAsk(const rdpMonitor* monitors, size_t count,
	                                                   bool spanMonitors)
	{
		std::vector<rdpMonitor> out(monitors, monitors + count);
		if (!spanMonitors || (count < 2))
			return out;

		auto one = out.front();
		int64_t left = one.x;
		int64_t top = one.y;
		int64_t right = left;
		int64_t bottom = top;
		for (const auto& m : out)
		{
			if (m.is_primary)
				one = m;
			left = std::min<int64_t>(left, m.x);
			top = std::min<int64_t>(top, m.y);
			right = std::max<int64_t>(right, static_cast<int64_t>(m.x) + m.width);
			bottom = std::max<int64_t>(bottom, static_cast<int64_t>(m.y) + m.height);
		}
		if ((right - left > maxMonitorSide) || (bottom - top > maxMonitorSide))
			return {};
		one.x = 0;
		one.y = 0;
		one.width = static_cast<int32_t>(right - left);
		one.height = static_cast<int32_t>(bottom - top);
		one.is_primary = TRUE;
		one.attributes.physicalWidth = 0;
		one.attributes.physicalHeight = 0;
		one.attributes.orientation = 0;
		return { one };
	}

	/** @return the windows for a server layout. The plan follows the server only with
	 * /multimon, a server list, and a list that is not the layout the client sent; each server
	 * monitor then gets a client screen, primary to primary, the others left to right, and is
	 * letterboxed there. More server monitors than client screens keep today's windows. */
	[[nodiscard]] inline Plan plan(bool multimon, const std::optional<Layout>& server,
	                               const std::vector<Rect>& sent,
	                               const std::vector<Display>& displays)
	{
		Plan p;
		if (!multimon)
		{
			p.reason = "no /multimon";
			return p;
		}
		if (!server || server->monitors.empty())
		{
			p.reason = "no server list";
			return p;
		}
		const auto& monitors = server->monitors;
		if (sameLayout(monitors, sent))
		{
			p.reason = "same as sent";
			return p;
		}
		if (monitors.size() > displays.size())
		{
			p.reason = "the server has " + std::to_string(monitors.size()) +
			           " monitors, the client " + std::to_string(displays.size()) + " screens";
			p.warn = true;
			return p;
		}

		/* session pixels: the desktop's top left is the monitors' common top left */
		int32_t minX = monitors.front().left;
		int32_t minY = monitors.front().top;
		for (const auto& m : monitors)
		{
			minX = std::min(minX, m.left);
			minY = std::min(minY, m.top);
		}
		for (size_t x = 0; x < monitors.size(); x++)
		{
			auto r = rectOf(monitors[x]);
			r.x -= minX;
			r.y -= minY;
			const bool inside = (r.w > 0) && (r.h > 0) &&
			                    (static_cast<int64_t>(r.x) + r.w <= server->width) &&
			                    (static_cast<int64_t>(r.y) + r.h <= server->height);
			if (!inside)
			{
				p.reason = "server monitor " + std::to_string(x) + " is not inside its " +
				           std::to_string(server->width) + "x" + std::to_string(server->height) +
				           " desktop";
				p.warn = true;
				return p;
			}
		}
		for (const auto& d : displays)
		{
			if ((d.bounds.w <= 0) || (d.bounds.h <= 0))
			{
				p.reason = "a client screen has no size";
				p.warn = true;
				return p;
			}
		}

		const auto serverOrder = placeOrder(
		    monitors, [](const MONITOR_DEF& m) { return (m.flags & MONITOR_PRIMARY) != 0; },
		    [](const MONITOR_DEF& m) { return rectOf(m); });
		const auto displayOrder = placeOrder(
		    displays, [](const Display& d) { return d.primary; },
		    [](const Display& d) { return d.bounds; });
		for (size_t x = 0; x < serverOrder.size(); x++)
		{
			const size_t index = serverOrder[x];
			const auto& display = displays[displayOrder[x]];
			Window w;
			w.monitor = index;
			w.display = display.id;
			w.source = rectOf(monitors[index]);
			w.source.x -= minX;
			w.source.y -= minY;
			std::tie(w.target, w.scale) = letterbox(w.source, display.bounds);
			p.windows.push_back(w);
		}
		p.follow = true;
		p.reason = "the server's " + std::to_string(monitors.size()) + " monitors";
		return p;
	}

	/** A damaged part of the session, as one window following the server draws it */
	struct Draw
	{
		Rect source; /* the damage inside the window's source, session pixels */
		Rect target; /* where it goes, window pixels: may pass the letterbox by the rounding,
		              * so the caller clips to the window's target */
	};

	/** @return @a damage clipped to @a source and placed in the window, none if it is not in
	 * the source (the damage of another monitor never reaches this window or its bars) */
	[[nodiscard]] inline std::optional<Draw> toWindow(const Rect& damage, const Rect& source,
	                                                  const Rect& target, float scale)
	{
		const int32_t x0 = std::max(damage.x, source.x);
		const int32_t y0 = std::max(damage.y, source.y);
		const int32_t x1 = std::min(damage.x + damage.w, source.x + source.w);
		const int32_t y1 = std::min(damage.y + damage.h, source.y + source.h);
		if ((x1 <= x0) || (y1 <= y0))
			return std::nullopt;
		Draw d;
		d.source = { x0, y0, x1 - x0, y1 - y0 };
		/* edges by rounding each one, so neighbouring damage meets without a gap */
		const auto edge = [&](int32_t at, int32_t from, int32_t base)
		{ return base + static_cast<int32_t>(static_cast<float>(at - from) * scale + 0.5f); };
		const int32_t l = edge(x0, source.x, target.x);
		const int32_t t = edge(y0, source.y, target.y);
		const int32_t r = edge(x1, source.x, target.x);
		const int32_t b = edge(y1, source.y, target.y);
		d.target = { l, t, std::max(r - l, 1), std::max(b - t, 1) };
		return d;
	}

	/** @return the session pixel of a window pixel (the inverse of toWindow), kept inside the
	 * source: a point on a bar goes to the source's nearest edge */
	/** One window for one server monitor, in a session in windows (no /multimon):
	 * /server-screens:<n>,...,windows */
	struct ScreenWindow
	{
		size_t monitor = 0; /* its index in the server's list (Reset Graphics order) */
		Rect source;        /* the part of the session it shows, session pixels */
		int32_t width = 0;  /* the window's size: the monitor's, smaller to fit the client's */
		int32_t height = 0; /* screen, the aspect kept */
	};

	struct WindowsPlan
	{
		std::vector<ScreenWindow> windows; /* empty: one window shows the whole session */
		std::string reason;
		bool warn = false;
	};

	/** @return a window for each of the server's monitors, in the order Reset Graphics lists
	 * them (a FreeRDP server lists its shared screens in SCREENS order). Keyed off Reset
	 * Graphics, not off the screen list: two quick picks may come as one Reset Graphics. Each
	 * window is the monitor's size, smaller when that does not fit @a usable (the client
	 * screen's usable area), never larger. A desktop part no monitor covers (a screen between
	 * two picked ones) is in no window. */
	[[nodiscard]] inline WindowsPlan planWindows(const std::optional<Layout>& server,
	                                             const Rect& usable)
	{
		WindowsPlan p;
		if (!server || server->monitors.empty())
		{
			p.reason = "no server list";
			return p;
		}
		const auto& monitors = server->monitors;
		int32_t minX = monitors.front().left;
		int32_t minY = monitors.front().top;
		for (const auto& m : monitors)
		{
			minX = std::min(minX, m.left);
			minY = std::min(minY, m.top);
		}
		std::vector<ScreenWindow> windows;
		for (size_t x = 0; x < monitors.size(); x++)
		{
			auto r = rectOf(monitors[x]);
			r.x -= minX;
			r.y -= minY;
			if ((r.w <= 0) || (r.h <= 0) || (static_cast<int64_t>(r.x) + r.w > server->width) ||
			    (static_cast<int64_t>(r.y) + r.h > server->height))
			{
				p.reason = "server monitor " + std::to_string(x) + " is not inside its " +
				           std::to_string(server->width) + "x" + std::to_string(server->height) +
				           " desktop";
				p.warn = true;
				return p;
			}
			ScreenWindow w;
			w.monitor = x;
			w.source = r;
			float scale = 1.0f;
			if ((usable.w > 0) && (usable.h > 0))
				scale = std::min({ 1.0f, static_cast<float>(usable.w) / static_cast<float>(r.w),
				                   static_cast<float>(usable.h) / static_cast<float>(r.h) });
			w.width = std::max(1, static_cast<int32_t>(static_cast<float>(r.w) * scale));
			w.height = std::max(1, static_cast<int32_t>(static_cast<float>(r.h) * scale));
			windows.push_back(w);
		}
		p.windows = std::move(windows);
		p.reason =
		    "a window for each of the server's " + std::to_string(monitors.size()) + " monitors";
		return p;
	}

	/** @return the screen number (as /server-screens names it) of each server monitor, matched
	 * by place: a monitor's place in the session is its screen's place less the shared
	 * screens' common top left. @a shared: the numbers and places of the screens the server
	 * says it shares, in its own coordinates. 0 where none matches. */
	[[nodiscard]] inline std::vector<uint32_t>
	screenNumbers(const Layout& server, const std::vector<std::pair<uint32_t, Rect>>& shared)
	{
		std::vector<uint32_t> numbers(server.monitors.size(), 0);
		if (server.monitors.empty() || shared.empty())
			return numbers;
		int32_t minX = server.monitors.front().left;
		int32_t minY = server.monitors.front().top;
		for (const auto& m : server.monitors)
		{
			minX = std::min(minX, m.left);
			minY = std::min(minY, m.top);
		}
		int32_t sharedX = shared.front().second.x;
		int32_t sharedY = shared.front().second.y;
		for (const auto& s : shared)
		{
			sharedX = std::min(sharedX, s.second.x);
			sharedY = std::min(sharedY, s.second.y);
		}
		for (size_t x = 0; x < server.monitors.size(); x++)
		{
			auto r = rectOf(server.monitors[x]);
			r.x -= minX;
			r.y -= minY;
			for (const auto& s : shared)
			{
				const Rect place = { s.second.x - sharedX, s.second.y - sharedY, s.second.w,
					                 s.second.h };
				if (place == r)
					numbers[x] = s.first;
			}
		}
		return numbers;
	}

	/** Closing one window of a window per screen (/server-screens:...,windows; the product
	 * owner, 2026-12-03): that screen leaves the pick, live, and the others go on; the last
	 * window ends the session. */
	struct Close
	{
		bool end = false;           /**< the session ends (the last window, or a window whose
		                                 screen the server has not told yet) */
		uint32_t screen = 0;        /**< the screen that leaves the pick */
		std::vector<uint32_t> keep; /**< the new pick: the other windows' screens, in order */
		std::string line;           /**< what to log */
	};

	/** @param shown the screen of each open window, in window order (0: not told yet)
	 *  @param window the index of the window closed */
	[[nodiscard]] inline Close closeWindow(const std::vector<uint32_t>& shown, size_t window)
	{
		Close c;
		if ((window >= shown.size()) || (shown.size() <= 1))
		{
			c.end = true;
			c.line = "the last window closed: the session ends";
			return c;
		}
		c.screen = shown[window];
		if (c.screen == 0)
		{
			c.end = true;
			c.line = "a window closed before the server told its screens: the session ends";
			return c;
		}
		for (size_t x = 0; x < shown.size(); x++)
		{
			const auto n = shown[x];
			if ((x != window) && (n != 0) && (n != c.screen) &&
			    (std::find(c.keep.begin(), c.keep.end(), n) == c.keep.end()))
				c.keep.push_back(n);
		}
		std::sort(c.keep.begin(), c.keep.end());
		if (c.keep.empty())
		{
			c.end = true;
			c.line = "the last window closed: the session ends";
			return c;
		}
		c.line = "screen " + std::to_string(c.screen) +
		         " closed: no longer shown (the bar's Screens brings it back)";
		return c;
	}

	/** Which windows show the plan's needed screens: the open ones first, in their order, then
	 * closed ones opened again (a screen brought back), then new ones (SIZE_MAX each)
	 * @param open per window, whether it is open */
	[[nodiscard]] inline std::vector<size_t> pickWindows(const std::vector<bool>& open,
	                                                     size_t needed)
	{
		std::vector<size_t> out;
		for (size_t x = 0; (x < open.size()) && (out.size() < needed); x++)
		{
			if (open[x])
				out.push_back(x);
		}
		for (size_t x = 0; (x < open.size()) && (out.size() < needed); x++)
		{
			if (!open[x])
				out.push_back(x);
		}
		while (out.size() < needed)
			out.push_back(SIZE_MAX);
		return out;
	}

	/** The bar's Screens with a window per screen: a screen not shown is added to the ones
	 * shown (its window comes back); a shown one is shown alone, as without windows */
	[[nodiscard]] inline std::vector<uint32_t> barPick(const std::vector<uint32_t>& shown,
	                                                   uint32_t screen)
	{
		if (std::find(shown.begin(), shown.end(), screen) != shown.end())
			return { screen };
		auto out = shown;
		out.push_back(screen);
		std::sort(out.begin(), out.end());
		out.erase(std::unique(out.begin(), out.end()), out.end());
		return out;
	}

	/** The server's answer to a pick that dropped closed screens: nothing yet while it asks
	 * again (1: the list changed), "" when it was done, else the line saying the server still
	 * sends them and why (never silent: the product owner) */
	[[nodiscard]] inline std::optional<std::string>
	closedAnswer(uint64_t result, const std::vector<uint32_t>& dropped, const std::string& why)
	{
		if (result == 1)
			return std::nullopt;
		if ((result == 0) || dropped.empty())
			return std::string();
		std::string list;
		for (const auto n : dropped)
			list += (list.empty() ? "" : ",") + std::to_string(n);
		return "the server still sends screen " + list + " (" + why + ")";
	}

	[[nodiscard]] inline std::pair<float, float> toSession(float x, float y, const Rect& source,
	                                                       const Rect& target, float scale)
	{
		const float s = (scale > 0.0f) ? scale : 1.0f;
		float sx = static_cast<float>(source.x) + (x - static_cast<float>(target.x)) / s;
		float sy = static_cast<float>(source.y) + (y - static_cast<float>(target.y)) / s;
		const float maxX = static_cast<float>(source.x + source.w - 1);
		const float maxY = static_cast<float>(source.y + source.h - 1);
		sx = std::clamp(sx, static_cast<float>(source.x), maxX);
		sy = std::clamp(sy, static_cast<float>(source.y), maxY);
		return { sx, sy };
	}
} // namespace sdl_server_layout
