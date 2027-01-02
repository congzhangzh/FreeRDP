/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Display Control Channel
 *
 * Copyright 2023 Armin Novak <armin.novak@thincast.com>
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
#include <mutex>
#include <vector>
#include <winpr/sysinfo.h>
#include <winpr/assert.h>

#include <freerdp/gdi/gdi.h>

#include <SDL3/SDL.h>

#include "sdl_disp.hpp"
#include "sdl_hidpi.hpp"
#include "sdl_input.hpp"
#include "sdl_context.hpp"
#include "sdl_events_of.hpp"
#include "sdl_server_layout.hpp"

#include <freerdp/log.h>
#define TAG CLIENT_TAG("sdl.disp")

static constexpr UINT64 RESIZE_MIN_DELAY = 500; /* minimum delay in ms between two resizes */
static constexpr unsigned MAX_RETRIES = 5;

static auto operator==(const DISPLAY_CONTROL_MONITOR_LAYOUT& a,
                       const DISPLAY_CONTROL_MONITOR_LAYOUT& b)
{
	if (a.Flags != b.Flags)
		return false;
	if (a.Left != b.Left)
		return false;
	if (a.Top != b.Top)
		return false;
	if (a.Width != b.Width)
		return false;
	if (a.Height != b.Height)
		return false;
	if (a.PhysicalWidth != b.PhysicalWidth)
		return false;
	if (a.PhysicalHeight != b.PhysicalHeight)
		return false;
	if (a.Orientation != b.Orientation)
		return false;
	if (a.DesktopScaleFactor != b.DesktopScaleFactor)
		return false;
	if (a.DeviceScaleFactor != b.DeviceScaleFactor)
		return false;
	return true;
}

bool sdlDispContext::settings_changed(const std::vector<DISPLAY_CONTROL_MONITOR_LAYOUT>& layout)
{
	return (layout != _last_sent_layout);
}

bool sdlDispContext::sendResize()
{
	auto settings = _sdl->context()->settings;

	if (!settings)
		return false;

	{
		std::unique_lock lock(_lock);
		if (!_activated || !_disp)
			return true;
	}

	/* the monitor array is replaced on the event thread (a window or display changed), so it
	 * is read there only: other threads post SDL_EVENT_USER_DISPLAY_LAYOUT (requestLayout) */
	if (SDL_GetCurrentThreadID() != _eventThread)
	{
		WLog_Print(_sdl->getWLog(), WLOG_ERROR, "display layout asked off the event thread");
		return false;
	}

	if (GetTickCount64() - _lastSentDate < RESIZE_MIN_DELAY)
		return true;

	_lastSentDate = GetTickCount64();

	const UINT32 mcount = freerdp_settings_get_uint32(settings, FreeRDP_MonitorCount);
	auto monitors = static_cast<const rdpMonitor*>(
	    freerdp_settings_get_pointer(settings, FreeRDP_MonitorDefArray));
	/* The timer runs on its own thread and may fire while there is no layout (no window
	 * yet): there is nothing to send, which is no reason to abort the client. */
	if (!monitors || (mcount == 0))
	{
		WLog_Print(_sdl->getWLog(), WLOG_DEBUG, "no monitor layout yet, nothing to send");
		return true;
	}
	return sendLayout(monitors, mcount);
}

bool sdlDispContext::setWindowResizeable()
{
	return _sdl->setResizeable(true);
}

static bool sdl_disp_check_context(void* context, SdlContext** ppsdl, sdlDispContext** ppsdlDisp,
                                   rdpSettings** ppSettings)
{
	if (!context)
		return false;

	auto sdl = get_context(context);
	if (!sdl)
		return false;

	if (!sdl->context()->settings)
		return false;

	*ppsdl = sdl;
	*ppsdlDisp = &sdl->getDisplayChannelContext();
	*ppSettings = sdl->context()->settings;
	return true;
}

