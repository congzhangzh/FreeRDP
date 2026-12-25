/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what a failed login means for a lost connection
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

#include <freerdp/client.h>
#include <freerdp/error.h>

#include "sdl_not_asked.hpp"

namespace sdl::lost_refusal
{
	struct Verdict
	{
		bool ends;                  /* the session ends, and a window says why */
		CLIENT_LOGIN_RESULT result; /* else: what the rules of the lost connection are told */
	};

	/* error: freerdp_get_last_error(). judge(): client_auto_reconnect_result(), asked only when the
	 * certificate didn't end the login */
	template <typename Judge>
	[[nodiscard]] Verdict verdict(not_asked::Question notAsked, bool certDeclined, UINT32 error,
	                              Judge judge)
	{
		/* the next login could not show the question either */
		if (notAsked != not_asked::Question::None)
			return { true, CLIENT_LOGIN_REFUSED };
		/* as Stop: no login by itself, Connect again asks again */
		if (certDeclined)
			return { false, CLIENT_LOGIN_REFUSED };
		const CLIENT_LOGIN_RESULT result = judge();
		/* the user said no, to the question for a password for example: as Stop too */
		return { (result == CLIENT_LOGIN_REFUSED) && (error != FREERDP_ERROR_CONNECT_CANCELLED),
			     result };
	}
} // namespace sdl::lost_refusal
