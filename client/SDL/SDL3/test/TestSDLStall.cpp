/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client test: the line about a blocked window thread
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

#include <cstdio>
#include <string>
#include <thread>

#include "../sdl_stall.hpp"

static int fails = 0;

static void check(bool ok, const char* what)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s\n", what);
		fails++;
	}
}

int main()
{
	using namespace std::chrono_literals;
	using sdl::stall::LIMIT;
	using sdl::stall::Step;
	using sdl::stall::Watch;

	const sdl::stall::Clock::time_point start{ 100s };

	check(!Watch::current(), "no watch runs at first");
	{
		Watch watch(start);
		check(Watch::current() == &watch, "the watch of this thread runs");
		check(watch.blocked(LIMIT, start + 1000ms).empty(), "a second is no block");
		check(watch.blocked(LIMIT, start + 1500ms) == "1500 ms", "without a step: the time alone");

		watch.step("uploading the picture", 300ms);
		watch.step("presenting", 5200ms);
		watch.step("settling the window", 40ms);
		check(watch.blocked(LIMIT, start + 5600ms) == "5600 ms, longest step: presenting 5200 ms",
		      "the longest step is named, not the last");
		check(watch.blocked(2000ms, start + 1900ms).empty(),
		      "the wait for events has its own limit");

		Watch* other = &watch;
		std::thread([&other]() { other = Watch::current(); }).join();
		check(!other, "another thread's steps do not count");
	}
	check(!Watch::current(), "the watch ended");
	{
		Watch watch(start);
		{
			const Step step("a real step");
			std::this_thread::sleep_for(5ms);
		}
		check(watch.blocked(LIMIT, start + 2000ms).find("a real step") != std::string::npos,
		      "a step reports to the watch of its thread");
	}
	{
		Watch watch;
		{
			const sdl::stall::Loop loop;
			{
				Watch inner(start);
				check(!inner.blocked(LIMIT, start + 1500ms).empty(), "a block in the loop is one");
			}
			std::this_thread::sleep_for(60ms);
		}
		check(Watch::current() == &watch, "the outer watch runs again after the loop");
		check(watch.blocked(50ms).empty(), "a loop inside of an event is no block");
	}
	{
		const sdl::stall::Loop loop; /* no watch: must do nothing */
	}
	{
		const Step step("no watch"); /* must do nothing */
	}

	if (fails == 0)
		(void)printf("TestSDLStall: ok\n");
	return fails;
}
