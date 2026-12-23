/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client tests: a session fitted to a window of another size (sdl::hidpi::fit), when it
 * is (draw, /sdl-view), and the 1:1 view's pan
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
#include <string>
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

static bool test_shadow_fit()
{
	/* a Windows shadow server with two 2560x1440 screens keeps 5120x1440 (both side by side);
	 * a MacBook Air's window of 1470x956: the width fills, bars above and below */
	auto f = sdl::hidpi::fit(5120, 1440, 1470, 956, true);
	CHECK(near(f.scaleX, 1470.0f / 5120.0f) && near(f.scaleY, f.scaleX));
	CHECK(near(f.offsetX, 0.0f) && near(f.offsetY, static_cast<float>((956 - 413) / 2)));
	CHECK(fitsWhole(5120, 1440, 1470, 956));
	/* the Mac shadow server keeps 1440x900 on a 1920x1080 screen: scaled up, bars beside */
	f = sdl::hidpi::fit(1440, 900, 1920, 1080, true);
	CHECK(near(f.scaleX, 1.2f) && near(f.offsetX, 96.0f) && near(f.offsetY, 0.0f));
	return true;
}

static bool test_one_to_one()
{
	/* the NUC's zero-copy round: /size:1280x720 without /dynamic-resolution is a fitted view,
	 * but at the session's own size nothing is scaled: the GPU's video can be shown */
	CHECK(sdl::hidpi::isOneToOne(sdl::hidpi::fit(1280, 720, 1280, 720, true)));
	CHECK(sdl::hidpi::isOneToOne(sdl::hidpi::fit(1280, 720, 1280, 720, false)));
	/* the user makes the window a little smaller, or larger: scaled */
	CHECK(!sdl::hidpi::isOneToOne(sdl::hidpi::fit(1280, 720, 1100, 700, true)));
	CHECK(!sdl::hidpi::isOneToOne(sdl::hidpi::fit(1280, 720, 1281, 721, true)));
	/* a window wider than the session, the same height: the smaller ratio is 1, so pixel
	 * for pixel, centred with bars beside */
	const auto wide = sdl::hidpi::fit(1280, 720, 1400, 720, true);
	CHECK(sdl::hidpi::isOneToOne(wide) && near(wide.offsetX, 60.0f) && near(wide.offsetY, 0.0f));
	/* stretched (/smart-sizing) only when both axes match */
	CHECK(!sdl::hidpi::isOneToOne(sdl::hidpi::fit(1280, 720, 1400, 720, false)));
	/* no session or no window yet: fit() says 1:1 */
	CHECK(sdl::hidpi::isOneToOne(sdl::hidpi::fit(0, 0, 1280, 720, true)));
	return true;
}

static sdl::hidpi::DrawInput session(int32_t sw, int32_t sh, int32_t aw, int32_t ah)
{
	sdl::hidpi::DrawInput in;
	in.dynamicResolution = true;
	in.sessionWidth = sw;
	in.sessionHeight = sh;
	in.askedWidth = aw;
	in.askedHeight = ah;
	return in;
}

static bool test_draw()
{
	using sdl::hidpi::Draw;
	using sdl::hidpi::View;

	/* the server gave what was asked: 1:1 (or scale:N) as before */
	auto in = session(1470, 956, 1470, 956);
	CHECK(sdl::hidpi::draw(in) == Draw::Mapped);
	in.fullscreen = true;
	in.dynamicResolution = false;
	CHECK(sdl::hidpi::draw(in) == Draw::Mapped);

	/* a server that keeps its size (/dynamic-resolution or /f): fitted, 1:1 with actual */
	for (const bool fs : { false, true })
	{
		in = session(5120, 1440, 1470, 956);
		in.fullscreen = fs;
		in.dynamicResolution = !fs;
		CHECK(sdl::hidpi::draw(in) == Draw::Fit);
		in.view = View::Actual;
		CHECK(sdl::hidpi::draw(in) == Draw::Mapped);
	}

	/* a window of a fixed size: fitted always (the aspect kept now, it was stretched) */
	in = session(1600, 900, 1280, 720);
	in.dynamicResolution = false;
	CHECK(sdl::hidpi::draw(in) == Draw::Fit);
	in.view = View::Actual;
	CHECK(sdl::hidpi::draw(in) == Draw::Mapped);

	/* /smart-sizing stretches whatever the view */
	in.smartSizing = true;
	CHECK(sdl::hidpi::draw(in) == Draw::Stretch);

	/* /multimon and RemoteApp are not changed */
	in = session(5120, 1440, 1470, 956);
	in.multimon = true;
	CHECK(sdl::hidpi::draw(in) == Draw::Mapped);
	in = session(5120, 1440, 1470, 956);
	in.remoteApp = true;
	CHECK(sdl::hidpi::draw(in) == Draw::Mapped);

	/* a server that rounds the size down a little: 1:1, not blurred; a little larger: fitted
	 * (nothing cut) */
	in = session(1464, 944, 1470, 956);
	CHECK(sdl::hidpi::draw(in) == Draw::Mapped);
	in = session(1470 - sdl::hidpi::roundingSlack - 1, 956, 1470, 956);
	CHECK(sdl::hidpi::draw(in) == Draw::Fit);
	in = session(1472, 956, 1470, 956);
	CHECK(sdl::hidpi::draw(in) == Draw::Fit);

	/* nothing asked yet: as before */
	in = session(5120, 1440, 0, 0);
	CHECK(sdl::hidpi::draw(in) == Draw::Mapped);

	/* the browser fits always, /multimon there maps */
	in = session(1470, 956, 1470, 956);
	in.inBrowser = true;
	CHECK(sdl::hidpi::draw(in) == Draw::Fit);
	in.multimon = true;
	CHECK(sdl::hidpi::draw(in) == Draw::Mapped);
	in.smartSizing = true;
	CHECK(sdl::hidpi::draw(in) == Draw::Fit);
	return true;
}