void sdlDispContext::OnActivated(void* context, const ActivatedEventArgs* e)
{
	SdlContext* sdl = nullptr;
	sdlDispContext* sdlDisp = nullptr;
	rdpSettings* settings = nullptr;

	if (!sdl_disp_check_context(context, &sdl, &sdlDisp, &settings))
		return;

	sdlDisp->_waitingResize = false;

	if (!sdlDisp->_activated)
		return;

	/* The desktop size agreed on at connect time is capped by the protocol (4096x2048,
	 * MS-RDPBCGR 2.2.1.3.2), so a larger window starts out with a smaller session. Only the
	 * display control channel can raise it, and in fullscreen nothing else triggers a layout:
	 * the window is never resized by hand. */
	if (!freerdp_settings_get_bool(settings, FreeRDP_Fullscreen))
	{
		if (!sdlDisp->setWindowResizeable())
			return;

		/* The connect only carries a single monitor, so a canvas the page splits into several
		 * (sdl_monitors_emscripten.js) needs a layout at once: its size may never change. Ask
		 * the page again, a reconnect starts from the settings of the command line. */
#if defined(__EMSCRIPTEN__)
		if (!sdl->updateWindowList())
			return;
		const bool split = freerdp_settings_get_uint32(settings, FreeRDP_MonitorCount) > 1;
#else
		const bool split = false;
#endif
		if (e->firstActivation && !split)
			return;
	}

	std::ignore = sdlDisp->requestLayout(LAYOUT_ARM);
}

void sdlDispContext::OnGraphicsReset(void* context, const GraphicsResetEventArgs* e)
{
	SdlContext* sdl = nullptr;
	sdlDispContext* sdlDisp = nullptr;
	rdpSettings* settings = nullptr;

	WINPR_UNUSED(e);
	if (!sdl_disp_check_context(context, &sdl, &sdlDisp, &settings))
		return;

	sdlDisp->_waitingResize = false;

	if (!sdlDisp->_activated)
		return;

	if (freerdp_settings_get_bool(settings, FreeRDP_Fullscreen))
		std::ignore = sdlDisp->requestLayout(LAYOUT_ARM);
	else if (sdlDisp->setWindowResizeable())
		std::ignore = sdlDisp->requestLayout(LAYOUT_ARM);
}

Uint32 sdlDispContext::OnTimer(void* param, [[maybe_unused]] SDL_TimerID timerID, Uint32 interval)
{
	auto ctx = static_cast<sdlDispContext*>(param);
	if (!ctx)
		return 0;

	SdlContext* sdl = ctx->_sdl;
	if (!sdl)
		return 0;

	sdlDispContext* sdlDisp = nullptr;
	rdpSettings* settings = nullptr;

	if (!sdl_disp_check_context(sdl->context(), &sdl, &sdlDisp, &settings))
		return 0;

	WLog_Print(sdl->getWLog(), WLOG_TRACE, "checking for display changes...");

	/* SDL's timer thread: the check runs on the event thread */
	if (!sdlDisp->requestLayout(LAYOUT_TICK))
		WLog_Print(sdl->getWLog(), WLOG_TRACE, "failed to ask for the display layout");

	if (sdlDisp->_timer_retries++ >= MAX_RETRIES)
	{
		WLog_Print(sdl->getWLog(), WLOG_TRACE, "deactivate timer, retries exceeded");
		return 0;
	}

	WLog_Print(sdl->getWLog(), WLOG_TRACE, "fire timer one more time");
	return interval;
}

/* the session a layout asks for: its monitors' box (/sdl-view fits a session of another size) */
static std::pair<int32_t, int32_t> boxOf(const std::vector<DISPLAY_CONTROL_MONITOR_LAYOUT>& layouts)
{
	int32_t right = 0;
	int32_t bottom = 0;
	for (const auto& l : layouts)
	{
		right = std::max(right, l.Left + static_cast<int32_t>(l.Width));
		bottom = std::max(bottom, l.Top + static_cast<int32_t>(l.Height));
	}
	return { right, bottom };
}

