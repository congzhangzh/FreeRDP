/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a question that could not be shown (sdl_not_asked.hpp)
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

#include "../sdl_not_asked.hpp"

static int fails = 0;

static void check(bool ok, const char* what)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s\n", what);
		fails++;
	}
}

static bool has(const std::string& text, const char* part)
{
	return text.find(part) != std::string::npos;
}

int main()
{
	using namespace sdl::not_asked;

	check(answer(true, 0) == 0, "shown and cancelled: a no");
	check((answer(true, 1) == 1) && (answer(true, 2) == 2), "shown and accepted: that answer");
	for (int pressed = -1; pressed <= 2; pressed++)
		check(answer(false, pressed) == NOT_ASKED,
		      "not shown: not asked, whatever the button says");
	check(NOT_ASKED < 0, "not asked is neither a no (0) nor an answer that accepts (> 0)");

	/* the real SDL_ShowMessageBox(): the dummy video driver has no message box, and with this hint
	 * SDL tries no other driver, so no window can open */
	if (!SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy") || !SDL_Init(SDL_INIT_VIDEO))
		check(false, "SDL starts with the dummy video driver");
	else
	{
		const SDL_MessageBoxButtonData button = { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 24,
			                                      "yes" };
		const SDL_MessageBoxData data = {
			SDL_MESSAGEBOX_WARNING, nullptr, "a question", "text", 1, &button, nullptr
		};
		bool pressed = false;
		const int rc = ask(data,
		                   [&pressed](int)
		                   {
			                   pressed = true;
			                   return 2;
		                   });
		check(rc == NOT_ASKED, "SDL can show nothing: not asked");
		check(!pressed, "SDL can show nothing: no button is looked at");
		SDL_Quit();
	}

	const auto first = message(Question::NewCertificate, false);
	const auto changed = message(Question::ChangedCertificate, false);
	const auto gateway = message(Question::Gateway, false);
	check(message(Question::None, true).empty(), "every question was shown: nothing to tell");
	check(has(first, "a question about the server's certificate") && !has(first, "changed"),
	      "the words at a first connect");
	check(has(changed, "The server's certificate has changed."), "the words at a changed one");
	check(has(gateway, "The gateway has a message for you"), "the words for a gateway's message");
	for (const auto& text : { first, changed, gateway })
	{
		check(has(text, "so it didn't connect."), "every text says that it didn't connect");
		check(!has(text, "zenity"), "zenity is there: not a word about it");
	}
	check(has(message(Question::NewCertificate, true), "Install the program \"zenity\""),
	      "zenity is missing: what to install");

#if defined(SDL_PLATFORM_LINUX) || defined(SDL_PLATFORM_FREEBSD) || \
    defined(SDL_PLATFORM_OPENBSD) || defined(SDL_PLATFORM_NETBSD)
	check(zenityMissing("/nonexistent-a:/nonexistent-b"), "zenity in no folder: missing");
	check(zenityMissing(nullptr), "no PATH: missing");
#else
	check(!zenityMissing("/nonexistent-a"), "this system needs no zenity");
#endif

	const std::string code = "ERRCONNECT_TLS_CONNECT_FAILED [0x00020008]";
	check(withDetail("", code) == code, "nothing to tell: the code's text as it was");
	check(withDetail(first, code) == first + "\n\n" + code, "the reason first, the code below it");
	check(withDetail(first, "") == first, "no code: the reason alone");

	if (fails == 0)
		(void)printf("TestSDLNotAsked: all passed\n");
	return fails == 0 ? 0 : 1;
}
