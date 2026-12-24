/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the pointer's place in the session, when it has one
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

#include <optional>

#include <SDL3/SDL_rect.h>

namespace sdl::pointer
{
	/** What the pointer is over */
	enum class Under
	{
		Nothing,    /**< no window of the session: another program, the desktop, a dialog */
		RemoteApp,  /**< a RemoteApp window, 1:1 */
		NoRenderer, /**< a session window SDL has no renderer for */
		Session     /**< a session window, its places are the renderer's */
	};

	/** The pointer's place on what the renderer draws, nothing when it has none. 0,0 is a place
	 * like any other: sent without need it puts the remote pointer into the top left corner, which
	 * opens the overview in GNOME.
	 * @param convert bool(const SDL_FPoint& window, SDL_FPoint& drawn), false when it failed */
	template <typename Convert>
	[[nodiscard]] std::optional<SDL_FPoint> place(Under under, const SDL_FPoint& pos,
	                                              Convert&& convert)
	{
		switch (under)
		{
			case Under::RemoteApp:
			case Under::NoRenderer:
				return pos;
			case Under::Session:
			{
				SDL_FPoint drawn{};
				if (convert(pos, drawn))
					return drawn;
				return std::nullopt;
			}
			case Under::Nothing:
			default:
				return std::nullopt;
		}
	}
} // namespace sdl::pointer
