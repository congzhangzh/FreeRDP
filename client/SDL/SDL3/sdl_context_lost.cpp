/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the lines of a lost connection in the session windows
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

#include <cstdlib>
#include <string>
#include <utility>

#include <freerdp/input.h>

#include "sdl_context.hpp"
#include "sdl_utils.hpp"

/* The part of SdlContext that shows what became of a lost connection (sdl_lost_model.hpp): one box
 * for the client, drawn in every window of the session. */

using sdl::lost::Action;
using sdl::lost::Line;

#if defined(SDL_CONTROL_TEST_HOOKS)
/* FREERDP_SDL_LOST_TEST="3000=1,5000=2,9000=3": the states of CLIENT_LOST_STATE at these ms after
 * the windows came, without a lost connection. Stop then shows 4, Connect again 2 */
static Uint32 lostTest(void* userdata, SDL_TimerID /* id */, Uint32 interval)
{
	static const Uint64 begin = SDL_GetTicks();
	static std::string todo = std::getenv("FREERDP_SDL_LOST_TEST");
	auto* sdl = static_cast<SdlContext*>(userdata);
	const auto show = [sdl](int state)
	{
		if ((state == CLIENT_LOST_FINE) || (state == CLIENT_LOST_BACK))
			std::ignore = freerdp_input_hold(sdl->context()->input, FALSE);
		const bool shown = sdl->lostShow(static_cast<CLIENT_LOST_STATE>(state));
		WLog_Print(sdl->getWLog(), WLOG_INFO, "lost: test shows %d: %s", state,
		           shown ? "yes" : "no");
	};
	switch (sdl->lostAsked())
	{
		case Action::Stop:
			show(CLIENT_LOST_ENDED);
			break;
		case Action::Again:
			show(CLIENT_LOST_GONE);
			break;
		default:
			break;
	}
	char* rest = nullptr;
	const auto due = std::strtoull(todo.c_str(), &rest, 10);
	if (rest && (*rest == '=') && (SDL_GetTicks() - begin >= due))
	{
		const auto state = static_cast<int>(std::strtol(rest + 1, &rest, 10));
		todo = (*rest == ',') ? std::string(rest + 1) : std::string();
		show(state);
	}
	return interval;
}
#endif

void SdlContext::lostCreate()
{
	if (_lost)
	{
		lostWindows();
		return;
	}
	_lost = std::make_unique<Line>();
	_lost->setUsable(false);
	lostWindows();
	if (!_lostUsable)
		WLog_Print(_log, WLOG_WARN, "lost: no window can show the lines of a lost connection");
#if defined(SDL_CONTROL_TEST_HOOKS)
	if (std::getenv("FREERDP_SDL_LOST_TEST"))
		_lostTimer = SDL_AddTimer(50, lostTest, this);
#endif
}

/* Windows came or went, also while a line is up: a new one shows it at once */
void SdlContext::lostWindows()
{
	if (!_lost)
		return;
	bool usable = false;
	for (auto& [id, window] : _windows)
	{
		window.setLost(_lost.get(), id == _lostWindow);
		usable = (!window.closed() && window.placeLost()) || usable;
	}
	/* windows that go while a line is up take nothing back: the caller learns it from lostShow() */
	if (usable)
		_lost->setUsable(true);
	_lostUsable = usable;
	if (_lost->visible())
		lostRedraw();
}

bool SdlContext::lostShow(CLIENT_LOST_STATE state)
{
	if (!_lostUsable)
		return false;
	const auto before = _lostState.exchange(state);
	if (!sdl_push_user_event(SDL_EVENT_USER_LOST))
	{
		_lostState = before;
		return false;
	}
	/* last: what can't be shown holds nothing back */
	if ((state != CLIENT_LOST_FINE) && (state != CLIENT_LOST_BACK))
		std::ignore = freerdp_input_hold(context()->input, TRUE);
	return true;
}

Action SdlContext::lostAsked()
{
	return _lostAsked.exchange(Action::None);
}