bool sdlDispContext::sendLayout(const rdpMonitor* monitors, size_t nmonitors)
{
	WINPR_ASSERT(monitors);
	WINPR_ASSERT(nmonitors > 0);

	/* the windows show the server's own monitors: it did not take the client's layout, and
	 * another would only reset the session */
	if (_sdl->followsServer())
	{
		WLog_Print(_sdl->getWLog(), WLOG_DEBUG, "layout not sent: following the server's monitors");
		return true;
	}

	auto settings = _sdl->context()->settings;
	WINPR_ASSERT(settings);

	const auto asked = sdl_server_layout::toAsk(
	    monitors, nmonitors, freerdp_settings_get_bool(settings, FreeRDP_SpanMonitors));
	if (asked.empty())
	{
		WLog_Print(_sdl->getWLog(), WLOG_DEBUG,
		           "layout not sent: /span is larger than one monitor may be");
		return true;
	}

	std::vector<DISPLAY_CONTROL_MONITOR_LAYOUT> layouts;
	layouts.reserve(asked.size());
	std::vector<SDL_DisplayID> displays; /* the display of each layout entry */
	displays.reserve(asked.size());

	for (const auto& entry : asked)
	{
		auto monitor = &entry;
		DISPLAY_CONTROL_MONITOR_LAYOUT layout = {};

		layout.Flags = (monitor->is_primary ? DISPLAY_CONTROL_MONITOR_PRIMARY : 0);
		layout.Left = monitor->x;
		layout.Top = monitor->y;
		layout.Width = WINPR_ASSERTING_INT_CAST(uint32_t, monitor->width);
		layout.Height = WINPR_ASSERTING_INT_CAST(uint32_t, monitor->height);
		layout.Orientation = ORIENTATION_LANDSCAPE;
		layout.PhysicalWidth = monitor->attributes.physicalWidth;
		layout.PhysicalHeight = monitor->attributes.physicalHeight;

		switch (monitor->attributes.orientation)
		{
			case ORIENTATION_PORTRAIT:
				layout.Orientation = ORIENTATION_PORTRAIT;
				break;

			case ORIENTATION_LANDSCAPE_FLIPPED:
				layout.Orientation = ORIENTATION_LANDSCAPE_FLIPPED;
				break;

			case ORIENTATION_PORTRAIT_FLIPPED:
				layout.Orientation = ORIENTATION_PORTRAIT_FLIPPED;
				break;

			case ORIENTATION_LANDSCAPE:
			default:
				/* MS-RDPEDISP - 2.2.2.2.1:
				 * Orientation (4 bytes): A 32-bit unsigned integer that specifies the
				 * orientation of the monitor in degrees. Valid values are 0, 90, 180
				 * or 270
				 *
				 * So we default to ORIENTATION_LANDSCAPE
				 */
				layout.Orientation = ORIENTATION_LANDSCAPE;
				break;
		}

		layout.DesktopScaleFactor = monitor->attributes.desktopScaleFactor;
		layout.DeviceScaleFactor = monitor->attributes.deviceScaleFactor;

		auto mask = freerdp_settings_get_uint64(settings, FreeRDP_MonitorOverrideFlags);
		if ((mask & FREERDP_MONITOR_OVERRIDE_ORIENTATION) != 0)
			layout.Orientation = freerdp_settings_get_uint16(settings, FreeRDP_DesktopOrientation);
		if ((mask & FREERDP_MONITOR_OVERRIDE_DESKTOP_SCALE) != 0)
			layout.DesktopScaleFactor =
			    freerdp_settings_get_uint32(settings, FreeRDP_DesktopScaleFactor);
		if ((mask & FREERDP_MONITOR_OVERRIDE_DEVICE_SCALE) != 0)
			layout.DeviceScaleFactor =
			    freerdp_settings_get_uint32(settings, FreeRDP_DeviceScaleFactor);
		else /* the step that goes with the desktop scale sent, which may be an override */
			layout.DeviceScaleFactor = sdl::hidpi::deviceScaleFactor(layout.DesktopScaleFactor);
		layouts.emplace_back(layout);
		displays.emplace_back(monitor->orig_screen);
	}

	if (!settings_changed(layouts))
		return true;

	/* one of the server's screens is shown (/sdl-screen): it stays that size, whatever the
	 * window's. The layout counts as told, so going back to all the screens asks for nothing
	 * either: only the next change of the window does. */
	if (_sdl->holdsSize())
	{
		WLog_Print(_sdl->getWLog(), WLOG_INFO,
		           "layout not sent: one of the server's screens is shown");
		const auto [width, height] = boxOf(layouts);
		_sdl->noteAskedSize(width, height);
		_last_sent_layout = std::move(layouts);
		return true;
	}

	for (const auto& l : layouts)
		WLog_Print(_sdl->getWLog(), WLOG_DEBUG,
		           "layout: %" PRIu32 "x%" PRIu32 "%+" PRId32 "%+" PRId32 " scale %" PRIu32
		           " device %" PRIu32 "%s",
		           l.Width, l.Height, l.Left, l.Top, l.DesktopScaleFactor, l.DeviceScaleFactor,
		           (l.Flags & DISPLAY_CONTROL_MONITOR_PRIMARY) ? " primary" : "");

	const size_t len = layouts.size();
	WINPR_ASSERT(len <= UINT32_MAX);
	{
		/* the server may close the channel at any time, and uninit() then resets _disp on the
		 * channel's thread: held until the layout is sent */
		std::unique_lock lock(_lock);
		if (!_disp)
			return true;
		const auto ret = IFCALLRESULT(CHANNEL_RC_OK, _disp->SendMonitorLayout, _disp,
		                              static_cast<UINT32>(len), layouts.data());
		if (ret != CHANNEL_RC_OK)
			return false;
	}

	/* one line per monitor, for tools that show the session's mode (on the event thread, where
	 * SDL's display functions may be called) */
	for (size_t i = 0; i < layouts.size(); i++)
	{
		const auto& l = layouts.at(i);
		const auto id = displays.at(i);
		float density = 1.0f;
		const auto* mode = SDL_GetCurrentDisplayMode(id);
		if (mode && (mode->pixel_density > 0.0f))
			density = mode->pixel_density;
		const auto line = sdl::hidpi::layoutText(
		    id, SdlWindow::hiDpiSetting(id), density, static_cast<int32_t>(l.Width),
		    static_cast<int32_t>(l.Height), l.DesktopScaleFactor, l.DeviceScaleFactor);
		WLog_Print(_sdl->getWLog(), WLOG_INFO, "%s", line.c_str());
	}
	std::vector<sdl_server_layout::Rect> sent;
	sent.reserve(layouts.size());
	for (const auto& l : layouts)
		sent.push_back(
		    { l.Left, l.Top, static_cast<int32_t>(l.Width), static_cast<int32_t>(l.Height) });
	const auto [width, height] = boxOf(layouts);
	_sdl->noteAskedSize(width, height);
	_sdl->noteSentLayout(std::move(sent));
	_last_sent_layout = std::move(layouts);
	return true;
}

