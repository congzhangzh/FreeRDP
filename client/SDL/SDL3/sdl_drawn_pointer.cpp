/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the pointer the client draws itself (a finger as a touchpad)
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

#include "sdl_drawn_pointer.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace sdl::view
{
	/* a usual pointer is 32 pixels high, its arrow about two thirds of that: never under this
	 * many points for the 32 */
	static constexpr float leastPoints = 24.0F;
	static constexpr float usualHeight = 32.0F;

	/* a slow connection's round trip, and some */
	static constexpr uint64_t echoMs = 1000;

	std::optional<Finger> parseFinger(const std::string& value)
	{
		if (value == "touch")
			return Finger::Touch;
		if (value == "pointer")
			return Finger::Pointer;
		return std::nullopt;
	}

	std::string fingerWord(Finger finger)
	{
		return (finger == Finger::Pointer) ? "pointer" : "touch";
	}

	PointerImage arrow()
	{
		/* # black, . white, the rest is clear */
		static constexpr std::array<const char*, 19> rows = {
			"#           ", "##          ", "#.#         ", "#..#        ", "#...#       ",
			"#....#      ", "#.....#     ", "#......#    ", "#.......#   ", "#........#  ",
			"#.........# ", "#......#####", "#...#..#    ", "#..##..#    ", "#.#  #..#   ",
			"##   #..#   ", "#     #..#  ", "      #..#  ", "       ##   "
		};
		PointerImage image;
		image.size = { 12, static_cast<int32_t>(rows.size()) };
		image.pixels.reserve(rows.size() * 12 * 4);
		for (const char* row : rows)
		{
			for (size_t x = 0; x < 12; x++)
			{
				const uint8_t colour = (row[x] == '.') ? 0xFF : 0x00;
				const uint8_t alpha = (row[x] == ' ') ? 0x00 : 0xFF;
				image.pixels.insert(image.pixels.end(), { colour, colour, colour, alpha });
			}
		}
		return image;
	}

	Point DrawnPointer::at() const
	{
		return _at.value_or(Point{});
	}

	void DrawnPointer::place(Point p)
	{
		_at = p;
	}

	bool DrawnPointer::tell(Point p, uint64_t now)
	{
		if (_slidMs && (now < (*_slidMs + echoMs)))
			return false;
		_at = p;
		return true;
	}

	Point DrawnPointer::atOr(const sdl::hidpi::Fit& fit, Size window) const
	{
		if (_at || !(fit.scaleX > 0.0F) || !(fit.scaleY > 0.0F))
			return at();
		return toSession(fit, { static_cast<float>(window.width) / 2.0F,
		                        static_cast<float>(window.height) / 2.0F });
	}

	bool DrawnPointer::placed() const
	{
		return _at.has_value();
	}

	void DrawnPointer::slide(Point by, const sdl::hidpi::Fit& fit, const Part& part, Size window,
	                         uint64_t now)
	{
		if (!(fit.scaleX > 0.0F) || !(fit.scaleY > 0.0F) || (window.width <= 0) ||
		    (window.height <= 0))
			return;
		const auto first = toSession(fit, {});
		const auto last = toSession(
		    fit, { static_cast<float>(window.width - 1), static_cast<float>(window.height - 1) });
		_slidMs = now;
		auto p = inPart(part, atOr(fit, window));
		p.x = std::clamp(p.x, first.x, std::max(first.x, last.x));
		p.y = std::clamp(p.y, first.y, std::max(first.y, last.y));
		_at = inPart(part, { p.x + (by.x / fit.scaleX), p.y + (by.y / fit.scaleY) });
	}

	Rect pointerRect(Point at, Point spot, Size image, float scale, float density)
	{
		const auto width = static_cast<float>(image.width);
		const auto height = static_cast<float>(image.height);
		const float k = std::max(scale, leastPoints * density / std::max(height, usualHeight));
		return { at.x - (spot.x * k), at.y - (spot.y * k), width * k, height * k };
	}
} // namespace sdl::view
