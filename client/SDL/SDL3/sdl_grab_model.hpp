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

#pragma once

#include <cstdint>
#include <set>
#include <vector>

/* The grab is the user's choice (Boss Cong, 2026-12-04). A session starts without one: the
 * pointer over a window takes nothing, the local desktop's keys (Super, Alt+Tab, Win+D) stay
 * local. Alt+Shift+G grabs the keyboard and the mouse, until a lone Ctrl+Alt tap (Ctrl+Option on
 * a Mac: press both, release, no other key between) or Alt+Shift+G again releases them; every
 * release lets go of the keys and buttons the server holds down. Alt+Shift+Enter is full screen
 * and back, nothing else. Nothing here knows SDL, so the unit tests drive it with plain values. */
namespace sdl::grab
{
	/** The modifiers held with a key */
	struct Mods
	{
		bool alt = false;
		bool shift = false;
		bool ctrl = false;
		bool gui = false;
	};

	/** Alt+Shift+Enter (no Ctrl, no GUI key), either Enter: full screen and back */
	[[nodiscard]] bool isFullscreenKey(const Mods& mods, bool enter);
	/** Alt+Shift+G (no Ctrl, no GUI key): the grab on or off */
	[[nodiscard]] bool isGrabKey(const Mods& mods, bool g);

	/** What a key is to the lone Ctrl+Alt tap */
	enum class Key
	{
		Ctrl,
		Alt,
		Other
	};

	/** Finds the lone Ctrl+Alt tap: Ctrl and Alt both down, then one of them released, with no
	 * other key pressed since the first of them went down. Ctrl+Alt+<a key> is no tap: that
	 * key reaches the server. */
	class CtrlAltTap
	{
	  public:
		/** A key went down (repeats too) or up; code tells left and right apart.
		 * @return true when this release ends a tap */
		[[nodiscard]] bool key(Key key, uint32_t code, bool down);
		void reset();

	  private:
		std::set<uint32_t> _ctrl; /**< the Ctrl keys held */
		std::set<uint32_t> _alt;
		bool _both = false;    /**< both were held at once */
		bool _spoiled = false; /**< another key was pressed meanwhile */
	};

	/** The keys and buttons the server holds down: what was sent pressed and not yet released */
	class Held
	{
	  public:
		void key(uint32_t scancode, bool down);
		/** RDP pointer button flags (PTR_FLAGS_BUTTON1..3) or extended ones (PTR_XFLAGS_BUTTON1,
		 * 2), told apart by extended */
		void button(uint16_t flag, bool extended, bool down);

		struct Button
		{
			uint16_t flag = 0;
			bool extended = false;
		};
		/** What is held, forgotten here: the caller sends their releases */
		[[nodiscard]] std::vector<uint32_t> takeKeys();
		[[nodiscard]] std::vector<Button> takeButtons();
		[[nodiscard]] bool empty() const;

	  private:
		std::set<uint32_t> _keys;
		std::set<uint32_t> _buttons; /**< flag, | 0x10000 when extended */
	};
} // namespace sdl::grab
