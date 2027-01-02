/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the round button and its panel in a session's windows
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
#include <string>
#include <utility>

#include <freerdp/channels/rdpecam.h>
#include <freerdp/client/codec.h>
#include <freerdp/metrics.h>

#include "sdl_context.hpp"
#include "sdl_utils.hpp"
#include "sdl_events_of.hpp"
#if defined(SDL_PLATFORM_IOS)
#include "sdl_ios.hpp"
#endif

/* The part of SdlContext that runs the round button and its panel (sdl_panel_model.hpp): one for
 * the whole client, in the window the pointer is in. Its actions are the top bar's. */

using sdl::panel::Panel;

bool SdlContext::hasPanel() const
{
	return _panel != nullptr;
}

void SdlContext::panelCreate()
{
	if (!_panel)
	{
		const bool key = !_input.panelKeyName().empty();
		_panel = std::make_unique<Panel>(sdl::panel::startWith({}, _topBarOption, key),
		                                 _topBarOption && _topBarOption->pinned);
		_panelSession = _sessions;
		std::ignore = _panel->wake(SDL_GetTicks());
	}
	topBarAttach(_windows.begin()->first);
	topBarSpread();
	topBarSchedule();
}

bool SdlContext::panelState()
{
	const auto* settings = context()->settings;
	const auto info = _overlay.barInfo();
	sdl::panel::State state;
	state.lang = _barLang;
	state.fullscreen = fullscreen();
	state.watchOnly = freerdp_settings_get_bool(settings, FreeRDP_SuspendInput);
	state.fit = _partShown || (_view == sdl::hidpi::View::Fit);
	state.statistics = _overlay.visible();
	if (sdl::panel::switchesDevices)
	{
		auto& usb = _devices.usb();
		state.usbState = usb.state();
		state.usb = state.usbState == sdl::panel::Usb::Unlisted;
		state.usbClosed = usb.closed();
		for (auto& row : usb.rows())
		{
			state.usbDevices.push_back({ std::move(row.name), row.here, row.on, row.disk });
		}
		state.cameras = _devices.cameras();
		state.sound = _devices.state(SdlDevices::Kind::Sound);
		state.microphone = _devices.state(SdlDevices::Kind::Microphone);
	}
	else
		state.usbState = sdl::panel::Usb::None;
	state.codecs = panelCodecs(info);
	state.live = sdl::topbar::shortPair(info.live);
	state.key = _input.panelKeyName();

	const bool own = ownView();
	auto picked = _screenPick.shown().number;
	if (severalPicks())
	{
		/* the button's own display */
		const auto pick = _monitorPicks.find(_topBarWindow);
		const auto* window = getWindowForId(_topBarWindow);
		if (window && window->ownSource() && (pick != _monitorPicks.end()))
			picked = pick->second;
	}
	/* one screen of the picture is always fitted */
	state.canView = !own || (picked == 0);
	for (const auto& screen : info.screens)
		state.screens.push_back({ screen.number, own ? (screen.number == picked) : screen.shared,
		                          !own || screen.shared });
	state.allScreens = own ? (picked == 0)
	                       : std::all_of(info.screens.begin(), info.screens.end(),
	                                     [](const auto& screen) { return screen.shared; });
	if (sdl::hidpi::onMobile)
		panelPhone(state);
	return _panel->setState(std::move(state));
}

/* what only a phone or a tablet has, or does in its own way */
void SdlContext::panelPhone(sdl::panel::State& state)
{
	const auto fingers = fingerView();
	state.fit = fingers.fit;
	state.between = !fingers.fit && !fingers.actual;
	state.canActual = fingers.canActual;
	state.canView = true;
	state.pointer = _finger == sdl::view::Finger::Pointer;
	state.typing = SDL_HasKeyboard();
	state.covered = static_cast<float>(_keyboardPoints);
	if (auto* host = topBarHost())
		state.keyboard = SDL_TextInputActive(host->window());
	state.camera = freerdp_dynamic_channel_collection_find(context()->settings,
	                                                       RDPECAM_CHANNEL_NAME) != nullptr;
#if defined(SDL_PLATFORM_IOS)
	state.files = sdl::ios::filesState() != sdl::ios::FilesState::Hidden;
	state.copying = sdl::ios::filesBusy();
	state.computers = sdl::ios::listThere();
	if (state.camera)
	{
		const auto now = sdl::ios::cameraLens();
		for (const auto& lens : sdl::ios::cameraLenses())
		{
			if (lens.id == now)
				state.lens = static_cast<uint32_t>(state.lenses.size());
			state.lenses.push_back(lens.name);
		}
	}
#endif
}

