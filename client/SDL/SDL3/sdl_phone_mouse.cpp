/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a mouse on an iPhone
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

#include "sdl_phone_mouse.hpp"

#include <cmath>

namespace sdl::mouse
{
	std::string word(Way way)
	{
		switch (way)
		{
			case Way::Hover:
				return "places";
			case Way::Lock:
				return "lock";
			case Way::Movements:
				return "movements, the first press decides";
			default:
				return "nothing yet";
		}
	}

	static float length(sdl::view::Point p)
	{
		return std::hypot(p.x, p.y);
	}

	void Phone::here(bool is)
	{
		if (is == _here)
			return;
		const bool locked = _locked;
		const auto fingers = _fingers;
		*this = {};
		_here = is;
		_locked = locked;
		/* a finger on the glass stays what it is */
		for (const auto& [id, f] : fingers)
		{
			if (f.state != Held::State::Waits)
				_fingers.emplace(id, f);
		}
	}

	bool Phone::here() const
	{
		return _here;
	}

	void Phone::again()
	{
		_blind = 0.0F;
		_blindMost = probePoints;
	}

	std::vector<Action> Phone::letGo()
	{
		std::vector<Action> actions;
		for (auto& [id, f] : _fingers)
		{
			if (f.state == Held::State::Waits)
				actions.push_back({ Action::Kind::Forget, {}, 0, id });
		}
		_fingers.clear();
		_waiting.clear();
		_slid = {};
		_down.clear();
		_unpaired.reset();
		_inside = false;
		_leaves = false;
		return actions;
	}

	Way Phone::way() const
	{
		return _way;
	}

	bool Phone::wantsLock() const
	{
		return _here && ((_way == Way::Lock) || (_way == Way::Movements));
	}

	bool Phone::ownPointer() const
	{
		return _here &&
		       ((_way == Way::Lock) || ((_way == Way::Movements) && (_system != System::Shows)));
	}

	bool Phone::systemPointer() const
	{
		return _here && _last && !ownPointer();
	}

	void Phone::go(Way way)
	{
		_way = way;
		_blind = 0.0F;
		if (way != Way::Hover)
			_inside = false;
	}

	void Phone::locked(bool is, uint64_t now)
	{
		if (is && !_locked)
			_lockedMs = now;
		_locked = is;
		if (is && (_way == Way::Movements))
			go(Way::Lock);
		else if (!is && (_way == Way::Lock))
			go(Way::Movements);
	}

	const std::optional<Pair>& Phone::pair() const
	{
		return _pair;
	}

	uint64_t Phone::hold() const
	{
		return (_system == System::Unknown) ? twinMs : holdMs;
	}

	bool Phone::isNear(sdl::view::Point p) const
	{
		return _at && (length({ p.x - _at->x, p.y - _at->y }) <= twinPoints);
	}

	/* the place is known: the pointer goes there, and so do the presses that waited for it */
	void Phone::placed(sdl::view::Point p, std::vector<Action>& actions, bool moves)
	{
		const bool same = _at && (_at->x == p.x) && (_at->y == p.y);
		_at = p;
		_last = true;
		_blind = 0.0F;
		_leaves = false;
		_system = System::Shows;
		if (!same)
			actions.push_back({ moves ? Action::Kind::Move : Action::Kind::Jump, p, 0, 0 });
		for (const auto& w : _waiting)
		{
			actions.push_back({ Action::Kind::Press, p, w.button, 0 });
			if (w.released)
				actions.push_back({ Action::Kind::Release, p, w.button, 0 });
			else
				_down[w.button] = false;
		}
		_waiting.clear();
		_slid = {};
	}

	std::vector<Action> Phone::hover(sdl::view::Point p, uint64_t now)
	{
		std::vector<Action> actions;
		if (_locked && (_way != Way::Hover))
		{
			/* told before the lock and read after it; one that still moves later is real */
			const bool moves = _at && !((_at->x == p.x) && (_at->y == p.y));
			if (!moves || (now < _lockedMs + 500))
			{
				_at = p;
				return actions;
			}
		}
		_here = true;
		if (_way != Way::Hover)
			go(Way::Hover);
		_blindMost = lostPoints;
		const bool waited = !_waiting.empty();
		const bool moves = _inside && !waited;
		_inside = true;
		placed(p, actions, moves);
		if (waited)
			_unpaired = now;
		return actions;
	}

	void Phone::hoverEnd(uint64_t now)
	{
		if (!_inside)
			return;
		_inside = false;
		_leftMs = now;
		/* a press ends it too: the pointer did not leave */
		_leaves = _down.empty();
	}

	void Phone::told(sdl::view::Point by)
	{
		if (!_here || _locked || (_way == Way::Lock))
			return;
		if (_way == Way::Movements)
		{
			_last = true;
			return;
		}
		_blind += length(by);
		if (_blind < _blindMost)
			return;
		/* places came before: that pointer may be gone */
		_system = System::Unknown;
		go(Way::Movements);
		_last = true;
	}

	std::vector<Action> Phone::slide(sdl::view::Point by)
	{
		if (_way == Way::Movements)
			_last = true;
		if (!ownPointer())
			return {};
		if (!_waiting.empty())
		{
			/* a press counts where the pointer was: the way since then goes after it */
			_slid.x += by.x;
			_slid.y += by.y;
			return {};
		}
		return { { Action::Kind::Slide, by, 0, 0 } };
	}

