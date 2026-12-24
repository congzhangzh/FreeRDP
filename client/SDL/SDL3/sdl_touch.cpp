/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * FreeRDP SDL touch/mouse input
 *
 * Copyright 2022 Armin Novak <armin.novak@thincast.com>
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

#include <freerdp/config.h>

#include "sdl_touch.hpp"
#include "sdl_touch_gestures.hpp"

#include <vector>
#include "sdl_context.hpp"
#include "sdl_prefs.hpp"

#include <winpr/wtypes.h>
#include <winpr/assert.h>

#include <freerdp/freerdp.h>
#include <freerdp/gdi/gdi.h>

#include <SDL3/SDL.h>

[[nodiscard]] static bool send_mouse_wheel(SdlContext* sdl, UINT16 flags, INT32 avalue)
{
	WINPR_ASSERT(sdl);
	if (avalue < 0)
	{
		flags |= PTR_FLAGS_WHEEL_NEGATIVE;
		avalue = -avalue;
	}

	while (avalue > 0)
	{
		const UINT16 cval = (avalue > 0xFF) ? 0xFF : static_cast<UINT16>(avalue);
		UINT16 cflags = flags | cval;
		/* Convert negative values to 9bit twos complement */
		if (flags & PTR_FLAGS_WHEEL_NEGATIVE)
			cflags = (flags & 0xFF00) | (0x100 - cval);
		if (!freerdp_client_send_wheel_event(sdl->common(), cflags))
			return sdl::utils::inputSent(sdl->context(), sdl->getWLog(), FALSE, "wheel event");

		avalue -= cval;
	}
	return TRUE;
}

[[nodiscard]] static UINT32 sdl_scale_pressure(const float pressure)
{
	const float val = pressure * 0x400; /* [MS-RDPEI] 2.2.3.3.1.1 RDPINPUT_TOUCH_CONTACT */
	if (val < 0.0f)
		return 0;
	if (val > 0x400)
		return 0x400;
	return static_cast<UINT32>(val);
}

bool SdlTouch::touchUp(SdlContext* sdl, const SDL_TouchFingerEvent& ev)
{
	WINPR_ASSERT(sdl);

	return sdl::utils::inputSent(
	    sdl->context(), sdl->getWLog(),
	    freerdp_client_handle_touch(sdl->common(), FREERDP_TOUCH_UP | FREERDP_TOUCH_HAS_PRESSURE,
	                                static_cast<INT32>(ev.fingerID),
	                                sdl_scale_pressure(ev.pressure), static_cast<Sint32>(ev.x),
	                                static_cast<Sint32>(ev.y)),
	    "touch up");
}

bool SdlTouch::touchCancel(SdlContext* sdl, const SDL_TouchFingerEvent& ev)
{
	WINPR_ASSERT(sdl);

	return sdl::utils::inputSent(
	    sdl->context(), sdl->getWLog(),
	    freerdp_client_handle_touch(
	        sdl->common(), FREERDP_TOUCH_CANCEL | FREERDP_TOUCH_HAS_PRESSURE,
	        static_cast<INT32>(ev.fingerID), sdl_scale_pressure(ev.pressure),
	        static_cast<Sint32>(ev.x), static_cast<Sint32>(ev.y)),
	    "touch cancel");
}

bool SdlTouch::touchDown(SdlContext* sdl, const SDL_TouchFingerEvent& ev)
{
	WINPR_ASSERT(sdl);

	sdl->pressed({ static_cast<int>(ev.x), static_cast<int>(ev.y) });
	return sdl::utils::inputSent(
	    sdl->context(), sdl->getWLog(),
	    freerdp_client_handle_touch(sdl->common(), FREERDP_TOUCH_DOWN | FREERDP_TOUCH_HAS_PRESSURE,
	                                static_cast<INT32>(ev.fingerID),
	                                sdl_scale_pressure(ev.pressure), static_cast<Sint32>(ev.x),
	                                static_cast<Sint32>(ev.y)),
	    "touch down");
}

bool SdlTouch::touchMotion(SdlContext* sdl, const SDL_TouchFingerEvent& ev)
{
	WINPR_ASSERT(sdl);

	return sdl::utils::inputSent(
	    sdl->context(), sdl->getWLog(),
	    freerdp_client_handle_touch(
	        sdl->common(), FREERDP_TOUCH_MOTION | FREERDP_TOUCH_HAS_PRESSURE,
	        static_cast<INT32>(ev.fingerID), sdl_scale_pressure(ev.pressure),
	        static_cast<Sint32>(ev.x), static_cast<Sint32>(ev.y)),
	    "touch motion");
}

