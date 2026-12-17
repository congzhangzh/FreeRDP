/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: says once what the server did with its screens ("Screens on the server"), and
 * that it can't show only the ones asked for ("Screens to show")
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
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <freerdp/channels/astats.h>
#include <freerdp/client.h>
#include <freerdp/metrics.h>

#include "sdl_overlay_model.hpp"

/** What the server did with the wish for its screens (/screens-on-server), as one word for the
 * log: client_common_screens_answer() decides, this says it once per connection. No SDL, and no
 * words for a user: RDP Kit Client reads the line "screens on the server: <word>" and has those.
 * Its tests (tests/test_server_screens.py) have the same words as TestSDLScreensAnswer.cpp: never
 * change one, add new ones on both sides. */
namespace sdl::screens
{
	/** A server that has told nothing for this long after its first picture will not:
	 * client_common_screens_answer()'s own limit */
	static constexpr uint64_t answerMs = 10000;

	/** @return the word, nullptr while there is nothing to say */
	[[nodiscard]] static inline const char* word(CLIENT_SCREENS_ANSWER answer)
	{
		switch (answer)
		{
			case CLIENT_SCREENS_MADE:
				return "made";
			case CLIENT_SCREENS_KEPT:
				return "kept";
			case CLIENT_SCREENS_OTHER_DEVICE:
				return "other-device";
			case CLIENT_SCREENS_REAL:
				return "real-screens";
			case CLIENT_SCREENS_VIEW_ONLY:
				return "view-only";
			case CLIENT_SCREENS_TOO_OLD:
				return "too-old";
			case CLIENT_SCREENS_UNKNOWN_SERVER:
				return "unknown-server";
			case CLIENT_SCREENS_UNKNOWN_ANSWER:
				return "unknown-answer";
			case CLIENT_SCREENS_NOTHING:
			case CLIENT_SCREENS_WAITING:
			default:
				return nullptr;
		}
	}

	/** One connection's answer, said once; a further answer of the server (another device has
	 * the screens now) is said too. One thread. */
	class Teller
	{
	  public:
		/** The session is active, also after a reconnect. The metrics outlive the connection:
		 * the answer of the last one goes, its list of screens stays for those who show it. */
		void start(rdpMetrics* metrics)
		{
			_told = 0;
			_guessed = false;
			_lists = metrics ? metrics->ServerScreensUpdates : 0;
			if (metrics)
				metrics->ServerScreensDidAnswers = 0;
		}

		/** @param pictureMs how long ago this connection's first picture came, nothing before it.
		 * Not how long the session is active: our server checks the password and makes the
		 * screens in a session that is active already, however long that takes, and neither
		 * answers nor draws before it is done.
		 * @return the word to log now, nullptr for none */
		[[nodiscard]] const char* tell(const rdpContext* context, std::optional<uint64_t> pictureMs)
		{
			const uint64_t ms = pictureMs.value_or(0);
			const CLIENT_SCREENS_ANSWER answer = client_common_screens_answer(context, ms);
			const rdpMetrics* metrics = context->metrics;
			const bool inferred =
			    (answer == CLIENT_SCREENS_TOO_OLD) || (answer == CLIENT_SCREENS_UNKNOWN_SERVER);
			const uint32_t answers = metrics ? metrics->ServerScreensDidAnswers : 0;
			if (answers > 0)
			{
				/* it came while the line above looked: the next call says it */
				if (inferred || !word(answer) || (answers == _told))
					return nullptr;
				_told = answers;
				return word(answer);
			}
			if (!inferred || _guessed)
				return nullptr;
			/* "too old" goes by a list without an answer: this connection's list, not the last */
			if ((answer == CLIENT_SCREENS_TOO_OLD) && metrics &&
			    (metrics->ServerScreensUpdates == _lists) && (ms < answerMs))
				return nullptr;
			_guessed = true;
			return word(answer);
		}

	  private:
		uint32_t _told = 0;    /* the server's answers said */
		uint32_t _lists = 0;   /* the lists of screens told before this connection */
		bool _guessed = false; /* what follows from no answer was said */
	};

	/** Whether the screens of /server-screens:<n>[,<n>...] (RDP Kit Client's ticks in "Screens to
	 * show") are the only ones shown, as one word for the line "screens to show: <word>":
	 *
	 *  - "refused": the server refused the pick (it can't change its screens live, another session
	 *    shares the picture), so all of its screens show;
	 *  - "missing": it has none of them, so all of its screens show;
	 *  - "shown":   only they show now, after one of the other two was said.
	 *
	 * Refused and missing are one thing to the user: the first of them is said, once per
	 * connection. Only what came on this connection counts, the metrics outlive it. The
	 * ScreenPicker asks and logs each step, this only looks on. The words as above: the same on
	 * both sides, never change one. One thread. */
	class Ticks
	{
	  public:
		/** /server-screens' numbers, none: nothing is ever said. Before the session starts. */
		void ask(std::vector<uint32_t> numbers)
		{
			_asked = std::move(numbers);
			_ours = !_asked.empty();
		}

		/** The user picked others in the session (the top bar, a closed window): a refusal of
		 * those is not about the ticks. They can still end what was said. */
		void picked(std::vector<uint32_t> numbers)
		{
			_asked = std::move(numbers);
			_ours = false;
		}

		/** The session is active, also after a reconnect */
		void start(const rdpMetrics* metrics)
		{
			_lists = metrics ? metrics->ServerScreensUpdates : 0;
			_answers = metrics ? metrics->ServerPickAnswers : 0;
			_said = false;
		}

		/** @param lists how many lists of screens came (ServerScreensUpdates)
		 * @param screens the newest of them
		 * @param answers how many picks were answered (ServerPickAnswers)
		 * @param result the newest answer (ASTATS_PICK_*)
		 * @return the word to log now, nullptr for none */
		[[nodiscard]] const char* tell(uint64_t lists,
		                               const std::vector<overlay::ServerScreen>& screens,
		                               uint64_t answers, uint64_t result)
		{
			const bool listed = (lists != _lists) && !screens.empty();
			if (_up && listed && onlyAsked(screens))
			{
				_up = false;
				return "shown";
			}
			if (!_ours || _said)
				return nullptr;
			/* done: the next list shows it; stale: asked again on the list that follows */
			const bool refused = (answers != _answers) && (result != ASTATS_PICK_DONE) &&
			                     (result != ASTATS_PICK_STALE);
			const bool missing =
			    listed && std::none_of(screens.begin(), screens.end(),
			                           [this](const auto& s) { return asked(s.number); });
			if (!refused && !missing)
				return nullptr;
			_said = true;
			_up = true;
			return refused ? "refused" : "missing";
		}

	  private:
		[[nodiscard]] bool asked(uint32_t number) const
		{
			return std::find(_asked.begin(), _asked.end(), number) != _asked.end();
		}

		/** every asked screen the server has is shown, and no other */
		[[nodiscard]] bool onlyAsked(const std::vector<overlay::ServerScreen>& screens) const
		{
			return std::any_of(screens.begin(), screens.end(),
			                   [](const auto& s) { return s.shared; }) &&
			       std::all_of(screens.begin(), screens.end(),
			                   [this](const auto& s) { return s.shared == asked(s.number); });
		}

		std::vector<uint32_t> _asked;
		bool _ours = false;    /* _asked is /server-screens', not a pick in the session */
		bool _said = false;    /* this connection's refused or missing was said */
		bool _up = false;      /* the last word said, on any connection, was one of them */
		uint64_t _lists = 0;   /* the lists told before this connection */
		uint64_t _answers = 0; /* the picks answered before this connection */
	};
} // namespace sdl::screens