bool sdlDispContext::addTimer()
{
	if (SDL_WasInit(SDL_INIT_EVENTS) == 0)
		return false;

	SDL_RemoveTimer(_timer);
	WLog_Print(_sdl->getWLog(), WLOG_TRACE, "adding new display check timer");

	_timer_retries = 0;
	if (!sendResize())
		return false;
	_timer = SDL_AddTimer(1000, sdlDispContext::OnTimer, this);
	return true;
}

bool sdlDispContext::requestLayout(LayoutRequest request) const
{
	const sdl::events::Of of(_sdl->session());
	return sdl_push_user_event(SDL_EVENT_USER_DISPLAY_LAYOUT, static_cast<int>(request));
}

bool sdlDispContext::handleLayoutEvent(int request)
{
	switch (request)
	{
		case LAYOUT_TICK:
			return sendResize();
		case LAYOUT_CAPS:
			/* A new display channel means a new server instance, e.g. after a server redirection
			 * (GNOME Remote Desktop hands the connection over from the login screen to the user
			 * session). It does not know the layout sent to the previous instance, and the
			 * window size did not change, so settings_changed() would suppress it: forget it
			 * and send the current layout again. Windows ignores a layout sent right after the
			 * caps: count the caps as a send, so the timer sends the layout once
			 * RESIZE_MIN_DELAY has passed instead of addTimer() sending it now. */
			_last_sent_layout.clear();
			_lastSentDate = GetTickCount64();
			return addTimer();
		case LAYOUT_ARM:
		default:
			return addTimer();
	}
}

bool sdlDispContext::tellSize()
{
	return handleLayoutEvent(LAYOUT_CAPS);
}

bool sdlDispContext::updateMonitor(SDL_WindowID id)
{
	if (!freerdp_settings_get_bool(_sdl->context()->settings, FreeRDP_DynamicResolutionUpdate))
		return true;
	/* /multimon out of full screen: one window shows the screens scaled, the server's layout
	 * stays as it was */
	if (_sdl->multimonWindowed())
		return true;

	if (!_sdl->updateWindow(id))
		return false;

	if (!_sdl->updateWindowList())
		return false;

	return addTimer();
}

