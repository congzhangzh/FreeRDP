/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: one of the server's screens, picked for this device alone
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

#include "sdl_view_screen.hpp"

#include <algorithm>

namespace sdl::view
{
	std::optional<uint32_t> parseScreen(const std::string& value)
	{
		if (value == "all")
			return 0;
		const auto numbers = overlay::parseScreenNumbers(value);
		if (!numbers || (numbers->size() != 1))
			return std::nullopt;
		return numbers->front();
	}

	std::string screenWord(uint32_t number)
	{
		return (number == 0) ? "all" : std::to_string(number);
	}

	Shown shownScreen(const std::vector<overlay::ServerScreen>& screens, uint32_t number,
	                  Size session)
	{
		Shown out;
		if (number == 0)
			return out;
		const auto found =
		    std::find_if(screens.begin(), screens.end(),
		                 [&](const overlay::ServerScreen& s) { return s.number == number; });
		if (found == screens.end())
		{
			out.missing = screens.empty() ? "the server doesn't tell its screens"
			                              : "the server has no such screen";
			out.waiting = screens.empty();
			return out;
		}
		if (!found->shared)
		{
			out.missing = "not shared by the server";
			return out;
		}

		/* 64 bits: the server's numbers are not checked yet */
		int64_t left = found->left;
		int64_t top = found->top;
		int64_t right = left;
		int64_t bottom = top;
		for (const auto& s : screens)
		{
			if (!s.shared)
				continue;
			left = std::min<int64_t>(left, s.left);
			top = std::min<int64_t>(top, s.top);
			right = std::max<int64_t>(right, int64_t{ s.left } + s.width);
			bottom = std::max<int64_t>(bottom, int64_t{ s.top } + s.height);
		}
		if ((right - left != session.width) || (bottom - top != session.height) ||
		    (found->width == 0) || (found->height == 0))
		{
			out.missing = "the server's screens are changing";
			out.waiting = true;
			return out;
		}
		/* inside the picture, whose size fits an int32_t */
		Part part;
		part.x = static_cast<int32_t>(found->left - left);
		part.y = static_cast<int32_t>(found->top - top);
		part.size = { static_cast<int32_t>(found->width), static_cast<int32_t>(found->height) };
		out.number = number;
		out.part = part;
		return out;
	}

	std::string shownText(const Shown& shown, uint32_t picked)
	{
		std::string text = screenWord(shown.number);
		if (shown.part)
			text += " (" + std::to_string(shown.part->size.width) + "x" +
			        std::to_string(shown.part->size.height) + " at " +
			        std::to_string(shown.part->x) + "," + std::to_string(shown.part->y) + ")";
		else if (!shown.missing.empty())
			text += " (screen " + std::to_string(picked) + ": " + shown.missing + ")";
		return text;
	}

	void ScreenPick::enable(uint32_t number)
	{
		_enabled = true;
		_picked = number;
	}

	bool ScreenPick::enabled() const
	{
		return _enabled;
	}

	void ScreenPick::pick(uint32_t number)
	{
		_picked = number;
		_seen = false;
	}

	uint32_t ScreenPick::picked() const
	{
		return _picked;
	}

	bool ScreenPick::update(const std::vector<overlay::ServerScreen>& screens, Size session,
	                        bool silent)
	{
		const auto before = _shown.part;
		_session = session;
		_silent = silent;
		_shown = shownScreen(screens, _enabled ? _picked : 0, session);
		_seen = _seen || _shown.part.has_value();
		return !(before == _shown.part);
	}

	bool ScreenPick::holdsSize() const
	{
		if (!_enabled || (_picked == 0))
			return false;
		/* nothing was worked out before the first picture: the list is still to come */
		const bool waiting = (_session == Size{}) || _shown.waiting;
		return _seen || (waiting && !_silent);
	}

	const Shown& ScreenPick::shown() const
	{
		return _shown;
	}

	Size ScreenPick::session() const
	{
		return _session;
	}

	std::string ScreenPick::news()
	{
		if (!_enabled)
			return {};
		std::string line = "screen view: shows " + shownText(_shown, _picked);
		if (line == _said)
			return {};
		_said = line;
		return line;
	}
} // namespace sdl::view
