/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client keyboard helper
 *
 * Copyright 2022 Armin Novak <armin.novak@thincast.com>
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

#include <optional>
#include <string>
#include <map>
#include <list>
#include <atomic>

#include <winpr/wtypes.h>
#include <freerdp/freerdp.h>
#include <freerdp/locale/keyboard.h>
#include <SDL3/SDL.h>

#include "sdl_types.hpp"
#include "sdl_grab_model.hpp"
#include "sdl_key_row.hpp"

class sdlInput
{
  public:
	explicit sdlInput(SdlContext* sdl);
	sdlInput(const sdlInput& other) = delete;
	sdlInput(sdlInput&& other) = delete;
	virtual ~sdlInput();

	sdlInput& operator=(const sdlInput& other) = delete;
	sdlInput& operator=(sdlInput&& other) = delete;

	[[nodiscard]] bool initialize();

	[[nodiscard]] bool keyboard_sync_state();
	[[nodiscard]] bool keyboard_focus_in();

	[[nodiscard]] bool handleEvent(const SDL_KeyboardEvent& ev);
	/** Text from the on-screen keyboard: what no key of the keymap types (é, ä, 中, あ) goes as
	 * Unicode; the rest came as keys */
	[[nodiscard]] bool handleEvent(const SDL_TextInputEvent& ev);

	[[nodiscard]] bool mouse_focus(Uint32 windowID);

	/** The grab, the user's choice: none at the start; Alt+Shift+G (or the grab hotkey) grabs
	 * the keyboard and confines the mouse to the window, until a lone Ctrl+Alt tap or the key
	 * again. Every release lets go of what the server holds down. */
	[[nodiscard]] bool setGrab(Uint32 windowID, bool on, const char* why);
	[[nodiscard]] bool toggleGrab(Uint32 windowID, const char* why);
	[[nodiscard]] bool grabbed() const;
	/** The windows changed (full screen, the /multimon windows): a grab moves to windowID */
	[[nodiscard]] bool regrab(Uint32 windowID);
	/** A button sent to the server (PTR_FLAGS_* or, extended, PTR_XFLAGS_*), at x,y */
	void buttonSent(uint16_t flag, bool extended, bool down, int32_t x, int32_t y, bool relative);

	/** The pointer sent to the server, for the release of a button held meanwhile */
	void pointerSent(int32_t x, int32_t y, bool relative);

	/** The panel opens: the server is told that every key and button it holds is released, the
	 * grab pauses, and no key is sent until panelClosed(). That takes the grab back as it was;
	 * told: the session is still there, its lock keys are set to this computer's */
	[[nodiscard]] bool panelOpened();
	[[nodiscard]] bool panelClosed(bool told);
	/** A line says that the connection may be lost: like the panel, but nothing is sent, the
	 * library holds the input back and releases what the server holds down */
	void lostOpened();
	[[nodiscard]] bool lostClosed();
	/** The panel's key as the user reads it, empty when it is switched off */
	[[nodiscard]] std::string panelKeyName() const;

	/** Every key and button the server holds down goes up (the app is left) */
	[[nodiscard]] bool letGo();
	/** A key held on a phone (its hardware keyboard or the key row): when its next repeat is due,
	 * and sending it */
	[[nodiscard]] std::optional<uint64_t> repeatDue() const;
	[[nodiscard]] bool repeatTick(uint64_t now);
	/** A key of the key row went down or up: held, it repeats as well */
	void rowKey(uint32_t code, bool down, uint64_t now);

	[[nodiscard]] static BOOL keyboard_set_indicators(rdpContext* context, UINT16 led_flags);
	[[nodiscard]] static BOOL keyboard_set_ime_status(rdpContext* context, UINT16 imeId,
	                                                  UINT32 imeState, UINT32 imeConvMode);

	[[nodiscard]] bool prefToEnabled();
	[[nodiscard]] uint32_t prefToMask();
	[[nodiscard]] static uint32_t prefKeyValue(const std::string& key,
	                                           uint32_t fallback = SDL_SCANCODE_UNKNOWN);

  private:
	bool _keylessTold = false; /* a character without a key was typed: said once */
	[[nodiscard]] static std::list<std::string> tokenize(const std::string& data,
	                                                     const std::string& delimiter = ",");
	[[nodiscard]] static bool extract(const std::string& token, uint32_t& key, uint32_t& value);

	[[nodiscard]] UINT32 scancode_to_rdp(Uint32 scancode);
	[[nodiscard]] bool handleKey(const SDL_KeyboardEvent& ev);
	/** The panel's own keys. @return true when the key is not the server's; rc: what it did
	 * went well */
	[[nodiscard]] bool panelKey(const SDL_KeyboardEvent& ev, bool& rc);
	/** The client's own keys: full screen, the grab, the hotkeys. @return nothing when it is none
	 * of them, else whether what it did went well */
	[[nodiscard]] std::optional<bool> clientKey(const SDL_KeyboardEvent& ev);
	/** Any key while a line says that the connection may be lost */
	[[nodiscard]] bool lostKey(const SDL_KeyboardEvent& ev);
	/** The grab on its window, without a word about it */
	void holdGrab(bool on);
	[[nodiscard]] bool sendKey(const SDL_KeyboardEvent& ev, UINT32 scancode, SDL_Keymod mods);
	/** Lets go of the keys and buttons the server holds down */
	[[nodiscard]] bool releaseHeld();

	SdlContext* _sdl = nullptr;
	Uint32 _lastWindowID = 0;

	// hotkey handling
	bool _hotkeysEnabled = false;
	uint32_t _hotkeyModmask = 0; // modifier keys mask
	uint32_t _hotkeyFullscreen = 0;
	uint32_t _hotkeyResizable = 0;
	uint32_t _hotkeyView = 0;
	uint32_t _hotkeyGrab = 0;
	uint32_t _hotkeyDisconnect = 0;
	uint32_t _hotkeyMinimize = 0;
	uint32_t _hotkeyInfo = 0;
	uint32_t _hotkeyPanel = 0; /**< with Ctrl and the left Alt; unknown: switched off */
	sdl::grab::KeyOwner _owner;
	bool _panelOpen = false;
	bool _lostOpen = false;
	/* the key of the client's own Alt+Shift+Enter or Alt+Shift+G while it is down: its repeats
	 * and release are the client's too */
	SDL_Scancode _ownKey = SDL_SCANCODE_UNKNOWN;
	bool _grabbed = false;
	Uint32 _grabWindow = 0;
	sdl::grab::CtrlAltTap _tap;
	sdl::grab::Held _held;
	sdl::keys::Repeat _repeat; /**< mobile only: iOS tells no repeats */
	sdl::keys::Twice _twice;
	int32_t _buttonX = 0; /**< where the last button was sent, for its release */
	int32_t _buttonY = 0;
	bool _buttonRelative = false;
	FREERDP_REMAP_TABLE* _remapTable = nullptr;
};