bool sdlDispContext::updateMonitors(SDL_EventType type, SDL_DisplayID displayID)
{
	auto settings = _sdl->context()->settings;
	if (!freerdp_settings_get_bool(settings, FreeRDP_UseMultimon))
		return true;

	if (!freerdp_settings_get_bool(settings, FreeRDP_DynamicResolutionUpdate))
		return true;

	/* RemoteApp takes every display for its windows, /span (which sets UseMultimon too) one
	 * desktop over all: as they were */
	const bool asItWas = freerdp_settings_get_bool(settings, FreeRDP_RemoteApplicationMode) ||
	                     freerdp_settings_get_bool(settings, FreeRDP_SpanMonitors);
	switch (type)
	{
		case SDL_EVENT_DISPLAY_ADDED:
			/* the session's displays follow (a new one joins, with its window, with /multimon
			 * and no /monitors: list) and the layout is made again; a display the session does
			 * not show gets no window */
			if (asItWas)
			{
				if (!_sdl->addDisplayWindow(displayID))
					return false;
			}
			else if (!_sdl->changeDisplaySet(displayID, true))
				return false;
			break;
		case SDL_EVENT_DISPLAY_REMOVED:
			if (!_sdl->removeDisplayWindow(displayID))
				return false;
			/* the layout without it, which the timer below sends; before, the layout from
			 * connect stayed and nothing was sent */
			if (!asItWas && !_sdl->changeDisplaySet(displayID, false))
				return false;
			break;
		default:
			/* a new scale, mode, orientation or place: the timer sends the new layout, with
			 * the display's new desktop and device scale factors */
			if (!_sdl->refreshDisplay(displayID))
				WLog_Print(_sdl->getWLog(), WLOG_WARN,
				           "display %" PRIu32 ": no new layout, the last one is kept", displayID);
			break;
	}

	if (!_sdl->updateWindowList())
		return false;
	return addTimer();
}

bool sdlDispContext::handleEvent(const SDL_DisplayEvent& ev)
{
	const auto cat = SDL_LOG_CATEGORY_APPLICATION;
	switch (ev.type)
	{
		case SDL_EVENT_DISPLAY_ADDED:
			SDL_LogDebug(cat, "A new display with id %u was connected", ev.displayID);
			return updateMonitors(ev.type, ev.displayID);
		case SDL_EVENT_DISPLAY_REMOVED:
			SDL_LogDebug(cat, "The display with id %u was disconnected", ev.displayID);
			return updateMonitors(ev.type, ev.displayID);
		case SDL_EVENT_DISPLAY_ORIENTATION:
			SDL_LogDebug(cat, "The orientation of display with id %u was changed", ev.displayID);
			return updateMonitors(ev.type, ev.displayID);
		case SDL_EVENT_DISPLAY_MOVED:
			SDL_LogDebug(cat, "The display with id %u was moved", ev.displayID);
			return updateMonitors(ev.type, ev.displayID);
		case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
			SDL_LogDebug(cat, "The display with id %u changed scale", ev.displayID);
			return updateMonitors(ev.type, ev.displayID);
#if SDL_VERSION_ATLEAST(3, 3, 2)
		case SDL_EVENT_DISPLAY_USABLE_BOUNDS_CHANGED:
			SDL_LogDebug(cat, "The display with id %u changed usable bounds", ev.displayID);
			return updateMonitors(ev.type, ev.displayID);
#endif
		case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
			SDL_LogDebug(cat, "The display with id %u changed mode", ev.displayID);
			return updateMonitors(ev.type, ev.displayID);
		case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
			SDL_LogDebug(cat, "The display with id %u changed desktop mode", ev.displayID);
			return updateMonitors(ev.type, ev.displayID);
		default:
			return true;
	}
}

bool sdlDispContext::handleEvent(const SDL_WindowEvent& ev)
{
	auto window = _sdl->getWindowForId(ev.windowID);
	if (!window)
		return true;

	auto bordered = freerdp_settings_get_bool(_sdl->context()->settings, FreeRDP_Decorations);
	window->setBordered(bordered);

	switch (ev.type)
	{
		case SDL_EVENT_WINDOW_HIDDEN:
		case SDL_EVENT_WINDOW_MINIMIZED:
			/* Other monitors may still show the session. */
			if (_sdl->pictureWanted())
				return true;
			return _sdl->redraw(true);
		case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
		case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
			/* whatever asked for it, the client or the window manager: the bar shows */
			_sdl->fullscreenChanged(ev.windowID, ev.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN);
			return updateMonitor(ev.windowID);

		case SDL_EVENT_WINDOW_EXPOSED:
		case SDL_EVENT_WINDOW_SHOWN:
		case SDL_EVENT_WINDOW_MAXIMIZED:
		case SDL_EVENT_WINDOW_RESTORED:
			/* (iOS lays out and exposes the window of an app in the background too) */
			if (!_sdl->redraw(!_sdl->pictureWanted()))
				return false;

			/* fallthrough */
			WINPR_FALLTHROUGH
		case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
		case SDL_EVENT_WINDOW_RESIZED:
			return updateMonitor(ev.windowID);
		case SDL_EVENT_WINDOW_MOUSE_LEAVE:
			/* the grab is the user's (Alt+Shift+G): the pointer leaving keeps it */
			return true;
		case SDL_EVENT_WINDOW_MOUSE_ENTER:
			/* nor does the pointer coming in grab anything: the local desktop's keys (Super,
			 * Alt+Tab) stay local until the user grabs */
			WINPR_ASSERT(_sdl);
			return _sdl->getInputChannelContext().keyboard_focus_in();
		case SDL_EVENT_WINDOW_FOCUS_GAINED:
			return _sdl->getInputChannelContext().keyboard_focus_in();

		default:
			return true;
	}
}

