/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: when a window is asked for full screen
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

namespace sdl::fullscreen
{
	struct Window
	{
		bool wayland;    /**< SDL runs on Wayland */
		bool fullscreen; /**< it is in full screen now */
		bool picture;    /**< it has shown a picture */
	};

	/** @return true when a call to enter or leave full screen is passed on to SDL.
	 *
	 * A /f window is created in full screen on its display, and the login asks for that once more.
	 * On Wayland SDL drops the repeat only when it knows the window's display, and it learns that
	 * from the window's first picture. Before it, moving the window, its full screen mode and
	 * full screen itself each went to the compositor as a new request, with an empty commit of a
	 * window it had not drawn yet. weston then left the shadow of the window's frame above it:
	 * the session stood 12 pixels too far up and left, and no click reached it. It hit the starts
	 * where the login was faster than the first picture. */
	[[nodiscard]] constexpr bool ask(bool enter, const Window& window)
	{
		return !enter || !window.wayland || !window.fullscreen || window.picture;
	}
}
