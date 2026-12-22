/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a paste whose data came too late (macOS), test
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
#include <set>
#include <string>
#include <vector>

#include "../sdl_clip_mac.hpp"

#define CHECK(x)                                                  \
	do                                                            \
	{                                                             \
		if (!(x))                                                 \
		{                                                         \
			(void)fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
			return 1;                                             \
		}                                                         \
	} while (0)

int main()
{
	using Mimes = std::vector<std::string>;
	std::set<std::string> arrived;
	const auto here = [&arrived](const std::string& mime) { return arrived.count(mime) > 0; };
	ClipUnpasted unpasted;

	/* an answer in time: nothing to give, however often it is looked for */
	arrived = { "image/bmp" };
	CHECK(unpasted.empty());
	CHECK(unpasted.take(here).empty());

	/* a paste got nothing, its answer comes later: given once, not again */
	arrived.clear();
	unpasted.missed("image/bmp");
	unpasted.missed("image/bmp");
	CHECK(unpasted.take(here).empty());
	CHECK(!unpasted.empty());
	arrived = { "image/bmp" };
	CHECK(unpasted.take(here) == Mimes{ "image/bmp" });
	CHECK(unpasted.take(here).empty());
	CHECK(unpasted.empty());

	/* two programs asked for two types, one is here: the other one stays */
	unpasted.missed("image/png");
	unpasted.missed("text/plain");
	arrived = { "text/plain" };
	CHECK(unpasted.take(here) == Mimes{ "text/plain" });
	arrived = { "text/plain", "image/png" };
	CHECK(unpasted.take(here) == Mimes{ "image/png" });

	/* a newer copy here or on the server, or the end of the session, between the answer and the
	 * moment it is given: nothing of the old one */
	unpasted.missed("image/bmp");
	arrived = { "image/bmp" };
	unpasted.forget();
	CHECK(unpasted.take(here).empty());

	/* and the newer copy has its own */
	unpasted.missed("image/bmp");
	CHECK(unpasted.take(here) == Mimes{ "image/bmp" });
	return 0;
}
