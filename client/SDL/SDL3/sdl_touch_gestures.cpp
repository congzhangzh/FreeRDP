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

#include <algorithm>
#include <cmath>

namespace sdl::touch
{
	bool Action::operator==(const Action& other) const
	{
		return (kind == other.kind) && (x == other.x) && (y == other.y) && (delta == other.delta) &&
		       (fromX == other.fromX) && (fromY == other.fromY) && (factor == other.factor);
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
		a.x = p.x;
		a.y = p.y;
		return a;
	}

	/* the distance of two fingers; a hand's width of noise apart they would zoom wildly */
	float Gestures::spread() const
	{
		if (_fingers.size() != 2)
			return 0.0F;
		const auto& a = _fingers.begin()->second;
		const auto& b = _fingers.rbegin()->second;
		return std::max(std::hypot(a.x - b.x, a.y - b.y),
		                _config.leastSpreadPoints * _config.pixelsPerPoint);
	}

	/* the fingers on the screen changed: what they do next counts from where they are */
	void Gestures::startPair()
	{
		_scrollFrom = centroid();
		_spread = spread();
		_spreadStart = _spread;
		_pinching = false;
		_moved.clear();
	}

	void Gestures::startDrag(std::vector<Action>& out, Point to)
	{
		_state = State::Drag;
		out.push_back(at(Action::Kind::Move, _start));
		out.push_back(at(Action::Kind::LeftDown, _start));
		out.push_back(at(Action::Kind::Move, to));
	}

	/* As far as the finger went, less for a slow one (a small target), more for a fast one: a
	 * phone is smaller than the desktop it shows */
	void Gestures::slide(std::vector<Action>& out, Point to, uint64_t now)
	{
		const float dx = to.x - _slideFrom.x;
		const float dy = to.y - _slideFrom.y;
		if ((dx == 0.0F) && (dy == 0.0F))
			return;
		const auto ms =
		    static_cast<float>(std::max<uint64_t>((now > _slideMs) ? now - _slideMs : 0, 1));
		const float speed = std::hypot(dx, dy) / _config.pixelsPerPoint / ms; /* points per ms */
		const float gain = std::clamp(0.8F + (1.2F * speed), 0.8F, 2.6F);
		_slideFrom = to;
		_slideMs = now;
		out.push_back(at(Action::Kind::Slide, Point{ dx * gain, dy * gain }));
	}

	void Gestures::letGo(std::vector<Action>& out)
	{
		if (_held)
			out.push_back(at(Action::Kind::LeftUp, {}));
		_held = false;
		_heldUntil = 0;
	}

	std::vector<Action> Gestures::tick(uint64_t now)
	{
		std::vector<Action> out;
		if (_held && _fingers.empty() && (now >= _heldUntil))
			letGo(out);
		return out;
	}

	std::optional<uint64_t> Gestures::deadline() const
	{
		if (_held && _fingers.empty())
			return _heldUntil;
		return std::nullopt;
	}

