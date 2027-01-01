/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the keys in the box that asks about a server's certificate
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
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string_view>
#include <utility>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keycode.h>

namespace sdl
{
	/** A window that loses the keyboard: SDL lets go of every key by itself, without a keyboard
	 *  and without a key's own number. The key may still be down, and a desktop goes on repeating
	 *  it in the window that has the keyboard next, where it looks like a new press. */
	[[nodiscard]] inline bool letGoBySDL(const SDL_KeyboardEvent& ev)
	{
		return !ev.down && (ev.which == 0) && (ev.raw == 0);
	}

	/** So long after that a new press may be the desktop's repeating (ms). It covers a desktop
	 *  that waits less than a second before it repeats a key (KDE: 600 ms), no longer delay. */
	static constexpr std::uint64_t STILL_HELD = 1000;

	/** Which key moves to or presses which button. No window and no clock of its own: the time of
	 *  each event (ms) is handed in.
	 *
	 *  Cancel is chosen when the box opens: who presses Enter without reading trusts nobody.
	 *
	 *  At a changed certificate Enter and Space press a button only after a second without any key,
	 *  the first Tab stays at cancel, and every other key takes the choice back to cancel.
	 *
	 *  The window's half: every key event that comes to the box goes through key() and then down()
	 *  or up(), letters too, not only the keys named here, and text goes to text(). The keys that
	 *  are down when the box opens go to held(). */
	class CertKeys
	{
	  public:
		enum class Key
		{
			Enter,
			Space,
			Tab,
			BackTab, /* Shift+Tab */
			Escape,
			Modifier, /* Shift, Ctrl, Alt and the like: neither a choice nor text */
			Other
		};
		enum class Button
		{
			None,
			Permanent,
			Temporary,
			Cancel
		};

		/** A changed certificate: no key counts this long after the box is on the screen, and
		 *  Enter and Space not this long after the last key */
		static constexpr std::uint64_t PAUSE = 1000;

		/** What a key is here. With Ctrl, Alt or Super, Tab, Enter and Space are other keys: they
		 *  switch windows, for example */
		[[nodiscard]] static Key key(SDL_Keycode code, SDL_Keymod mod)
		{
			const bool combined =
			    (mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI | SDL_KMOD_MODE)) != 0;
			switch (code)
			{
				case SDLK_LSHIFT:
				case SDLK_RSHIFT:
				case SDLK_LCTRL:
				case SDLK_RCTRL:
				case SDLK_LALT:
				case SDLK_RALT:
				case SDLK_LGUI:
				case SDLK_RGUI:
				case SDLK_MODE:
				case SDLK_CAPSLOCK:
				case SDLK_NUMLOCKCLEAR:
				case SDLK_SCROLLLOCK:
					return Key::Modifier;
				case SDLK_ESCAPE:
					return Key::Escape;
				case SDLK_TAB:
				case SDLK_LEFT_TAB:
					if (combined)
						return Key::Other;
					return ((code == SDLK_LEFT_TAB) || ((mod & SDL_KMOD_SHIFT) != 0)) ? Key::BackTab
					                                                                  : Key::Tab;
				case SDLK_RETURN:
				case SDLK_KP_ENTER:
					return combined ? Key::Other : Key::Enter;
				case SDLK_SPACE:
					return combined ? Key::Other : Key::Space;
				default:
					return Key::Other;
			}
		}

		/** @param changed the certificate is another one than before; else it is a first connect */
		explicit CertKeys(bool changed)
		    : _changed(changed), _chosen(changed ? Button::None : Button::Cancel)
		{
		}

		/** The box's first picture is on the screen: before that no key counts */
		void shown(std::uint64_t now)
		{
			if (_shown)
				return;
			_shown = true;
			_shownAt = now;
		}

		/** The key is down already when the box opens: it counts again once it was let go */
		void held(Key key)
		{
			_held[index(key)] = true; /* of letters it doesn't matter */
		}

		/** @param bySDL see letGoBySDL(): the key counts as held, for a second at most */
		void up(Key key, bool bySDL = false, std::uint64_t now = 0)
		{
			_held[index(key)] = bySDL;
			_until[index(key)] = bySDL ? (now + STILL_HELD) : 0;
		}

