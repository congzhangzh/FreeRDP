/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The codec part of the panel: what both ends can, and what became of a choice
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
#include <optional>
#include <string>
#include <vector>

#include "sdl_overlay_model.hpp"
#include "sdl_panel_model.hpp"

/* Nothing here draws or knows SDL: the unit tests drive it with plain values. */
namespace sdl::codec
{
	using panel::Form;

	/** Of a name as the server tells it ("HEVC"); codec 0 for another one */
	[[nodiscard]] Form formOf(const std::string& codec, uint32_t chroma, uint32_t depth);

	/** What the server's settings offer and an encoder takes, and this computer decodes */
	[[nodiscard]] std::vector<Form> both(const std::vector<overlay::Ability>& server,
	                                     const std::vector<overlay::Ability>& client);

	/** The server's encoder and this computer's decoder of the pictures now */
	struct InUse
	{
		Form form;
		uint32_t there = 0; /**< FREERDP_DECODE_HARDWARE: 0 unknown, 1 processor, 2 graphics card */
		uint32_t here = 0;
	};
	/** "HEVC 4:4:4 10-bit · there: graphics card · here: processor", what is not known left out */
	[[nodiscard]] std::string inUseText(const InUse& now, shell::Lang lang);

	/** The user keeps a choice for the next connections: the program that started this client saves
	 * it. It reads the client's log, and answers in a file it named (/sdl-codec-keep). */
	class Keeper
	{
	  public:
		static constexpr uint64_t waitMs = 5000;

		/** The user pressed something in this row (Action::Codec, Colour, Depth) */
		void chose(panel::Action row);
		/** The choices answered so far, and how the last one ended: only one that was done counts
		 */
		void answered(uint32_t answers, bool done);
		/** @return true when there is something to keep: only the rows chosen in this session are
		 */
		[[nodiscard]] bool any() const;

		/** @return the log's line: "codec keep 1: HEVC 444 -", "Automatic" and 0 for a row the user
		 * left open on purpose, "-" for one that was not touched */
		[[nodiscard]] std::string ask(const Form& form, uint64_t now);
		[[nodiscard]] bool waiting() const;
		/** file: what stands in the file now, "1 kept" or "1 failed".
		 * @return whether it was kept, none while that is open. No answer in time is a no */
		[[nodiscard]] std::optional<bool> look(const std::string& file, uint64_t now);

	  private:
		uint32_t _number = 0;
		std::optional<uint64_t> _askedAt;
		uint32_t _answers = 0;
		panel::Action _row = panel::Action::None; /**< of the choice on its way */
		bool _codec = false;
		bool _colour = false;
		bool _depth = false;
	};

	/** Follows the choices of one session: which form the rows show, and the line for the user when
	 * one was not done or the server left it later. The session goes on in each case. */
	class Watch
	{
	  public:
		struct Now
		{
			uint32_t answers = 0; /**< the choices that were answered */
			bool done = false;    /**< how the last of them ended */
			bool waiting = false; /**< one is on its way */
			Form chosen;          /**< in use, as the client asked for it */
			Form wished;          /**< the last one made */
			Form sent;            /**< what the server's encoder makes, codec 0 while unknown */
		};
		/** @return the line for the user, empty for none */
		[[nodiscard]] std::string look(const Now& now, shell::Lang lang);
		/** For the panel's rows */
		[[nodiscard]] const Form& shown() const;

	  private:
		uint32_t _answers = 0;
		bool _met = false;  /**< the choice came: the server sent it */
		bool _left = false; /**< and sends another one since */
		Form _shown;
	};
} // namespace sdl::codec
