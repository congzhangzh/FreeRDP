/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the app's own box that asks about a server's certificate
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
#include <utility>
#include <vector>

#include "sdl_cert_box.hpp"
#include "../sdl_context.hpp"
#include "../sdl_utils.hpp"

using Button = sdl::CertKeys::Button;
using Result = sdl::Questions::Result;

static constexpr int boxWidth = 900;
static constexpr int buttonHeight = 40;
static constexpr int margin = 12;
/* what SdlButtonList::populate() leaves between two buttons, twice right of the last one */
static constexpr int buttonGap = 10;
/* of the text, in the box's points: just enough, so that on a small screen the line of a lost
 * connection with its Stop stays free above the box */
static constexpr int lineHeight = 19;

SdlCertBox::SdlCertBox(SdlContext* sdl) : _sdl(sdl)
{
}

SdlCertBox::~SdlCertBox()
{
	destroy();
}

void SdlCertBox::destroy()
{
	close(false);
}

Result SdlCertBox::ask(const std::string& title, const std::string& text, bool changed,
                       const std::function<bool()>& stopped)
{
	const auto number = _questions.ask();
	{
		const std::scoped_lock lock(_lock);
		_waiting[number] = { title, text, changed };
	}
	if (!sdl_push_user_event(SDL_EVENT_USER_CERT_BOX))
		std::ignore = _questions.answer(number, Result::NotAsked);
	const auto result = _questions.wait(number, stopped);
	{
		const std::scoped_lock lock(_lock);
		_waiting.erase(number);
	}
	/* a box that is still there goes away */
	std::ignore = sdl_push_user_event(SDL_EVENT_USER_CERT_BOX);
	return result;
}

void SdlCertBox::look()
{
	/* over without an answer from here: the connection ends */
	if ((_number != 0) && !_questions.open(_number))
		close(false);
	if (_number != 0)
		return;

	Question question;
	{
		const std::scoped_lock lock(_lock);
		const auto it = std::find_if(_waiting.begin(), _waiting.end(), [this](const auto& waiting)
		                             { return _questions.open(waiting.first); });
		if (it == _waiting.end())
			return;
		_number = it->first;
		question = it->second;
	}
	if (open(question))
		return;
	WLog_Print(_sdl->getWLog(), WLOG_ERROR, "the question \"%s\" could not be shown: %s",
	           question.title.c_str(), SDL_GetError());
	finish(Result::NotAsked);
}

/* What it means first, then the certificates. Without the message's own empty lines at the end and
 * more than one between two parts: the box stays low. */
[[nodiscard]] static std::string words(const std::string& technical, bool changed)
{
	std::string text = changed
	                       ? "This server doesn't show the certificate it had last time. That is "
	                         "normal if the server was set up again.\n"
	                         "If you don't know why it changed, somebody may be listening in: "
	                         "choose Cancel and ask whoever runs the server.\n\n"
	                       : "The app can't check this server's certificate. Continue only if "
	                         "you know this server.\n\n";
	for (const char c : technical)
	{
		if ((c != '\n') || (text.compare(text.size() - 2, 2, "\n\n") != 0))
			text += c;
	}
	while (text.back() == '\n')
		text.pop_back();
	return text;
}