/* the codec part, and the line when a choice was not done or did not last */
std::optional<sdl::panel::Codecs> SdlContext::panelCodecs(const SdlOverlay::BarInfo& info)
{
	const auto* metrics = context()->metrics;
	FREERDP_CLIENT_CODEC_STATE now = {};
	if (!sdl::panel::replacesTopBar || !metrics || !freerdp_client_codec_state(context(), &now))
		return std::nullopt;

	const auto form = [](const FREERDP_CLIENT_FORM& f)
	{ return sdl::panel::Form{ f.codec, f.chroma, f.bitDepth }; };
	sdl::codec::InUse inUse;
	inUse.form = sdl::codec::formOf(metrics->ServerEncoderCodec, metrics->ServerEncoderChroma,
	                                metrics->ServerEncoderBitDepth);
	inUse.there = metrics->ServerEncoderHardware;
	inUse.here = info.decoder;
	const auto line =
	    _codecWatch.look({ now.answers, now.result == ASTATS_CODEC_DONE, now.waiting != FALSE,
	                       form(now.form), form(now.wished), inUse.form },
	                     _barLang);
	if (!line.empty())
	{
		WLog_Print(_log, WLOG_INFO, "panel: %s%s%s", line.c_str(), now.why[0] ? " " : "", now.why);
		_codecLine = line;
	}

	sdl::panel::Codecs codecs;
	codecs.live = now.live;
	codecs.waiting = now.waiting;
	codecs.chosen = _codecWatch.shown();
	codecs.can = info.codecs;
	codecs.inUse = sdl::codec::inUseText(inUse, _barLang);
	codecs.keeps = !_codecKeepFile.empty();
	/* before a choice the rows say Automatic, whatever the connection was started with */
	_codecKeeper.answered(now.answers, now.result == ASTATS_CODEC_DONE);
	codecs.keepable = _codecKeeper.any() && !_codecKeeper.waiting();
	return codecs;
}

void SdlContext::panelKeep()
{
	if (!_panel->state().codecs || _codecKeeper.waiting())
		return;
	WLog_Print(_log, WLOG_INFO, "%s",
	           _codecKeeper.ask(_panel->state().codecs->chosen, SDL_GetTicks()).c_str());
	std::ignore = panelState();
	topBarRedraw();
}

/* nothing is said before the other program saved it */
void SdlContext::panelKept()
{
	if (!_codecKeeper.waiting())
		return;
	std::string text;
	size_t size = 0;
	if (void* data = SDL_LoadFile(_codecKeepFile.c_str(), &size))
	{
		text.assign(static_cast<const char*>(data), size);
		SDL_free(data);
	}
	const auto kept = _codecKeeper.look(text, SDL_GetTicks());
	if (!kept)
		return;
	WLog_Print(_log, *kept ? WLOG_INFO : WLOG_WARN, "panel: the codec was %s",
	           *kept ? "kept" : "not kept");
	topBarNote(sdl::panel::panelWord(*kept ? "Kept for this computer." : "It could not be kept.",
	                                 _barLang));
}

void SdlContext::panelCodec(sdl::panel::Action row, uint32_t value)
{
	if (!_panel->state().codecs)
		return;
	const auto form = _panel->state().codecs->with(row, value);
	const FREERDP_CLIENT_FORM wish = { static_cast<BYTE>(form.codec),
		                               static_cast<UINT16>(form.chroma),
		                               static_cast<BYTE>(form.depth) };
	const auto rc = freerdp_client_codec_choose(context(), &wish);
	if (rc == CHANNEL_RC_OK)
		_codecKeeper.chose(row);
	WLog_Print(_log, WLOG_INFO, "panel: codec %s: %s",
	           sdl::panel::formText(form, sdl::shell::Lang::En).c_str(),
	           (rc == CHANNEL_RC_OK) ? "asked" : "not sent");
	std::ignore = panelState();
	topBarRedraw();
}

