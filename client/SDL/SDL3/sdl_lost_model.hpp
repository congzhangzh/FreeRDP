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
		Modifier, /**< Ctrl, Alt, Shift or the GUI key */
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
		 * complete a name in a shell. Enter counts only this long after Tab. When it gave up, a
		 * button is chosen from the start: keys count only when none was typed for this long */
		static constexpr uint64_t settleMs = 1000;

		/** false when a window can't draw it (no font): it stays invisible then and takes
		 * nothing, a dark picture without a word would be worse than none */
		void setUsable(bool usable);
		[[nodiscard]] bool usable() const;

		/** now: as for key(). @return true when it is to be drawn again */
		bool setState(CLIENT_LOST_STATE state, uint64_t now = 0);
		[[nodiscard]] CLIENT_LOST_STATE state() const;
		[[nodiscard]] bool visible() const;
		/** Another window says what happened: the box is gone, the picture stays dark and nothing
		 * is taken from it. @return true when it is to be drawn again */
		bool hideBox();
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

		/** The mouse, its buttons numbered as SDL does; a finger is the left one. Only that one
		 * presses a button of the box. The release of a press that was taken is taken too, also
		 * after the line is gone */
		static constexpr uint32_t leftButton = 1;
		[[nodiscard]] Result press(uint32_t button, float x, float y);
		[[nodiscard]] Result motion(float x, float y);
		[[nodiscard]] Result release(uint32_t button, float x, float y);
		/** It was down when the line came: the server is told that it is up, the real release is
		 * the client's */
		void takeButton(uint32_t button);

		/** A key went down while the line takes the input; whose a key is, also after the line,
		 * sdl::grab::KeyOwner knows. repeat: it is still the same press, which never does a
		 * second thing */
		[[nodiscard]] Result key(Key key, bool repeat, uint64_t now);

	  private:
		static constexpr size_t none = SIZE_MAX;

		[[nodiscard]] size_t at(float x, float y) const;

		bool _usable = true;
		CLIENT_LOST_STATE _state = CLIENT_LOST_FINE;
		bool _hidden = false;
		Rect _box;
		Rect _place;
		float _lineHeight = 0.0F;
		std::vector<std::string> _words;
		std::vector<Button> _buttons;
		size_t _chosen = none;
		uint64_t _chosenAt = 0;
		size_t _hover = none;
		size_t _armed = none;     /**< the mouse button went down on it */
		std::set<uint32_t> _held; /**< the mouse buttons whose release is ours */
	};
}
