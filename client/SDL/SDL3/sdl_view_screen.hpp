/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: one of the server's screens, picked for this device alone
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

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "sdl_overlay_model.hpp"
#include "sdl_view_zoom.hpp"

/** This device's own choice of the server's screens (/sdl-screen, the bar's Screens): all of them,
 * or one, cut out of the session's picture here. The server is asked for nothing, so another
 * device on the same server keeps its picture, and each can look at another screen. The server
 * tells every client its screens with their places (ASTATS_PDU_SCREENS); the picture is the
 * bounding box of those it shares. No SDL: tested without a screen. */
namespace sdl::view
{
	/** /sdl-screen's value: "all" is 0, else a screen's number, 1 to 16 as /server-screens
	 * counts them; nothing for any other text */
	[[nodiscard]] std::optional<uint32_t> parseScreen(const std::string& value);

	/** "all", or the number */
	[[nodiscard]] std::string screenWord(uint32_t number);

	struct Shown
	{
		uint32_t number = 0;      /**< the screen shown, 0: the whole picture */
		std::optional<Part> part; /**< its part of the session, none: the whole picture */
		std::string missing;      /**< why a picked screen is not shown, empty when it is */
		bool waiting = false;     /**< missing only until the server's (new) list comes */
	};

	/** @param number the screen picked, 0 for all
	 * @param session the size of the session's picture
	 * @return the picked screen's part of the picture. The whole picture when the server doesn't
	 * have or doesn't share that screen, and while its list and the picture don't agree (the
	 * server changes its screens: the list comes after the new picture) */
	[[nodiscard]] Shown shownScreen(const std::vector<overlay::ServerScreen>& screens,
	                                uint32_t number, Size session);

	/** @return "2 (1280x800 at 1280,0)", "all", or "all (screen 2: <why>)" for a screen picked
	 * and missing */
	[[nodiscard]] std::string shownText(const Shown& shown, uint32_t picked);

	/** The pick of one session, and what it shows as the server's list and picture change */
	class ScreenPick
	{
	  public:
		/** On: the bar's Screens picks here. Off: it asks the server, as /server-screens */
		void enable(uint32_t number);
		[[nodiscard]] bool enabled() const;

		/** The user's pick, 0 for all. It stays the pick while its screen is missing. */
		void pick(uint32_t number);
		[[nodiscard]] uint32_t picked() const;

		/** The server's list or the picture's size changed, or the pick
		 * @param silent the server will tell no list (an old one)
		 * @return true when another part is shown now */
		bool update(const std::vector<overlay::ServerScreen>& screens, Size session,
		            bool silent = false);
		/** The window's size is not the session's to follow: one screen is shown, or will be
		 * once the server told its list. A server asked for the window's size could drop the
		 * very screen that is looked at, and changes every other device's picture. A screen
		 * that was shown and went away still holds: its pick stays until the user's next. */
		[[nodiscard]] bool holdsSize() const;
		[[nodiscard]] const Shown& shown() const;
		/** the picture's size update() last went by */
		[[nodiscard]] Size session() const;

		/** @return what to log once it changed ("screen view: shows 2 (1280x800 at 1280,0)"),
		 * else empty. freerdp-tk reads "screen view: picked <all|n>" (the context logs it at a
		 * pick) to remember the user's choice; this line is never the choice. */
		[[nodiscard]] std::string news();

	  private:
		bool _enabled = false;
		bool _silent = false;
		bool _seen = false; /**< the picked screen was shown */
		uint32_t _picked = 0;
		Shown _shown;
		Size _session;
		std::string _said;
	};
} // namespace sdl::view
