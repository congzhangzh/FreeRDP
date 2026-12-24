/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what a high pixel density display asks of the server (/sdl-hidpi)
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

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cinttypes>
#include <cstdlib>

#include "sdl_hidpi.hpp"

namespace sdl::hidpi
{
	std::optional<Setting> parse(const std::string& value)
	{
		if (value == "points")
			return Setting{ Mode::Points };
		if (value == "pixels")
			return Setting{ Mode::Pixels };
		const std::string prefix = "scale:";
		if (value.rfind(prefix, 0) != 0)
			return std::nullopt;
		const auto number = value.substr(prefix.size());
		if (number.empty() || (number.size() > 3) ||
		    (number.find_first_not_of("0123456789") != std::string::npos))
			return std::nullopt;
		const auto percent = static_cast<uint32_t>(std::strtoul(number.c_str(), nullptr, 10));
		if ((percent < minPercent) || (percent > maxPercent))
			return std::nullopt;
		return Setting{ Mode::Scale, percent };
	}

	Setting Policy::forDisplay(uint32_t id) const
	{
		const auto it = displays.find(id);
		return (it != displays.end()) ? it->second : fallback;
	}

	std::optional<Policy> parsePolicy(const std::string& value)
	{
		Policy policy;
		bool fallbackSeen = false;
		size_t start = 0;
		while (start <= value.size())
		{
			const auto end = std::min(value.find(',', start), value.size());
			const auto part = value.substr(start, end - start);
			const auto colon = part.find(':');
			const bool byId = (colon != std::string::npos) && (colon > 0) &&
			                  (part.find_first_not_of("0123456789") == colon);
			if (!byId)
			{
				const auto setting = parse(part);
				if (!setting || fallbackSeen)
					return std::nullopt;
				policy.fallback = *setting;
				fallbackSeen = true;
			}
			else
			{
				const auto setting = parse(part.substr(colon + 1));
				if (!setting)
					return std::nullopt;
				errno = 0;
				const unsigned long id = std::strtoul(part.substr(0, colon).c_str(), nullptr, 10);
				if ((errno != 0) || (id > UINT32_MAX))
					return std::nullopt;
				policy.displays[static_cast<uint32_t>(id)] = *setting;
			}
			start = end + 1;
		}
		return policy;
	}

	const char* name(Mode mode)
	{
		switch (mode)
		{
			case Mode::Pixels:
				return "pixels";
			case Mode::Scale:
				return "scale";
			case Mode::Points:
			default:
				return "points";
		}
	}

	std::string describe(const Setting& setting)
	{
		if (setting.mode == Mode::Scale)
			return "scale:" + std::to_string(setting.percent);
		return name(setting.mode);
	}

	int32_t evenRound(double v)
	{
		return static_cast<int32_t>(2 * std::lround(v / 2.0));
	}

	MonitorSize monitorSize(int32_t pointsWidth, int32_t pointsHeight, float density,
	                        float contentScale, const Setting& setting)
	{
		if (!(density > 0.0f))
			density = 1.0f;
		if (!(contentScale > 0.0f))
			contentScale = 1.0f;
		MonitorSize size;
		if (setting.mode == Mode::Scale)
		{
			/* the points times N/100 at scale 100, drawn scaled to the window */
			const double factor = static_cast<double>(setting.percent) / 100.0;
			size.width = evenRound(static_cast<double>(pointsWidth) * factor);
			size.height = evenRound(static_cast<double>(pointsHeight) * factor);
			size.scale = 100;
			return size;
		}
		/* points: one session pixel per point; a display of one pixel per point is the same */
		const float pixels = (setting.mode == Mode::Pixels) ? density : 1.0f;
		size.width = static_cast<int32_t>(std::lround(static_cast<double>(pointsWidth) * pixels));
		size.height = static_cast<int32_t>(std::lround(static_cast<double>(pointsHeight) * pixels));
		size.scale = static_cast<uint32_t>(std::lround(pixels * contentScale * 100.0f));
		return size;
	}

	uint32_t percent(float scale)
	{
		if (!(scale > 0.0f))
			return 100;
		return static_cast<uint32_t>(std::lround(scale * 100.0f));
	}

	std::string listMonitorFields(float contentScale, float density)
	{
		if (!(density > 0.0f))
			density = 1.0f;
		char fields[48] = {};
		(void)std::snprintf(fields, sizeof(fields), "\t%" PRIu32 "%%\t%gx", percent(contentScale),
		                    static_cast<double>(density));
		return fields;
	}

	uint32_t deviceScaleFactor(uint32_t desktopScaleFactor)
	{
		if (desktopScaleFactor >= 180)
			return 180;
		if (desktopScaleFactor >= 140)
			return 140;
		return 100;
	}

	Fit fit(int32_t sessionWidth, int32_t sessionHeight, int32_t windowWidth, int32_t windowHeight,
	        bool keepAspect)
	{
		Fit f;
		if ((sessionWidth <= 0) || (sessionHeight <= 0) || (windowWidth <= 0) ||
		    (windowHeight <= 0))
			return f;
		f.scaleX = static_cast<float>(windowWidth) / static_cast<float>(sessionWidth);
		f.scaleY = static_cast<float>(windowHeight) / static_cast<float>(sessionHeight);
		if (!keepAspect)
			return f;
		const float s = std::min(f.scaleX, f.scaleY);
		f.scaleX = s;
		f.scaleY = s;
		/* in whole pixels, no larger than the window: the float product of the axis that fills
		 * can pass it by a hair (1472 x 1552/1472 = 1552.0001), which floored to -1 cut a row */
		const auto w = std::min(
		    windowWidth, static_cast<int32_t>(std::lround(static_cast<float>(sessionWidth) * s)));
		const auto h = std::min(
		    windowHeight, static_cast<int32_t>(std::lround(static_cast<float>(sessionHeight) * s)));
		f.offsetX = static_cast<float>((windowWidth - w) / 2);
		f.offsetY = static_cast<float>((windowHeight - h) / 2);
		return f;
	}