		/** @return the button this key presses, None for no button */
		[[nodiscard]] Button down(Key key, bool repeat, std::uint64_t now)
		{
			if (key == Key::Modifier)
				return Button::None;
			if (key == Key::Other)
			{
				/* somebody types text: the next Tab begins at cancel again */
				if (_changed)
				{
					_chosen = Button::None;
					_keyAt = std::max(_keyAt, now);
				}
				return Button::None;
			}
			if (repeat || held(key, now))
				return Button::None;
			if (!_shown || (_changed && !passed(_shownAt, now)))
				return Button::None;

			switch (key)
			{
				case Key::Escape:
					return Button::Cancel;
				case Key::Tab:
				case Key::BackTab:
					_chosen = next(_chosen, key == Key::BackTab);
					_keyAt = now;
					return Button::None;
				case Key::Enter:
				case Key::Space:
				{
					const bool quiet = passed(_keyAt, now);
					_keyAt = now;
					return (_changed && !quiet) ? Button::None : chosen();
				}
				default:
					return Button::None;
			}
		}

		/** The button to draw as chosen: cancel until somebody chooses another one */
		[[nodiscard]] Button chosen() const
		{
			return (_chosen == Button::None) ? Button::Cancel : _chosen;
		}

		/** Text that came by itself: an input method keeps the keys it was typed with to itself.
		 *  A space comes with its key; empty text says only that a composition is over, or that the
		 *  input method was switched. */
		void text(const char* text)
		{
			const std::string_view typed(text ? text : "");
			if (!typed.empty() && (typed != " "))
				(void)down(Key::Other, false, 0);
		}

		/** The mouse or a finger goes down on a button (None: beside them). The box can open right
		 *  under it, at a first connect with the second click of a double click: only cancel counts
		 *  before the box was on the screen for a second. */
		void press(Button button, std::uint64_t now)
		{
			const bool seen = _shown && passed(_shownAt, now);
			_pressed = (seen || (button == Button::Cancel)) ? button : Button::None;
		}

		/** ... and is let go: @return the button it presses, the one it went down on */
		[[nodiscard]] Button release(Button button)
		{
			const auto pressed = std::exchange(_pressed, Button::None);
			return (button == pressed) ? pressed : Button::None;
		}

	  private:
		/** still down since before the box, or since SDL let go of it */
		[[nodiscard]] bool held(Key key, std::uint64_t now)
		{
			const auto until = _until[index(key)];
			if ((until != 0) && (now >= until))
				_held[index(key)] = false;
			return _held[index(key)];
		}

		[[nodiscard]] static std::size_t index(Key key)
		{
			/* Tab and Shift+Tab are one key */
			return static_cast<std::size_t>((key == Key::BackTab) ? Key::Tab : key);
		}

		[[nodiscard]] static bool passed(std::uint64_t since, std::uint64_t now)
		{
			return (now >= since) && (now - since >= PAUSE);
		}

		/* on the screen: permanent, temporary, cancel; from no button to cancel */
		[[nodiscard]] static Button next(Button from, bool back)
		{
			switch (from)
			{
				case Button::Permanent:
					return back ? Button::Cancel : Button::Temporary;
				case Button::Temporary:
					return back ? Button::Permanent : Button::Cancel;
				case Button::Cancel:
					return back ? Button::Temporary : Button::Permanent;
				default:
					return Button::Cancel;
			}
		}

		bool _changed;
		Button _chosen;
		Button _pressed = Button::None;
		bool _shown = false;
		std::uint64_t _shownAt = 0;
		std::uint64_t _keyAt = 0;
		std::array<bool, static_cast<std::size_t>(Key::Other) + 1> _held = {};
		std::array<std::uint64_t, static_cast<std::size_t>(Key::Other) + 1> _until = {};
	};

	/** Whose an event is, the box's or the session's: a key, a mouse button or a finger belongs to
	 *  where it went down until it is let go, though the box opened or closed since. */
	class Owner
	{
	  public:
		/** @param open down here is down in the box
		 *  @param code which key, button or finger
		 *  @param bySDL see letGoBySDL(): the box's key stays the box's, for a second at most
		 *  @return true: the box's, the session never hears of it */
		[[nodiscard]] bool box(bool open, std::uint64_t code, bool down, bool repeat = false,
		                       bool bySDL = false, std::uint64_t now = 0)
		{
			if (!down)
			{
				const bool ours = _box.erase(code) != 0;
				if (ours && bySDL)
					_until[code] = now + STILL_HELD;
				return ours;
			}
			const auto it = _until.find(code);
			const bool held = (it != _until.end()) && (now < it->second);
			if (it != _until.end())
				_until.erase(it);
			if (open || held)
			{
				if (!repeat)
					_box.insert(code);
				return true;
			}
			if (repeat)
				return _box.count(code) != 0;
			_box.erase(code);
			return false;
		}

		[[nodiscard]] bool has(std::uint64_t code) const
		{
			return _box.count(code) != 0;
		}

		[[nodiscard]] bool any() const
		{
			return !_box.empty();
		}

	  private:
		std::set<std::uint64_t> _box;
		std::map<std::uint64_t, std::uint64_t> _until; /* let go by SDL */
	};
} // namespace sdl
