/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a mouse on an iPhone
 *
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

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "sdl_view_zoom.hpp"

/** A mouse on an iPhone. iOS shows a pointer of its own with AssistiveTouch on and none without it,
 * and no call says which: the app goes by what really arrives. One press can arrive twice, as the
 * mouse's button and as a finger iOS makes of it. No SDL: plain numbers (the window's points,
 * milliseconds), tested without a phone. */
namespace sdl::mouse
{
	/** How the mouse tells where it is */
	enum class Way
	{
		Unknown,  /**< nothing told yet */
		Hover,    /**< iOS tells its pointer's place: that one is the only cursor */
		Lock,     /**< iOS took its pointer away: the movements slide the client's own */
		Movements /**< neither: a press tells whether iOS shows a pointer, by a finger made of it */
	};
	[[nodiscard]] std::string word(Way way);

	/** What SDL does not tell of it: the code of SDL_EVENT_USER_MOUSE */
	enum class Told
	{
		HoverEnd,
		Hover,  /**< at two numbers */
		Moved,  /**< by two numbers */
		Locked, /**< the first number: 0, 1, or -1 when iOS has no answer */
	};

	struct Action
	{
		enum class Kind
		{
			Move,    /**< the pointer came to `at` */
			Jump,    /**< it is at `at`, a press may follow at once: the picture must not move */
			Press,   /**< `button` goes down at `at` */
			Release, /**< and up */
			Slide,   /**< the client's pointer moves by `at` */
			PressOwn,
			ReleaseOwn, /**< the same buttons where the client's own pointer is */
			Replay,     /**< the held finger is a finger: its events go on, `button` is none */
			Forget,     /**< the held finger was the mouse's: its events are dropped */
			Edge,       /**< iOS's pointer left the window at `at`: what lies beyond is wanted */
			Lost        /**< `button` was pressed, nobody knows where: not sent */
		};
		Kind kind = Kind::Move;
		sdl::view::Point at;
		uint8_t button = 0;
		int64_t finger = 0;
	};

	enum class Finger
	{
		Down,
		Motion,
		Up
	};

	/** What to do with a finger's event */
	enum class Verdict
	{
		Pass, /**< a finger: as ever */
		Hold, /**< keep it for Replay or Forget */
		Ours  /**< the mouse's: drop it, the actions have what it said */
	};

	/** How one press came: what only the phone itself can show, for the log */
	struct Pair
	{
		bool together = false;    /**< as a button and as a finger */
		bool buttonFirst = false; /**< and which of them came first */
		uint64_t apart = 0;       /**< so many milliseconds before the other */
	};

	class Phone
	{
	  public:
		/** A mouse came or went. What it told before is forgotten. */
		void here(bool is);
		[[nodiscard]] bool here() const;
		/** The app is in front again: iOS may tell it another way now */
		void again();
		/** The app is left: nothing stays down (the sender lets go of what the server holds) */
		[[nodiscard]] std::vector<Action> letGo();

		/** iOS says whether its pointer is locked (taken away) */
		void locked(bool is, uint64_t now);
		/** iOS's pointer is at p: no button down, or a press that is no finger */
		[[nodiscard]] std::vector<Action> hover(sdl::view::Point p, uint64_t now);
		/** It left the window, or a press began: the next moment tells */
		void hoverEnd(uint64_t now);
		/** The mouse moved: told also while nothing is locked */
		void told(sdl::view::Point by);
		/** A movement for the client's own pointer */
		[[nodiscard]] std::vector<Action> slide(sdl::view::Point by);
		[[nodiscard]] std::vector<Action> button(uint8_t button, bool down, uint64_t now);
		[[nodiscard]] std::vector<Action> finger(int64_t id, Finger phase, sdl::view::Point p,
		                                         uint64_t now, Verdict& verdict);

		/** What is due at deadline() */
		[[nodiscard]] std::vector<Action> tick(uint64_t now);
		[[nodiscard]] std::optional<uint64_t> deadline() const;

		[[nodiscard]] Way way() const;
		/** iOS shall take its pointer away: it tells no place */
		[[nodiscard]] bool wantsLock() const;
		/** The mouse slides the pointer the client draws */
		[[nodiscard]] bool ownPointer() const;
		/** The mouse was the last to point, with iOS's pointer: the client draws none */
		[[nodiscard]] bool systemPointer() const;

		/** The last press whose case is known */
		[[nodiscard]] const std::optional<Pair>& pair() const;

		/** A finger iOS makes of a press comes within this time of the button, either way */
		static constexpr uint64_t twinMs = 100;
		/** So long a finger waits for its button: not felt when it is a finger after all. As long
		 * as twinMs until the first press has told whether iOS shows a pointer. */
		static constexpr uint64_t holdMs = 60;
		/** Such a finger is at the pointer, this many points from it at most */
		static constexpr float twinPoints = 8.0F;
		/** The mouse moved so far and no place was told: there are none. Where places came
		 * before, the pointer may just be over the keyboard: many times that. */
		static constexpr float probePoints = 300.0F;
		static constexpr float lostPoints = 4000.0F;

	  private:
		struct Held
		{
			enum class State
			{
				Waits,
				Ours,
				Passed
			};
			State state = State::Passed;
			uint64_t since = 0;
			sdl::view::Point at;
			bool ended = false;
		};
		struct Waiting
		{
			uint8_t button = 0;
			uint64_t since = 0;
			bool released = false;
		};

		/** Is there a pointer of iOS's? Its places say so, or a press that is a finger too. */
		enum class System
		{
			Unknown,
			Shows,
			None /**< a press came alone */
		};

		void go(Way way);
		void placed(sdl::view::Point p, std::vector<Action>& actions, bool moves = false);
		[[nodiscard]] bool isNear(sdl::view::Point p) const;
		[[nodiscard]] uint64_t hold() const;

		bool _here = false;
		bool _locked = false;
		uint64_t _lockedMs = 0;
		Way _way = Way::Unknown;
		System _system = System::Unknown;
		bool _last = false;
		std::optional<sdl::view::Point> _at;
		bool _inside = false;
		uint64_t _leftMs = 0;
		bool _leaves = false; /**< out since _leftMs, no press so far */
		float _blind = 0.0F;  /**< moved so far since the last place */
		float _blindMost = probePoints;
		bool _noTwins = false;             /**< a finger waited and no button came: none is told */
		std::optional<uint64_t> _unpaired; /**< a press sent, its finger may still come */
		std::map<uint8_t, bool> _down;     /**< buttons down, true: at the client's own pointer */
		std::vector<Waiting> _waiting;     /**< pressed, the place is not known yet */
		sdl::view::Point _slid;            /**< moved while a press waits */
		std::optional<Pair> _pair;
		std::map<int64_t, Held> _fingers;
	};
} // namespace sdl::mouse