UINT sdlDispContext::DisplayControlCaps(DispClientContext* disp, UINT32 maxNumMonitors,
                                        UINT32 maxMonitorAreaFactorA, UINT32 maxMonitorAreaFactorB)
{
	/* we're called only if dynamic resolution update is activated */
	WINPR_ASSERT(disp);

	auto sdlDisp = reinterpret_cast<sdlDispContext*>(disp->custom);
	return sdlDisp->DisplayControlCaps(maxNumMonitors, maxMonitorAreaFactorA,
	                                   maxMonitorAreaFactorB);
}

UINT sdlDispContext::DisplayControlCaps(UINT32 maxNumMonitors, UINT32 maxMonitorAreaFactorA,
                                        UINT32 maxMonitorAreaFactorB)
{
	auto settings = _sdl->context()->settings;
	WINPR_ASSERT(settings);

	WLog_DBG(TAG,
	         "DisplayControlCapsPdu: MaxNumMonitors: %" PRIu32 " MaxMonitorAreaFactorA: %" PRIu32
	         " MaxMonitorAreaFactorB: %" PRIu32 "",
	         maxNumMonitors, maxMonitorAreaFactorA, maxMonitorAreaFactorB);
	_activated = true;

	/* the channel's thread: forgetting the last layout and the timer run on the event thread,
	 * where the layout is sent (handleLayoutEvent) */
	if (freerdp_settings_get_bool(settings, FreeRDP_Fullscreen))
	{
		/* Window events have long passed by the time the channel comes up, and a fullscreen
		 * window produces no further ones, so let the timer send the layout. */
		std::ignore = requestLayout(LAYOUT_CAPS);
		return CHANNEL_RC_OK;
	}

	WLog_DBG(TAG, "DisplayControlCapsPdu: setting the window as resizable");
	if (!setWindowResizeable())
		return CHANNEL_RC_NO_MEMORY;
	std::ignore = requestLayout(LAYOUT_CAPS);
	return CHANNEL_RC_OK;
}

bool sdlDispContext::init(DispClientContext* disp)
{
	if (!disp)
		return false;

	auto settings = _sdl->context()->settings;

	if (!settings)
		return false;

	{
		std::unique_lock lock(_lock);
		_disp = disp;
	}
	disp->custom = this;

	if (freerdp_settings_get_bool(settings, FreeRDP_DynamicResolutionUpdate))
	{
		disp->DisplayControlCaps = sdlDispContext::DisplayControlCaps;
	}

	return _sdl->setResizeable(true);
}

bool sdlDispContext::uninit(DispClientContext* disp)
{
	if (!disp)
		return false;

	{
		/* waits for a layout that is being sent */
		std::unique_lock lock(_lock);
		_disp = nullptr;
	}
	return _sdl->setResizeable(false);
}

sdlDispContext::sdlDispContext(SdlContext* sdl)
    : _sdl(sdl), _eventThread(SDL_GetCurrentThreadID()) /* created on the event thread */
{
	WINPR_ASSERT(_sdl);
	WINPR_ASSERT(_sdl->context()->settings);
	WINPR_ASSERT(_sdl->context()->pubSub);

	auto pubSub = _sdl->context()->pubSub;

	if (PubSub_SubscribeActivated(pubSub, sdlDispContext::OnActivated) < 0)
		throw std::exception();
	if (PubSub_SubscribeGraphicsReset(pubSub, sdlDispContext::OnGraphicsReset) < 0)
		throw std::exception();
	std::ignore = addTimer();
}

sdlDispContext::~sdlDispContext()
{
	wPubSub* pubSub = _sdl->context()->pubSub;
	WINPR_ASSERT(pubSub);

	PubSub_UnsubscribeActivated(pubSub, sdlDispContext::OnActivated);
	PubSub_UnsubscribeGraphicsReset(pubSub, sdlDispContext::OnGraphicsReset);
	SDL_RemoveTimer(_timer);
}
