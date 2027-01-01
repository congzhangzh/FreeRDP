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
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <SDL3/SDL.h>

#include "sdl_widget.hpp"
#include "sdl_widget_list.hpp"
#include "../sdl_cert_keys.hpp"
#include "../sdl_questions.hpp"

class SdlContext;

/** Above the session's window, but it doesn't block it: the app's event loop runs on, and Stop of a
 *  lost connection works beside the box. Everything but ask() belongs to the window's thread. */
class SdlCertBox : public SdlWidgetList
{
  public:
	explicit SdlCertBox(SdlContext* sdl);
	SdlCertBox(const SdlCertBox& other) = delete;
	SdlCertBox(SdlCertBox&& other) = delete;
	~SdlCertBox() override;

	SdlCertBox& operator=(const SdlCertBox& other) = delete;
	SdlCertBox& operator=(SdlCertBox&& other) = delete;

	/** The connection's thread: asks and waits.
	 *  @param changed another certificate than before, else the first connect
	 *  @param stopped the connection is to end */
	[[nodiscard]] sdl::Questions::Result ask(const std::string& title, const std::string& text,
	                                         bool changed, const std::function<bool()>& stopped);

	/** SDL_EVENT_USER_CERT_BOX: opens the box for a question that waits, or takes it away */
	void look();

	/** The app ends: an open box goes away while SDL and its fonts are still there */
	void destroy();

	/** @return true: the event was the box's, nobody else gets it */
	[[nodiscard]] bool handle(const SDL_Event& event);

  protected:
	[[nodiscard]] bool updateInternal() override;

  private:
	struct Question
	{
		std::string title;
		std::string text;
		bool changed = false;
	};

	[[nodiscard]] bool open(const Question& question);
	/** @param back the connection goes on: its dialog comes back, if it was there */
	void close(bool back);
	/** Takes the box away, then tells the result: the connection's thread may hide its dialog as
	 *  soon as it knows, that must not come before the dialog is back. */
	void finish(sdl::Questions::Result result);
	void choose(sdl::CertKeys::Button button);
	void draw();
	[[nodiscard]] bool ours(SDL_WindowID id) const;
	[[nodiscard]] bool key(const SDL_KeyboardEvent& ev);
	[[nodiscard]] bool mouse(const SDL_MouseButtonEvent& ev);
	[[nodiscard]] sdl::CertKeys::Button buttonAt(float x, float y);
	[[nodiscard]] bool finger(const SDL_TouchFingerEvent& ev);

	SdlContext* _sdl;
	sdl::Questions _questions;
	std::mutex _lock;
	std::map<std::uint64_t, Question> _waiting; /* guarded by _lock */

	std::uint64_t _number = 0; /* the question on the screen, 0 for none */
	sdl::CertKeys _keys{ true };
	std::unique_ptr<SdlWidget> _text;
	std::string _message;
	bool _dialog = false; /* the connection's dialog made room for the box */
	/* what went down in the box is let go of here too, open or not */
	sdl::Owner _keyOwner;
	sdl::Owner _mouseOwner;
	sdl::Owner _fingerOwner;
	SDL_FingerID _finger = 0;
};
