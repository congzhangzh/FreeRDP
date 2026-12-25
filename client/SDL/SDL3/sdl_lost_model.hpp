/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the lines of a lost connection: what they show and take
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

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include <freerdp/client/lost.h>

#include "sdl_panel_model.hpp"

/* The small box at the top edge that says what became of a lost connection, with its buttons. When
 * to show which state is decided in client_lost.c; here is where it is drawn and which clicks and
 * keys it takes. Nothing here draws or knows SDL, so the unit tests drive it with plain numbers. */
namespace sdl::lost
{
	using panel::Frame;
	using topbar::Measure;
	using topbar::Rect;

	enum class Action
	{
		None,
		Stop,
		Again,
		Close
	};

	struct Button
	{
		Action action = Action::None;
		std::string text;
		Rect rect;
	};

	enum class Key
	{
		Next,
		Previous,
		Press,
		Other
	};

	struct Result
	{
		bool taken = false; /**< the client's: the server never sees it */
		bool redraw = false;
		Action action = Action::None; /**< for the context to run */
	};

	class Line
	{
	  public:
		/** While it connects again the keys may still be meant for the document: Tab and Enter
		 * complete a name in a shell. Enter counts only this long after Tab */
		static constexpr uint64_t settleMs = 1000;

		/** @return true when it is to be drawn again */
		bool setState(CLIENT_LOST_STATE state);
		[[nodiscard]] CLIENT_LOST_STATE state() const;
		[[nodiscard]] bool visible() const;
		/** the picture under the line is to be darker */
		[[nodiscard]] bool darker() const;
		/** All of keyboard, mouse and touch is held back, not only what is on the box */
		[[nodiscard]] bool takesInput() const;

		/** Place everything; a window too narrow for one row gets the buttons under the words */
		void layout(const Frame& frame, const Measure& measure);
		[[nodiscard]] const Rect& box() const;
		[[nodiscard]] const std::vector<std::string>& words() const;
		/** Where the first of words() begins, each next one is lineHeight() lower */
		[[nodiscard]] const Rect& wordsPlace() const;
		[[nodiscard]] float lineHeight() const;
		[[nodiscard]] const std::vector<Button>& buttons() const;
		/** chosen by the keyboard, or under the pointer */
		[[nodiscard]] bool chosen(size_t button) const;
		[[nodiscard]] bool hovered(size_t button) const;

		[[nodiscard]] Result press(float x, float y);
		[[nodiscard]] Result motion(float x, float y);
		[[nodiscard]] Result release(float x, float y);

		/** To be told of every key in every state: a key that was pressed under a line stays the
		 * client's until it is let go, and one that is held down never presses a second button
		 * @param code tells the keys apart, for example the scancode */
		[[nodiscard]] Result keyDown(uint32_t code, Key key, uint64_t now);
		[[nodiscard]] Result keyUp(uint32_t code);
		/** The window lost the keyboard: no key will be reported as let go */
		void keysGone();

	  private:
		static constexpr size_t none = SIZE_MAX;

		[[nodiscard]] size_t at(float x, float y) const;
		[[nodiscard]] Result move(Key key, uint64_t now);

		CLIENT_LOST_STATE _state = CLIENT_LOST_FINE;
		Rect _box;
		Rect _place;
		float _lineHeight = 0.0F;
		std::vector<std::string> _words;
		std::vector<Button> _buttons;
		size_t _chosen = none;
		uint64_t _chosenAt = 0;
		size_t _hover = none;
		size_t _armed = none;      /**< the mouse button went down on it */
		bool _pressTaken = false;  /**< then its release is ours too */
		std::set<uint32_t> _down;  /**< every key that is held */
		std::set<uint32_t> _taken; /**< those of them that went down under a line */
	};
}
