/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a finger as a mouse, for a server without the touch channel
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

#include "sdl_touch_gestures.hpp"

#include <cmath>

namespace sdl::touch
{
	bool Action::operator==(const Action& other) const
	{
		return (kind == other.kind) && (x == other.x) && (y == other.y) && (delta == other.delta);
	}

	Gestures::Gestures(Config config) : _config(config)
	{
	}

	void Gestures::setConfig(const Config& config)
	{
		_config = config;
	}

	bool Gestures::idle() const
	{
		return _fingers.empty();
	}

	float Gestures::slop() const
	{
		return _config.slopPoints * _config.pixelsPerPoint;
	}

	Gestures::Point Gestures::centroid() const
	{
		Point c;
		if (_fingers.empty())
			return c;
		for (const auto& [id, p] : _fingers)
		{
			c.x += p.x;
			c.y += p.y;
		}
		c.x /= static_cast<float>(_fingers.size());
		c.y /= static_cast<float>(_fingers.size());
		return c;
	}

	Action Gestures::at(Action::Kind kind, Point p)
	{
		Action a;
		a.kind = kind;
		a.x = static_cast<int32_t>(std::lround(p.x));
		a.y = static_cast<int32_t>(std::lround(p.y));
		return a;
	}

	std::vector<Action> Gestures::down(int64_t finger, float x, float y, uint64_t now)
	{
		std::vector<Action> out;
		_fingers[finger] = Point{ x, y };
		_most = std::max(_most, _fingers.size());
		switch (_state)
		{
			case State::Idle:
				_state = State::Press;
				_first = finger;
				_start = Point{ x, y };
				_startMs = now;
				_most = 1;
				_scrolled = false;
				break;
			case State::Press:
				/* a second finger before the first moved: two fingers, a scroll or a tap */
				_state = State::Multi;
				_scrollFrom = centroid();
				_wheelRest = 0.0F;
				_hwheelRest = 0.0F;
				break;
			case State::Multi:
				/* a third finger: the scroll restarts from the new centre */
				_scrollFrom = centroid();
				break;
			case State::Drag:
			case State::Done:
				/* the drag keeps its one finger; others are ignored */
				break;
		}
		return out;
	}

	void Gestures::scroll(std::vector<Action>& out)
	{
		/* scrolling is two fingers; three are a tap or nothing */
		if (_fingers.size() != 2)
			return;
		const auto c = centroid();
		const float dx = c.x - _scrollFrom.x;
		const float dy = c.y - _scrollFrom.y;
		if (!_scrolled && (std::hypot(dx, dy) < slop()))
			return;
		_scrolled = true;
		_scrollFrom = c;
		const float perPixel = _config.wheelPerPoint / _config.pixelsPerPoint;
		/* the picture follows the fingers: down scrolls up (positive), left scrolls right */
		_wheelRest += dy * perPixel;
		_hwheelRest += -dx * perPixel;
		const auto wheel = static_cast<int32_t>(_wheelRest);
		const auto hwheel = static_cast<int32_t>(_hwheelRest);
		_wheelRest -= static_cast<float>(wheel);
		_hwheelRest -= static_cast<float>(hwheel);
		if (wheel != 0)
			out.push_back(Action{ Action::Kind::Wheel, 0, 0, wheel });
		if (hwheel != 0)
			out.push_back(Action{ Action::Kind::HWheel, 0, 0, hwheel });
	}

	std::vector<Action> Gestures::motion(int64_t finger, float x, float y, uint64_t now)
	{
		std::vector<Action> out;
		auto it = _fingers.find(finger);
		if (it == _fingers.end())
			return out;
		it->second = Point{ x, y };
		switch (_state)
		{
			case State::Press:
				if (std::hypot(x - _start.x, y - _start.y) >= slop())
				{
					/* moved: a drag from where the finger went down */
					_state = State::Drag;
					out.push_back(at(Action::Kind::Move, _start));
					out.push_back(at(Action::Kind::LeftDown, _start));
					out.push_back(at(Action::Kind::Move, Point{ x, y }));
				}
				break;
			case State::Drag:
				if (finger == _first)
					out.push_back(at(Action::Kind::Move, Point{ x, y }));
				break;
			case State::Multi:
				scroll(out);
				break;
			case State::Idle:
			case State::Done:
				break;
		}
		(void)now;
		return out;
	}

	std::vector<Action> Gestures::up(int64_t finger, float x, float y, uint64_t now)
	{
		std::vector<Action> out;
		auto it = _fingers.find(finger);
		if (it == _fingers.end())
			return out;
		it->second = Point{ x, y };
		switch (_state)
		{
			case State::Press:
				/* lifted without moving: a tap, or a long press */
				out.push_back(at(Action::Kind::Move, _start));
				if ((now - _startMs) >= _config.longPressMs)
					out.push_back(at(Action::Kind::RightClick, _start));
				else
				{
					out.push_back(at(Action::Kind::LeftDown, _start));
					out.push_back(at(Action::Kind::LeftUp, _start));
				}
				_state = State::Done;
				break;
			case State::Drag:
				if (finger == _first)
				{
					out.push_back(at(Action::Kind::Move, Point{ x, y }));
					out.push_back(at(Action::Kind::LeftUp, Point{ x, y }));
					_state = State::Done;
				}
				break;
			case State::Multi:
				scroll(out);
				/* the first finger lifted ends the gesture: a tap when nothing scrolled */
				if (!_scrolled && ((now - _startMs) <= _config.multiTapMs))
				{
					if (_most == 2)
					{
						out.push_back(at(Action::Kind::Move, _start));
						out.push_back(at(Action::Kind::RightClick, _start));
					}
					else if (_most == 3)
						out.push_back(Action{ Action::Kind::Keyboard, 0, 0, 0 });
				}
				_state = State::Done;
				break;
			case State::Idle:
			case State::Done:
				break;
		}
		_fingers.erase(finger);
		if (_fingers.empty())
		{
			_state = State::Idle;
			_most = 0;
		}
		return out;
	}

	std::vector<Action> Gestures::cancel()
	{
		std::vector<Action> out;
		if ((_state == State::Drag) && (_fingers.count(_first) != 0))
			out.push_back(at(Action::Kind::LeftUp, _fingers[_first]));
		_fingers.clear();
		_state = State::Idle;
		_most = 0;
		return out;
	}
} // namespace sdl::touch
