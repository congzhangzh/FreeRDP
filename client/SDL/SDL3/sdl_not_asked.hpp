/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a question that could not be shown is not a "no"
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

#include <sstream>
#include <string>

#include <SDL3/SDL.h>

#if defined(SDL_PLATFORM_LINUX) || defined(SDL_PLATFORM_FREEBSD) || \
    defined(SDL_PLATFORM_OPENBSD) || defined(SDL_PLATFORM_NETBSD)
#include <unistd.h>
#endif

namespace sdl::not_asked
{
	/* SDL_ShowMessageBox() returns false when it could show nothing: under Wayland it starts the
	 * program zenity, which may be missing. Nobody answered then: the connection is still not
	 * made, but the user is told why instead of being taken for somebody who said no. */
	constexpr int NOT_ASKED = -1;

	enum class Question
	{
		None, /* every question was shown */
		NewCertificate,
		ChangedCertificate,
		Gateway
	};

	/* The answer from what SDL_ShowMessageBox() returned and the answer that belongs to the button
	 * pressed (0, a "no", for a window closed without one). Never more than 0 without a window. */
	[[nodiscard]] inline int answer(bool shown, int pressed)
	{
		return shown ? pressed : NOT_ASKED;
	}

	/* Window thread: shows the question and waits. pressed(button) gives the answer that belongs to
	 * a button (-1: closed without one). */
	template <typename Pressed>
	[[nodiscard]] int ask(const SDL_MessageBoxData& data, Pressed pressed)
	{
		int button = -1;
		const bool shown = SDL_ShowMessageBox(&data, &button);
		if (!shown)
			SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "the question \"%s\" could not be shown: %s",
			             data.title ? data.title : "", SDL_GetError());
		return answer(shown, shown ? pressed(button) : 0);
	}

	/* SDL's message box is the program zenity on Linux and BSD: missing when it is in no folder of
	 * path (the PATH variable). False on any other system */
	[[nodiscard]] inline bool zenityMissing([[maybe_unused]] const char* path)
	{
#if defined(SDL_PLATFORM_LINUX) || defined(SDL_PLATFORM_FREEBSD) || \
    defined(SDL_PLATFORM_OPENBSD) || defined(SDL_PLATFORM_NETBSD)
		std::istringstream folders(path ? path : "");
		for (std::string folder; std::getline(folders, folder, ':');)
		{
			if (access(((folder.empty() ? "." : folder) + "/zenity").c_str(), X_OK) == 0)
				return false;
		}
		return true;
#else
		return false;
#endif
	}

	/* What the user reads (the product owner's words) */
	[[nodiscard]] inline std::string message(Question question, bool missingZenity)
	{
		std::string text;
		switch (question)
		{
			case Question::NewCertificate:
				text =
				    "The app has a question about the server's certificate, but couldn't show it, "
				    "so it didn't connect.";
				break;
			case Question::ChangedCertificate:
				text = "The server's certificate has changed. The app must ask you about it, but "
				       "couldn't show the question, so it didn't connect.";
				break;
			case Question::Gateway:
				text =
				    "The gateway has a message for you, but the app couldn't show it, so it didn't "
				    "connect.";
				break;
			default:
				return text;
		}
		if (missingZenity)
			text += " Install the program \"zenity\", then connect again.";
		return text;
	}

	/* The error window's text: the reason first, then the code as the client reported it */
	[[nodiscard]] inline std::string withDetail(const std::string& why, const std::string& detail)
	{
		if (why.empty())
			return detail;
		return detail.empty() ? why : why + "\n\n" + detail;
	}
} // namespace sdl::not_asked
