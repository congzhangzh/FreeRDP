/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the round button and its panel: what they show and do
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
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "sdl_shell_model.hpp"
#include "sdl_topbar_model.hpp"

/* A round button on the right (or left) edge of a session window, and the panel it opens. The
 * button fades to a third 3 s after its last use and never goes away by itself; it can be dragged
 * along both side edges and hidden, then Ctrl+Alt+0 still opens the panel. While the panel is open
 * nothing the user presses reaches the server. One layout for a computer and a phone: it takes the
 * size of the window and whether fingers are used. Nothing here draws or knows SDL, so the unit
 * tests drive it with plain numbers. */
namespace sdl::panel
{
	/** The round button in place of the bar at the top: Linux, Windows, the Mac, iPhone and iPad.
	 * Android keeps its bar until its own step, the web page has controls of its own */
#if (defined(__linux__) && !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)) || \
    defined(_WIN32) || defined(__APPLE__)
	constexpr bool replacesTopBar = true;
#else
	constexpr bool replacesTopBar = false;
#endif
	/** Sound, microphone and cameras switched during a session: computers only for now. iOS has to
	 * be asked for the microphone, and its camera is chosen by its lens */
#if defined(__APPLE__) && TARGET_OS_IPHONE
	constexpr bool switchesDevices = false;
#else
	constexpr bool switchesDevices = replacesTopBar;
#endif
	/** The lines of a lost connection in the session's window: Linux only for now */
#if defined(__linux__) && !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
	constexpr bool showsLost = true;
#else
	constexpr bool showsLost = false;
#endif
	/** The panel's key as it is written here, before the key's own name */
#if defined(__APPLE__)
	constexpr const char* keyPrefix = "Ctrl+Option+";
#else
	constexpr const char* keyPrefix = "Ctrl+Alt+";
#endif

	using topbar::Measure;
	using topbar::Rect;

	enum class Side
	{
		Right,
		Left
	};

	/** What is kept for this computer */
	struct Kept
	{
		Side side = Side::Right;
		uint32_t height = 250; /**< the button's middle, in thousandths of the window's height */
		bool hidden = false;
	};
	/** The kept values as lines of name=value, and back; what can't be read stays the default.
	 * @param whole set when each of them was there */
	[[nodiscard]] std::string toText(const Kept& kept);
	[[nodiscard]] Kept fromText(const std::string& text, bool* whole = nullptr);
	/** What a run starts with: /sdl-topbar's value, when given, over what was kept. A kept
	 * "hidden" does not count when the key is switched off: nothing would open the panel */
	[[nodiscard]] Kept startWith(Kept kept, const std::optional<topbar::Option>& option, bool key);

	/** What the user just changed */
	enum class Change
	{
		None,
		Place,
		Hidden
	};
	/** The kept values with that change: what the command line gave this run is not kept */
	[[nodiscard]] Kept changed(Kept kept, const Kept& now, Change change);

	enum class Action
	{
		None,
		Keyboard,   /**< the on-screen keyboard (touch) */
		Finger,     /**< one finger is a touch <-> slides the pointer (touch) */
		Files,      /**< the phone's files for the server, and back (touch) */
		Computers,  /**< the list of computers, over the session (touch) */
		Lens,       /**< Cell::value: its place in State::lenses (touch) */
		Fullscreen, /**< full screen <-> window */
		CtrlAltDel,
		Disconnect, /**< asked twice */
		Screen,     /**< Cell::value: the screen's number, 0 = all */
		View,       /**< Cell::value: 1 = fit, 0 = actual size */
		Statistics,
		Sound,      /**< on <-> off */
		Microphone, /**< on <-> off */
		Camera,     /**< Cell::value: its place in State::cameras; on <-> off */
		Usb,        /**< Cell::value: its place in State::usbDevices; on <-> off */
		UsbAnyway,  /**< the same, though it is being written to */
		NotNow,     /**< the question is put away */
		Codec,      /**< Cell::value: Form::codec */
		Colour,     /**< Cell::value: Form::chroma */
		Depth,      /**< Cell::value: Form::depth */
		Keep,       /**< what the codec rows show, for the next connections too */
		Side,       /**< Cell::value: 0 = right, 1 = left */
		Hide
	};

