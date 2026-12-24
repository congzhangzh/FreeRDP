/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the client's own keys and the keyboard and mouse grab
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

#include "sdl_grab_model.hpp"

#include <algorithm>
#include <utility>

namespace sdl::grab
{
	namespace
	{
		constexpr uint32_t extendedBit = 0x10000;
	} // namespace

	bool isFullscreenKey(const Mods& mods, bool enter)
	{
		return mods.alt && mods.shift && !mods.ctrl && !mods.gui && enter;
	}

	bool isGrabKey(const Mods& mods, bool g)
	{
		return mods.alt && mods.shift && !mods.ctrl && !mods.gui && g;
	}

	bool isPanelKey(const PanelMods& mods, bool zero)
	{
		return mods.ctrl && mods.leftAlt && !mods.rightAlt && !mods.altGr && !mods.shift &&
		       !mods.gui && zero;
	}

	bool KeyOwner::key(uint32_t code, bool modifier, bool down, bool open)
	{
		if (!down)
		{
			_down.erase(code);
			return (_ours.erase(code) != 0) || open;
		}
		if (_ours.count(code) != 0)
			return true;
		const bool ours = open || std::any_of(_ours.begin(), _ours.end(),
		                                      [](const auto& held) { return held.second; });
		(ours ? _ours : _down)[code] = modifier;
		return ours;
	}

	void KeyOwner::take(uint32_t code)
	{
		auto held = _down.extract(code);
		if (!held.empty())
			_ours.insert(std::move(held));
	}

	void KeyOwner::takeAll()
	{
		_ours.insert(_down.begin(), _down.end());
		_down.clear();
	}

	void KeyOwner::reset()
	{
		_down.clear();
		_ours.clear();
	}

	bool CtrlAltTap::key(Key key, uint32_t code, bool down)
	{
		if (key == Key::Other)
		{
			if (down && (!_ctrl.empty() || !_alt.empty()))
				_spoiled = true;
			return false;
		}
		auto& held = (key == Key::Ctrl) ? _ctrl : _alt;
		if (down)
		{
			/* a repeat is the same key again */
			held.insert(code);
			if (!_ctrl.empty() && !_alt.empty())
				_both = true;
			return false;
		}
		/* an up without its down (pressed before the grab) ends nothing */
		const bool tap =
		    (held.count(code) != 0) && _both && !_spoiled && !_ctrl.empty() && !_alt.empty();
		held.erase(code);
		if (_ctrl.empty() && _alt.empty())
			reset();
		else if (tap)
			/* the other one comes up later: it ends nothing */
			_spoiled = true;
		return tap;
	}

	void CtrlAltTap::reset()
	{
		_ctrl.clear();
		_alt.clear();
		_both = false;
		_spoiled = false;
	}

	void Held::key(uint32_t scancode, bool down)
	{
		if (down)
			_keys.insert(scancode);
		else
			_keys.erase(scancode);
	}

	void Held::button(uint16_t flag, bool extended, bool down)
	{
		const uint32_t id = flag | (extended ? extendedBit : 0U);
		if (down)
			_buttons.insert(id);
		else
			_buttons.erase(id);
	}

	std::vector<uint32_t> Held::takeKeys()
	{
		std::vector<uint32_t> keys(_keys.begin(), _keys.end());
		_keys.clear();
		return keys;
	}

	std::vector<Held::Button> Held::takeButtons()
	{
		std::vector<Button> buttons;
		buttons.reserve(_buttons.size());
		for (const auto id : _buttons)
			buttons.push_back({ static_cast<uint16_t>(id & 0xFFFFU), (id & extendedBit) != 0 });
		_buttons.clear();
		return buttons;
	}

	bool Held::empty() const
	{
		return _keys.empty() && _buttons.empty();
	}
} // namespace sdl::grab
