/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a finger as a mouse, for a server without the touch channel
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
#include <map>
#include <vector>

/** Fingers to mouse actions, where the finger touches (direct touch), when the server has no
 * touch channel ([MS-RDPEI]): a tap clicks, a long press is a right click, a drag holds the left
 * button, two fingers scroll, a two-finger tap is a right click, a three-finger tap asks for the
 * keyboard. Plain numbers in and out, no SDL: positions in the session's pixels, times in ms. */
namespace sdl::touch
{
	struct Config
	{
		/** The session's pixels per point of the screen: the distances below are in points,
		 * the size of a finger, whatever the session's scale */
		float pixelsPerPoint = 1.0F;
		float slopPoints = 10.0F;      /**< a tap or a press moves less than that */
		uint64_t longPressMs = 500;    /**< held that long without moving: a right click */
		uint64_t multiTapMs = 400;     /**< two or three fingers down and up within that: a tap */
		float wheelPerPoint = 4.0F;    /**< wheel units (120 a notch) per point two fingers move */
	};

	struct Action
	{
		enum class Kind
		{
			Move,      /**< the pointer to x,y */
			LeftDown,  /**< at x,y */
			LeftUp,    /**< at x,y */
			RightClick,/**< down and up at x,y */
			Wheel,     /**< delta: positive scrolls up (the picture follows the fingers down) */
			HWheel,    /**< delta: positive scrolls right (the fingers move left) */
			Keyboard   /**< show or hide the on-screen keyboard */
		};
		Kind kind = Kind::Move;
		int32_t x = 0;
		int32_t y = 0;
		int32_t delta = 0;

		bool operator==(const Action& other) const;
	};

	class Gestures
	{
	  public:
		explicit Gestures(Config config = {});
		void setConfig(const Config& config);

		[[nodiscard]] std::vector<Action> down(int64_t finger, float x, float y, uint64_t now);
		[[nodiscard]] std::vector<Action> motion(int64_t finger, float x, float y, uint64_t now);
		[[nodiscard]] std::vector<Action> up(int64_t finger, float x, float y, uint64_t now);
		/** The system took the fingers (a call, a system gesture): a held button is let go */
		[[nodiscard]] std::vector<Action> cancel();

		/** No finger down */
		[[nodiscard]] bool idle() const;

	  private:
		enum class State
		{
			Idle,
			Press,    /**< one finger, not moved yet: a tap, a long press or a drag to come */
			Drag,     /**< one finger moved: the left button held */
			Multi,    /**< two or more fingers: a scroll or a tap */
			Done      /**< the gesture is over, the remaining fingers wait to be lifted */
		};

		struct Point
		{
			float x = 0.0F;
			float y = 0.0F;
		};

		[[nodiscard]] float slop() const;
		[[nodiscard]] Point centroid() const;
		[[nodiscard]] static Action at(Action::Kind kind, Point p);
		void scroll(std::vector<Action>& out);

		Config _config;
		State _state = State::Idle;
		std::map<int64_t, Point> _fingers;
		int64_t _first = 0;
		Point _start;
		uint64_t _startMs = 0;
		size_t _most = 0;
		bool _scrolled = false;
		Point _scrollFrom;
		float _wheelRest = 0.0F;
		float _hwheelRest = 0.0F;
	};
} // namespace sdl::touch
