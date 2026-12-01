/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the exit code of a session that ran and ended (test)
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

#include "../sdl_session_end.hpp"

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
	using sdl::session_end::exitCode;
	using sdl::session_end::STRICT_EXIT;

	/* kit run 46733141165 (arm64, strict-trip): the strict last error set at the caps confirm,
	 * the server's error info still ERRINFO_SUCCESS when the session loop ended: 162, not 0 */
	check(exitCode(ERRINFO_SUCCESS, FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT, 0) == STRICT_EXIT,
	      "strict last error, then ERRINFO_SUCCESS: the strict exit code (162)");
	check(STRICT_EXIT == 162, "162, as the kit's strict-trip and depth-trip expect");

	/* nothing else changes */
	check(exitCode(ERRINFO_SUCCESS, FREERDP_ERROR_SUCCESS, 0) == 0,
	      "a session that ended normally stays a success");
	check(exitCode(ERRINFO_SUCCESS, FREERDP_ERROR_CONNECT_FAILED, 0) == 0,
	      "another last error keeps the error info's exit code");
	check(exitCode(ERRINFO_LOGOFF_BY_USER, FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT, 12) == 12,
	      "a reason the server gave wins over the strict last error");

	if (fails == 0)
		(void)printf("TestSDLSessionEnd: all passed\n");
	return fails == 0 ? 0 : 1;
}