bool SdlTouch::handleEvent(SdlContext* sdl, const SDL_MouseMotionEvent& ev)
{
	WINPR_ASSERT(sdl);

	if (!sdl->getInputChannelContext().mouse_focus(ev.windowID))
		return FALSE;

	const BOOL relative =
	    freerdp_client_use_relative_mouse_events(sdl->common()) && !sdl->hasCursor();
	auto x = static_cast<INT32>(relative ? ev.xrel : ev.x);
	auto y = static_cast<INT32>(relative ? ev.yrel : ev.y);
	/* a button held now is let go of here, not where it was pressed */
	sdl->getInputChannelContext().pointerSent(x, y, relative);
	return sdl::utils::inputSent(
	    sdl->context(), sdl->getWLog(),
	    freerdp_client_send_button_event(sdl->common(), relative, PTR_FLAGS_MOVE, x, y),
	    "mouse move");
}

bool SdlTouch::handleEvent(SdlContext* sdl, const SDL_MouseWheelEvent& ev)
{
	WINPR_ASSERT(sdl);

	const bool flipped = (ev.direction == SDL_MOUSEWHEEL_FLIPPED) &&
	                     !SdlPref::instance()->get_bool("UseLocalMouseScrollDirection");
	const float sign = flipped ? -1.0f : 1.0f;
	const auto x = sdl->wheelAxis(true).add(ev.x * sign);
	const auto y = sdl->wheelAxis(false).add(ev.y * sign);

	/* [MS-RDPBCGR] 2.2.8.1.1.3.1.1.3 Pointer Event: a wheel rotation event carries no flags
	 * besides PTR_FLAGS_WHEEL_NEGATIVE and the rotation itself, so the two axes cannot share
	 * one event. Keep the flags apart, the horizontal rotation would otherwise be applied to
	 * the vertical axis. */
	if (y != 0)
	{
		if (!send_mouse_wheel(sdl, PTR_FLAGS_WHEEL, y))
			return false;
	}

	if (x != 0)
	{
		if (!send_mouse_wheel(sdl, PTR_FLAGS_HWHEEL, x))
			return false;
	}
	return TRUE;
}

