/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the keys a phone's keyboard does not have
 *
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
#include <optional>
#include <string>
#include <vector>

namespace sdl::keys
{
	/** A key to send: its RDP scancode (RDP_SCANCODE_*) */
	struct Event
	{
		uint32_t code = 0;
		bool down = false;
	};

	struct Key
	{
		enum class Kind
		{
			Press, /**< down and up at once, when the finger lets go */
			Hold,  /**< Ctrl, Alt, Shift, Win: stays down for the next key or click */
			Repeat /**< down as long as the finger is on it */
		};
		std::string label; /**< as on a keyboard, not translated */
		uint32_t code = 0;
		Kind kind = Kind::Press;
	};

	/** The row above the on-screen keyboard, left to right */
	[[nodiscard]] const std::vector<Key>& row();
	/** So many of them are seen without sliding the row, on a phone held upright */
	constexpr size_t rowFirst = 11;

	/** What the row's keys do. Every key it presses it lets go of. */
	class Row
	{
	  public:
		/** A finger on the key \p index, and off again (always told, also when it slid away) */
		[[nodiscard]] std::vector<Event> touch(size_t index, bool down);
		/** A key of the keyboard or a click was sent: what was held for it is let go */
		[[nodiscard]] std::vector<Event> used();
		/** The keyboard closed or the app was left: nothing stays down */
		[[nodiscard]] std::vector<Event> release();
		/** The held keys (bit: the key's index), to show them lit */
		[[nodiscard]] uint32_t lit() const;

	  private:
		uint32_t _lit = 0;
		std::optional<size_t> _repeating;
	};

	/** A key held on a keyboard that tells no repeats (iOS tells none): an RDP server repeats
	 * nothing by itself, the client sends the repeats. Times in milliseconds. */
	class Repeat
	{
	  public:
		static constexpr uint64_t delay = 500;
		static constexpr uint64_t interval = 40;

		void down(uint32_t code, uint64_t now);
		void up(uint32_t code);
		void reset();
		/** When the next repeat is due */
		[[nodiscard]] std::optional<uint64_t> deadline() const;
		/** The key to send once more, if one is due: never two for a late call */
		[[nodiscard]] std::optional<uint32_t> tick(uint64_t now);

	  private:
		uint32_t _code = 0;
		std::optional<uint64_t> _due;
	};

	/** A key held by itself: Ctrl, Shift, Alt, Win, left or right */
	[[nodiscard]] bool isModifier(uint32_t code);

	/** The same letter told twice: iOS gives a hardware keyboard's key to the app and, with the
	 * on-screen keyboard's text field open, its letter to that too. The second is dropped. */
	class Twice
	{
	  public:
		static constexpr uint64_t window = 250;

		void hardware(uint32_t code, uint64_t now);
		/** @return true when this event of the text field repeats a hardware key's */
		[[nodiscard]] bool text(uint32_t code, bool down, uint64_t now);

	  private:
		struct Seen
		{
			uint32_t code = 0;
			uint64_t at = 0;
		};
		std::vector<Seen> _seen;
		std::vector<uint32_t> _dropped;
	};
} // namespace sdl::keys
