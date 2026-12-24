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
#include <map>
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

	/** The modifiers held with a key, left and right Alt told apart */
	struct PanelMods
	{
		bool ctrl = false;
		bool leftAlt = false;
		bool rightAlt = false;
		bool altGr = false; /**< AltGr, whatever the system calls it */
		bool shift = false;
		bool gui = false;
	};

	/** Ctrl+Alt+0 opens and closes the panel: either Ctrl, the left Alt only. AltGr+0 types @ on
	 * a French keyboard and } on a German one, and Windows reports AltGr as Ctrl and the right Alt
	 * together: it goes to the server */
	[[nodiscard]] bool isPanelKey(const PanelMods& mods, bool zero);

	/** Whose a key press is. While the panel is open every key is the client's, and one the client
	 * took stays the client's until it is let go, also after the panel closed: the server never
	 * sees half of a press. When the panel closes with Ctrl, Alt, Shift or the GUI key still held,
	 * the keys pressed with it are the client's too: the server was told that it is up, so Ctrl+C
	 * would arrive there as a plain c. */
	class KeyOwner
	{
	  public:
		/** A key went down (repeats too) or up; modifier: Ctrl, Alt, Shift or the GUI key.
		 * @return true when it is the client's */
		[[nodiscard]] bool key(uint32_t code, bool modifier, bool down, bool open);
		/** The panel's own key, whether it opens or not: its repeats and release are the client's
		 */
		void take(uint32_t code);
		/** The panel opens: the server is told that the keys now down are released, so their real
		 * release is the client's */
		void takeAll();
		void reset();

	  private:
		std::map<uint32_t, bool> _down; /**< held, the server knows them; true: a modifier */
		std::map<uint32_t, bool> _ours;
	};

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
