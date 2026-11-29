/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what the user reads when the server refused the login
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

namespace sdl::refused_login
{
	/* A server that refuses the login sends ERRINFO_SERVER_INSUFFICIENT_PRIVILEGES (0x9): a wrong
	 * user name or password on FreeRDP's shadow server, an account that may not use Remote
	 * Desktop on Windows. The client ends with one of these exit codes: 144
	 * (INSUFFICIENT_PRIVILEGES) when it came while connecting, 9 (USER_PRIVILEGES) when it came
	 * later. sdl_context.cpp checks that they are sdl::error's. */
	constexpr int SESSION_CODE = 9;
	constexpr int CONNECT_CODE = 144;

	/* What it means for the user, in place of "Insufficient privileges to establish a
	 * connection." (English, as the client's other messages) */
	constexpr const char* TEXT =
	    "The server refused the login. Check the user name and password, and that this account "
	    "may use Remote Desktop on that computer. On a Mac, use the short name of the account "
	    "whose screen is shared.";

	[[nodiscard]] inline bool matches(int exitCode)
	{
		return (exitCode == SESSION_CODE) || (exitCode == CONNECT_CODE);
	}

	/* The error dialog's text: for a refused login the sentence above, then the code as the
	 * client reported it (for whoever reads the details); any other text as it is. */
	[[nodiscard]] inline std::string message(int exitCode, const std::string& detail)
	{
		if (!matches(exitCode))
			return detail;
		if (detail.empty())
			return TEXT;
		return std::string(TEXT) + "\n\n" + detail;
	}
} // namespace sdl::refused_login