	enum class Kind
	{
		Heading,
		Label, /**< the name before its choices */
		Words, /**< text, nothing to press */
		Press
	};

	struct Cell
	{
		Kind kind = Kind::Words;
		Action action = Action::None;
		uint32_t value = 0;
		std::vector<std::string> lines; /**< the text, broken to fit */
		std::string state;              /**< "On" or "Off" at the right end */
		bool on = false;                /**< drawn as chosen */
		bool enabled = true;
		bool danger = false; /**< it ends the session at the next press */
		Rect rect;
	};

	struct Screen
	{
		uint32_t number = 0;
		bool shown = false;
		bool enabled = true;
	};

	/** A device of this computer the session may use */
	struct Device
	{
		bool on = false;
		bool live = false; /**< the switch works now, else from the next connection */
		bool used = false; /**< this computer's device is open: it records */
	};

	/** A camera of this computer; it keeps its place in the list when it is pulled out */
	struct Camera
	{
		std::string name;
		bool here = true; /**< plugged in */
		bool on = false;
		bool used = false; /**< it records */
	};

	/** A USB device of this computer; it keeps its place too */
	struct UsbDevice
	{
		std::string name;
		bool here = true; /**< plugged in, and the user may open it */
		bool on = false;
		bool disk = false; /**< it is to be ejected there first, off is asked twice */
	};

	/** A codec, its colour and depth; 0 is Automatic, or any */
	struct Form
	{
		uint32_t codec = 0;  /**< as ASTATS_CODEC_*: 1 H.264, 2 HEVC, 3 AV1, 4 AV2 */
		uint32_t chroma = 0; /**< 420, 444 */
		uint32_t depth = 0;  /**< 8, 10 */

		bool operator==(const Form& other) const
		{
			return (codec == other.codec) && (chroma == other.chroma) && (depth == other.depth);
		}
		/** @return true when form is one of those this one leaves open */
		[[nodiscard]] bool takes(const Form& form) const;
	};
	/** "HEVC 4:4:4 10-bit", what is open is left out, "Automatic" when all is */
	[[nodiscard]] std::string formText(const Form& form, shell::Lang lang);

	/** The codec part */
	struct Codecs
	{
		bool live = false;     /**< it can be changed now, else from the next connection */
		bool waiting = false;  /**< a choice is on its way */
		Form chosen;           /**< what the rows show */
		std::vector<Form> can; /**< the server sends it and this computer shows it */
		std::string inUse;     /**< text, empty before the first picture */
		bool keeps = false;    /**< the program that started this one can keep the choice */
		bool keepable = false; /**< there is one, made in this session, and none is being kept */

		/** The choice with this row changed */
		[[nodiscard]] Form with(Action row, uint32_t value) const;
		/** @return true when that works together with the two other rows */
		[[nodiscard]] bool offers(Action row, uint32_t value) const;
	};

	/** USB in this connection */
	enum class Usb
	{
		Listed,   /**< a switch for each device */
		Unlisted, /**< the user named what is shared, there is no list */
		Refused,  /**< the server takes none */
		None      /**< not used: no word of it */
	};

	/** The client's state the panel shows */
	struct State
	{
		shell::Lang lang = shell::Lang::En;
		bool fullscreen = false;
		bool watchOnly = false; /**< no input is sent in this connection */
		std::vector<Screen> screens;
		bool allScreens = true;
		bool fit = true;
		bool canView = true; /**< fit and actual size can be chosen now */
		bool between = false;  /**< fingers enlarged it to neither of the two */
		bool canActual = true; /**< actual size is larger than fit */
		std::string live;    /**< how the connection runs, empty before the first picture */
		bool statistics = false;
		std::optional<Device> sound; /**< no row without it */
		std::optional<Device> microphone;
		Usb usbState = Usb::Listed;
		bool usb = false; /**< shared, when no device is listed */
		std::vector<UsbDevice> usbDevices;
		size_t usbClosed = 0; /**< so many more this program may not open */
		bool camera = false;  /**< shared, for a client that has no list */
		std::vector<Camera> cameras;
		std::optional<Codecs> codecs; /**< no codec part without it */
		std::string key;              /**< "Ctrl+Alt+0", empty when it is switched off */
		/** A phone or a tablet */
		bool keyboard = false; /**< the on-screen keyboard is shown */
		bool typing = false;   /**< a real keyboard is connected: no button for the other one */
		float covered = 0.0F;  /**< points at the window's lower edge under that keyboard */
		bool pointer = false;
		bool files = false;   /**< there is something to do with files */
		bool computers = false; /**< there is a list to go to */
		bool copying = false; /**< a file is being copied: said before the session ends */
		std::vector<std::string> lenses;
		std::optional<uint32_t> lens; /**< the one the server gets now */
	};