	std::vector<Action> Phone::button(uint8_t button, bool down, uint64_t now)
	{
		std::vector<Action> actions;
		if (!down)
		{
			for (auto& w : _waiting)
			{
				if (w.button == button)
					w.released = true;
			}
			const auto it = _down.find(button);
			if (it == _down.end())
				return actions;
			actions.push_back({ it->second ? Action::Kind::ReleaseOwn : Action::Kind::Release,
			                    _at.value_or(sdl::view::Point{}), button, 0 });
			_down.erase(it);
			return actions;
		}
		_noTwins = false;
		_leaves = false;
		if ((_way == Way::Lock) || ((_way == Way::Movements) && (_system == System::None)))
		{
			if (_way == Way::Movements)
				_unpaired = now;
			_down[button] = true;
			actions.push_back({ Action::Kind::PressOwn, {}, button, 0 });
			return actions;
		}
		for (auto& [id, f] : _fingers)
		{
			if (f.state == Held::State::Waits)
			{
				/* its finger came first */
				_pair = Pair{ true, false, now - f.since };
				f.state = Held::State::Ours;
				actions.push_back({ Action::Kind::Forget, {}, 0, id });
				_waiting.push_back({ button, now, false });
				placed(f.at, actions);
				if (f.ended)
					_fingers.erase(id);
				return actions;
			}
			/* it went on as a finger already: that is this press */
			if ((f.state == Held::State::Passed) && (now <= f.since + twinMs))
			{
				_pair = Pair{ true, false, now - f.since };
				return actions;
			}
		}
		if (_at && (_inside || ((_way == Way::Hover) && (now <= _leftMs + holdMs))))
		{
			_last = true;
			_unpaired = now;
			_down[button] = false;
			actions.push_back({ Action::Kind::Press, *_at, button, 0 });
			return actions;
		}
		_waiting.push_back({ button, now, false });
		return actions;
	}

	std::vector<Action> Phone::finger(int64_t id, Finger phase, sdl::view::Point p, uint64_t now,
	                                  Verdict& verdict)
	{
		std::vector<Action> actions;
		verdict = Verdict::Pass;
		if (phase == Finger::Down)
		{
			Held f;
			f.since = now;
			f.at = p;
			if (!_here || (_way == Way::Lock))
				;
			else if (!_waiting.empty())
			{
				f.state = Held::State::Ours;
				_pair = Pair{ true, true, now - _waiting.front().since };
				placed(p, actions);
			}
			else if (_unpaired && (now <= *_unpaired + twinMs) && (ownPointer() || isNear(p)))
			{
				f.state = Held::State::Ours;
				_pair = Pair{ true, true, now - *_unpaired };
				_unpaired.reset();
				placed(p, actions);
			}
			else if (!_noTwins && (!_inside || isNear(p)))
				f.state = Held::State::Waits;
			_fingers[id] = f;
			if (f.state == Held::State::Passed)
				_last = false;
			verdict = (f.state == Held::State::Passed)  ? Verdict::Pass
			          : (f.state == Held::State::Waits) ? Verdict::Hold
			                                            : Verdict::Ours;
			return actions;
		}
		const auto it = _fingers.find(id);
		if (it == _fingers.end())
			return actions;
		auto& f = it->second;
		const bool up = phase == Finger::Up;
		f.at = p;
		switch (f.state)
		{
			case Held::State::Waits:
				verdict = Verdict::Hold;
				f.ended = up;
				return actions;
			case Held::State::Ours:
				verdict = Verdict::Ours;
				placed(p, actions);
				break;
			default:
				break;
		}
		if (up)
			_fingers.erase(it);
		return actions;
	}

	std::vector<Action> Phone::tick(uint64_t now)
	{
		std::vector<Action> actions;
		for (auto it = _fingers.begin(); it != _fingers.end();)
		{
			auto& f = it->second;
			if ((f.state == Held::State::Waits) && (now >= f.since + hold()))
			{
				f.state = Held::State::Passed;
				_noTwins = true;
				_last = false;
				actions.push_back({ Action::Kind::Replay, f.at, 0, it->first });
				if (f.ended)
				{
					it = _fingers.erase(it);
					continue;
				}
			}
			++it;
		}
		for (auto it = _waiting.begin(); it != _waiting.end();)
		{
			if (now >= it->since + twinMs)
			{
				if (ownPointer())
				{
					/* no finger came of it: iOS has no pointer here, the client's counts */
					_system = System::None;
					actions.push_back({ Action::Kind::PressOwn, {}, it->button, 0 });
					if (it->released)
						actions.push_back({ Action::Kind::ReleaseOwn, {}, it->button, 0 });
					else
						_down[it->button] = true;
				}
				else
					actions.push_back({ Action::Kind::Lost, {}, it->button, 0 });
				_pair = Pair{};
				it = _waiting.erase(it);
			}
			else
				++it;
		}
		if (_waiting.empty() && ((_slid.x != 0.0F) || (_slid.y != 0.0F)))
		{
			if (ownPointer())
				actions.push_back({ Action::Kind::Slide, _slid, 0, 0 });
			_slid = {};
		}
		if (_leaves && (now >= _leftMs + twinMs))
		{
			_leaves = false;
			if (_at)
				actions.push_back({ Action::Kind::Edge, *_at, 0, 0 });
		}
		if (_unpaired && (now >= *_unpaired + twinMs))
		{
			_pair = Pair{};
			_unpaired.reset();
		}
		return actions;
	}

	std::optional<uint64_t> Phone::deadline() const
	{
		std::optional<uint64_t> due;
		const auto sooner = [&due](uint64_t t)
		{
			if (!due || (t < *due))
				due = t;
		};
		for (const auto& [id, f] : _fingers)
		{
			if (f.state == Held::State::Waits)
				sooner(f.since + hold());
		}
		for (const auto& w : _waiting)
			sooner(w.since + twinMs);
		if (_unpaired)
			sooner(*_unpaired + twinMs);
		if (_leaves)
			sooner(_leftMs + twinMs);
		return due;
	}
} // namespace sdl::mouse
