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

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>

#include <freerdp/client/lost.h>
#include <freerdp/freerdp.h>
#include <freerdp/input.h>

#include "sdl_context.hpp"
#include "sdl_lost_refusal.hpp"
#include "sdl_utils.hpp"
#include "sdl_events_of.hpp"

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
	const sdl::events::Of of(_session);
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
	if (_lostRefused)
	{
		if (_lost->hideBox())
			lostRedraw();
		_lostShown.set();
		return;
	}
	const bool took = _lost->takesInput();
	if (!_lost->setState(_lostState, SDL_GetTicks()))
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
	/* what a new connection is told of the keyboard and the pointer was held back until now */
	if (!takes && _lostNew.exchange(false))
	{
		_lostFocus = true;
		_lostWake.set();
	}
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

void SdlContext::lostPress(Action action)
{
	{
		/* the login that runs, never the connection it may just have made */
		const std::scoped_lock lock(_lostLoginLock);
		_lostAsked = action;
		if (_lostLoginRuns && (action == Action::Stop))
			std::ignore = freerdp_abort_connect_context(context());
	}
	_lostWake.set();
}

bool SdlContext::lostSettle(const sdl::lost::Result& result)
{
	switch (result.action)
	{
		case Action::Stop:
		case Action::Again:
			WLog_Print(_log, WLOG_INFO, "lost: %s pressed",
			           (result.action == Action::Stop) ? "Stop" : "Connect again");
			lostPress(result.action);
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

/* The session's thread: it alone reads the connection's signs of life, asks the rules
 * (client_lost_step()) and ends the connection. */

/* a key goes out on SDL's thread, the session's does not wake up for it: that something waits for
 * an answer is seen at the next look, so much later at most */
static constexpr DWORD lostLookMs = 500;
/* a picture may come in many pieces: not each is a look */
static constexpr Uint64 lostSampleMs = 100;
/* the device's addresses: at each look, but not at each piece of a picture */
static constexpr Uint64 lostAddressMs = 400;

/* a new connection counts without a picture after this: a minimized window gets none */
static constexpr Uint64 lostPictureMs = 5000;

void SdlContext::lostBegin()
{
	_lostRules.reset();
	_lostKnock.reset();
	_lostKnown = false;
	_lostNoAddress = false;
	_lostAddressAt = 0;
	_lostLoginAt = 0;
	_lostAsked = Action::None; /* pressed for the connection before */
	lostRelease();
	/* as without lines: who does not want to be connected again, and /control, which has nobody to
	 * look at them. The test hook shows its own states. */
#if defined(SDL_PLATFORM_LINUX)
	_lostWanted = !_control && (_lostTimer == 0) &&
	              freerdp_settings_get_bool(context()->settings, FreeRDP_AutoReconnectionEnabled);
#else
	_lostWanted = false; /* not yet: over TCP nothing is known of the server there */
#endif
}

DWORD SdlContext::lostEvents(HANDLE* handles, DWORD room) const
{
	DWORD count = 0;
	if (_lostWanted && (count < room))
		handles[count++] = _lostWake.handle();
	if (_lostKnock && (count < room))
		handles[count++] = freerdp_knock_get_event(_lostKnock.get());
	return count;
}

DWORD SdlContext::lostWait() const
{
	if (!_lostRules || (!_lostKnown && (client_lost_state(_lostRules.get()) == CLIENT_LOST_FINE)))
		return INFINITE;
	const DWORD wait = client_lost_wait(_lostRules.get(), SDL_GetTicks());
	return (_lostFront || (_lostLoginAt != 0)) ? std::min(wait, lostLookMs) : wait;
}

/* @return false when nothing can be said about the server */
bool SdlContext::lostSample(Uint64 now)
{
	if (_lostKnown && (now - _lostSampled < lostSampleMs))
		return true;
	UINT64 received = 0;
	UINT64 acked = 0;
	BOOL waiting = FALSE;
	_lostKnown = freerdp_get_life(context(), &received, &acked, &waiting);
	if (!_lostKnown)
		return false;
	_lostSampled = now;
	client_lost_sample(_lostRules.get(), now, received, acked, waiting);
	return true;
}

void SdlContext::lostRelease()
{
	if (std::exchange(_lostHeld, false) && !freerdp_input_hold(context()->input, FALSE))
		WLog_Print(_log, WLOG_WARN, "lost: keys or buttons could not be let go of");
}

/* What happened since the last call, and what the rules ask for, but for a login: the caller's */
UINT32 SdlContext::lostStep(Uint64 now)
{
	auto* const rules = _lostRules.get();
	const bool knocked =
	    _lostKnock &&
	    (WaitForSingleObject(freerdp_knock_get_event(_lostKnock.get()), 0) == WAIT_OBJECT_0);
	/* before the knock's answer is looked at: it may have come because the address is back */
	if (knocked || (now - _lostAddressAt >= lostAddressMs))
	{
		_lostAddressAt = now;
		const bool gone = freerdp_is_address_gone(context());
		if (gone != std::exchange(_lostNoAddress, gone))
			WLog_Print(_log, WLOG_INFO, "lost: this computer %s the connection's address",
			           gone ? "no longer has" : "no longer misses");
		client_lost_address(rules, now, !gone);
	}
	if (knocked)
	{
		const BOOL answered = freerdp_knock_answered(_lostKnock.get());
		freerdp_knock_stop(_lostKnock.get());
		if (answered)
			_lostAnswered = now;
		client_lost_knocked(rules, now, answered);
	}
	client_lost_front(rules, now, _lostFront);
	switch (lostAsked())
	{
		case Action::Stop:
			client_lost_stop(rules, now);
			break;
		case Action::Again:
			client_lost_again(rules, now);
			break;
		default:
			break;
	}

	const UINT32 todo = client_lost_step(rules, now);
	if (((todo & CLIENT_LOST_DO_ASK) != 0) && !freerdp_ask_for_life(context()))
		WLog_Print(_log, WLOG_DEBUG, "lost: the server can't be asked");
	if (((todo & CLIENT_LOST_DO_END_KNOCK) != 0) && _lostKnock)
		freerdp_knock_stop(_lostKnock.get());
	if ((todo & CLIENT_LOST_DO_KNOCK) != 0)
	{
		_lostAnswered = 0;
		if (!_lostKnock)
			_lostKnock.reset(freerdp_knock_new(context()->settings));
		if (_lostKnock)
			freerdp_knock_start(_lostKnock.get());
		else
			client_lost_knocked(rules, now, TRUE); /* a login will find out */
	}
	if ((todo & CLIENT_LOST_DO_RELEASE) != 0)
		lostRelease();
	return todo;
}

/* The state, when it is another one than the last. @return false: no window can show it */
bool SdlContext::lostSay()
{
	const auto state = client_lost_state(_lostRules.get());
	if (state == _lostSaid)
		return true;
	const auto before = std::exchange(_lostSaid, state);
	WLog_Print(_log, WLOG_INFO, "lost: %d after %d", static_cast<int>(state),
	           static_cast<int>(before));
	if (state != CLIENT_LOST_GONE)
		_lostKnock.reset();
	if (state == CLIENT_LOST_QUIET)
		_slowLink.silence();
	else if ((state == CLIENT_LOST_BACK) || (state == CLIENT_LOST_FINE))
		_slowLink.heard(SDL_GetTicks());
	if ((state == CLIENT_LOST_BACK) && !_lostNew && (_lostAnswered != 0))
		WLog_Print(_log, WLOG_INFO,
		           "lost: the old connection was back %" PRIu64 " ms after the server",
		           static_cast<uint64_t>(SDL_GetTicks() - _lostAnswered));
	if (state != CLIENT_LOST_GONE)
		_lostAnswered = 0;
	if (!lostShow(state))
	{
		WLog_Print(_log, WLOG_WARN, "lost: no line can be shown");
		return false;
	}
	if ((state != CLIENT_LOST_FINE) && (state != CLIENT_LOST_BACK))
		_lostHeld = true;
	return true;
}

SdlContext::LostNext SdlContext::lostWatch()
{
	if (!_lostWanted)
		return LostNext::Go;
	_lostWake.clear();
	if (_lostFocus.exchange(false))
		freerdp_set_focus(context()->instance);
	const Uint64 now = SDL_GetTicks();
	if (!_lostRules)
	{
		/* no desktop yet: a connection that fails now has its dialog */
		if (!_lostUsable || !_lostPicture)
			return LostNext::Go;
		_lostRules.reset(client_lost_new(freerdp_knock_possible(context()->settings),
		                                 client_lost_limit(context()->settings), now));
		if (!_lostRules)
			return LostNext::Go;
		_lostSaid = CLIENT_LOST_FINE;
		WLog_Print(_log, WLOG_DEBUG, "lost: the connection is watched");
	}
	auto* const rules = _lostRules.get();
	const bool known = lostSample(now);
	if (_lostPicture)
		client_lost_picture(rules);
	if ((_lostLoginAt != 0) && (_lostPicture || (now - _lostLoginAt >= lostPictureMs)))
	{
		WLog_Print(
		    _log, WLOG_INFO, "lost: connected again over %s, %s %" PRIu64 " ms after the login",
		    context()->metrics ? context()->metrics->Transport : "?",
		    _lostPicture ? "a picture" : "no picture", static_cast<uint64_t>(now - _lostLoginAt));
		_lostLoginAt = 0;
		_lostNew = true;
		client_lost_login(rules, now, CLIENT_LOGIN_OK);
	}
	if (!known && (client_lost_state(rules) == CLIENT_LOST_FINE) && (_lostSaid == CLIENT_LOST_FINE))
		return LostNext::Go;

	const UINT32 todo = lostStep(now);
	if (((todo & CLIENT_LOST_DO_LOGIN) != 0) || (client_lost_state(rules) == CLIENT_LOST_ENDED))
		return lostReturn(todo);
	if (!lostSay())
	{
		/* going on without lines: this connection ends by itself or comes back */
		lostRelease();
		_lostRules.reset();
		_lostKnock.reset();
		_lostWanted = false;
	}
	return LostNext::Go;
}

SdlContext::LostNext SdlContext::lostClosed()
{
	if (!_lostRules || lostLeaving())
		return LostNext::Plain;
	auto* const rules = _lostRules.get();
	const Uint64 now = SDL_GetTicks();
#if defined(SDL_CONTROL_TEST_HOOKS)
	/* Stop pressed in the last moment: nobody hits it by hand */
	if (std::getenv("FREERDP_SDL_LOST_STOP"))
		_lostAsked = Action::Stop;
#endif
	if (lostAsked() == Action::Stop)
	{
		/* not seen by lostWatch() any more, and still a Stop: no new connection */
		_lostLoginAt = 0;
		client_lost_closed(rules, now);
		client_lost_stop(rules, now);
		WLog_Print(_log, WLOG_INFO, "lost: stopped as the connection ended");
	}
	else if (std::exchange(_lostLoginAt, 0) != 0)
	{
		/* the server took the login and refused the session or just closed the connection, or the
		 * line broke again */
		if (lostRefusal(now, freerdp_is_closed_by_server(context())))
			return lostEnd();
	}
	else
	{
		/* somebody wanted it, or it would end like this again */
		if (!client_auto_reconnect_allowed(context()->instance))
			return LostNext::Plain;
		if (freerdp_is_closed_by_server(context()))
			client_lost_closed_by_server(rules, now);
		else
			client_lost_closed(rules, now);
	}
	return lostReturn(0);
}

/* The user closes the app, or it ends. Asked for beside the abort event: that is also set to end a
 * login, and freerdp_reconnect() takes it back. */
bool SdlContext::lostLeaving() const
{
	return _stopRequested || _joining;
}

/* A connection or a login ended with an abort: it is taken back, or a new one fails at once.
 * @param cancelled the user ended the login, not the app
 * @return false when the app is to end: an abort for that is never taken back */
bool SdlContext::lostTakeBack(bool cancelled)
{
	if (freerdp_get_last_error(context()) == FREERDP_ERROR_CONNECT_CANCELLED)
	{
		if (!cancelled)
			return false;
		freerdp_set_last_error(context(), FREERDP_ERROR_SUCCESS);
	}
	std::ignore = ResetEvent(freerdp_abort_event(context()));
	/* only now: each of them sets its mark first, then the event */
	if (!lostLeaving())
		return true;
	std::ignore = freerdp_abort_connect_context(context());
	return false;
}

/* A login failed.
 * @param closed the server had taken it, and closed the connection before a picture
 * @return true when it must not be tried again */
bool SdlContext::lostRefusal(Uint64 now, bool closed)
{
	const auto error = freerdp_get_last_error(context());
	WLog_Print(_log, WLOG_INFO, "lost: the login failed: %s", freerdp_get_last_error_name(error));
	if (notAsked() != sdl::not_asked::Question::None)
		WLog_Print(_log, WLOG_ERROR, "lost: a question for the user could not be shown");
	else if (loginCertDeclined())
		WLog_Print(_log, WLOG_INFO, "lost: the certificate was declined");
	const auto verdict =
	    sdl::lost_refusal::verdict(notAsked(), loginCertDeclined(), error, [this]()
	                               { return client_auto_reconnect_result(context()->instance); });
	if (!verdict.ends)
	{
		const bool silent = closed && (verdict.result == CLIENT_LOGIN_FAILED);
		client_lost_login(_lostRules.get(), now, silent ? CLIENT_LOGIN_CLOSED : verdict.result);
	}
	return verdict.ends;
}

/* freerdp_reconnect() takes back an abort twice, at its begin and when the old connection is down:
 * a Stop, or the end of the app, from before that would be forgotten until the login has ended by
 * itself. So it is said again until then, on SDL's timer thread: the window's may wait in join().
 */
Uint32 SdlContext::lostInsist(void* userdata, SDL_TimerID /* id */, Uint32 interval)
{
	auto* const sdl = static_cast<SdlContext*>(userdata);
	const std::scoped_lock lock(sdl->_lostLoginLock);
	if (!sdl->_lostLoginRuns)
		return 0;
	if (((sdl->_lostAsked == Action::Stop) || sdl->lostLeaving()) &&
	    !freerdp_shall_disconnect_context(sdl->context()))
		std::ignore = freerdp_abort_connect_context(sdl->context());
	return interval;
}

#if defined(SDL_CONTROL_TEST_HOOKS)
/* FREERDP_SDL_LOST_LOGIN="0,50,200c": Stop so many ms after the first, second... login began; c:
 * the app is closed. Nobody hits these moments by hand. An odd interval closes */
Uint32 SdlContext::lostTestLogin(void* userdata, SDL_TimerID /* id */, Uint32 interval)
{
	auto* const sdl = static_cast<SdlContext*>(userdata);
	const bool closes = (interval % 2) != 0;
	WLog_Print(sdl->_log, WLOG_INFO, "lost: test: %s during the login", closes ? "Close" : "Stop");
	if (closes)
		std::ignore = sdl->abortConnect();
	else
		sdl->lostPress(Action::Stop);
	return 0;
}

static std::optional<Uint32> lostTestDue()
{
	static const char* todo = std::getenv("FREERDP_SDL_LOST_LOGIN");
	char* rest = nullptr;
	const auto ms = todo ? static_cast<Uint32>(std::strtoul(todo, &rest, 10)) : 0;
	if (!todo || (rest == todo))
		return {};
	const bool closes = *rest == 'c';
	rest += closes ? 1 : 0;
	todo = (*rest == ',') ? rest + 1 : rest;
	return (ms / 2 * 2) + (closes ? 1 : 0);
}
#endif

SdlContext::LostLogin SdlContext::lostLogin()
{
	auto* const instance = context()->instance;
	{
		const std::scoped_lock lock(_lostLoginLock);
		if (_lostAsked == Action::Stop)
			return LostLogin::Failed; /* the next step takes it */
		_lostLoginRuns = true;
	}
	_lostPicture = false;
	_lostKnown = false;
	setLoginCertDeclined(false);
	setNotAsked(sdl::not_asked::Question::None);
	/* the panel closes, the button is there again afterwards */
	sessionChanged();
	const Uint64 begin = SDL_GetTicks();
	WLog_Print(_log, WLOG_INFO, "lost: logging in, %" PRIu64 " ms after the server answered",
	           static_cast<uint64_t>((_lostAnswered != 0) ? begin - _lostAnswered : 0));
	const auto insist = SDL_AddTimer(20, lostInsist, this);
	if (insist == 0)
		WLog_Print(_log, WLOG_WARN, "lost: Stop may have to wait for the login's end");
#if defined(SDL_CONTROL_TEST_HOOKS)
	if (const auto due = lostTestDue())
	{
		if (*due < 2)
			std::ignore = lostTestLogin(this, 0, *due);
		else
			std::ignore = SDL_AddTimer(*due, lostTestLogin, this);
	}
#endif
	/* what was typed before the line must not arrive in the new session */
	freerdp_drop_unsent(context());
	const bool there = freerdp_reconnect(instance);
	{
		const std::scoped_lock lock(_lostLoginLock);
		_lostLoginRuns = false;
	}
	std::ignore = SDL_RemoveTimer(insist);

	const Uint64 now = SDL_GetTicks();
	if (lostLeaving())
	{
		std::ignore = freerdp_abort_connect_context(context());
		return LostLogin::There;
	}
	if (_lostAsked == Action::Stop)
	{
		std::ignore = lostAsked();
		client_lost_stop(_lostRules.get(), now);
		WLog_Print(_log, WLOG_INFO, "lost: the login was stopped after %" PRIu64 " ms",
		           static_cast<uint64_t>(now - begin));
		return LostLogin::Failed;
	}
	if (there)
	{
		_lostLoginAt = now;
		return LostLogin::There;
	}
	return lostRefusal(now) ? LostLogin::Refused : LostLogin::Failed;
}

/* The line goes, the picture stays dark: a window says why. Drawn before the session ends, nothing
 * is after that. */
SdlContext::LostNext SdlContext::lostEnd()
{
	_lostShown.clear();
	_lostRefused = true;
	const HANDLE events[] = { _lostShown.handle(), freerdp_abort_event(context()) };
	/* the server's own end of the connection may have set the abort: nothing is drawn then */
	_lostReturning = true;
	if (lostTakeBack(false) && sdl_push_user_event(SDL_EVENT_USER_LOST) &&
	    (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 1000) != WAIT_OBJECT_0))
		WLog_Print(_log, WLOG_WARN, "lost: the line may still be there");
	_lostReturning = false;
	return LostNext::Refused;
}

SdlContext::LostNext SdlContext::lostReturn(UINT32 todo)
{
	_lostReturning = true;
	const auto next = lostConnect(todo);
	_lostReturning = false;
	return next;
}

/* There is no connection, or it is given up here: until there is a new one, or the end */
SdlContext::LostNext SdlContext::lostConnect(UINT32 todo)
{
	auto* const rules = _lostRules.get();
	if (!lostTakeBack(false))
		return LostNext::Go;
	while (true)
	{
		if ((todo & CLIENT_LOST_DO_LOGIN) != 0)
		{
			/* the old connection is closed first */
			switch (lostLogin())
			{
				case LostLogin::There:
					return LostNext::Go;
				case LostLogin::Refused:
					return lostEnd();
				default:
					break;
			}
			if (!lostTakeBack(true))
				return LostNext::Go;
		}

		const bool ended = client_lost_state(rules) == CLIENT_LOST_ENDED;
		if (ended && (_lostSaid != CLIENT_LOST_ENDED))
		{
			/* What is left of a connection ends at once, and before Close can be pressed: a line
			 * that comes back must not bring a session back under "Could not connect again". The
			 * picture stays. */
			if (!freerdp_disconnect_before_reconnect_context(context()))
				WLog_Print(_log, WLOG_WARN, "lost: the old connection did not end cleanly");
			if (!lostTakeBack(false))
				return LostNext::Go;
		}
		if (!lostSay())
		{
			if (!ended)
				return LostNext::Plain;
			/* nobody can be asked: it ends, as after the last try without lines */
			std::ignore = freerdp_abort_connect_context(context());
			return LostNext::Go;
		}

		HANDLE events[4] = { freerdp_abort_event(context()) };
		const DWORD count = 1 + lostEvents(&events[1], ARRAYSIZE(events) - 1);
		const DWORD status =
		    WaitForMultipleObjects(count, events, FALSE, client_lost_wait(rules, SDL_GetTicks()));
		if (status == WAIT_FAILED)
			std::ignore = freerdp_abort_connect_context(context());
		if (freerdp_shall_disconnect_context(context()))
			return LostNext::Go;
		_lostWake.clear();
		todo = lostStep(SDL_GetTicks());
	}
}

void SdlContext::lostOver()
{
	/* Nothing typed under a line may arrive in a later session: held until that one is there */
	if (_lostRules && (_lostSaid != CLIENT_LOST_FINE) && !lostShow(CLIENT_LOST_FINE))
		WLog_Print(_log, WLOG_WARN, "lost: the line could not be taken away");
	_lostRules.reset();
	_lostKnock.reset();
	_lostWanted = false;
	_lostPicture = false;
}