	std::vector<Action> Gestures::down(int64_t finger, float x, float y, uint64_t now)
	{
		/* a tap's time may be over with its timer still on the way */
		auto out = tick(now);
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
				_pair = Pair::None;
				break;
			case State::Slide:
				/* a drag keeps its one finger */
				if (_held)
					break;
				[[fallthrough]];
			case State::Press:
				letGo(out);
				/* a second finger before the first moved: two fingers, a scroll or a tap */
				_state = State::Multi;
				startPair();
				_wheelRest = 0.0F;
				_hwheelRest = 0.0F;
				break;
			case State::Multi:
				/* a third finger: the scroll restarts from the new centre */
				startPair();
				break;
			case State::Done:
				/* one finger stayed after a zoom and the other is back: the zoom goes on */
				if ((_pair == Pair::View) && (_fingers.size() == 2))
				{
					_state = State::Multi;
					startPair();
				}
				break;
			case State::Drag:
				/* the drag keeps its one finger; others are ignored */
				break;
		}
		return out;
	}

	static Action amount(Action::Kind kind, int32_t delta)
	{
		Action a;
		a.kind = kind;
		a.delta = delta;
		return a;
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
			out.push_back(amount(Action::Kind::Wheel, wheel));
		if (hwheel != 0)
			out.push_back(amount(Action::Kind::HWheel, hwheel));
	}

	/* two fingers zoom and move the picture: what was between them stays between them */
	void Gestures::view(std::vector<Action>& out)
	{
		const auto c = centroid();
		const float d = spread();
		/* moving it, the fingers' distance trembles: it zooms from a finger's slop on */
		if (!_pinching && (std::fabs(d - _spreadStart) >= slop()))
		{
			_pinching = true;
			_spread = d;
		}
		Action a = at(Action::Kind::View, c);
		a.fromX = _scrollFrom.x;
		a.fromY = _scrollFrom.y;
		a.factor = (_pinching && (_spread > 0.0F)) ? (d / _spread) : 1.0F;
		if (_pinching)
			_spread = d;
		_scrollFrom = c;
		if ((a.x != a.fromX) || (a.y != a.fromY) || (a.factor != 1.0F))
			out.push_back(a);
	}

	/* two fingers moved, both where they are now */
	void Gestures::pair(std::vector<Action>& out)
	{
		_moved.clear();
		if (!_config.zoom)
		{
			scroll(out);
			return;
		}
		if (_fingers.size() != 2)
			return;
		const auto c = centroid();
		const float move = std::hypot(c.x - _scrollFrom.x, c.y - _scrollFrom.y);
		const float pinch = std::fabs(spread() - _spreadStart);
		switch (_pair)
		{
			case Pair::None:
				if (std::max(move, pinch) < slop())
					return;
				_scrolled = true;
				if (!_config.enlarged && (pinch <= move))
				{
					_pair = Pair::Scroll;
					scroll(out);
					return;
				}
				_pair = Pair::View;
				/* from here on: the picture does not jump by the slop */
				_pinching = pinch > move;
				_scrollFrom = c;
				_spread = spread();
				if (!_pinching)
					_spreadStart = _spread;
				return;
			case Pair::Scroll:
				/* scrolling, the fingers then clearly go apart or together: a zoom after all */
				if (pinch < (4.0F * slop()))
				{
					scroll(out);
					return;
				}
				_pair = Pair::View;
				_pinching = true;
				_scrollFrom = c;
				_spread = spread();
				return;
			case Pair::View:
				view(out);
				return;
		}
	}

	std::vector<Action> Gestures::motion(int64_t finger, float x, float y, uint64_t now)
	{
		std::vector<Action> out;
		auto it = _fingers.find(finger);
		if (it == _fingers.end())
			return out;
		/* The fingers of one moment come one event after the other: two that go down together,
		 * one looked at before the other, seem to part. They are looked at when each has moved,
		 * or when one moves again (the other rests). */
		if ((_state == State::Multi) && (_moved.count(finger) != 0))
			pair(out);
		it->second = Point{ x, y };
		switch (_state)
		{
			case State::Press:
				if (_config.pointer)
				{
					if (std::hypot(x - _start.x, y - _start.y) <
					    (_config.slidePoints * _config.pixelsPerPoint))
						break;
					/* from here on: the pointer does not jump by the slop */
					_state = State::Slide;
					_slideFrom = Point{ x, y };
					_slideMs = now;
					break;
				}
				/* moved: a drag from where the finger went down */
				if ((std::hypot(x - _start.x, y - _start.y) >= slop()) &&
				    (!_config.zoom || ((now - _startMs) >= _config.dragDelayMs)))
					startDrag(out, Point{ x, y });
				break;
			case State::Drag:
				if (finger == _first)
					out.push_back(at(Action::Kind::Move, Point{ x, y }));
				break;
			case State::Slide:
				if (finger == _first)
					slide(out, Point{ x, y }, now);
				break;
			case State::Multi:
				_moved.insert(finger);
				if (_moved.size() >= _fingers.size())
					pair(out);
				break;
			case State::Idle:
			case State::Done:
				break;
		}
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
				if (_config.pointer)
				{
					const bool again = _held;
					letGo(out);
					_state = State::Done;
					if ((now - _startMs) < _config.longPressMs)
					{
						out.push_back(at(Action::Kind::LeftDown, {}));
						_held = true;
						_heldUntil = now + _config.tapHoldMs;
					}
					else if (!again)
						out.push_back(at(Action::Kind::RightClick, {}));
					break;
				}
				/* a quick flick, over before the drag's delay */
				if (std::hypot(x - _start.x, y - _start.y) >= slop())
				{
					startDrag(out, Point{ x, y });
					out.push_back(at(Action::Kind::LeftUp, Point{ x, y }));
					_state = State::Done;
					break;
				}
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
			case State::Slide:
				if (finger == _first)
				{
					slide(out, Point{ x, y }, now);
					letGo(out);
					_state = State::Done;
				}
				break;
			case State::Multi:
				pair(out);
				/* the first finger lifted ends the gesture: a tap when nothing scrolled */
				if (!_scrolled && ((now - _startMs) <= _config.multiTapMs))
				{
					if (_most == 2)
					{
						out.push_back(at(Action::Kind::Move, _start));
						out.push_back(at(Action::Kind::RightClick, _start));
					}
					else if (_most == 3)
						out.push_back(amount(Action::Kind::Keyboard, 0));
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
		letGo(out);
		_fingers.clear();
		_state = State::Idle;
		_most = 0;
		return out;
	}
} // namespace sdl::touch
