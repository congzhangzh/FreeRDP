/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: whose event it is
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
#pragma once

#include <cstdint>

#include <SDL3/SDL.h>

/* An iPhone runs several sessions at once, and SDL has one event queue: a session's threads and
 * timers, and its work on the main thread, say whose events they send. Everywhere else there is one
 * session and nobody asks. */
namespace sdl::events
{
	/** No session named: the one the user sees */
	constexpr uint32_t seen = 0;

	/** The session this thread sends events for */
	[[nodiscard]] uint32_t owner();

	/** This thread sends for that session while this lives */
	class Of
	{
	  public:
		explicit Of(uint32_t session);
		~Of();
		Of(const Of&) = delete;
		Of(Of&&) = delete;
		Of& operator=(const Of&) = delete;
		Of& operator=(Of&&) = delete;

	  private:
		uint32_t _before;
	};

	/** SDL_PushEvent, with the owner in the field SDL leaves to nobody */
	[[nodiscard]] inline bool push(SDL_Event& event)
	{
		event.common.reserved = owner();
		return SDL_PushEvent(&event);
	}
	[[nodiscard]] uint32_t ownerOf(const SDL_Event& event);

	/** What becomes of an event while several sessions run */
	enum class To
	{
		Seen,  /**< the session the user sees */
		Owner, /**< the one that sent it, seen or not */
		Later, /**< a question of one not seen: when the user is back there */
		Nobody
	};
	/** @param known the owner still runs
	 * @param seenNow the session the user sees, 0 for none
	 * @param list the computer list is over it: the keys and touches are the list's */
	[[nodiscard]] To route(const SDL_Event& event, bool known, uint32_t seenNow, bool list);
} // namespace sdl::events