void SdlContext::lostTick()
{
	if (!_lost)
		return;
	const bool took = _lost->takesInput();
	if (!_lost->setState(_lostState))
		return;
	const bool takes = _lost->takesInput();
	WLog_Print(_log, WLOG_INFO, "lost: the window shows %d", static_cast<int>(_lost->state()));
	if (takes && !took)
	{
		if (_panel && _panel->open() && !panelKey(sdl::panel::Key::Close))
			WLog_Print(_log, WLOG_WARN, "lost: the panel could not be closed");
		const auto buttons = SDL_GetMouseState(nullptr, nullptr);
		for (uint32_t button = 1; button <= 5; button++)
		{
			if ((buttons & SDL_BUTTON_MASK(button)) != 0)
				_lost->takeButton(button);
		}
		_input.lostOpened();
	}
	else if (took && !takes && !_input.lostClosed())
		WLog_Print(_log, WLOG_WARN, "lost: the lock keys could not be set");
	if (_panel)
		_panel->setBlocked(takes);
	if (std::exchange(_lostCursor, takes) != takes)
	{
		if (!restoreCursor())
			WLog_Print(_log, WLOG_WARN, "lost: the pointer could not be changed");
	}
	lostRedraw();
}

void SdlContext::lostRedraw()
{
	auto* const overlay = overlayWindow();
	for (auto& [id, window] : _windows)
	{
		window.setLost(_lost.get(), id == _lostWindow);
		if (!window.parked())
			window.updateSurface((&window == overlay) ? &_overlay : nullptr);
	}
}

bool SdlContext::lostSettle(const sdl::lost::Result& result)
{
	switch (result.action)
	{
		case Action::Stop:
		case Action::Again:
			WLog_Print(_log, WLOG_INFO, "lost: %s pressed",
			           (result.action == Action::Stop) ? "Stop" : "Connect again");
			_lostAsked = result.action;
			break;
		case Action::Close:
			WLog_Print(_log, WLOG_INFO, "lost: Close pressed");
			std::ignore = abortConnect();
			break;
		case Action::None:
		default:
			break;
	}
	if (result.redraw)
		lostRedraw();
	return result.taken;
}

bool SdlContext::lostKey(sdl::lost::Key key, bool repeat)
{
	if (_lost)
		std::ignore = lostSettle(_lost->key(key, repeat, SDL_GetTicks()));
	return true;
}

/* The windows may differ in size: the box is placed as in the one an event is for. */
bool SdlContext::lostMotion(SDL_WindowID id, float x, float y)
{
	if (!_lost)
		return false;
	auto* window = getWindowForId(id);
	if (_lost->takesInput() && window)
	{
		_lostWindow = id;
		std::ignore = window->placeLost();
	}
	return lostSettle(_lost->motion(x, y));
}

bool SdlContext::lostButton(const SDL_MouseButtonEvent& ev)
{
	if (!_lost)
		return false;
	auto* window = getWindowForId(ev.windowID);
	if (_lost->takesInput() && window)
		std::ignore = window->placeLost();
	return lostSettle((ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
	                      ? _lost->press(ev.button, ev.x, ev.y)
	                      : _lost->release(ev.button, ev.x, ev.y));
}

bool SdlContext::lostFinger(const SDL_TouchFingerEvent& ev, float x, float y)
{
	if (!_lost)
		return false;
	auto* window = getWindowForId(ev.windowID);
	if (_lost->takesInput() && window)
		std::ignore = window->placeLost();
	if (ev.type == SDL_EVENT_FINGER_DOWN)
	{
		if (!_lost->takesInput())
			return false;
		/* one finger presses, the others beside it do nothing */
		const bool first = _lostFingers.empty();
		_lostFingers.insert(ev.fingerID);
		return !first || lostSettle(_lost->press(Line::leftButton, x, y));
	}
	const bool ours = _lostFingers.count(ev.fingerID) != 0;
	if (ev.type == SDL_EVENT_FINGER_MOTION)
		return ours || _lost->takesInput();
	/* one that went down in the session: the client's touch code learns its end, the library
	 * holds it back */
	if (!ours)
		return false;
	_lostFingers.erase(ev.fingerID);
	if (_lostFingers.empty())
		std::ignore = lostSettle(_lost->release(Line::leftButton, x, y));
	return true;
}
