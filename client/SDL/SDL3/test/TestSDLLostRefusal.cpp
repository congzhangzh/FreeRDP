/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a failed login of a lost connection (sdl_lost_refusal.hpp)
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

#include "../sdl_lost_refusal.hpp"

using sdl::not_asked::Question;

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
	int judged = 0;
	const auto verdict =
	    [&judged](Question notAsked, bool declined, UINT32 error, CLIENT_LOGIN_RESULT result)
	{
		judged = 0;
		return sdl::lost_refusal::verdict(notAsked, declined, error,
		                                  [&judged, result]()
		                                  {
			                                  judged++;
			                                  return result;
		                                  });
	};

	/* what the library reports after every certificate that wasn't accepted */
	const UINT32 tls = FREERDP_ERROR_TLS_CONNECT_FAILED;
	for (const auto question :
	     { Question::NewCertificate, Question::ChangedCertificate, Question::Gateway })
	{
		check(verdict(question, false, tls, CLIENT_LOGIN_FAILED).ends,
		      "a question could not be shown: the session ends, no further login");
		check(judged == 0, "a question could not be shown: the error doesn't matter");
	}

	auto v = verdict(Question::None, true, tls, CLIENT_LOGIN_FAILED);
	check(!v.ends && (v.result == CLIENT_LOGIN_REFUSED), "declined: as Stop, the session stays");
	check(judged == 0, "declined: the error doesn't matter");

	v = verdict(Question::None, false, tls, CLIENT_LOGIN_FAILED);
	check(!v.ends && (v.result == CLIENT_LOGIN_FAILED), "a failed login: tried again");
	check(judged == 1, "a failed login: judged once");
	v = verdict(Question::None, false, FREERDP_ERROR_AUTHENTICATION_FAILED,
	            CLIENT_LOGIN_AUTH_FAILED);
	check(!v.ends && (v.result == CLIENT_LOGIN_AUTH_FAILED), "a failed authentication: the rules");
	check(verdict(Question::None, false, FREERDP_ERROR_CONNECT_WRONG_PASSWORD, CLIENT_LOGIN_REFUSED)
	          .ends,
	      "a refused login: the session ends");
	v = verdict(Question::None, false, FREERDP_ERROR_CONNECT_CANCELLED, CLIENT_LOGIN_REFUSED);
	check(!v.ends && (v.result == CLIENT_LOGIN_REFUSED), "cancelled by the user: as Stop");

	if (fails == 0)
		(void)printf("TestSDLLostRefusal: all passed\n");
	return fails == 0 ? 0 : 1;
}
