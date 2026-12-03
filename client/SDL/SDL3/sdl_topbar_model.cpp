/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the top bar: what it shows and what a click on it does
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

#include "sdl_topbar_model.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace sdl::topbar
{
	namespace
	{
		constexpr float handleWidth = 56.0F;
		constexpr float handleHeight = 6.0F;
		constexpr float itemHeight = 26.0F;
		constexpr float itemPad = 10.0F;
		constexpr float itemGap = 2.0F;

		[[nodiscard]] bool reached(const std::optional<uint64_t>& since, uint64_t now,
		                           uint64_t wait)
		{
			return since && (now >= *since) && (now - *since >= wait);
		}
	} // namespace

	bool Rect::contains(float px, float py) const
	{
		return (w > 0.0F) && (h > 0.0F) && (px >= x) && (py >= y) && (px < x + w) && (py < y + h);
	}

	std::string screensText(const State& state)
	{
		if (!state.screensTold || state.screens.empty())
			return "Screens: not told";
		const auto shown = std::count_if(state.screens.begin(), state.screens.end(),
		                                 [](const auto& screen) { return screen.shared; });
		return "Screens " + std::to_string(shown) + " of " + std::to_string(state.screens.size());
	}

	std::string screenText(const overlay::ServerScreen& screen)
	{
		std::string text = std::to_string(screen.number) + ": " + std::to_string(screen.width) +
		                   " \xC3\x97 " + std::to_string(screen.height) + " at " +
		                   std::to_string(screen.left) + "," + std::to_string(screen.top);
		if (screen.primary)
			text += " \xC2\xB7 primary";
		return text;
	}

	std::string shortPair(std::string pair)
	{
		const auto colon = pair.find(": ");
		if (colon != std::string::npos)
			pair.replace(colon, 2, " \xC2\xB7 ");
		for (const auto& [from, to] : { std::pair<std::string, std::string>{ " (software)", "" },
		                                { " (hardware)", " (hw)" } })
		{
			for (auto at = pair.find(from); at != std::string::npos; at = pair.find(from, at))
				pair.replace(at, from.size(), to);
		}
		return pair;
	}

	std::optional<Option> parseOption(const std::string& value)
	{
		Option option;
		bool mode = false;
		bool place = false;
		size_t start = 0;
		while (start <= value.size())
		{
			const auto end = std::min(value.find(',', start), value.size());
			const auto part = value.substr(start, end - start);
			start = end + 1;
			if (part.empty() && (value.empty()))
				break;
			if ((part == "on") || (part == "off") || (part == "pin"))
			{
				if (mode)
					return std::nullopt;
				mode = true;
				option.on = (part != "off");
				option.pinned = (part == "pin");
			}
			else if ((part == "left") || (part == "right"))
			{
				if (place)
					return std::nullopt;
				place = true;
				option.place = (part == "left") ? Place::Left : Place::Right;
			}
			else
				return std::nullopt;
		}
		return option;
	}

	TopBar::TopBar(bool pinned, Place place) : _open(pinned), _pinned(pinned), _place(place)
	{
	}

	Place TopBar::place() const
	{
		return _place;
	}

	void TopBar::setFrame(float width, float scale)
	{
		_width = std::max(width, 0.0F);
		_scale = (scale > 0.0F) ? scale : 1.0F;
		_handle = handleRect(_width, _scale, _place);
	}

	Rect TopBar::handleRect(float width, float scale, Place place)
	{
		const float s = (scale > 0.0F) ? scale : 1.0F;
		const float w = std::round(handleWidth * s);
		const float full = std::max(width, 0.0F);
		/* a corner keeps its gap, unless the window is too narrow for it: then centred */
		const float gap = std::round(cornerGap * s);
		float x = std::floor((full - w) / 2.0F);
		if ((place == Place::Left) && (full >= 2.0F * gap + w))
			x = gap;
		else if ((place == Place::Right) && (full >= 2.0F * gap + w))
			x = full - gap - w;
		return { x, 0.0F, w, std::round(handleHeight * s) };
	}

	TopBar::Draw TopBar::drawFor(bool barsWindow) const
	{
		return (barsWindow && _open) ? Draw::Bar : Draw::Handle;
	}

	void TopBar::setState(State state)
	{
		_state = std::move(state);
	}

	void TopBar::layout(const Measure& measure)
	{
		const auto told = _state.screensTold && !_state.screens.empty();
		std::vector<Item> list = {
			{ Action::Screens, screensText(_state), {}, _menu, told },
			{ Action::View, _state.fit ? "View: fit" : "View: 1:1", {}, false, true },
			{ Action::Info, _state.live.empty() ? "Info" : _state.live, {}, _state.info, true },
			{ Action::Fullscreen, _state.fullscreen ? "Window" : "Full screen", {}, false, true },
			{ Action::Usb, _state.usb ? "USB: on" : "USB: off", {}, _state.usb, false },
			{ Action::Camera,
			  _state.camera ? "Camera: on" : "Camera: off",
			  {},
			  _state.camera,
			  false },
			{ Action::CtrlAltDel, "Ctrl+Alt+Del", {}, false, true },
			{ Action::Disconnect,
			  _askedAt ? "Disconnect? yes" : "Disconnect",
			  {},
			  _askedAt.has_value(),
			  true },
			{ Action::Pin, _pinned ? "Pinned" : "Pin", {}, _pinned, true },
		};

		/* whole pixels: text drawn between two samples blurs into its neighbours */
		const float pad = std::round(itemPad * _scale);
		const float gap = std::round(itemGap * _scale);
		const float h = std::round(itemHeight * _scale);
		float total = 0.0F;
		for (auto& item : list)
		{
			item.rect.w = std::ceil(measure(item.text)) + 2.0F * pad;
			item.rect.h = h;
			total += item.rect.w;
		}
		total += gap * static_cast<float>(list.size() - 1);
		/* centred, or against its edge: the open bar takes the pointer, nothing reaches the
		 * session's corner under it */
		float x = std::floor(std::max(0.0F, (_width - total) / 2.0F));
		if (_place == Place::Left)
			x = 0.0F;
		else if (_place == Place::Right)
			x = std::floor(std::max(0.0F, _width - total));
		const float x0 = x;
		for (auto& item : list)
		{
			item.rect.x = x;
			x += item.rect.w + gap;
		}
		_items = std::move(list);
		_bar = { x0, 0.0F, total, h };

		/* the screens: all of them first, then each, under the screens item */
		_menuItems.clear();
		_menuRect = {};
		if (!told)
		{
			_menu = false;
			return;
		}
		std::vector<Item> menu;
		const auto all = std::all_of(_state.screens.begin(), _state.screens.end(),
		                             [](const auto& screen) { return screen.shared; });
		menu.push_back({ Action::Screen, "All screens", {}, all, true, 0 });
		for (const auto& screen : _state.screens)
			menu.push_back(
			    { Action::Screen, screenText(screen), {}, screen.shared, true, screen.number });
		float widest = 0.0F;
		for (auto& item : menu)
			widest = std::max(widest, std::ceil(measure(item.text)) + 2.0F * pad);
		const auto& anchor = _items.front().rect;
		float y = h + gap;
		for (auto& item : menu)
		{
			item.rect = { anchor.x, y, widest, h };
			y += h;
		}
		_menuRect = { anchor.x, h + gap, widest, y - (h + gap) };
		_menuItems = std::move(menu);
	}

	std::optional<size_t> TopBar::hit(const std::vector<Item>& list, float x, float y) const
	{
		for (size_t i = 0; i < list.size(); i++)
		{
			if (list.at(i).rect.contains(x, y))
				return i;
		}
		return std::nullopt;
	}

	bool TopBar::motion(float x, float y, uint64_t now)
	{
		const auto hover = _hover;
		const auto menuHover = _menuHover;
		if (!_open)
		{
			if (_handle.contains(x, y))
			{
				if (!_restingSince)
					_restingSince = now;
			}
			else
				_restingSince.reset();
			return false;
		}

		const bool over = covers(x, y) || _handle.contains(x, y);
		if (over)
			_leftAt.reset();
		else if (!_pinned && !_leftAt)
			_leftAt = now;
		_hover = hit(_items, x, y);
		_menuHover = _menu ? hit(_menuItems, x, y) : std::nullopt;
		return (hover != _hover) || (menuHover != _menuHover);
	}

	bool TopBar::leave(uint64_t now)
	{
		_restingSince.reset();
		const bool redraw = _hover.has_value() || _menuHover.has_value();
		_hover.reset();
		_menuHover.reset();
		if (_open && !_pinned && !_leftAt)
			_leftAt = now;
		return redraw;
	}

	void TopBar::close()
	{
		_open = false;
		_menu = false;
		_askedAt.reset();
		_leftAt.reset();
		_restingSince.reset();
		_hover.reset();
		_menuHover.reset();
	}

	TopBar::Click TopBar::press(float x, float y, uint64_t now)
	{
		Click click;
		if (!_open)
		{
			if (!_handle.contains(x, y))
				return click;
			_open = true;
			_restingSince.reset();
			_leftAt.reset();
			click.taken = true;
			click.redraw = true;
			return click;
		}

		if (_menu && _menuRect.contains(x, y))
		{
			click.taken = true;
			const auto index = hit(_menuItems, x, y);
			if (!index)
				return click;
			_menu = false;
			_askedAt.reset();
			click.redraw = true;
			click.action = Action::Screen;
			click.screen = _menuItems.at(*index).screen;
			return click;
		}

		if (_bar.contains(x, y))
		{
			click.taken = true;
			const auto index = hit(_items, x, y);
			if (!index)
				return click;
			const auto& item = _items.at(*index);
			if (item.action != Action::Disconnect)
				_askedAt.reset();
			if (item.action != Action::Screens)
				_menu = false;
			click.redraw = true;
			if (!item.enabled)
				return click;
			switch (item.action)
			{
				case Action::Screens:
					_menu = !_menu;
					return click;
				case Action::Pin:
					_pinned = !_pinned;
					_leftAt.reset();
					click.action = Action::Pin;
					return click;
				case Action::Disconnect:
					if (!_askedAt)
					{
						_askedAt = now;
						return click;
					}
					_askedAt.reset();
					click.action = Action::Disconnect;
					return click;
				default:
					click.action = item.action;
					return click;
			}
		}

		/* a press on the session: the server's; an open list or question closes */
		if (_menu || _askedAt)
		{
			_menu = false;
			_askedAt.reset();
			click.redraw = true;
		}
		return click;
	}

	bool TopBar::tick(uint64_t now)
	{
		bool redraw = false;
		if (!_open && reached(_restingSince, now, openMs))
		{
			_open = true;
			_restingSince.reset();
			_leftAt.reset();
			redraw = true;
		}
		if (_open && !_pinned && reached(_leftAt, now, hideMs))
		{
			close();
			redraw = true;
		}
		if (reached(_askedAt, now, confirmMs))
		{
			_askedAt.reset();
			redraw = true;
		}
		return redraw;
	}

	std::optional<uint64_t> TopBar::deadline() const
	{
		std::optional<uint64_t> next;
		const auto earliest = [&](const std::optional<uint64_t>& since, uint64_t wait)
		{
			if (since && (!next || (*since + wait < *next)))
				next = *since + wait;
		};
		if (!_open)
			earliest(_restingSince, openMs);
		else if (!_pinned)
			earliest(_leftAt, hideMs);
		earliest(_askedAt, confirmMs);
		return next;
	}

	bool TopBar::takes(float x, float y) const
	{
		return _handle.contains(x, y) || covers(x, y);
	}

	bool TopBar::covers(float x, float y) const
	{
		return _open && (_bar.contains(x, y) || (_menu && _menuRect.contains(x, y)));
	}

	bool TopBar::open() const
	{
		return _open;
	}

	bool TopBar::pinned() const
	{
		return _pinned;
	}

	bool TopBar::menuOpen() const
	{
		return _menu;
	}

	bool TopBar::asking() const
	{
		return _askedAt.has_value();
	}

	Rect TopBar::handle() const
	{
		return _handle;
	}

	Rect TopBar::bar() const
	{
		return _bar;
	}

	Rect TopBar::menu() const
	{
		return _menuRect;
	}

	const std::vector<Item>& TopBar::items() const
	{
		return _items;
	}

	const std::vector<Item>& TopBar::menuItems() const
	{
		return _menuItems;
	}

	std::optional<size_t> TopBar::hovered() const
	{
		return _hover;
	}

	std::optional<size_t> TopBar::menuHovered() const
	{
		return _menuHover;
	}
} // namespace sdl::topbar
