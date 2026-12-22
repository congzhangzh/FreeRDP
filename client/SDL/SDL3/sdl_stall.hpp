/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: how long the window thread was blocked, and by which step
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

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

namespace sdl::stall
{
	using Clock = std::chrono::steady_clock;

	/** Handling one event for longer than this leaves the windows without an answer */
	constexpr std::chrono::milliseconds LIMIT{ 1000 };

	/** Times one event of the window thread and keeps its longest step. */
	class Watch
	{
	  public:
		explicit Watch(Clock::time_point start = Clock::now())
		    : _start(start), _thread(std::this_thread::get_id()), _outer(slot().exchange(this))
		{
		}
		~Watch()
		{
			slot() = _outer;
		}
		Watch(const Watch&) = delete;
		Watch(Watch&&) = delete;
		Watch& operator=(const Watch&) = delete;
		Watch& operator=(Watch&&) = delete;

		void step(const char* name, Clock::duration time)
		{
			if (time <= _longest)
				return;
			_longest = time;
			_step = name;
		}

		/** This long the thread did handle events, in a loop inside of the event it watches */
		void exclude(Clock::duration time)
		{
			_start += time;
		}

		/** "5300 ms, longest step: present 5200 ms", empty if it was not over @p limit */
		[[nodiscard]] std::string blocked(Clock::duration limit = LIMIT,
		                                  Clock::time_point now = Clock::now()) const
		{
			if (now - _start <= limit)
				return {};
			auto text = ms(now - _start);
			if (_step)
				text += std::string(", longest step: ") + _step + " " + ms(_longest);
			return text;
		}

		/** The running watch, if the calling thread is the one it watches */
		[[nodiscard]] static Watch* current()
		{
			auto watch = slot().load();
			return (watch && (watch->_thread == std::this_thread::get_id())) ? watch : nullptr;
		}

	  private:
		[[nodiscard]] static std::atomic<Watch*>& slot()
		{
			static std::atomic<Watch*> watch{ nullptr };
			return watch;
		}
		[[nodiscard]] static std::string ms(Clock::duration d)
		{
			return std::to_string(
			           std::chrono::duration_cast<std::chrono::milliseconds>(d).count()) +
			       " ms";
		}

		Clock::time_point _start;
		std::thread::id _thread;
		Watch* _outer;
		const char* _step = nullptr;
		Clock::duration _longest{};
	};

	/** An event loop inside of an event: its time blocks no window, its own events are watched one
	 * by one. */
	class Loop
	{
	  public:
		Loop() : _watch(Watch::current()), _start(Clock::now())
		{
		}
		~Loop()
		{
			if (_watch)
				_watch->exclude(Clock::now() - _start);
		}
		Loop(const Loop&) = delete;
		Loop(Loop&&) = delete;
		Loop& operator=(const Loop&) = delete;
		Loop& operator=(Loop&&) = delete;

	  private:
		Watch* _watch;
		Clock::time_point _start;
	};

	/** One step that can block, for the watch of this thread (none: it costs two loads). It names
	 *  the step only: never a key, a text or a picture. */
	class Step
	{
	  public:
		explicit Step(const char* name)
		    : _watch(Watch::current()), _name(name),
		      _start(_watch ? Clock::now() : Clock::time_point{})
		{
		}
		~Step()
		{
			if (_watch)
				_watch->step(_name, Clock::now() - _start);
		}
		Step(const Step&) = delete;
		Step(Step&&) = delete;
		Step& operator=(const Step&) = delete;
		Step& operator=(Step&&) = delete;

	  private:
		Watch* _watch;
		const char* _name;
		Clock::time_point _start;
	};
} // namespace sdl::stall
