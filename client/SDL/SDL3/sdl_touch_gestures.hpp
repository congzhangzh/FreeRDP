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

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

/** Fingers to mouse actions, where the finger touches (direct touch), when the server has no
 * touch channel ([MS-RDPEI]): a tap clicks, a long press is a right click, a drag holds the left
 * button, two fingers scroll, a two-finger tap is a right click, a three-finger tap asks for the
 * keyboard. On a phone (Config::zoom) two fingers are also the view's: a pinch enlarges the
 * picture, and while it is enlarged they move it instead of scrolling. With Config::pointer one
 * finger works as on a laptop's touchpad: it slides a pointer, a tap clicks where that is, a tap
 * and a touch right after it that slides is a drag. Plain numbers in and out, no
 * SDL: positions in the window's pixels (the session's move under the fingers with the zoom; the
 * caller maps each action when it is sent), times in ms. */
namespace sdl::touch
{
	struct Config
	{
		/** The window's pixels per point of the screen: the distances below are in points,
		 * the size of a finger, whatever the screen's density */
		float pixelsPerPoint = 1.0F;
		float slopPoints = 10.0F;   /**< a tap or a press moves less than that */
		uint64_t longPressMs = 500; /**< held that long without moving: a right click */
		uint64_t multiTapMs = 400;  /**< two or three fingers down and up within that: a tap */
		float wheelPerPoint = 4.0F; /**< wheel units (120 a notch) per point two fingers move */
		bool zoom = false;          /**< two fingers also zoom and move the picture (View) */
		bool enlarged = false;      /**< the picture is enlarged now: two fingers move it */
		/** with zoom: a drag waits that long for a second finger, so that a pinch whose fingers
		 * land one after the other does not press the button first */
		uint64_t dragDelayMs = 80;
		float leastSpreadPoints = 20.0F; /**< fingers nearer than that count as that far apart */
		bool pointer = false;            /**< one finger slides the pointer (Slide) */
		float slidePoints = 3.0F;        /**< with pointer: a tap moves less than that */
		/** with pointer: a tap presses the button at once and lets go that much later, unless
		 * the finger is back by then: sliding it is a drag, and no double click came before */
		uint64_t tapHoldMs = 200;
	};

	struct Action
	{
		enum class Kind
		{
			Move,       /**< the pointer to x,y */
			LeftDown,   /**< at x,y */
			LeftUp,     /**< at x,y */
			RightClick, /**< down and up at x,y */
			Wheel,      /**< delta: positive scrolls up (the picture follows the fingers down) */
			HWheel,     /**< delta: positive scrolls right (the fingers move left) */
			Keyboard,   /**< show or hide the on-screen keyboard */
			View,       /**< the picture under fromX,fromY goes to x,y, factor times as large */
			Slide       /**< the pointer moves by x,y window pixels; with Config::pointer the
			             * buttons are at the pointer, their x,y say nothing */
		};
		Kind kind = Kind::Move;
		float x = 0.0F;
		float y = 0.0F;
		int32_t delta = 0;
		float fromX = 0.0F;
		float fromY = 0.0F;
		float factor = 1.0F;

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

		/** With Config::pointer: the button of a tap is let go when its time is over */
		[[nodiscard]] std::vector<Action> tick(uint64_t now);
		/** When tick() has something to do next */
		[[nodiscard]] std::optional<uint64_t> deadline() const;

		/** No finger down */
		[[nodiscard]] bool idle() const;

	  private:
		enum class State
		{
			Idle,
			Press, /**< one finger, not moved yet: a tap, a long press or a drag to come */
			Drag,  /**< one finger moved: the left button held */
			Slide, /**< one finger moves the pointer, the button held or not (_held) */
			Multi, /**< two or more fingers: a scroll, a zoom or a tap */
			Done   /**< the gesture is over, the remaining fingers wait to be lifted */
		};

		struct Point
		{
			float x = 0.0F;
			float y = 0.0F;
		};

		/** What two fingers do, once they moved */
		enum class Pair
		{
			None,
			Scroll,
			View
		};

		[[nodiscard]] float slop() const;
		[[nodiscard]] Point centroid() const;
		[[nodiscard]] float spread() const;
		void startPair();
		void pair(std::vector<Action>& out);
		void view(std::vector<Action>& out);
		void startDrag(std::vector<Action>& out, Point to);
		void slide(std::vector<Action>& out, Point to, uint64_t now);
		void letGo(std::vector<Action>& out);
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
		Pair _pair = Pair::None;
		bool _pinching = false; /**< the fingers' distance changed: it zooms, not only moves */
		float _spread = 0.0F;   /**< the fingers' distance the next factor counts from */
		float _spreadStart = 0.0F;
		std::set<int64_t> _moved; /**< moved since the pair was last looked at */
		bool _held = false;       /**< Config::pointer: the button is down */
		uint64_t _heldUntil = 0;  /**< without a finger: let go then */
		Point _slideFrom;
		uint64_t _slideMs = 0;
		Point _scrollFrom;
		float _wheelRest = 0.0F;
		float _hwheelRest = 0.0F;
	};
} // namespace sdl::touch