/* any thread */
void SdlContext::sessionChanged()
{
	_sessions++;
	const sdl::events::Of of(_session);
	if (sdl::panel::replacesTopBar)
		std::ignore = sdl_push_user_event(SDL_EVENT_USER_TOPBAR);
}

void SdlContext::panelFresh()
{
	const uint32_t now = _sessions;
	if (!_panel || (_panelSession == now))
		return;
	_panelSession = now;
	_panel->close(SDL_GetTicks());
	if (std::exchange(_panelInput, false))
		std::ignore = _input.panelClosed(false);
	panelPointer(false);
	std::ignore = _panel->wake(SDL_GetTicks());
	topBarRedraw();
	topBarSchedule();
}

void SdlContext::panelPointer(bool ours)
{
	if (_panelCursor == ours)
		return;
	_panelCursor = ours;
	if (!restoreCursor())
		WLog_Print(_log, WLOG_WARN, "panel: the pointer could not be changed");
}

/* any thread */
void SdlContext::devicesChanged()
{
	_devicesChanged = true;
	const sdl::events::Of of(_session);
	std::ignore = sdl_push_user_event(SDL_EVENT_USER_TOPBAR);
}

void SdlContext::panelSwitch(SdlDevices::Kind kind)
{
	if (!_devices.toggle(kind) && (kind == SdlDevices::Kind::Microphone))
		topBarNote(sdl::panel::panelWord("The microphone can't be opened.", _barLang));
	topBarRedraw();
}

bool SdlContext::panelSettle(const Panel::Result& result)
{
	bool rc = true;
	const bool open = _panel->open();
	if (open != _panelInput)
	{
		_panelInput = open;
		WLog_Print(_log, WLOG_INFO, "panel: %s", open ? "opened" : "closed");
		if (open)
		{
			/* the server is told that they are released: their real release is ours */
			_topBarButtons |= SDL_GetMouseState(nullptr, nullptr);
			rc = _input.panelOpened();
		}
		else
			rc = _input.panelClosed(true);
	}
	panelPointer(open || _panel->covers(_panelAt.x, _panelAt.y));
	if (result.redraw)
		topBarRedraw();

	using sdl::panel::Action;
	sdl::topbar::TopBar::Click click;
	switch (result.action)
	{
		case Action::Fullscreen:
			click.action = sdl::topbar::Action::Fullscreen;
			break;
		case Action::CtrlAltDel:
			click.action = sdl::topbar::Action::CtrlAltDel;
			break;
		case Action::Disconnect:
			click.action = sdl::topbar::Action::Disconnect;
			break;
		case Action::Screen:
			click.action = sdl::topbar::Action::Screen;
			click.screen = result.value;
			break;
		case Action::View:
			click.action = sdl::topbar::Action::View;
			click.fit = result.value == 1;
			break;
		case Action::Keyboard:
			click.action = sdl::topbar::Action::Keyboard;
			break;
		case Action::Finger:
			click.action = sdl::topbar::Action::Finger;
			break;
		case Action::Files:
			click.action = sdl::topbar::Action::Files;
			break;
#if defined(SDL_PLATFORM_IOS)
		case Action::Computers:
			WLog_Print(_log, WLOG_INFO, "panel: the computers");
			sdl::ios::listAsked();
			break;
#endif
		case Action::Lens:
			click.action = sdl::topbar::Action::Lens;
			click.screen = result.value;
			break;
		case Action::Statistics:
			click.action = sdl::topbar::Action::Info;
			break;
		case Action::Sound:
			panelSwitch(SdlDevices::Kind::Sound);
			break;
		case Action::Microphone:
			panelSwitch(SdlDevices::Kind::Microphone);
			break;
		case Action::Camera:
			_devices.toggleCamera(result.value);
			topBarRedraw();
			break;
		case Action::Codec:
		case Action::Colour:
		case Action::Depth:
			panelCodec(result.action, result.value);
			break;
		case Action::Keep:
			panelKeep();
			break;
		case Action::Usb:
		case Action::UsbAnyway:
			_devices.usb().toggle(result.value, result.action == Action::UsbAnyway);
			topBarRedraw();
			break;
		default:
			break;
	}
	if (click.action != sdl::topbar::Action::None)
	{
		rc = topBarRun(click) && rc;
		topBarRedraw();
	}
	topBarSchedule();
	return rc;
}

