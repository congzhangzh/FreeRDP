/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the iPhone and iPad keyboard
 *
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

#include <string>
#include <vector>

#include <SDL3/SDL.h>

namespace sdl::ios
{
	/** The on-screen keyboard SDL just showed for \p window, made a raw one: ASCII only (no
	 * pinyin or kana composed on the phone, no emoji), no smart quotes, dashes or inserts, no
	 * predictions. Every character it types is a key; the remote computer's own input method
	 * composes Chinese or Japanese.
	 * @return the keyboard's language (e.g. "en-US"), empty if SDL's text field was not found */
	[[nodiscard]] std::string rawKeyboard(SDL_Window* window);

	/** The connection list (UIKit, before any session window): saved connections, a ready
	 * link from the clipboard, the four transport modes. Returns once the user pressed Connect.
	 * @param note a line shown above the list (how the last session ended), may be empty
	 * @param args the session's command line, without the program name (it holds the password:
	 *             wipe it after use)
	 * @param title the connection's name, for the next note
	 * @return false when no screen can show the list */
	[[nodiscard]] bool shell(const std::string& note, std::vector<std::string>& args,
	                         std::string& title);

	/** The device's language for the list and the words around a session (BCP 47, e.g.
	 * "zh-Hans-CN"): the first of the user's preferred languages */
	[[nodiscard]] std::string language();

	/** The note for a session that failed: "{name}: it did not connect: {why}", in the
	 * device's language */
	[[nodiscard]] std::string endedNote(const std::string& title, const std::string& why);
} // namespace sdl::ios
