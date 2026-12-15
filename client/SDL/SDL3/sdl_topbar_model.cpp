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
		if (state.ownView && (state.ownScreen == 0))
			return "Screens: all";
		if (state.ownView)
			return "Screen " + std::to_string(state.ownScreen) + " of " +
			       std::to_string(state.screens.size());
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
		/* where the decoder runs is always said (the owner's decision, decode order v32,
		 * decisions v5 #1: "dav1d (software)", never a bare name) */
		for (const auto& [from, to] :
		     { std::pair<std::string, std::string>{ " (software)", " (sw)" },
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
	}

	void TopBar::setSafe(float left, float top, float right)
	{
		_safeLeft = std::max(left, 0.0F);
		_safeTop = std::max(top, 0.0F);
		_safeRight = std::max(right, 0.0F);
	}

	void TopBar::setHeight(float height)
	{
		_height = std::max(height, 0.0F);
	}

	float TopBar::tooWide() const
	{
		return _tooWide;
	}

	bool TopBar::drawsBar(bool barsWindow) const
	{
		return barsWindow && (_open || _state.touch || !_note.empty());
	}

	void TopBar::show(uint64_t now)
	{
		_open = true;
		/* the pointer is not on it yet: it hides hideMs later unless it comes */
		_leftAt = now;
	}

	bool TopBar::reveal(uint64_t now)
	{
		if (_open)
			return false;
		show(now);
		return true;
	}

	void TopBar::note(std::string text, uint64_t now, uint64_t forMs)
	{
		_note = std::move(text);
		_noteAt = now;
		/* a sentence takes longer than a word on a phone: about 60 ms a letter, never less than the
		 * caller's own time */
		_noteFor = _state.touch
		               ? std::max<uint64_t>(forMs, std::clamp<uint64_t>(_note.size() * 60, noteMs, 8000))
		               : forMs;
		if (_note.empty())
			_noteAt.reset();
	}

	const std::string& TopBar::noteText() const
	{
		return _note;
	}

	Rect TopBar::noteRect() const
	{
		return _noteRect;
	}

	void TopBar::setState(State state)
	{
		_state = std::move(state);
	}

	void TopBar::layout(const Measure& measure)
	{
		if (_state.touch)
		{
			layoutTouch(measure);
			return;
		}
		const auto told = _state.screensTold && !_state.screens.empty();
		std::vector<Item> list = {
			{ Action::Screens, screensText(_state), {}, _menu, told },
			/* one screen of the picture is always fitted (and enlarged by the fingers) */
			{ Action::View,
			  _state.fit ? "View: fit" : "View: 1:1",
			  {},
			  false,
			  !_state.ownView || (_state.ownScreen == 0) },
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
		const float top = std::round(_safeTop);
		const float left = std::round(_safeLeft);
		const float room = std::max(0.0F, _width - _safeLeft - _safeRight);
		const auto width = [&]()
		{
			float total = 0.0F;
			for (auto& item : list)
			{
				item.rect.w = std::ceil(measure(item.text)) + 2.0F * pad;
				item.rect.h = h;
				item.rect.y = top;
				total += item.rect.w;
			}
			return total + gap * static_cast<float>(list.size() - 1);
		};
		float total = width();
		/* too wide (a phone held upright): the live pair is the longest text, its details stay
		 * in the Info panel */
		if (total > room)
		{
			for (auto& item : list)
			{
				if (item.action == Action::Info)
					item.text = "Info";
			}
			total = width();
		}
		_tooWide = (room > 0.0F) ? std::max(total / room, 0.0F) : 1.0F;
		/* centred, or against its edge: the open bar takes the pointer, nothing reaches the
		 * session's corner under it */
		float x = left + std::floor(std::max(0.0F, (room - total) / 2.0F));
		if (_place == Place::Left)
			x = left;
		else if (_place == Place::Right)
			x = left + std::floor(std::max(0.0F, room - total));
		const float x0 = x;
		for (auto& item : list)
		{
			item.rect.x = x;
			x += item.rect.w + gap;
		}
		_items = std::move(list);
		_bar = { x0, top, total, h };

		/* the note: centred under the bar's row, the bar shown or not */
		_noteRect = {};
		if (!_note.empty())
		{
			const float w = std::ceil(measure(_note)) + 2.0F * pad;
			_noteRect = { left + std::floor(std::max(0.0F, (room - w) / 2.0F)),
				          top + h + 2.0F * gap, w, h };
		}

		/* the screens: all of them first, then each, under the screens item */
		_menuItems.clear();
		_menuRect = {};
		if (!told)
		{
			_menu = false;
			return;
		}
		std::vector<Item> menu;
		const auto all = _state.ownView
		                     ? (_state.ownScreen == 0)
		                     : std::all_of(_state.screens.begin(), _state.screens.end(),
		                                   [](const auto& screen) { return screen.shared; });
		menu.push_back({ Action::Screen, "All screens", {}, all, true, 0 });
		for (const auto& screen : _state.screens)
		{
			Item item{ Action::Screen, screenText(screen), {}, screen.shared, true, screen.number };
			if (_state.ownView)
			{
				item.on = screen.number == _state.ownScreen;
				item.enabled = screen.shared;
				if (!screen.shared)
					item.text += " \xC2\xB7 not shared by the server";
			}
			menu.push_back(std::move(item));
		}
		float widest = 0.0F;
		for (auto& item : menu)
			widest = std::max(widest, std::ceil(measure(item.text)) + 2.0F * pad);
		const auto& anchor = _items.front().rect;
		float y = top + h + gap;
		for (auto& item : menu)
		{
			item.rect = { anchor.x, y, widest, h };
			y += h;
		}
		_menuRect = { anchor.x, top + h + gap, widest, y - (top + h + gap) };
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
			return false;

		const bool over = covers(x, y);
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
		_hover.reset();
		_menuHover.reset();
	}

	TopBar::Click TopBar::press(float x, float y, uint64_t now)
	{
		if (_state.touch)
			return pressTouch(x, y, now);
		Click click;
		if (!_open)
			return click;

		if (_menu && _menuRect.contains(x, y))
		{
			click.taken = true;
			const auto index = hit(_menuItems, x, y);
			if (!index || !_menuItems.at(*index).enabled)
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
		if (_open && !_pinned && reached(_leftAt, now, hideMs))
		{
			close();
			redraw = true;
		}
		/* the touch bar asks in its open list, until that closes */
		if (!_state.touch && reached(_askedAt, now, confirmMs))
		{
			_askedAt.reset();
			redraw = true;
		}
		if (reached(_noteAt, now, _noteFor))
		{
			_note.clear();
			_noteAt.reset();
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
		if (_open && !_pinned)
			earliest(_leftAt, hideMs);
		if (!_state.touch)
			earliest(_askedAt, confirmMs);
		earliest(_noteAt, _noteFor);
		return next;
	}

	bool TopBar::takes(float x, float y) const
	{
		return covers(x, y);
	}

	bool TopBar::covers(float x, float y) const
	{
		if (_state.touch)
		{
			/* beside an open list a touch only closes it: it clicks nothing on the server */
			return _menu || _bar.contains(x, y);
		}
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

	bool TopBar::touch() const
	{
		return _state.touch;
	}

	bool TopBar::menuOpen() const
	{
		return _menu;
	}

	bool TopBar::asking() const
	{
		return _askedAt.has_value();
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
