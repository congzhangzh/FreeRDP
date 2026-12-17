/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: says once what the server did with its screens ("Screens on the server")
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

#include <freerdp/client.h>
#include <freerdp/metrics.h>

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
} // namespace sdl::screens