	std::pair<int32_t, int32_t> windowedSize(int32_t areaWidth, int32_t areaHeight,
	                                         int32_t sessionWidth, int32_t sessionHeight)
	{
		if ((areaWidth <= 0) || (areaHeight <= 0) || (sessionWidth <= 0) || (sessionHeight <= 0))
			return { 0, 0 };
		const double fit =
		    std::min(0.8 * areaWidth / sessionWidth, 0.8 * areaHeight / sessionHeight);
		return { std::max(1, static_cast<int32_t>(std::lround(sessionWidth * fit))),
			     std::max(1, static_cast<int32_t>(std::lround(sessionHeight * fit))) };
	}

	bool isOneToOne(const Fit& f)
	{
		/* exact: a scale of 1 is the quotient of two equal sizes, no rounding */
		return (f.scaleX == 1.0f) && (f.scaleY == 1.0f);
	}

	std::optional<View> parseView(const std::string& value)
	{
		if (value == "fit")
			return View::Fit;
		if (value == "actual")
			return View::Actual;
		return std::nullopt;
	}

	const char* describe(View view)
	{
		return (view == View::Actual) ? "actual" : "fit";
	}

	Draw draw(const DrawInput& in)
	{
		/* the page sizes the canvas, and the session may not follow it: always fitted */
		if (in.inBrowser)
			return (in.smartSizing || !in.multimon) ? Draw::Fit : Draw::Mapped;
		if (in.smartSizing)
			return Draw::Stretch;
		if (in.multimon)
			return Draw::Mapped;
		/* a window that does not ask the server to follow it: scaled to it, as before */
		if (!in.dynamicResolution && !in.fullscreen)
			return ((in.view == View::Actual) && !in.remoteApp) ? Draw::Mapped : Draw::Fit;
		if (in.remoteApp || (in.view == View::Actual))
			return Draw::Mapped;
		/* out of full screen with a server that keeps the display's size: it is the size asked
		 * for, but the window is smaller, and 1:1 would cut it */
		if (in.leftFullscreen && !(in.dynamicResolution && in.displayControl))
			return Draw::Fit;
		if ((in.askedWidth <= 0) || (in.askedHeight <= 0))
			return Draw::Mapped;
		/* a server that rounds the size asked for down a little (to a multiple of 4, 8, 16)
		 * stays 1:1: scaled by 0.99 it would be blurred for a few pixels' edge */
		const auto dw = in.askedWidth - in.sessionWidth;
		const auto dh = in.askedHeight - in.sessionHeight;
		if ((dw >= 0) && (dh >= 0) && (dw <= roundingSlack) && (dh <= roundingSlack))
			return Draw::Mapped;
		return Draw::Fit;
	}

	bool fixedSize(const DrawInput& in)
	{
		/* the page sizes the canvas, /smart-sizing leaves the size to the user */
		if (in.inBrowser || in.smartSizing)
			return false;
		return !in.dynamicResolution && !in.fullscreen && !in.multimon;
	}

	int32_t pan(float pointer, int32_t windowSize, int32_t sessionSize)
	{
		if ((windowSize <= 1) || (sessionSize <= windowSize))
			return 0;
		const float last = static_cast<float>(windowSize - 1);
		const float p = std::clamp(pointer, 0.0f, last);
		const auto range = sessionSize - windowSize;
		const auto v = static_cast<int32_t>(std::lround(p * static_cast<float>(range) / last));
		return std::clamp(v, 0, range);
	}

	std::pair<float, float> toWindow(float x, float y, const Mapping& m)
	{
		return { (x + static_cast<float>(m.offsetX)) * m.scaleX,
			     (y + static_cast<float>(m.offsetY)) * m.scaleY };
	}

	std::pair<float, float> toSession(float x, float y, const Mapping& m)
	{
		const float sx = (m.scaleX > 0.0f) ? m.scaleX : 1.0f;
		const float sy = (m.scaleY > 0.0f) ? m.scaleY : 1.0f;
		return { (x / sx) - static_cast<float>(m.offsetX),
			     (y / sy) - static_cast<float>(m.offsetY) };
	}

	std::string layoutText(uint32_t displayId, const Setting& setting, float density, int32_t width,
	                       int32_t height, uint32_t desktopScale, uint32_t deviceScale)
	{
		if (!(density > 0.0f))
			density = 1.0f;
		char line[160] = {};
		(void)std::snprintf(line, sizeof(line),
		                    "HiDPI: %" PRIu32 " %s (display %gx, %" PRId32 "x%" PRId32
		                    " -> desktop %" PRIu32 "/%" PRIu32 ")",
		                    displayId, describe(setting).c_str(), static_cast<double>(density),
		                    width, height, desktopScale, deviceScale);
		return line;
	}

	std::string overlayText(const Setting& setting, float density)
	{
		char d[32] = {};
		(void)std::snprintf(d, sizeof(d), "%gx", static_cast<double>(density));
		if (setting.mode == Mode::Scale)
			return describe(setting) + " (display " + d + "): the session at the points x " +
			       std::to_string(setting.percent) + " %, drawn to fit";
		if (!(density > 1.0f))
			return std::string(name(setting.mode)) + " (display " + d + ": every pixel)";
		if (setting.mode == Mode::Pixels)
			return std::string("pixels (display ") + d + "): every pixel, the server scales its UI";
		return std::string("points (display ") + d +
		       "): the session in points, the system scales it";
	}
} // namespace sdl::hidpi
