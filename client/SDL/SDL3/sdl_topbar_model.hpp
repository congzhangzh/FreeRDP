/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the top bar: what it shows and what a click on it does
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
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "sdl_overlay_model.hpp"

/* The thin bar at the top of a session window. A small handle sits in the top centre; the bar
 * opens on it (the pointer resting there, or a click), not on the whole top edge, which is
 * the remote desktop's own (GNOME's panel, the Mac menu bar, a maximized window's title). It
 * stays while the pointer is over it, hides a while after the pointer left, and stays for good
 * when pinned. Each item runs one of the client's actions; what is pressed on the bar never
 * reaches the server. Nothing here draws or knows SDL: the window's painter draws what this
 * lays out, the context runs the actions, so the unit tests drive it with plain numbers. */
namespace sdl::topbar
{
	struct Rect
	{
		float x = 0.0F;
		float y = 0.0F;
		float w = 0.0F;
		float h = 0.0F;

		[[nodiscard]] bool contains(float px, float py) const;
	};

	/** Where the handle and the bar sit along the top edge (/sdl-topbar:...,left|right) */
	enum class Place
	{
		Centre,
		Left,
		Right
	};

	/** /sdl-topbar's value: [on|off|pin][,left|right], empty = on, centred */
	struct Option
	{
		bool on = true;
		bool pinned = false;
		Place place = Place::Centre;
	};
	[[nodiscard]] std::optional<Option> parseOption(const std::string& value);

	enum class Action
	{
		None,
		Screens,    /**< opens the list of the server's screens */
		Screen,     /**< a screen of that list picked (Click::screen, 0 = all) */
		View,       /**< fit <-> 1:1 */
		Info,       /**< the overlay: both ends' abilities, the live pair, the statistics */
		Fullscreen, /**< full screen <-> window */
		Usb,        /**< state only */
		Camera,     /**< state only */
		CtrlAltDel,
		Disconnect, /**< asked twice: the first click only asks */
		Pin
	};

	struct Item
	{
		Action action = Action::None;
		std::string text;
		Rect rect;
		bool on = false;     /**< drawn as switched on */
		bool enabled = true; /**< a click does something */
		uint32_t screen = 0; /**< Action::Screen: the screen's number, 0 = all of them */
	};

	/** The client's state the bar shows, set before it is laid out */
	struct State
	{
		bool fit = true;
		bool fullscreen = false;
		bool info = false;
		bool usb = false;
		bool camera = false;
		std::string live; /**< the live pair, empty before the first picture */
		bool screensTold = false;
		std::vector<overlay::ServerScreen> screens;
	};

	/** The width of a text in the window's pixels */
	using Measure = std::function<float(const std::string&)>;

	class TopBar
	{
	  public:
		static constexpr uint64_t openMs = 300;     /**< resting on the handle opens the bar */
		static constexpr uint64_t hideMs = 1000;    /**< after the pointer left it */
		static constexpr uint64_t confirmMs = 3000; /**< "Disconnect? yes" waits that long */

		explicit TopBar(bool pinned = false, Place place = Place::Centre);
		/** The gap between a corner's handle and its edge, at scale 1: a pointer resting on the
		 * closed handle stays the session's, and a corner of the remote desktop may do something
		 * (GNOME's hot corner opens its overview) */
		static constexpr float cornerGap = 64.0F;

		/** The window's size in pixels and its display scale; places the handle */
		void setFrame(float width, float scale);
		/** Where the handle sits in a window of that width and scale: what setFrame places for
		 * the window the bar is in, and what every other window draws without touching the
		 * bar's own frame */
		[[nodiscard]] static Rect handleRect(float width, float scale, Place place = Place::Centre);
		[[nodiscard]] Place place() const;

		/** What a window draws: the window the pointer is in (the bar's) draws the open bar
		 * when it is open; every other window, and the bar's own while closed, its handle */
		enum class Draw
		{
			Handle,
			Bar
		};
		[[nodiscard]] Draw drawFor(bool barsWindow) const;
		void setState(State state);
		/** Lays the items out with the painter's font */
		void layout(const Measure& measure);

		/** The pointer moved, in the window's pixels; now in ms. @return true to redraw */
		[[nodiscard]] bool motion(float x, float y, uint64_t now);
		/** The pointer left the window */
		[[nodiscard]] bool leave(uint64_t now);

		struct Click
		{
			bool taken = false; /**< the bar's: the server never sees it */
			bool redraw = false;
			Action action = Action::None; /**< for the context to run */
			uint32_t screen = 0;
		};
		/** A press of a button at x,y */
		[[nodiscard]] Click press(float x, float y, uint64_t now);

		/** Timers: opening, hiding, the disconnect question. @return true to redraw */
		[[nodiscard]] bool tick(uint64_t now);
		/** When tick() has something to do next */
		[[nodiscard]] std::optional<uint64_t> deadline() const;

		/** A press at x,y is the bar's (the handle, the open bar, its menu) */
		[[nodiscard]] bool takes(float x, float y) const;
		/** The pointer at x,y is over the open bar or its menu: its motion is not the server's.
		 * The closed handle is not: the remote desktop under it keeps its hover. */
		[[nodiscard]] bool covers(float x, float y) const;

		[[nodiscard]] bool open() const;
		[[nodiscard]] bool pinned() const;
		[[nodiscard]] bool menuOpen() const;
		[[nodiscard]] bool asking() const;
		[[nodiscard]] Rect handle() const;
		[[nodiscard]] Rect bar() const;
		[[nodiscard]] Rect menu() const;
		[[nodiscard]] const std::vector<Item>& items() const;
		[[nodiscard]] const std::vector<Item>& menuItems() const;
		/** The item under the pointer: an index into items(), or into menuItems() */
		[[nodiscard]] std::optional<size_t> hovered() const;
		[[nodiscard]] std::optional<size_t> menuHovered() const;

	  private:
		void close();
		[[nodiscard]] std::optional<size_t> hit(const std::vector<Item>& list, float x,
		                                        float y) const;

		State _state;
		float _width = 0.0F;
		float _scale = 1.0F;
		bool _open = false;
		bool _pinned = false;
		Place _place = Place::Centre;
		bool _menu = false;
		std::optional<uint64_t> _restingSince; /**< on the closed handle */
		std::optional<uint64_t> _leftAt;       /**< the open bar, unpinned */
		std::optional<uint64_t> _askedAt;      /**< "Disconnect? yes" */
		std::optional<size_t> _hover;
		std::optional<size_t> _menuHover;
		Rect _handle;
		Rect _bar;
		Rect _menuRect;
		std::vector<Item> _items;
		std::vector<Item> _menuItems;
	};

	/** The text of the screens item: "Screens 1 of 2" (shown of all), or that the server
	 * doesn't tell them */
	[[nodiscard]] std::string screensText(const State& state);
	/** A screen in the menu: "2: 1280 × 800 at 1280,0 · primary" */
	[[nodiscard]] std::string screenText(const overlay::ServerScreen& screen);
	/** The live pair, short for the bar: "HEVC 4:4:4 10-bit: Kvazaar (software) » VideoToolbox
	 * (hardware)" becomes "HEVC 4:4:4 10-bit · Kvazaar » VideoToolbox (hw)"; software is the
	 * rule, hardware is said. The overlay has the long form. */
	[[nodiscard]] std::string shortPair(std::string pair);
} // namespace sdl::topbar
