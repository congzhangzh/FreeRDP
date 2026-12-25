/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the lines of a lost connection: what they show and take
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

#include "sdl_lost_model.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace sdl::lost
{
	namespace
	{
		/* in points, as in the panel */
		constexpr float textHeight = 19.0F;
		constexpr float pad = 10.0F;
		constexpr float gap = 8.0F;
		constexpr float edge = 8.0F;
		constexpr float buttonHeight = 28.0F;
		constexpr float touchHeight = 44.0F;

		std::string text(CLIENT_LOST_TEXT which)
		{
			/* English only until the client's font has the other languages' letters */
			return client_lost_text(which, "en");
		}

		std::string wordsOf(CLIENT_LOST_STATE state)
		{
			switch (state)
			{
				case CLIENT_LOST_QUIET:
					return text(CLIENT_LOST_TEXT_QUIET);
				case CLIENT_LOST_GONE:
					return text(CLIENT_LOST_TEXT_GONE);
				case CLIENT_LOST_BACK:
					return text(CLIENT_LOST_TEXT_BACK);
				case CLIENT_LOST_ENDED:
					return text(CLIENT_LOST_TEXT_ENDED);
				case CLIENT_LOST_FINE:
				default:
					return {};
			}
		}

		std::vector<std::string> split(const std::string& words, float width,
		                               const Measure& measure)
		{
			std::vector<std::string> lines;
			std::string line;
			for (size_t from = 0; from < words.size();)
			{
				const auto end = std::min(words.find(' ', from), words.size());
				const auto word = words.substr(from, end - from);
				const auto longer = line.empty() ? word : line + " " + word;
				if (!line.empty() && (measure(longer) > width))
				{
					lines.push_back(line);
					line = word;
				}
				else
					line = longer;
				from = end + 1;
			}
			if (!line.empty())
				lines.push_back(line);
			return lines;
		}
	}

	void Line::setUsable(bool usable)
	{
		_usable = usable;
		if (!usable)
			std::ignore = setState(CLIENT_LOST_FINE);
	}

	bool Line::usable() const
	{
		return _usable;
	}

	bool Line::setState(CLIENT_LOST_STATE state, uint64_t now)
	{
		if (!_usable)
			state = CLIENT_LOST_FINE;
		if (state == _state)
			return false;
		_state = state;
		_hidden = false;
		/* what was begun on the old buttons never ends on the new ones */
		_armed = none;
		_hover = none;
		_chosen = none;
		_buttons.clear();
		if (_state == CLIENT_LOST_GONE)
			_buttons.push_back({ Action::Stop, text(CLIENT_LOST_TEXT_STOP), {} });
		else if (_state == CLIENT_LOST_ENDED)
		{
			_buttons.push_back({ Action::Again, text(CLIENT_LOST_TEXT_AGAIN), {} });
			_buttons.push_back({ Action::Close, text(CLIENT_LOST_TEXT_CLOSE), {} });
			_chosen = 0;
			_chosenAt = now;
		}
		return true;
	}

	CLIENT_LOST_STATE Line::state() const
	{
		return _state;
	}

	bool Line::visible() const
	{
		return (_state != CLIENT_LOST_FINE) && !_hidden;
	}

	bool Line::hideBox()
	{
		if (!visible())
			return false;
		_hidden = true;
		_armed = none;
		_hover = none;
		_chosen = none;
		_buttons.clear();
		return true;
	}

	bool Line::darker() const
	{
		return (_state == CLIENT_LOST_GONE) || (_state == CLIENT_LOST_ENDED);
	}

	bool Line::takesInput() const
	{
		return (_state != CLIENT_LOST_FINE) && (_state != CLIENT_LOST_BACK);
	}

	void Line::layout(const Frame& frame, const Measure& measure)
	{
		const float s = frame.scale;
		const auto px = [s](float points) { return std::round(points * s); };
		const float room = frame.width - frame.left - frame.right - (2.0F * px(edge));
		const float inner = std::max(0.0F, room - (2.0F * px(pad)));
		const float high = px(frame.touch ? touchHeight : buttonHeight);
		_lineHeight = px(textHeight);

		float buttons = 0.0F;
		for (auto& b : _buttons)
		{
			b.rect.w = std::ceil(measure(b.text)) + (2.0F * px(pad));
			b.rect.h = high;
			buttons += b.rect.w + ((buttons > 0.0F) ? px(gap) : 0.0F);
		}

		const auto all = wordsOf(_state);
		const float wide = std::ceil(measure(all));
		const float row = wide + ((buttons > 0.0F) ? px(2.0F * gap) + buttons : 0.0F);
		const bool one = row <= inner;
		_words = one ? std::vector<std::string>{ all } : split(all, inner, measure);

		_place = {};
		for (const auto& w : _words)
			_place.w = std::max(_place.w, std::ceil(measure(w)));
		_place.h = _lineHeight * static_cast<float>(_words.size());

		const bool has = !_buttons.empty();
		_box.w = (one ? row : std::max(_place.w, buttons)) + (2.0F * px(pad));
		_box.h = (2.0F * px(pad)) + (one ? std::max(_place.h, has ? high : 0.0F)
		                                 : _place.h + (has ? px(gap) + high : 0.0F));
		_box.x = frame.left + px(edge) + std::max(0.0F, std::round((room - _box.w) / 2.0F));
		_box.y = frame.top + px(edge);

		const float inside = _box.h - (2.0F * px(pad));
		_place.x = _box.x + px(pad);
		_place.y = _box.y + px(pad) + (one ? (inside - _place.h) / 2.0F : 0.0F);
		float x = _box.x + _box.w - px(pad) - buttons;
		for (auto& b : _buttons)
		{
			b.rect.x = x;
			b.rect.y = one ? _box.y + px(pad) : _place.y + _place.h + px(gap);
			x += b.rect.w + px(gap);
		}
	}

	const Rect& Line::box() const
	{
		return _box;
	}

	const std::vector<std::string>& Line::words() const
	{
		return _words;
	}

	const Rect& Line::wordsPlace() const
	{
		return _place;
	}

	float Line::lineHeight() const
	{
		return _lineHeight;
	}

	const std::vector<Button>& Line::buttons() const
	{
		return _buttons;
	}

	bool Line::chosen(size_t button) const
	{
		return button == _chosen;
	}

	bool Line::hovered(size_t button) const
	{
		return button == _hover;
	}

	size_t Line::at(float x, float y) const
	{
		for (size_t i = 0; i < _buttons.size(); i++)
		{
			if (_buttons[i].rect.contains(x, y))
				return i;
		}
		return none;
	}

	Result Line::press(uint32_t button, float x, float y)
	{
		Result result;
		result.taken = takesInput();
		if (!result.taken)
		{
			_held.erase(button); /* its release never came */
			return result;
		}
		_held.insert(button);
		if (button == leftButton)
			_armed = at(x, y);
		return result;
	}

	void Line::takeButton(uint32_t button)
	{
		_held.insert(button);
	}

	Result Line::motion(float x, float y)
	{
		Result result;
		result.taken = takesInput();
		const auto hover = result.taken ? at(x, y) : none;
		result.redraw = hover != _hover;
		_hover = hover;
		return result;
	}

	Result Line::release(uint32_t button, float x, float y)
	{
		Result result;
		result.taken = (_held.erase(button) != 0) || takesInput();
		if (button != leftButton)
			return result;
		if ((_armed != none) && (at(x, y) == _armed))
			result.action = _buttons[_armed].action;
		_armed = none;
		return result;
	}

	Result Line::key(Key key, bool repeat, uint64_t now)
	{
		Result result;
		result.taken = takesInput();
		if (!result.taken || repeat)
			return result;
		const auto before = _chosen;
		const auto count = _buttons.size();
		if ((_state == CLIENT_LOST_ENDED) && (count != 0) && (key != Key::Modifier) &&
		    ((key == Key::Other) || (now < _chosenAt + settleMs)))
		{
			/* somebody types on: the wait begins anew */
			_chosen = 0;
			_chosenAt = now;
		}
		else if ((key == Key::Next) || (key == Key::Previous))
		{
			if (count == 0)
				return result;
			if (_chosen == none)
				_chosen = (key == Key::Next) ? 0 : count - 1;
			else
				_chosen = (_chosen + ((key == Key::Next) ? 1 : count - 1)) % count;
			if (_state == CLIENT_LOST_GONE)
				_chosenAt = now;
		}
		else if (_state == CLIENT_LOST_GONE)
		{
			if ((key == Key::Press) && (_chosen != none) && (now >= _chosenAt + settleMs))
				result.action = _buttons[_chosen].action;
			_chosen = none;
		}
		else if ((key == Key::Press) && (_chosen != none))
			result.action = _buttons[_chosen].action;
		result.redraw = _chosen != before;
		return result;
	}
}
