/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: fit wrapped text into a box, test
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

#include "../dialogs/sdl_text_fit.hpp"

static int fails = 0;

static void check(bool ok, const char* what)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s\n", what);
		fails++;
	}
}

/* a font of 30 px per character and 80 px per line, wrapped at whole characters */
static bool measure(size_t chars, float wrap, float& w, float& h)
{
	const size_t perLine = std::max<size_t>(1, static_cast<size_t>(wrap / 30.0f));
	const size_t lines = (chars + perLine - 1) / perLine;
	w = 30.0f * static_cast<float>(std::min(chars, perLine));
	h = 80.0f * static_cast<float>(lines);
	return true;
}

static std::string format(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	auto s = sdl::text_fit::vformat(fmt, ap);
	va_end(ap);
	return s;
}

int main()
{
	/* the dialog's text whole: at 127, 128 and 300 bytes the last character stays */
	for (const size_t n : { size_t(1), size_t(127), size_t(128), size_t(129), size_t(300) })
	{
		const std::string want = std::string(n - 1, 'x') + ")";
		const auto got = format("%s", want.c_str());
		check(got == want, "vformat keeps every character, the last one too");
	}
	check(format("%s %d", "exit code", 162) == "exit code 162", "vformat formats");
	check(format("%s", "").empty(), "an empty text");

	using sdl::text_fit::fit;
	/* the dialog's text box: 590 x 185 (600 x 300, padding, the button) */
	const float boxW = 590.0f;
	const float boxH = 185.0f;

	/* the strict sentence of the owner's kit test, ~260 characters: it was cut after 3 lines */
	const auto f =
	    fit(boxW, boxH, [](float wrap, float& w, float& h) { return measure(260, wrap, w, h); });
	float w = 0.0f;
	float h = 0.0f;
	(void)measure(260, f.wrap, w, h);
	(void)fprintf(stderr, "260 chars: wrap %.0f, scale %.3f, drawn %.0f x %.0f\n", f.wrap, f.scale,
	              w * f.scale, h * f.scale);
	check(h * f.scale <= boxH + 0.5f, "a long text: all of its lines in the box's height");
	check(w * f.scale <= boxW + 0.5f, "and in its width");
	check(f.scale < 1.0f, "drawn smaller, never cut");
	check(f.scale > 0.2f, "still readable: wrapped wider, not only shrunk");

	/* a short text keeps the font's size */
	const auto s =
	    fit(boxW, boxH, [](float wrap, float& w, float& h) { return measure(10, wrap, w, h); });
	check(std::fabs(s.scale - 1.0f) < 0.001f, "a short text: the font's own size");
	check(std::fabs(s.wrap - boxW) < 0.001f, "wrapped at the box's width");

	/* a measure that cannot tell: the box's width, no scaling */
	const auto n = fit(boxW, boxH, [](float, float&, float&) { return false; });
	check((n.wrap == boxW) && (n.scale == 1.0f), "no measure: as before");
	check(fit(0.0f, boxH, [](float wrap, float& w, float& h) { return measure(10, wrap, w, h); })
	              .scale == 1.0f,
	      "an empty box: nothing to fit");

	if (fails == 0)
		(void)printf("TestSDLTextFit: all passed\n");
	return fails == 0 ? 0 : 1;
}
