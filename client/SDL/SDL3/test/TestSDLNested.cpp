/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client test: event loops that run inside of each other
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

#include <cstddef>
#include <cstdio>

#include "../sdl_nested.hpp"

static int fails = 0;

static void check(bool ok, const char* what, size_t running)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s (%zu running)\n", what, running);
		fails++;
	}
}

/* As programs that paste one after the other while none has its answer: each starts inside of the
 * one before. Returns how many of @p more found room. */
static size_t paste(sdl::nested::Loops& loops, size_t more, size_t running = 0)
{
	if (more == 0)
		return 0;
	if (!loops.room())
		return paste(loops, more - 1, running);

	size_t waiting = 0;
	{
		const sdl::nested::Loops::Running loop(loops);
		waiting = 1 + paste(loops, more - 1, running + 1);
	}
	check(loops.room(), "one that ended leaves its room to the next", running);
	return waiting;
}

int main()
{
	sdl::nested::Loops loops;

	check(loops.room(), "room at first", 0);
	check(paste(loops, 10) == 10, "a clipboard manager that asks 10 times", 0);
	check(paste(loops, 31) == 31, "31 wait", 0);
	check(paste(loops, 32) == 32, "32 wait", 0);
	check(paste(loops, 33) == 32, "of 33 one can't wait", 0);
	check(paste(loops, 100) == 32, "of 100 there are 68 that can't", 0);
	check(paste(loops, 32) == 32, "and 32 wait again after that", 0);

	if (fails == 0)
		(void)printf("all good\n");
	return fails ? 1 : 0;
}
