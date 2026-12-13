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

#include <SDL3/SDL.h>

namespace sdl::ios
{
	/** The on-screen keyboard SDL just showed for \p window, made a raw one: ASCII only (no
	 * pinyin or kana composed on the phone, no emoji), no smart quotes, dashes or inserts, no
	 * predictions. Every character it types is a key; the remote computer's own input method
	 * composes Chinese or Japanese.
	 * @return the keyboard's language (e.g. "en-US"), empty if SDL's text field was not found */
	[[nodiscard]] std::string rawKeyboard(SDL_Window* window);
} // namespace sdl::ios