bool SdlContext::panelToggle(SDL_WindowID id)
{
	if (!_panel || (!_panel->open() && !getWindowForId(id)))
		return true;
	if (!_panel->open())
		topBarAttach(id);
	_panel->toggle(SDL_GetTicks());
	Panel::Result result;
	result.redraw = true;
	return panelSettle(result);
}

bool SdlContext::panelKey(sdl::panel::Key key)
{
	return !_panel || panelSettle(_panel->key(key, SDL_GetTicks()));
}

/* @return true when the motion is not the server's */
bool SdlContext::panelMotion(SDL_WindowID id, float x, float y)
{
	panelFresh();
	/* the panel stays where it was opened; a drag that started in the session stays there */
	const bool stays = _panel->open() || (_topBarButtons != 0);
	if (!stays && (SDL_GetMouseState(nullptr, nullptr) != 0))
		return false;
	if (!stays)
		topBarAttach(id);
	if (id != _topBarWindow)
		return stays;
	_panelAt = { x, y };
	const auto result = _panel->motion(x, y, SDL_GetTicks());
	panelPointer(result.taken);
	if (result.redraw)
		topBarRedraw();
	topBarSchedule();
	return result.taken;
}

void SdlContext::panelLeave()
{
	_panelAt = { -1.0F, -1.0F };
	if (_panel->leave(SDL_GetTicks()))
		topBarRedraw();
	if (!_panel->open())
		panelPointer(false);
	topBarSchedule();
}

bool SdlContext::panelButton(const SDL_MouseButtonEvent& ev)
{
	panelFresh();
	const auto mask = SDL_BUTTON_MASK(ev.button);
	const auto now = SDL_GetTicks();
	const bool here = ev.windowID == _topBarWindow;
	/* another window of the session is beside the panel */
	const float x = here ? ev.x : -1.0F;
	const float y = here ? ev.y : -1.0F;
	if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP)
	{
		if ((_topBarButtons & mask) == 0)
			return false;
		_topBarButtons &= ~mask;
		if ((ev.button == SDL_BUTTON_LEFT) && !panelSettle(_panel->release(x, y, now)))
			WLog_Print(_log, WLOG_WARN, "panel: the release failed");
		return true;
	}
	/* a release that never came does not take the next one */
	_topBarButtons &= ~mask;
	if (!_panel->open() && (!here || !_panel->covers(x, y)))
		return false;
	_topBarButtons |= mask;
	Panel::Result result;
	/* the other buttons press nothing, beside the panel they close it too */
	if ((ev.button == SDL_BUTTON_LEFT) || (_panel->open() && !_panel->box().contains(x, y)))
		result = _panel->press(x, y, now);
	if (!panelSettle(result))
		WLog_Print(_log, WLOG_WARN, "panel: the press failed");
	return true;
}

bool SdlContext::panelWheel(const SDL_MouseWheelEvent& ev)
{
	if (!_panel)
		return false;
	if (ev.windowID != _topBarWindow)
		return _panel->open();
	const auto result = _panel->wheel(ev.mouse_x, ev.mouse_y, -ev.y);
	if (result.redraw)
		topBarRedraw();
	return result.taken;
}