	/** The window: pixels, the display's scale, what is cut off (a phone's corners) */
	struct Frame
	{
		float width = 0.0F;
		float height = 0.0F;
		float scale = 1.0F;
		bool touch = false;
		float left = 0.0F;
		float top = 0.0F;
		float right = 0.0F;
		float bottom = 0.0F;
	};

	/** The keys that move in the open panel */
	enum class Key
	{
		Next,
		Previous,
		Press,
		Close
	};

	class Panel
	{
	  public:
		static constexpr uint64_t brightMs = 3000;
		static constexpr uint64_t confirmMs = 3000;
		static constexpr uint64_t noteMs = 2500;
		static constexpr uint64_t hiddenNoteMs = 8000;
		static constexpr uint64_t askMs = 8000;
		/** A second request to end the session within this time is the first one again: a window
		 * that closes also ends the program */
		static constexpr uint64_t leaveTwiceMs = 700;

		explicit Panel(const Kept& kept = {}, bool pinned = false);

		void setFrame(const Frame& frame);
		/** @return true when it differs from the last one */
		bool setState(State state);
		/** Places everything with the painter's font */
		void layout(const Measure& measure);

		struct Result
		{
			bool taken = false; /**< the client's: the server never sees it */
			bool redraw = false;
			Change change = Change::None; /**< of kept(), to be saved */
			Action action = Action::None; /**< for the context to run */
			uint32_t value = 0;
		};
		[[nodiscard]] Result press(float x, float y, uint64_t now);
		[[nodiscard]] Result motion(float x, float y, uint64_t now);
		[[nodiscard]] Result release(float x, float y, uint64_t now);
		/** down: towards the panel's end */
		[[nodiscard]] Result wheel(float x, float y, float down);
		[[nodiscard]] Result key(Key key, uint64_t now);
		/** The pointer left the window. @return true to redraw */
		[[nodiscard]] bool leave(uint64_t now);

		/** The key: opens with the first row marked, or closes */
		void toggle(uint64_t now);
		void close(uint64_t now);
		/** Connected, or full screen entered or left: the button in full brightness */
		[[nodiscard]] bool wake(uint64_t now);

		void note(std::string text, uint64_t now, uint64_t forMs = noteMs);
		/** A camera was plugged in: a note beside the button, "Use" gives Action::Camera with its
		 * place. The open panel has its row already: no question there */
		void askCamera(uint32_t place, uint64_t now);
		/** The same for a USB device: Action::Usb */
		void askUsb(uint32_t place, uint64_t now);
		/** It is being written to: Action::UsbAnyway takes it away all the same. The open panel
		 * closes for the question */
		void askWriting(uint32_t place, uint64_t now);
		/** The session is to end while the server has a disk. Asks once, beside the button:
		 * Action::Disconnect.
		 * @return true when it may end: there is none, or this is the second time */
		[[nodiscard]] bool mayLeave(uint64_t now);
		/** The note is a question that was not answered yet */
		[[nodiscard]] bool questioned() const;
		[[nodiscard]] const std::vector<Cell>& noteCells() const;
		[[nodiscard]] const std::vector<std::string>& noteLines() const;
		[[nodiscard]] Rect noteRect() const;

		/** @return true to redraw */
		[[nodiscard]] bool tick(uint64_t now);
		/** When tick() has something to do, none while all is still */
		[[nodiscard]] std::optional<uint64_t> deadline() const;

