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
#pragma once

#include <SDL3/SDL.h>

/* The keys typed into a session window belong to the remote, whose own input method composes
 * them: a local one (a CJK IME) would eat them into its own candidate window first. SDL turns
 * the local IME off only for the first window that ever touched it (SDL_windowskeyboard.c,
 * ime_hwnd_main), which in this client is a short-lived probe window, so every session window
 * kept Windows' default input context. This detaches it, as mstsc does: the keys arrive as
 * scancodes. Returns true when the window has no input context afterwards; always true off
 * Windows (nothing to do). */
bool sdl_win32_disable_ime(SDL_Window* window);
