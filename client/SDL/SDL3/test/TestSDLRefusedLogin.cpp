/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the refused login's message (sdl_refused_login.hpp)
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
#include <string>

#include "../sdl_refused_login.hpp"

static int fails = 0;

static void check(bool ok, const char* what)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s\n", what);
		fails++;
	}
}

int main()
{
	using namespace sdl::refused_login;
	const std::string detail =
	    "FREERDP_ERROR_INSUFFICIENT_PRIVILEGES [0x0002000A]\nInsufficient privileges to establish "
	    "a connection.";

	check(matches(144), "144 (refused while connecting) is a refused login");
	check(matches(9), "9 (refused during the session) is a refused login");
	check(!matches(0) && !matches(131) && !matches(132) && !matches(134) && !matches(154),
	      "success, a failed connect and the NLA logon failures are not");

	const auto msg = message(144, detail);
	check(msg.rfind(TEXT, 0) == 0, "the message starts with the sentence");
	check(msg.find(detail) != std::string::npos, "the code line is kept below it");
	check(message(9, "") == TEXT, "with no detail, the sentence alone");
	check(message(131, detail) == detail, "another failure keeps its own text");
	check(message(134, "Logon failed.") == "Logon failed.",
	      "an NLA logon failure keeps its own text");
	check(std::string(TEXT).find("refused the login") != std::string::npos &&
	          std::string(TEXT).find("short name") != std::string::npos,
	      "the product owner's sentence");

	if (fails == 0)
		(void)printf("TestSDLRefusedLogin: all passed\n");
	return fails == 0 ? 0 : 1;
}
