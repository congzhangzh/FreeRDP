/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client
 *
 * Copyright 2022 Armin Novak <armin.novak@thincast.com>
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

#include <functional>

#include "sdl_context.hpp"

/** SDL's thread: may sdl_run_while() be called now? Only from the main loop's wait for events, not
 *  while an event is handled (SDL takes events there too, and dialogs take their own), nor when too
 *  many of them run inside of each other. */
[[nodiscard]] bool sdl_can_run_while();

/** SDL's thread, from code that SDL calls and that must return with a result: the session goes on
 *  (keys, mouse, screen) as in the main loop while @p waiting returns true, for at most @p ms. Only
 *  if sdl_can_run_while(). Push an event when @p waiting changes: then it looks again.
 *  @return false when the session ends */
[[nodiscard]] bool sdl_run_while(SdlContext* sdl, const std::function<bool()>& waiting, Uint64 ms);