bool SdlContext::panelFinger(const SDL_TouchFingerEvent& ev, float x, float y)
{
	panelFresh();
	const auto now = SDL_GetTicks();
	const bool ours = _topBarFingers.count(ev.fingerID) != 0;
	bool rc = true;
	if (ev.type == SDL_EVENT_FINGER_DOWN)
	{
		if (!_panel->open())
			topBarAttach(ev.windowID);
		const bool here = ev.windowID == _topBarWindow;
		if (!_panel->open() && (!here || !_panel->covers(x, y)))
			return false;
		/* one finger presses, the others beside it do nothing */
		const bool first = _topBarFingers.empty();
		_topBarFingers.insert(ev.fingerID);
		if (first)
			rc = panelSettle(_panel->press(here ? x : -1.0F, here ? y : -1.0F, now));
	}
	else if (!ours)
		/* one that went down in the session before the panel opened: the server learns its end */
		return _panel->open() && (ev.type == SDL_EVENT_FINGER_MOTION);
	else if (ev.type == SDL_EVENT_FINGER_MOTION)
	{
		if (_panel->motion(x, y, now).redraw)
			topBarRedraw();
	}
	else
	{
		_topBarFingers.erase(ev.fingerID);
		if (_topBarFingers.empty())
		{
			const bool lifted = ev.type == SDL_EVENT_FINGER_UP;
			rc = panelSettle(_panel->release(lifted ? x : -1.0F, lifted ? y : -1.0F, now));
			/* a finger does not stay near it */
			panelLeave();
		}
	}
	if (!rc)
		WLog_Print(_log, WLOG_WARN, "panel: the touch failed");
	return true;
}

void SdlContext::panelTick()
{
	panelFresh();
	panelKept();
	const bool changed = _panel->tick(SDL_GetTicks());
	/* an open panel follows the session, drawn again only when it says something else; so does
	 * the button's mark of a microphone in use */
	const bool devices = _devicesChanged.exchange(false);
	const auto allowed = _devices.microphoneAnswered();
	const bool failed = _devices.microphoneFailed();
	if (failed || (allowed && !*allowed))
		topBarNote(sdl::panel::panelWord("The microphone can't be opened.", _barLang));
	const auto plugged = _panel->questioned() ? std::nullopt : _devices.pluggedCamera();
	/* one question after the other */
	const auto usb = (plugged || _panel->questioned()) ? std::nullopt : _devices.usb().news();
	const bool other = (_panel->open() || devices || plugged || usb) && panelState();
	if (const auto line = std::exchange(_codecLine, {}); !line.empty())
		topBarNote(line, Panel::askMs);
	if (plugged)
	{
		WLog_Print(_log, WLOG_INFO, "panel: a camera was plugged in");
		_panel->askCamera(static_cast<uint32_t>(*plugged), SDL_GetTicks());
	}
	if (usb)
		panelNews(*usb);
	if (other || changed || plugged || usb)
		topBarRedraw();
	topBarSchedule();
}

bool SdlContext::userLeaves(SDL_WindowID id)
{
	if (!_panel)
		return abortConnect();
	std::ignore = panelState();
	if (_panel->mayLeave(SDL_GetTicks()))
		return abortConnect();
	WLog_Print(_log, WLOG_INFO, "panel: a disk is in use there, asked before the session ends");
	if (getWindowForId(id))
		topBarAttach(id);
	if (auto* window = getWindowForId(_topBarWindow);
	    window && ((SDL_GetWindowFlags(window->window()) & SDL_WINDOW_MINIMIZED) != 0))
		std::ignore = SDL_RestoreWindow(window->window());
	Panel::Result result;
	result.redraw = true;
	return panelSettle(result);
}

void SdlContext::panelNews(const sdl::usb::News& news)
{
	using Kind = sdl::usb::News::Kind;
	const auto now = SDL_GetTicks();
	const auto place = static_cast<uint32_t>(news.place);
	const auto say = [&](const char* words)
	{
		auto text = sdl::panel::panelWord(words, _barLang);
		const std::string mark = "{device}";
		const auto at = text.find(mark);
		if (at != std::string::npos)
			text.replace(at, mark.size(), news.name);
		topBarNote(text);
	};
	switch (news.kind)
	{
		case Kind::Fresh:
			WLog_Print(_log, WLOG_INFO, "panel: a USB device was plugged in");
			_panel->askUsb(place, now);
			break;
		case Kind::Busy:
		{
			WLog_Print(_log, WLOG_INFO, "panel: the USB device is still being written to");
			_panel->askWriting(place, now);
			Panel::Result result;
			result.redraw = true;
			std::ignore = panelSettle(result);
			break;
		}
		case Kind::Failed:
			say("{device} can't be opened.");
			break;
		case Kind::Refused:
			say("The remote computer doesn't take {device}.");
			break;
		default:
			break;
	}
}