		/** A press or the pointer here is the client's */
		[[nodiscard]] bool covers(float x, float y) const;
		[[nodiscard]] bool open() const;
		[[nodiscard]] bool faded() const;
		/** The microphone is open: a red dot on the button, which does not fade then */
		[[nodiscard]] bool recording() const;
		/** A camera is in use: a green dot, the same */
		[[nodiscard]] bool filming() const;
		/** It can't be pressed now: faded, whatever else is true */
		void setBlocked(bool blocked);
		[[nodiscard]] bool asking() const;
		[[nodiscard]] bool hidden() const;
		[[nodiscard]] const Kept& kept() const;
		[[nodiscard]] Rect button() const;
		/** The one under it for the on-screen keyboard, empty without touch or when a real
		 * keyboard is connected. They are dragged together */
		[[nodiscard]] Rect keyboardButton() const;
		[[nodiscard]] Rect box() const;
		[[nodiscard]] const std::vector<Cell>& cells() const;
		/** Indexes into cells() */
		[[nodiscard]] std::optional<size_t> focused() const;
		[[nodiscard]] std::optional<size_t> hovered() const;
		/** The scroll mark at the panel's edge, empty when all of it is seen */
		[[nodiscard]] Rect scrollMark() const;
		[[nodiscard]] const State& state() const;

	  private:
		using Id = std::pair<Action, uint32_t>;

		void open(uint64_t now, bool byKey);
		void ask(const char* question, const std::string& device, Id yes, uint64_t now);
		[[nodiscard]] bool stillAsks() const;
		/** The names of those the server has now */
		[[nodiscard]] std::string disks() const;
		[[nodiscard]] uint64_t confirmFor() const;
		void bright(uint64_t now);
		void placeButton();
		void placeNote(const Measure& measure);
		[[nodiscard]] bool onButton(float x, float y) const;
		[[nodiscard]] bool onKeyboard(float x, float y) const;
		/** What is cut off at the lower edge, the on-screen keyboard too */
		[[nodiscard]] float low() const;
		[[nodiscard]] bool nearButton(float x, float y) const;
		[[nodiscard]] std::optional<size_t> hit(float x, float y) const;
		[[nodiscard]] Result run(const Cell& cell, uint64_t now);
		[[nodiscard]] bool scrolls(float x, float y);
		[[nodiscard]] float points(float value) const;

		struct Grip
		{
			float x = 0.0F;
			float y = 0.0F;
			bool drag = false;
			bool keyboard = false; /**< by its keyboard button */
		};
		/** A finger in the open panel: it scrolls, or presses the row it is lifted from */
		struct Hold
		{
			float x = 0.0F;
			float y = 0.0F;
			float scroll = 0.0F;
			bool drag = false;
			std::optional<Id> row;
		};

		Kept _kept;
		bool _pinned = false;
		Frame _frame;
		State _state;
		bool _open = false;
		bool _near = false;
		std::optional<uint64_t> _brightAt;
		bool _blocked = false;
		std::optional<uint64_t> _askedAt;
		std::optional<Id> _asked;  /**< the row that is to be pressed twice */
		std::optional<Grip> _grip; /**< the button is held */
		std::optional<Hold> _hold;
		std::optional<Id> _focus;
		bool _showFocus = false; /**< the next layout scrolls to it */
		std::optional<size_t> _hover;
		float _scroll = 0.0F;
		float _content = 0.0F; /**< the height of all rows */
		Rect _button;
		Rect _keyboard;
		Rect _box;
		std::vector<Cell> _cells;
		std::string _note;
		uint64_t _noteFor = noteMs;
		std::optional<uint64_t> _noteAt;
		Rect _noteRect;
		std::vector<std::string> _noteLines;
		std::optional<Id> _noteAsks;  /**< the note's question: what a yes does */
		std::vector<Cell> _noteCells; /**< its two buttons */
	};

	/** The panel's language for the computer's ("zh", "ja", "fr" of a locale), else English */
	[[nodiscard]] shell::Lang languageOf(const std::string& code);
	/** The panel's words; English is the key */
	[[nodiscard]] std::string panelWord(const std::string& english, shell::Lang lang);
} // namespace sdl::panel
