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
#include "sdl_shell_model.hpp"

/* The bar at the top of a session window. One state for the whole client, whatever its windows:
 * pinned, it is always shown; unpinned, it hides 3 s after the pointer left it; hidden, nothing
 * of it is drawn (no handle, no strip: the top edge is the remote desktop's own, GNOME's panel,
 * the Mac menu bar, a maximized window's title). It follows full screen, never a key: entering or
 * leaving it, whatever asked (the client, the window manager), shows it for those 3 s (Boss Cong,
 * 2026-12-04; Alt+Shift+Enter is full screen and back, nothing else). It is drawn in the window
 * the pointer is in, and so is a short note under it (the grab's "Ctrl+Alt releases"), shown
 * for noteMs whether the bar is shown or not. Each item runs one of the client's actions; what is
 * pressed on the bar never reaches the server. Nothing here draws or knows SDL: the window's
 * painter draws what this lays out, the context runs the actions, so the unit tests drive it with
 * plain numbers.
 *
 * A phone or a tablet (State::touch) has a bar of its own (sdl_topbar_touch.cpp): five places as
 * high as a finger needs, the rest in the list under "More", in the device's language. Hidden, it
 * leaves a small handle, as no pointer and no full screen change brings it back there. */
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

	/** Where the bar sits along the top edge (/sdl-topbar:...,left|right) */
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
		Pin,
		Keyboard, /**< the on-screen keyboard (a phone or a tablet) */
		Finger,   /**< one finger is a touch <-> slides the pointer */
		Files,    /**< the phone's files for the server, and back */
		More,     /**< opens the list of the rest */
		Cameras,  /**< a row of that list: opens the list of the phone's cameras */
		Lens,     /**< a camera of that list picked (Click::screen, its place in State::lenses) */
		Handle,   /**< the hidden bar's: shows it */
		Text      /**< a line of words, nothing to press */
	};

	struct Item
	{
		Action action = Action::None;
		std::string text;
		Rect rect;
		bool on = false;     /**< drawn as switched on */
		bool enabled = true; /**< a click does something */
		uint32_t screen = 0; /**< Action::Screen: the screen's number, 0 = all of them;
		                        Action::Lens: the camera's place in State::lenses */
		/** The touch bar's: an SF Symbol's name, empty for none */
		std::string icon = {};
		bool danger = false;                 /**< it ends something */
		std::vector<std::string> lines = {}; /**< the text, broken to fit its row */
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
		/** A phone or a tablet: always full screen, fingers instead of a pointer. The bar
		 * starts with the keyboard and leaves out full screen and the state-only items */
		bool touch = false;
		bool keyboard = false; /**< the on-screen keyboard is shown */
		/** The Screens list picks what this device shows (sdl_view_screen), not what the server
		 * sends: one is ticked, a screen outside the server's picture can't be picked */
		bool ownView = false;
		uint32_t ownScreen = 0; /**< the screen shown, 0 = all */
		/** The touch bar's */
		shell::Lang lang = shell::Lang::En;
		bool pointer = false;   /**< one finger slides the pointer */
		bool actual = false;    /**< the picture is enlarged to 1:1, which is not fit */
		bool canActual = false; /**< 1:1 is larger than fit */
		bool files = false;     /**< there is something to do with files */
		bool copying = false;   /**< a file is being copied: Disconnect asks first */
		/** the names of the cameras to choose from, none without the session's camera */
		std::vector<std::string> lenses;
		std::optional<uint32_t> lens; /**< the one the server gets now */
	};

	/** The width of a text in the window's pixels */
	using Measure = std::function<float(const std::string&)>;

	class TopBar
	{
	  public:
		static constexpr uint64_t hideMs = 3000;    /**< unpinned: after the pointer left it */
		static constexpr uint64_t confirmMs = 3000; /**< "Disconnect? yes" waits that long */
		static constexpr uint64_t noteMs = 2500;    /**< a note shows that long */

		explicit TopBar(bool pinned = false, Place place = Place::Centre);
		/** The window's size in pixels and its display scale */
		void setFrame(float width, float scale);
		/** The window's safe insets in pixels (an iPhone's camera island, its rounded corners):
		 * the bar, its note and its menu stay inside them. A desktop window has none */
		void setSafe(float left, float top, float right);
		/** The touch bar's lists are no higher than the window */
		void setHeight(float height);
		/** After layout(): the bar's width over the room it has, above 1 when it does not fit
		 * even with the short Info; the painter lays it out again at a smaller scale */
		[[nodiscard]] float tooWide() const;
		[[nodiscard]] Place place() const;
		/** What a window draws: the window the pointer is in (the bar's) the bar when it is
		 * shown, and the note; every other window, and a hidden bar without a note, nothing */
		[[nodiscard]] bool drawsBar(bool barsWindow) const;

		/** Full screen entered or left: a hidden bar shows (unpinned: it hides hideMs later
		 * unless the pointer is on it); a shown one stays. @return true to redraw */
		[[nodiscard]] bool reveal(uint64_t now);

		/** A short note under the bar's place, gone forMs later; a new one replaces it */
		void note(std::string text, uint64_t now, uint64_t forMs = noteMs);
		/** The note shown, empty for none */
		[[nodiscard]] const std::string& noteText() const;
		/** Where the note is drawn, after layout() */
		[[nodiscard]] Rect noteRect() const;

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
			bool fit = false; /**< the touch bar's Action::View: fit, else 1:1 */
		};
		/** A press of a button at x,y */
		[[nodiscard]] Click press(float x, float y, uint64_t now);
		/** A finger went down on the touch bar: what is under it is shown as held.
		 * @return true to redraw */
		[[nodiscard]] bool hold(float x, float y);
		/** It lifts: an action runs when it is still on what it held */
		[[nodiscard]] Click release(float x, float y, uint64_t now);

		/** Timers: opening, hiding, the disconnect question. @return true to redraw */
		[[nodiscard]] bool tick(uint64_t now);
		/** When tick() has something to do next */
		[[nodiscard]] std::optional<uint64_t> deadline() const;

		/** A press at x,y is the bar's (the shown bar, its menu) */
		[[nodiscard]] bool takes(float x, float y) const;
		/** The pointer at x,y is over the shown bar or its menu: its motion is not the server's */
		[[nodiscard]] bool covers(float x, float y) const;

		[[nodiscard]] bool open() const;
		[[nodiscard]] bool pinned() const;
		[[nodiscard]] bool touch() const;
		[[nodiscard]] bool menuOpen() const;
		[[nodiscard]] bool asking() const;
		[[nodiscard]] Rect bar() const;
		[[nodiscard]] Rect menu() const;
		[[nodiscard]] const std::vector<Item>& items() const;
		[[nodiscard]] const std::vector<Item>& menuItems() const;
		/** The item under the pointer: an index into items(), or into menuItems() */
		[[nodiscard]] std::optional<size_t> hovered() const;
		[[nodiscard]] std::optional<size_t> menuHovered() const;

	  private:
		enum class List
		{
			Screens,
			More,
			Cameras
		};

		void close();
		void show(uint64_t now);
		void layoutTouch(const Measure& measure);
		[[nodiscard]] std::vector<Item> touchPlaces() const;
		[[nodiscard]] std::vector<Item> touchList() const;
		[[nodiscard]] Click pressTouch(float x, float y, uint64_t now);
		[[nodiscard]] std::optional<size_t> hit(const std::vector<Item>& list, float x,
		                                        float y) const;

		State _state;
		float _width = 0.0F;
		float _safeLeft = 0.0F;
		float _safeTop = 0.0F;
		float _safeRight = 0.0F;
		float _tooWide = 1.0F;
		float _scale = 1.0F;
		bool _open = false;
		bool _pinned = false;
		Place _place = Place::Centre;
		bool _menu = false;
		List _list = List::Screens; /**< the touch bar's open list */
		float _height = 0.0F;
		uint64_t _noteFor = noteMs;
		std::optional<uint64_t> _leftAt;  /**< the open bar, unpinned */
		std::optional<uint64_t> _askedAt; /**< "Disconnect? yes" */
		std::string _note;
		std::optional<uint64_t> _noteAt;
		Rect _noteRect;
		std::optional<size_t> _hover;
		std::optional<size_t> _menuHover;
		Rect _bar;
		Rect _menuRect;
		std::vector<Item> _items;
		std::vector<Item> _menuItems;
	};

	/** A word of the touch bar in the device's language: where the connection list has the same
	 * English, it says the same */
	[[nodiscard]] std::string barWord(const std::string& english, shell::Lang lang);
	/** What one finger does now, said once when it changes */
	[[nodiscard]] std::string fingerNote(bool pointer, shell::Lang lang);
	/** "Screen 2 · 1280 × 800 · main" in the touch bar's list */
	[[nodiscard]] std::string touchScreenText(const overlay::ServerScreen& screen,
	                                          shell::Lang lang);
	/** The text in lines no wider than width, broken after a space or between Chinese and
	 * Japanese characters (never before a closing mark) */
	[[nodiscard]] std::vector<std::string> wrapped(const std::string& text, float width,
	                                               const Measure& measure);

	/** The text of the screens item: "Screens 1 of 2" (shown of all; this device's own view:
	 * "Screens: all", "Screen 2 of 2"), or that the server doesn't tell them */
	[[nodiscard]] std::string screensText(const State& state);
	/** A screen in the menu: "2: 1280 × 800 at 1280,0 · primary" */
	[[nodiscard]] std::string screenText(const overlay::ServerScreen& screen);
	/** The live pair, short for the bar: "HEVC 4:4:4 10-bit: Kvazaar (software) » VideoToolbox
	 * (hardware)" becomes "HEVC 4:4:4 10-bit · Kvazaar (sw) » VideoToolbox (hw)": where each end
	 * runs is always said. The overlay has the long form. */
	[[nodiscard]] std::string shortPair(std::string pair);
} // namespace sdl::topbar
