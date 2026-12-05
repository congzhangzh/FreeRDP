/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the session's windows have no local input method (Windows)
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
#include <cstdio>

#include <windows.h>
#include <imm.h>

#include "../sdl_win32_ime.hpp"

static HWND hwndOf(SDL_Window* window)
{
	return static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window),
	                                                SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
}

static bool hasContext(HWND hwnd)
{
	HIMC himc = ImmGetContext(hwnd);
	if (!himc)
		return false;
	ImmReleaseContext(hwnd, himc);
	return true;
}

/* The client measures each display with a short-lived window before it opens the session's
 * windows (SdlWindow::query). SDL turns the IME off only for the first window that touched it,
 * so the session's windows kept the default input context and a CJK IME took their keys. */
int main()
{
	if (!SDL_Init(SDL_INIT_VIDEO))
	{
		(void)fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
		return 1;
	}
	int rc = 0;
	SDL_Window* probe = SDL_CreateWindow("probe", 64, 64, SDL_WINDOW_BORDERLESS);
	SDL_Window* first = SDL_CreateWindow("session 1", 320, 200, 0);
	SDL_Window* second = SDL_CreateWindow("session 2", 320, 200, 0);
	if (!probe || !first || !second)
	{
		(void)fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
		SDL_Quit();
		return 1;
	}
	SDL_DestroyWindow(probe);

	SDL_Window* windows[] = { first, second };
	for (SDL_Window* window : windows)
	{
		const HWND hwnd = hwndOf(window);
		if (!hwnd)
		{
			(void)fprintf(stderr, "%s: no HWND\n", SDL_GetWindowTitle(window));
			rc = 1;
			continue;
		}
		/* a record, not a check: SDL may fix it one day */
		(void)printf("%s: input context before: %s\n", SDL_GetWindowTitle(window),
		             hasContext(hwnd) ? "yes (the local IME would take the keys)" : "none");
		if (!sdl_win32_disable_ime(window))
		{
			(void)fprintf(stderr, "%s: sdl_win32_disable_ime failed\n", SDL_GetWindowTitle(window));
			rc = 1;
		}
		if (hasContext(hwnd))
		{
			(void)fprintf(stderr, "%s: still has an input context\n", SDL_GetWindowTitle(window));
			rc = 1;
		}
		else
			(void)printf("%s: input context after: none\n", SDL_GetWindowTitle(window));
	}
	/* the session's windows never start SDL's text input, which would bring the IME back */
	for (SDL_Window* window : windows)
	{
		if (SDL_TextInputActive(window))
		{
			(void)fprintf(stderr, "%s: SDL text input is active\n", SDL_GetWindowTitle(window));
			rc = 1;
		}
	}
	SDL_DestroyWindow(second);
	SDL_DestroyWindow(first);
	SDL_Quit();
	(void)printf("%s\n", rc ? "FAIL" : "PASS");
	return rc;
}