static bool test_fixed_size()
{
	using sdl::hidpi::Draw;

	/* the user drags the window's corner: a new size is asked for and the session still has the
	 * old one. It is drawn fitted, and the window keeps the user's size: set back to its first
	 * size here, it jumped back under the user's hand */
	auto in = session(1600, 900, 1700, 940);
	CHECK(sdl::hidpi::draw(in) == Draw::Fit);
	CHECK(!sdl::hidpi::fixedSize(in));
	in = session(1600, 900, 1100, 700);
	CHECK(sdl::hidpi::draw(in) == Draw::Fit);
	CHECK(!sdl::hidpi::fixedSize(in));

	/* a server that keeps its own size: fitted for good, the window still is the user's */
	in = session(5120, 1440, 1470, 956);
	CHECK(sdl::hidpi::draw(in) == Draw::Fit);
	CHECK(!sdl::hidpi::fixedSize(in));

	/* /size without /dynamic-resolution: the size asked for, whatever the session's or the view */
	in = session(1280, 720, 1280, 720);
	in.dynamicResolution = false;
	CHECK(sdl::hidpi::fixedSize(in));
	in.view = sdl::hidpi::View::Actual;
	CHECK(sdl::hidpi::fixedSize(in));

	/* not these: the user, the displays or the page say how large they are */
	in.smartSizing = true;
	CHECK(!sdl::hidpi::fixedSize(in));
	in.smartSizing = false;
	in.fullscreen = true;
	CHECK(!sdl::hidpi::fixedSize(in));
	in.fullscreen = false;
	in.multimon = true;
	CHECK(!sdl::hidpi::fixedSize(in));
	in.multimon = false;
	in.inBrowser = true;
	CHECK(!sdl::hidpi::fixedSize(in));
	return true;
}

static bool test_pan()
{
	/* not larger: no pan */
	CHECK(sdl::hidpi::pan(500.0f, 1470, 1470) == 0);
	CHECK(sdl::hidpi::pan(500.0f, 1470, 1024) == 0);
	CHECK(sdl::hidpi::pan(0.0f, 1, 5120) == 0);
	/* the pointer on the first pixel shows the session's first, on the last its last */
	CHECK(sdl::hidpi::pan(0.0f, 1470, 5120) == 0);
	CHECK(sdl::hidpi::pan(1469.0f, 1470, 5120) == 5120 - 1470);
	CHECK(sdl::hidpi::pan(734.5f, 1470, 5120) == (5120 - 1470) / 2);
	/* outside the window (a grab): held at the ends */
	CHECK(sdl::hidpi::pan(-20.0f, 1470, 5120) == 0);
	CHECK(sdl::hidpi::pan(3000.0f, 1470, 5120) == 5120 - 1470);
	/* the session pixel under the pointer is the one shown there: pan + pointer, every
	 * session pixel reachable */
	for (int p = 0; p < 1470; p++)
	{
		const auto at = sdl::hidpi::pan(static_cast<float>(p), 1470, 5120) + p;
		CHECK(at >= 0 && at < 5120);
	}
	CHECK(sdl::hidpi::pan(1469.0f, 1470, 5120) + 1469 == 5119);
	return true;
}

static bool test_view_names()
{
	CHECK(sdl::hidpi::parseView("fit") == sdl::hidpi::View::Fit);
	CHECK(sdl::hidpi::parseView("actual") == sdl::hidpi::View::Actual);
	CHECK(!sdl::hidpi::parseView("1:1"));
	CHECK(!sdl::hidpi::parseView(""));
	CHECK(std::string(sdl::hidpi::describe(sdl::hidpi::View::Actual)) == "actual");
	CHECK(std::string(sdl::hidpi::describe(sdl::hidpi::View::Fit)) == "fit");
	return true;
}

int main()
{
	if (!test_browser() || !test_stretch() || !test_empty() || !test_shadow_fit() ||
	    !test_one_to_one() || !test_draw() || !test_fixed_size() || !test_pan() ||
	    !test_view_names())
		return -1;
	(void)printf("TestSDLLocalFit: OK\n");
	return 0;
}
