/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client tests: a session fitted to a window of another size (sdl::hidpi::fit)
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
#include <cmath>
#include <cstdio>
#include <utility>

#include "../sdl_hidpi.hpp"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return false;                                                    \
		}                                                                    \
	} while (0)

static bool near(float a, float b)
{
	return std::fabs(a - b) < 0.0001f;
}

/* the session's box in the window: inside it, touching it on one axis at least, centred */
static bool fitsWhole(int32_t sw, int32_t sh, int32_t ww, int32_t wh)
{
	const auto f = sdl::hidpi::fit(sw, sh, ww, wh, true);
	CHECK(near(f.scaleX, f.scaleY));
	const float w = static_cast<float>(sw) * f.scaleX;
	const float h = static_cast<float>(sh) * f.scaleY;
	CHECK(f.offsetX >= 0.0f && f.offsetY >= 0.0f);
	CHECK(f.offsetX + w <= static_cast<float>(ww) + 0.01f);
	CHECK(f.offsetY + h <= static_cast<float>(wh) + 0.01f);
	CHECK((std::fabs(w - static_cast<float>(ww)) < 0.5f) ||
	      (std::fabs(h - static_cast<float>(wh)) < 0.5f));
	CHECK(f.offsetX == std::floor(f.offsetX) && f.offsetY == std::floor(f.offsetY));
	CHECK(std::fabs(static_cast<float>(ww) - w - 2.0f * f.offsetX) <=
	      1.5f); /* an odd remainder + rounding */
	CHECK(std::fabs(static_cast<float>(wh) - h - 2.0f * f.offsetY) <= 1.5f);
	return true;
}

static bool test_browser()
{
	/* the Mac shadow server keeps 1600x900; the kit's page at 961x616 CSS, devicePixelRatio 2:
	 * the width fills, bars above and below */
	auto f = sdl::hidpi::fit(1600, 900, 1922, 1232, true);
	CHECK(near(f.scaleX, 1922.0f / 1600.0f) && near(f.scaleY, f.scaleX));
	CHECK(near(f.offsetX, 0.0f) && near(f.offsetY, 75.0f));

	/* a session of the connect's size after the page shrank (no /dynamic-resolution) */
	f = sdl::hidpi::fit(2322, 1472, 1922, 1232, true);
	CHECK(near(f.scaleX, 1922.0f / 2322.0f) && near(f.offsetX, 0.0f) && near(f.offsetY, 7.0f));

	/* and grew: the height fills, bars left and right */
	f = sdl::hidpi::fit(2322, 1472, 2482, 1552, true);
	CHECK(near(f.scaleY, 1552.0f / 1472.0f) && near(f.offsetX, 17.0f) && near(f.offsetY, 0.0f));

	/* the session at the canvas's size: 1:1, no offset */
	f = sdl::hidpi::fit(2322, 1472, 2322, 1472, true);
	CHECK(near(f.scaleX, 1.0f) && near(f.scaleY, 1.0f) && near(f.offsetX, 0.0f) &&
	      near(f.offsetY, 0.0f));

	for (const auto& s :
	     { std::pair{ 1600, 900 }, std::pair{ 1024, 768 }, std::pair{ 2322, 1472 } })
		for (const auto& w : { std::pair{ 1922, 1232 }, std::pair{ 800, 1200 },
		                       std::pair{ 3840, 2160 }, std::pair{ 1601, 901 } })
			CHECK(fitsWhole(s.first, s.second, w.first, w.second));
	return true;
}

static bool test_stretch()
{
	/* /smart-sizing on a desktop: stretched to the window, as it always was */
	const auto f = sdl::hidpi::fit(1600, 900, 1922, 1232, false);
	CHECK(near(f.scaleX, 1922.0f / 1600.0f) && near(f.scaleY, 1232.0f / 900.0f));
	CHECK(near(f.offsetX, 0.0f) && near(f.offsetY, 0.0f));
	return true;
}

static bool test_empty()
{
	/* no session or no window yet: 1:1, never a division by 0 */
	for (const bool keep : { true, false })
	{
		const auto f = sdl::hidpi::fit(0, 900, 1922, 1232, keep);
		CHECK(near(f.scaleX, 1.0f) && near(f.scaleY, 1.0f) && near(f.offsetX, 0.0f));
		const auto g = sdl::hidpi::fit(1600, 900, 1922, 0, keep);
		CHECK(near(g.scaleX, 1.0f) && near(g.scaleY, 1.0f) && near(g.offsetY, 0.0f));
	}
	return true;
}

int main()
{
	if (!test_browser() || !test_stretch() || !test_empty())
		return -1;
	(void)printf("TestSDLLocalFit: OK\n");
	return 0;
}
