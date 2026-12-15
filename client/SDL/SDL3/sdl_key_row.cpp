/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the keys a phone's keyboard does not have
 *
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

#include "sdl_key_row.hpp"

#include <algorithm>

#include <freerdp/scancode.h>

namespace sdl::keys
{
	const std::vector<Key>& row()
	{
		using Kind = Key::Kind;
		static const std::vector<Key> keys = {
			{ "Esc", RDP_SCANCODE_ESCAPE, Kind::Press },
			{ "Tab", RDP_SCANCODE_TAB, Kind::Press },
			{ "Ctrl", RDP_SCANCODE_LCONTROL, Kind::Hold },
			{ "Alt", RDP_SCANCODE_LMENU, Kind::Hold },
			{ "Shift", RDP_SCANCODE_LSHIFT, Kind::Hold },
			{ "Win", RDP_SCANCODE_LWIN, Kind::Hold },
			{ "\xE2\x86\x90", RDP_SCANCODE_LEFT, Kind::Repeat },
			{ "\xE2\x86\x91", RDP_SCANCODE_UP, Kind::Repeat },
			{ "\xE2\x86\x93", RDP_SCANCODE_DOWN, Kind::Repeat },
			{ "\xE2\x86\x92", RDP_SCANCODE_RIGHT, Kind::Repeat },
			{ "Del", RDP_SCANCODE_DELETE, Kind::Repeat },
			{ "Home", RDP_SCANCODE_HOME, Kind::Press },
			{ "End", RDP_SCANCODE_END, Kind::Press },
			{ "PgUp", RDP_SCANCODE_PRIOR, Kind::Press },
			{ "PgDn", RDP_SCANCODE_NEXT, Kind::Press },
			{ "F1", RDP_SCANCODE_F1, Kind::Press },
			{ "F2", RDP_SCANCODE_F2, Kind::Press },
			{ "F3", RDP_SCANCODE_F3, Kind::Press },
			{ "F4", RDP_SCANCODE_F4, Kind::Press },
			{ "F5", RDP_SCANCODE_F5, Kind::Press },
			{ "F6", RDP_SCANCODE_F6, Kind::Press },
			{ "F7", RDP_SCANCODE_F7, Kind::Press },
			{ "F8", RDP_SCANCODE_F8, Kind::Press },
			{ "F9", RDP_SCANCODE_F9, Kind::Press },
			{ "F10", RDP_SCANCODE_F10, Kind::Press },
			{ "F11", RDP_SCANCODE_F11, Kind::Press },
			{ "F12", RDP_SCANCODE_F12, Kind::Press },
		};
		return keys;
	}

	static void append(std::vector<Event>& to, const std::vector<Event>& more)
	{
		to.insert(to.end(), more.begin(), more.end());
	}

	std::vector<Event> Row::touch(size_t index, bool down)
	{
		const auto& keys = row();
		if (index >= keys.size())
			return {};
		const auto& key = keys[index];
		const uint32_t bit = 1u << index;
		std::vector<Event> events;
		switch (key.kind)
		{
			case Key::Kind::Hold:
				if (!down)
					break;
				_lit ^= bit;
				events.push_back({ key.code, (_lit & bit) != 0 });
				break;
			case Key::Kind::Press:
				if (!down)
					break;
				events = { { key.code, true }, { key.code, false } };
				append(events, used());
				break;
			case Key::Kind::Repeat:
				if (down)
				{
					if (_repeating == index)
						break;
					/* a second finger on another arrow: the first one's key goes up */
					if (_repeating)
						events.push_back({ keys[*_repeating].code, false });
					_repeating = index;
					events.push_back({ key.code, true });
				}
				else if (_repeating == index)
				{
					_repeating.reset();
					events.push_back({ key.code, false });
					append(events, used());
				}
				break;
		}
		return events;
	}

	std::vector<Event> Row::used()
	{
		std::vector<Event> events;
		const auto& keys = row();
		for (size_t i = 0; i < keys.size(); i++)
		{
			if ((_lit & (1u << i)) != 0)
				events.push_back({ keys[i].code, false });
		}
		_lit = 0;
		return events;
	}

	std::vector<Event> Row::release()
	{
		std::vector<Event> events;
		if (_repeating)
			events.push_back({ row()[*_repeating].code, false });
		_repeating.reset();
		append(events, used());
		return events;
	}

	uint32_t Row::lit() const
	{
		return _lit;
	}

	bool isModifier(uint32_t code)
	{
		switch (code)
		{
			case RDP_SCANCODE_LCONTROL:
			case RDP_SCANCODE_RCONTROL:
			case RDP_SCANCODE_LSHIFT:
			case RDP_SCANCODE_RSHIFT:
			case RDP_SCANCODE_LMENU:
			case RDP_SCANCODE_RMENU:
			case RDP_SCANCODE_LWIN:
			case RDP_SCANCODE_RWIN:
				return true;
			default:
				return false;
		}
	}

	void Repeat::down(uint32_t code, uint64_t now)
	{
		/* a lock key held switches once */
		if (isModifier(code) || (code == RDP_SCANCODE_CAPSLOCK) || (code == RDP_SCANCODE_NUMLOCK))
			return;
		_code = code;
		_due = now + delay;
	}

	void Repeat::up(uint32_t code)
	{
		if (code == _code)
			reset();
	}

	void Repeat::reset()
	{
		_code = 0;
		_due.reset();
	}

	std::optional<uint64_t> Repeat::deadline() const
	{
		return _due;
	}

	std::optional<uint32_t> Repeat::tick(uint64_t now)
	{
		if (!_due || (now < *_due))
			return {};
		_due = now + interval;
		return _code;
	}

	void Twice::hardware(uint32_t code, uint64_t now)
	{
		const auto old = [&](const Seen& s) { return (s.code == code) || (s.at + window < now); };
		_seen.erase(std::remove_if(_seen.begin(), _seen.end(), old), _seen.end());
		_seen.push_back({ code, now });
	}

	bool Twice::text(uint32_t code, bool down, uint64_t now)
	{
		const auto it = std::find(_dropped.begin(), _dropped.end(), code);
		if (!down)
		{
			if (it == _dropped.end())
				return false;
			_dropped.erase(it);
			return true;
		}
		const bool twice = std::any_of(_seen.begin(), _seen.end(), [&](const Seen& s)
		                               { return (s.code == code) && (now <= s.at + window); });
		if (twice && (it == _dropped.end()))
			_dropped.push_back(code);
		return twice;
	}
} // namespace sdl::keys
