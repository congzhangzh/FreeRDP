/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL3 Client - the local input method off for the session's windows (Windows)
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
#include "sdl_win32_ime.hpp"

#if defined(_WIN32)

#include <cstring>

#include <windows.h>
#include <imm.h>

bool sdl_win32_disable_ime(SDL_Window* window)
{
	if (!window)
		return false;
	/* another video driver (offscreen, dummy) has no HWND and no IME */
	const char* driver = SDL_GetCurrentVideoDriver();
	if (!driver || (strcmp(driver, "windows") != 0))
		return true;

	auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(
	    SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
	if (!hwnd)
		return false;

	/* a NULL context: no IME for this window (and none for child windows created later, which
	 * the session has none of) */
	if (!ImmAssociateContextEx(hwnd, nullptr, 0))
		return false;

	HIMC himc = ImmGetContext(hwnd);
	if (!himc)
		return true;
	ImmReleaseContext(hwnd, himc);
	return false;
}

#else

bool sdl_win32_disable_ime([[maybe_unused]] SDL_Window* window)
{
	return true;
}

#endif