bool SdlTouch::handleEvent(SdlContext* sdl, const SDL_MouseButtonEvent& ev)
{
	UINT16 flags = 0;
	UINT16 xflags = 0;

	WINPR_ASSERT(sdl);

	if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
	{
		flags |= PTR_FLAGS_DOWN;
		xflags |= PTR_XFLAGS_DOWN;
	}

	switch (ev.button)
	{
		case 1:
			flags |= PTR_FLAGS_BUTTON1;
			break;
		case 2:
			flags |= PTR_FLAGS_BUTTON3;
			break;
		case 3:
			flags |= PTR_FLAGS_BUTTON2;
			break;
		case 4:
			xflags |= PTR_XFLAGS_BUTTON1;
			break;
		case 5:
			xflags |= PTR_XFLAGS_BUTTON2;
			break;
		default:
			break;
	}

	const BOOL relative =
	    freerdp_client_use_relative_mouse_events(sdl->common()) && !sdl->hasCursor();
	auto x = static_cast<INT32>(relative ? 0 : ev.x);
	auto y = static_cast<INT32>(relative ? 0 : ev.y);

	const bool down = (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
	if (!relative)
		sdl->pressed({ x, y });
	if ((flags & (~PTR_FLAGS_DOWN)) != 0)
	{
		if (!sdl::utils::inputSent(
		        sdl->context(), sdl->getWLog(),
		        freerdp_client_send_button_event(sdl->common(), relative, flags, x, y),
		        "mouse button"))
			return false;
		/* what the server holds down, let go of when the grab is released */
		sdl->getInputChannelContext().buttonSent(static_cast<uint16_t>(flags & ~PTR_FLAGS_DOWN),
		                                         false, down, x, y, relative);
		return down || sdl->keyRowUsed();
	}
	if ((xflags & (~PTR_XFLAGS_DOWN)) != 0)
	{
		if (!sdl::utils::inputSent(
		        sdl->context(), sdl->getWLog(),
		        freerdp_client_send_extended_button_event(sdl->common(), relative, xflags, x, y),
		        "mouse button"))
			return false;
		sdl->getInputChannelContext().buttonSent(static_cast<uint16_t>(xflags & ~PTR_XFLAGS_DOWN),
		                                         true, down, x, y, relative);
		return true;
	}
	return true;
}

bool SdlTouch::touchChannel(SdlContext* sdl)
{
	WINPR_ASSERT(sdl);
#if defined(CHANNEL_RDPEI_CLIENT)
	return sdl->common()->rdpei != nullptr;
#else
	return false;
#endif
}

bool SdlTouch::gesture(SdlContext* sdl, const SDL_TouchFingerEvent& ev)
{
	WINPR_ASSERT(sdl);
	auto& gestures = sdl->touchGestures();
	const uint64_t now = ev.timestamp / SDL_NS_PER_MS;
	const auto id = static_cast<int64_t>(ev.fingerID);
	std::vector<sdl::touch::Action> actions;
	switch (ev.type)
	{
		case SDL_EVENT_FINGER_DOWN:
			actions = gestures.down(id, ev.x, ev.y, now);
			break;
		case SDL_EVENT_FINGER_MOTION:
			actions = gestures.motion(id, ev.x, ev.y, now);
			break;
		case SDL_EVENT_FINGER_UP:
			actions = gestures.up(id, ev.x, ev.y, now);
			break;
		case SDL_EVENT_FINGER_CANCELED:
			actions = gestures.cancel();
			break;
		default:
			return true;
	}
	return run(sdl, ev.windowID, actions);
}

bool SdlTouch::run(SdlContext* sdl, SDL_WindowID id, const std::vector<sdl::touch::Action>& actions)
{
	WINPR_ASSERT(sdl);
	auto* common = sdl->common();
	const auto button = [&](UINT16 flags, const sdl::touch::Action& a, const char* what)
	{
		/* the gesture is in the window's pixels: the session's under it, as it is shown now; in
		 * Pointer mode it says nothing of a place, the pointer does */
		const auto p = sdl->fingerPlace(id, SDL_FPoint{ a.x, a.y });
		if (flags != PTR_FLAGS_MOVE)
			sdl->pressed(p);
		return sdl::utils::inputSent(
		    sdl->context(), sdl->getWLog(),
		    freerdp_client_send_button_event(common, FALSE, flags, p.x, p.y), what);
	};
	using Kind = sdl::touch::Action::Kind;
	const bool pointer = sdl->finger() == sdl::view::Finger::Pointer;
	for (const auto& a : actions)
	{
		bool rc = true;
		/* A press is where the server's pointer is, and some servers (X11) read no place in it.
		 * Another client or the server itself may have moved the pointer since the last slide:
		 * the press is where this client shows it. */
		const bool press =
		    (a.kind == Kind::LeftDown) || (a.kind == Kind::LeftUp) || (a.kind == Kind::RightClick);
		if (pointer && press && !button(PTR_FLAGS_MOVE, a, "touch: pointer move"))
			return false;
		switch (a.kind)
		{
			case Kind::Move:
				rc = button(PTR_FLAGS_MOVE, a, "touch: pointer move");
				break;
			case Kind::LeftDown:
				rc = button(PTR_FLAGS_DOWN | PTR_FLAGS_BUTTON1, a, "touch: left button");
				break;
			case Kind::LeftUp:
				rc = button(PTR_FLAGS_BUTTON1, a, "touch: left button");
				break;
			case Kind::RightClick:
				rc = button(PTR_FLAGS_DOWN | PTR_FLAGS_BUTTON2, a, "touch: right button") &&
				     button(PTR_FLAGS_BUTTON2, a, "touch: right button");
				break;
			case Kind::Wheel:
				rc = send_mouse_wheel(sdl, PTR_FLAGS_WHEEL, a.delta);
				break;
			case Kind::HWheel:
				rc = send_mouse_wheel(sdl, PTR_FLAGS_HWHEEL, a.delta);
				break;
			case Kind::Keyboard:
				rc = sdl->toggleScreenKeyboard(id);
				break;
			case Kind::View:
				sdl->zoomView(id, SDL_FPoint{ a.fromX, a.fromY }, SDL_FPoint{ a.x, a.y }, a.factor);
				break;
			case Kind::Slide:
				sdl->slidePointer(id, SDL_FPoint{ a.x, a.y });
				rc = button(PTR_FLAGS_MOVE, a, "touch: pointer move");
				break;
		}
		if (!rc)
			return false;
		/* Ctrl of the key row was for this click */
		if (((a.kind == Kind::LeftUp) || (a.kind == Kind::RightClick)) && !sdl->keyRowUsed())
			return false;
	}
	return true;
}

bool SdlTouch::channel(SdlContext* sdl, const SDL_TouchFingerEvent& ev)
{
	switch (ev.type)
	{
		case SDL_EVENT_FINGER_CANCELED:
			return SdlTouch::touchCancel(sdl, ev);
		case SDL_EVENT_FINGER_UP:
			return SdlTouch::touchUp(sdl, ev) && sdl->keyRowUsed();
		case SDL_EVENT_FINGER_DOWN:
			return SdlTouch::touchDown(sdl, ev);
		case SDL_EVENT_FINGER_MOTION:
			return SdlTouch::touchMotion(sdl, ev);
		default:
			return false;
	}
}