bool SdlCertBox::open(const Question& question)
{
	_dialog = _sdl->getDialog().isVisible();
	_sdl->getDialog().show(false);

	auto* const parent = _sdl->getFirstWindow();
	int width = boxWidth;
	_message = words(question.text, question.changed);
	const auto lines = std::count(_message.begin(), _message.end(), '\n') + 1;
	int height = (static_cast<int>(lines) * lineHeight) + buttonHeight + (3 * margin);
	const auto display =
	    parent ? SDL_GetDisplayForWindow(parent->window()) : SDL_GetPrimaryDisplay();
	SDL_Rect room = {};
	if (SDL_GetDisplayUsableBounds(display, &room) && (room.w > 0) && (room.h > 0))
	{
		/* a small screen: the text shrinks, the buttons stay on it */
		width = std::min(width, room.w - (2 * margin));
		height = std::min(height, room.h - (5 * margin));
	}
	if ((width <= 0) || (height <= buttonHeight + (3 * margin)))
		return false;

	if (!reset(question.title, static_cast<size_t>(width), static_cast<size_t>(height)))
		return false;
	/* its child, so that it stays above it, but not modal: Stop beside it must work */
	if (parent && !SDL_SetWindowParent(_window.get(), parent->window()))
		WLog_Print(_sdl->getWLog(), WLOG_WARN, "the certificate box has no parent window: %s",
		           SDL_GetError());

	const SDL_FRect rect = { static_cast<float>(margin), static_cast<float>(margin),
		                     static_cast<float>(width - (2 * margin)),
		                     static_cast<float>(height - buttonHeight - (3 * margin)) };
	_text = std::make_unique<SdlWidget>(_renderer, rect);
	if (!_text->set_wrap(true, static_cast<size_t>(width)))
		return false;
	const int buttonWidth = (width - (2 * margin) - (2 * buttonGap)) / 3;
	if (!_buttons.populate(_renderer, { "Always trust", "Trust once", "Cancel" },
	                       { static_cast<int>(Button::Permanent),
	                         static_cast<int>(Button::Temporary),
	                         static_cast<int>(Button::Cancel) },
	                       width + (2 * buttonGap) - margin, height - buttonHeight - margin,
	                       buttonWidth, buttonHeight))
		return false;

	_keys = sdl::CertKeys(question.changed);
	int count = 0;
	const bool* const state = SDL_GetKeyboardState(&count);
	for (int code = 0; state && (code < count); code++)
	{
		if (state[code])
			_keys.held(sdl::CertKeys::key(
			    SDL_GetKeyFromScancode(static_cast<SDL_Scancode>(code), SDL_KMOD_NONE, false),
			    SDL_KMOD_NONE));
	}
	_finger = 0;
	if (!SDL_ShowWindow(_window.get()))
		return false;
	/* a desktop may refuse it: the box is above its parent anyway */
	std::ignore = SDL_RaiseWindow(_window.get());
	draw();
	return true;
}

void SdlCertBox::close(bool back)
{
	_number = 0;
	_text.reset();
	_message.clear();
	_buttons.clear();
	_renderer.reset();
	_window.reset();
	if (std::exchange(_dialog, false) && back)
		_sdl->getDialog().show(true);
}

void SdlCertBox::finish(Result result)
{
	const auto number = _number;
	close(true);
	std::ignore = _questions.answer(number, result);
}

void SdlCertBox::choose(Button button)
{
	Result result = Result::Declined;
	switch (button)
	{
		case Button::None:
			return;
		case Button::Permanent:
			result = Result::Permanent;
			break;
		case Button::Temporary:
			result = Result::Temporary;
			break;
		default:
			break;
	}
	finish(result);
}

bool SdlCertBox::updateInternal()
{
	return _text && _text->update_text(_message);
}

void SdlCertBox::draw()
{
	const auto chosen = _keys.chosen();
	if (chosen == Button::None)
		std::ignore = _buttons.set_highlight_next(true);
	else
		std::ignore = _buttons.set_highlight(static_cast<size_t>(chosen) - 1);
	std::ignore = update();
}

bool SdlCertBox::ours(SDL_WindowID id) const
{
	return _window && (SDL_GetWindowID(_window.get()) == id);
}

