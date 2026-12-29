/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what the system says about this computer's cameras and microphone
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

#include <atomic>
#include <cstdint>
#include <memory>

namespace sdl::watch
{
	/** How often the cameras are listed after a change: Windows names a new device a moment before
	 * its cameras can be listed */
#if defined(_WIN32)
	constexpr unsigned looksPerChange = 4;
#else
	constexpr unsigned looksPerChange = 1;
#endif

	/** The cameras there are as one number: another one when something was plugged in or pulled
	 * out. Opens none of them. Any thread */
	[[nodiscard]] uint64_t cameras();

	/** Whether the system lets this program use the microphone. Only the Mac asks its user before;
	 * elsewhere it is always Allowed and a refusal shows when the microphone is opened */
	enum class Access : int
	{
		Unasked,
		Asking,
		Allowed,
		Denied
	};
	[[nodiscard]] Access microphone();
	/** The system asks the user; the answer comes any time later, on any thread: into answer, then
	 * the event that runs the panel (SDL_EVENT_USER_TOPBAR) */
	void askMicrophone(const std::shared_ptr<std::atomic<Access>>& answer);
} // namespace sdl::watch
