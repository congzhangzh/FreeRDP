/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a session the user left, and the way back
 *
 * Copyright 2027 Cong Zhang <congzhangzh@gmail.com>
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


#include <tuple>

#include "sdl_context.hpp"
#include "sdl_events_of.hpp"
#include "sdl_utils.hpp"
#if defined(SDL_PLATFORM_IOS)
#include "sdl_ios.hpp"
#endif

/* The part of SdlContext for several sessions at once, on an iPhone: SDL gives the app one window
 * there, and the session the user sees has it. The others go on without one; the server sends them
 * no picture. Who sees what is decided in sdl_sessions_ios.cpp. */

uint32_t SdlContext::session() const
{
	return _session;
}

bool SdlContext::leaving() const
{
	return _leaving;
}

bool SdlContext::parked() const
{
	return _parked;
}

/* the session's thread. A server that changed its size starts with everything on again */
void SdlContext::stateChanged(void* context, const StateChangedEventArgs* e)
{
	auto* sdl = get_context(context);
	if (!sdl || !e || (e->newState != CONNECTION_STATE_ACTIVE) || !sdl->_connected)
		return;
	/* nothing can be sent before the state is set, right after this */
	sdl->_tellQuiet = true;
	const sdl::events::Of of(sdl->_session);
	std::ignore = sdl_push_update_after(50);
}

bool SdlContext::tellQuiet()
{
	const auto* gdi = context()->gdi;
	if (!_connected || !gdi || !gdi->suppressOutput)
		return true;
	if (!freerdp_is_active_state(context()))
		return false;
	const RECTANGLE_16 all = { 0, 0, static_cast<UINT16>(gdi->width),
		                       static_cast<UINT16>(gdi->height) };
	if (!context()->update->SuppressOutput(context(), FALSE, &all))
		WLog_Print(_log, WLOG_DEBUG, "the server could not be told again: nobody looks");
	return true;
}

void SdlContext::cover(bool covered)
{
	if (_covered.exchange(covered) == covered)
		return;
	if (covered)
	{
		/* nothing stays pressed there while the user is in the list */
		if (isConnected() && !letGo())
			WLog_Print(_log, WLOG_WARN, "a key may still be down on the server");
		/* their end goes to the list: a finger counted as down would keep the next ones out */
		std::ignore = _touchGestures.cancel();
		_topBarButtons = 0;
		_topBarFingers.clear();
		_channelFingers.clear();
		_mouseFingers.clear();
		_lostFingers.clear();
		if (_panel)
		{
			std::ignore = _panel->release(-1.0F, -1.0F, SDL_GetTicks());
			_panel->close(SDL_GetTicks());
			if (std::exchange(_panelInput, false))
				std::ignore = _input.panelClosed(false);
			topBarRedraw();
		}
		if (auto* window = getFirstWindow();
		    window && SDL_TextInputActive(window->window()) && !SDL_StopTextInput(window->window()))
			WLog_Print(_log, WLOG_WARN, "keyboard: %s", SDL_GetError());
	}
	if (!_parked && !redraw(covered))
		WLog_Print(_log, WLOG_WARN, "the picture could not be %s", covered ? "stopped" : "asked");
}

void SdlContext::park()
{
	if (_parked)
		return;
	cover(true);
	_parked = true;
	WLog_Print(_log, WLOG_INFO, "session %" PRIu32 ": the user goes to another one", _session);
	_devices.quiet(true);
#if defined(SDL_PLATFORM_IOS)
	sdl::ios::floatEnd();
#endif
	std::unique_lock lock(_critical);
	_gpuVideo.shutdown(_windows.empty() ? nullptr : _windows.begin()->second.renderer());
	_windows.clear();
	_extraWindows.clear();
	_screenMonitors.clear();
	_topBarWindow = 0;
	_pointerWindow = 0;
	_pointerDirty = 0;
	_zoomDirty = 0;
	_keyboardPoints = 0;
	_lastMotion = {};
	_lastRelease = {};
	_viewChanged = true;
}

bool SdlContext::show()
{
	if (!_parked.exchange(false))
	{
		cover(false);
		return true;
	}
	WLog_Print(_log, WLOG_INFO, "session %" PRIu32 ": the user is back", _session);
	_devices.quiet(false);
	_covered = false;
#if defined(SDL_PLATFORM_IOS)
	_clip.makeCurrent();
#endif
	if (!_windowsWanted) /* it still connects */
		return true;
	/* the phone may have been turned meanwhile */
	if (!detectDisplays() || !createWindows())
		return false;
	if (!isConnected())
		return true;
	_viewChanged = true;
	if (!redraw(false) || !drawToWindows() || !restoreCursor())
		return false;
	topBarRedraw();
	/* "connecting again": the old picture alone would say all is well */
	if (const auto note = std::exchange(_parkedNote, {});
	    !note.empty() && !freerdp_is_active_state(context()))
		topBarNote(note);
	/* what was copied on the phone meanwhile */
	SDL_Event ev = {};
	ev.clipboard.type = SDL_EVENT_CLIPBOARD_UPDATE;
	ev.clipboard.timestamp = SDL_GetTicksNS();
	ev.clipboard.owner = false;
	return sdl::events::push(ev);
}