bool SdlCertBox::key(const SDL_KeyboardEvent& ev)
{
	const auto now = SDL_GetTicks();
	const bool bySDL = sdl::letGoBySDL(ev);
	const bool box = _keyOwner.box(_number != 0, ev.scancode, ev.down, ev.repeat, bySDL, now);
	if (_number == 0)
		return box;
	if (!ev.down)
	{
		/* the same key, whatever was pressed beside it since */
		_keys.up(sdl::CertKeys::key(ev.key, SDL_KMOD_NONE), bySDL, now);
		return box;
	}
	const auto button = _keys.down(sdl::CertKeys::key(ev.key, ev.mod), ev.repeat, now);
	if (button != Button::None)
		choose(button);
	else
		draw();
	return box;
}

Button SdlCertBox::buttonAt(float x, float y)
{
	const auto button = _buttons.get_selected(x, y);
	return button ? static_cast<Button>(button->id()) : Button::None;
}

bool SdlCertBox::mouse(const SDL_MouseButtonEvent& ev)
{
	const bool here = ours(ev.windowID);
	const bool box = _mouseOwner.box(here, ev.button, ev.down);
	if ((_number == 0) || (ev.button != SDL_BUTTON_LEFT))
		return box;
	const auto button = here ? buttonAt(ev.x, ev.y) : Button::None;
	if (ev.down)
		_keys.press(button, SDL_GetTicks());
	else
		choose(_keys.release(button));
	return box;
}

bool SdlCertBox::finger(const SDL_TouchFingerEvent& ev)
{
	if (ev.type == SDL_EVENT_FINGER_MOTION)
		return _fingerOwner.has(ev.fingerID);
	const bool down = ev.type == SDL_EVENT_FINGER_DOWN;
	const bool here = ours(ev.windowID);
	const bool box = _fingerOwner.box(here, ev.fingerID, down);
	if ((_number == 0) || !box)
		return box;
	auto button = Button::None;
	int w = 0;
	int h = 0;
	if (here && SDL_GetWindowSize(_window.get(), &w, &h))
		button = buttonAt(ev.x * static_cast<float>(w), ev.y * static_cast<float>(h));
	/* one finger presses, others beside it do nothing */
	if (down && (_finger == 0))
	{
		_finger = ev.fingerID;
		_keys.press(button, SDL_GetTicks());
	}
	else if (!down && (_finger == ev.fingerID))
	{
		_finger = 0;
		choose(_keys.release((ev.type == SDL_EVENT_FINGER_UP) ? button : Button::None));
	}
	return box;
}

bool SdlCertBox::handle(const SDL_Event& event)
{
	switch (event.type)
	{
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
			return key(event.key);
		case SDL_EVENT_TEXT_EDITING:
		case SDL_EVENT_TEXT_INPUT:
			if (_number == 0)
				return _keyOwner.any();
			_keys.text((event.type == SDL_EVENT_TEXT_INPUT) ? event.text.text : event.edit.text);
			draw();
			return true;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
			return mouse(event.button);
		case SDL_EVENT_FINGER_DOWN:
		case SDL_EVENT_FINGER_UP:
		case SDL_EVENT_FINGER_MOTION:
		case SDL_EVENT_FINGER_CANCELED:
			return finger(event.tfinger);
		default:
			break;
	}
	if (_number == 0)
		return false;

	switch (event.type)
	{
		case SDL_EVENT_MOUSE_MOTION:
			if (!ours(event.motion.windowID))
				return false;
			_buttons.set_mouseover(event.motion.x, event.motion.y);
			draw();
			return true;
		case SDL_EVENT_MOUSE_WHEEL:
			return ours(event.wheel.windowID);
		default:
			break;
	}
	if ((event.type < SDL_EVENT_WINDOW_FIRST) || (event.type > SDL_EVENT_WINDOW_LAST) ||
	    !ours(event.window.windowID))
		return false;
	switch (event.type)
	{
		case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
			choose(Button::Cancel);
			break;
		case SDL_EVENT_WINDOW_EXPOSED:
			draw();
			/* now it can be read */
			_keys.shown(SDL_GetTicks());
			break;
		default:
			draw();
			break;
	}
	return true;
}
