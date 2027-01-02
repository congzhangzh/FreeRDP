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

#include "sdl_events_of.hpp"
#include "sdl_utils.hpp"

namespace sdl::events
{
	static thread_local uint32_t s_owner = seen;

	uint32_t owner()
	{
		return s_owner;
	}

	Of::Of(uint32_t session) : _before(s_owner)
	{
		s_owner = session;
	}

	Of::~Of()
	{
		s_owner = _before;
	}

	uint32_t ownerOf(const SDL_Event& event)
	{
		/* SDL's own events have nothing there */
		const bool ours =
		    (event.type >= SDL_EVENT_USER) || (event.type == SDL_EVENT_CLIPBOARD_UPDATE);
		return ours ? event.common.reserved : seen;
	}

	To route(const SDL_Event& event, bool known, uint32_t seenNow, bool list)
	{
		const auto from = ownerOf(event);
		if (from != seen)
		{
			/* what it points to went with its session */
			if (!known)
				return To::Nobody;
			const bool question = (event.type >= SDL_EVENT_USER_CERT_BOX) &&
			                      (event.type <= SDL_EVENT_USER_RETRY_DIALOG);
			return (question && (from != seenNow)) ? To::Later : To::Owner;
		}
		if (seenNow == seen)
			return To::Nobody;
		/* a password typed in the list is not the session's */
		const bool input =
		    ((event.type >= SDL_EVENT_KEY_DOWN) && (event.type < SDL_EVENT_CLIPBOARD_UPDATE)) ||
		    ((event.type >= SDL_EVENT_PEN_PROXIMITY_IN) && (event.type <= SDL_EVENT_PEN_AXIS));
		return (list && input) ? To::Nobody : To::Seen;
	}
} // namespace sdl::events
