/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: when the link is slow enough to say so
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

namespace sdl::slowlink
{
	/** the server's average round trip that is slow on any route */
	static constexpr uint32_t slowMs = 500;
	/** or this many times the connection's lowest, and at least riseMs above it */
	static constexpr uint32_t riseTimes = 3;
	static constexpr uint32_t riseMs = 300;
	/** slow that long without a break before it is said */
	static constexpr uint64_t holdMs = 10000;
	/** no report for longer than this (a server gives up on a probe after 10 s) is a break */
	static constexpr uint64_t gapMs = 15000;
	/** After a silence the average is slow because of the silence alone: slowness counts again once
	 * the average was normal, at the latest this long after the server is heard again */
	static constexpr uint64_t settleMs = 30000;
	/** but a report from the first moments may have been sent before the silence */
	static constexpr uint64_t staleMs = 5000;
	/** the note stays that long */
	static constexpr uint64_t noteMs = 10000;

	/** The round trips as the server reports them, in ms, 0 for not measured */
	[[nodiscard]] static inline bool slow(uint64_t averageMs, uint64_t baseMs)
	{
		if (averageMs >= slowMs)
			return true;
		return (baseMs != 0) && (averageMs >= riseTimes * baseMs) && (averageMs >= baseMs + riseMs);
	}

	[[nodiscard]] static inline std::string text(uint32_t averageMs)
	{
		return "Slow connection: the server takes about " + std::to_string(averageMs) +
		       " ms to answer. The picture, typing and sound may lag.";
	}

	/** Says it once per connection; it only tells, no setting follows from it. One thread. */
	class Watch
	{
	  public:
		/** A new connection, not an automatic reconnect of the same one */
		void reset()
		{
			*this = {};
		}

		/** Nothing is heard from the server, and the user was told */
		void silence()
		{
			_silent = true;
			_heard.reset();
			_since.reset();
		}

		/** The server is heard again since nowMs, over the old connection or a new one */
		void heard(uint64_t nowMs)
		{
			if (_silent && !_heard)
				_heard = nowMs;
		}

		/** The server's report at nowMs. @return the round trip to tell the user, once */
		[[nodiscard]] std::optional<uint32_t> report(uint32_t averageMs, uint32_t baseMs,
		                                             uint64_t nowMs)
		{
			const bool gap = _last && (nowMs - *_last > gapMs);
			_last = nowMs;
			if (_said)
				return std::nullopt;
			if (_silent && !settled(averageMs, baseMs, nowMs))
				return std::nullopt;
			if (!slow(averageMs, baseMs))
			{
				_since.reset();
				return std::nullopt;
			}
			if (!_since || gap)
				_since = nowMs;
			if (nowMs - *_since < holdMs)
				return std::nullopt;
			_said = true;
			return averageMs;
		}

	  private:
		/** @return true when what a silence did to the average is over */
		[[nodiscard]] bool settled(uint32_t averageMs, uint32_t baseMs, uint64_t nowMs)
		{
			if (!_heard)
				return false;
			const auto passed = nowMs - *_heard;
			if ((passed < staleMs) || (slow(averageMs, baseMs) && (passed < settleMs)))
				return false;
			_silent = false;
			_heard.reset();
			return true;
		}

		std::optional<uint64_t> _last;
		std::optional<uint64_t> _since;
		std::optional<uint64_t> _heard;
		bool _silent = false;
		bool _said = false;
	};
}
