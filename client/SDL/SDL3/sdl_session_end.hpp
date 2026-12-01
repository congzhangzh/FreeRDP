/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the exit code of a session that ran and ended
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

#include <winpr/wtypes.h>

#include <freerdp/error.h>

namespace sdl::session_end
{
	/** sdl::error::CONNECT_GFX_CODEC_STRICT (sdl_utils.hpp; sdl_context.cpp asserts they agree) */
	constexpr int STRICT_EXIT = 162;

	/** The exit code of a session that connected and then ended: the one its error info gives
	 *  (@p infoExitCode, from the server's ERRINFO_*), unless the server said nothing
	 *  (ERRINFO_SUCCESS) and the client ended the session itself because /gfx-codec-strict
	 *  tripped (its last error). The GFX channel's caps confirm may come just after the connection
	 *  completed (a fast machine): then the session loop ends by the abort, and the strict reason is
	 *  only in the last error. A reason the server gave wins. */
	[[nodiscard]] inline int exitCode(UINT32 errorInfo, UINT32 lastError, int infoExitCode)
	{
		if ((errorInfo == ERRINFO_SUCCESS) && (lastError == FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT))
			return STRICT_EXIT;
		return infoExitCode;
	}
} // namespace sdl::session_end
