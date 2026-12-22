/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: event loops that run inside of each other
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

namespace sdl::nested
{
	/** Counts the event loops of SDL's thread that run inside of each other: one for each program
	 *  that pastes while the server's answer is on its way. Not thread safe. */
	class Loops
	{
	  public:
		/** Each loop stays on the stack until all that started after it have ended, so there must
		 *  be an end. A clipboard manager may ask for the same picture again and again while it is
		 *  on its way and give up each time, which nobody tells us: CopyQ on Wayland does so 10
		 *  times. The user's own pastes must still find room after that. */
		static constexpr size_t MAX = 32;

		[[nodiscard]] bool room() const
		{
			return _running < MAX;
		}

		/** One loop, from its start to its end */
		class Running
		{
		  public:
			explicit Running(Loops& loops) : _loops(loops)
			{
				_loops._running++;
			}
			~Running()
			{
				_loops._running--;
			}
			Running(const Running&) = delete;
			Running(Running&&) = delete;
			Running& operator=(const Running&) = delete;
			Running& operator=(Running&&) = delete;

		  private:
			Loops& _loops;
		};

	  private:
		size_t _running = 0;
	};
} // namespace sdl::nested
