/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: one result for each question the connection asks the user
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

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>

namespace sdl
{
	/** The connection's thread asks and waits, the window's thread answers. Every question has a
	 *  number, so an answer never reaches another question, and one result: the first one. */
	class Questions
	{
	  public:
		enum class Result
		{
			Open,
			Permanent, /* accepted and remembered */
			Temporary, /* accepted for this connection */
			Declined,
			Stopped,  /* the connection ended first */
			NotAsked, /* the question could not be shown */
		};

		/** @return the new question's number, never 0 */
		[[nodiscard]] std::uint64_t ask()
		{
			const std::scoped_lock lock(_lock);
			_results.emplace(++_last, Result::Open);
			return _last;
		}

		/** @return false: too late, the question has a result or nobody waits for it any more */
		bool answer(std::uint64_t number, Result result)
		{
			const std::scoped_lock lock(_lock);
			const auto it = _results.find(number);
			if ((it == _results.end()) || (it->second != Result::Open) || (result == Result::Open))
				return false;
			it->second = result;
			_changed.notify_all();
			return true;
		}

		/** For the window: false when its box has to go away */
		[[nodiscard]] bool open(std::uint64_t number) const
		{
			const std::scoped_lock lock(_lock);
			const auto it = _results.find(number);
			return (it != _results.end()) && (it->second == Result::Open);
		}

		/** Waits for the result; the question is over afterwards. stopped() tells whether the
		 *  connection is to end. It is asked under the lock and must not come back here. It is
		 *  asked once more when there is an answer: a stop after the click still counts.
		 *  @return never Open */
		template <typename Stopped> [[nodiscard]] Result wait(std::uint64_t number, Stopped stopped)
		{
			std::unique_lock lock(_lock);
			const auto it = _results.find(number);
			if (it == _results.end())
				return Result::Stopped;
			while ((it->second == Result::Open) && !stopped())
				_changed.wait_for(lock, std::chrono::milliseconds(20));
			auto result = it->second;
			if ((result == Result::Open) || stopped())
				result = Result::Stopped;
			_results.erase(it);
			return result;
		}

		/** What the library wants to know: 1 accept and remember, 2 accept once, 0 no */
		[[nodiscard]] static std::uint32_t accepts(Result result)
		{
			switch (result)
			{
				case Result::Permanent:
					return 1;
				case Result::Temporary:
					return 2;
				default:
					return 0;
			}
		}

	  private:
		mutable std::mutex _lock;
		std::condition_variable _changed;
		std::map<std::uint64_t, Result> _results;
		std::uint64_t _last = 0;
	};
} // namespace sdl
