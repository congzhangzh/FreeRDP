/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client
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

#include <winpr/synch.h>
#include <winpr/wlog.h>

#include <freerdp/settings.h>

#include <SDL3/SDL.h>
#include <string>
#include <vector>
#include <memory>
#include <functional>

#include <sdl_common_utils.hpp>

template <typename T> using deleted_unique_ptr = std::unique_ptr<T, std::function<void(T*)>>;

enum
{
	SDL_EVENT_USER_UPDATE = SDL_EVENT_USER + 1,
	SDL_EVENT_USER_CREATE_WINDOWS,
	SDL_EVENT_USER_WINDOW_RESIZEABLE,
	SDL_EVENT_USER_WINDOW_FULLSCREEN,
	SDL_EVENT_USER_WINDOW_MINIMIZE,
	SDL_EVENT_USER_POINTER_NULL,
	SDL_EVENT_USER_POINTER_DEFAULT,
	SDL_EVENT_USER_POINTER_POSITION,
	SDL_EVENT_USER_POINTER_SET,
	SDL_EVENT_USER_RAIL_MOVE,
	SDL_EVENT_USER_OVERLAY,
	/* the display channel: check the layout and send it, on the thread that owns the monitor
	 * array (code: sdlDispContext::LayoutRequest) */
	SDL_EVENT_USER_DISPLAY_LAYOUT,
	/* the server sent its monitors (GFX Reset Graphics): the event carries nothing, SDL's thread
	 * takes the newest layout from the context (code: SdlContext::takeServerLayout) */
	SDL_EVENT_USER_SERVER_LAYOUT,
	SDL_EVENT_USER_QUIT,
	/* a mapped renderer (rdpContext::bitmapRenderService) got a frame. Before the dialogs:
	 * sdl_run() only takes the events up to SDL_EVENT_USER_RETRY_DIALOG, the *_RESULT ones are
	 * for the dialogs' wait loops */
	SDL_EVENT_USER_RENDERER,
	/* RemoteApp windows' info (rdpContext::windowInfoService) to refresh */
	SDL_EVENT_USER_WINDOW_INFO,
	/* the top bar's timer: open, hide, the disconnect question, a refresh */
	SDL_EVENT_USER_TOPBAR,
	/* what became of a lost connection is to be shown: SdlContext::lostShow() */
	SDL_EVENT_USER_LOST,
	/* the server takes long to answer (code: ms): told once per connection */
	SDL_EVENT_USER_SLOW_LINK,
	/* the fingers' timer: a tap in Pointer mode lets its button go */
	SDL_EVENT_USER_FINGERS,
	/* a finger on the key row above the on-screen keyboard (code: the key's index * 2, + 1 for
	 * down) */
	SDL_EVENT_USER_KEYROW,
	/* the on-screen keyboard covers the window's bottom (code: its points, 0 for none) */
	SDL_EVENT_USER_KEYBOARD,
	/* an iPhone's mouse, what SDL does not tell (code: sdl::mouse::Told; data1, data2: two
	 * numbers, 1/64 of a point) */
	SDL_EVENT_USER_MOUSE,
	/* the server told a new screen list: the windows of /server-screens:...,windows take
	 * their names from it */
	SDL_EVENT_USER_SCREENS,
	/* wakes the event loop inside of a paste (sdl_run_while): there is news for the clipboard */
	SDL_EVENT_USER_CLIPBOARD,
	/* an iPhone: the floating window (sdl_ios_float.mm) starts or ended */
	SDL_EVENT_USER_FLOATING,
	/* an iPhone: something was picked in the list of computers, or the list is wanted */
	SDL_EVENT_USER_LIST,
	/* a question about a certificate waits, or is over: SdlCertBox::look() */
	SDL_EVENT_USER_CERT_BOX,
	SDL_EVENT_USER_CERT_DIALOG,
	SDL_EVENT_USER_SHOW_DIALOG,
	SDL_EVENT_USER_AUTH_DIALOG,
	SDL_EVENT_USER_SCARD_DIALOG,
	SDL_EVENT_USER_RETRY_DIALOG,

	SDL_EVENT_USER_CERT_RESULT,
	SDL_EVENT_USER_SHOW_RESULT,
	SDL_EVENT_USER_AUTH_RESULT,
	SDL_EVENT_USER_SCARD_RESULT
};

typedef struct
{
	Uint32 type;
	Uint32 timestamp;
	char* title;
	char* user;
	char* domain;
	char* password;
	Sint32 result;
} SDL_UserAuthArg;

[[nodiscard]] bool sdl_push_user_event(Uint32 type, ...);

[[nodiscard]] bool sdl_push_quit();

/* Push SDL_EVENT_USER_UPDATE once after `ms`, so the main loop re-checks a deadline. */
[[nodiscard]] bool sdl_push_update_after(Uint32 ms);

[[nodiscard]] const char* sdl_error_string(Sint32 res);

#define sdl_log_error(res, log, what) sdl_log_error_ex(res, log, what, __FILE__, __LINE__, __func__)
[[nodiscard]] BOOL sdl_log_error_ex(Sint32 res, wLog* log, const char* what, const char* file,
                                    size_t line, const char* fkt);

namespace sdl::utils
{
	[[nodiscard]] std::string touchFlagsToString(Uint32 flags);
	[[nodiscard]] std::string toString(enum FreeRDP_DesktopRotationFlags orientation);
	[[nodiscard]] std::string toString(SDL_DisplayOrientation orientation);
	[[nodiscard]] std::string toString(const SDL_DisplayMode* mode);
	[[nodiscard]] std::string toString(Uint32 type);
	[[nodiscard]] std::string toString(SDL_Rect rect);
	[[nodiscard]] std::string toString(SDL_FRect rect);

	[[nodiscard]] UINT32 orientaion_to_rdp(SDL_DisplayOrientation orientation);

	[[nodiscard]] std::string generate_uuid_v4();

	enum HighDpiScaleMode
	{
		SCALE_MODE_INVALID,
		SCALE_MODE_X11,
		SCALE_MODE_WAYLAND
	};

	[[nodiscard]] HighDpiScaleMode platformScaleMode();

	/* True on the Wayland backend (toplevel windows can not be positioned or queried). */
	[[nodiscard]] bool isWaylandDriver();
	/* True on the X11 backend. */
	[[nodiscard]] bool isX11Driver();
	[[nodiscard]] bool isWindowsDriver();

	[[nodiscard]] std::string windowTitle(const rdpSettings* settings);

	/* A key press, a mouse move or click, a wheel turn or a focus change is sent to the
	 * server as it happens. When the connection is lost (a dropped network, a reconnect)
	 * the session is no longer active and the send fails: the event is lost, the connection
	 * reports its own state and the reconnect recovers, so handling the event succeeds.
	 * A send that fails while the session is active is still a failure. */
	[[nodiscard]] bool inputSent(rdpContext* context, wLog* log, BOOL sent, const char* what);

} // namespace sdl::utils

namespace sdl::error
{
	enum EXIT_CODE
	{
		/* section 0-15: protocol-independent codes */
		SUCCESS = 0,
		DISCONNECT = 1,
		LOGOFF = 2,
		IDLE_TIMEOUT = 3,
		LOGON_TIMEOUT = 4,
		CONN_REPLACED = 5,
		OUT_OF_MEMORY = 6,
		CONN_DENIED = 7,
		CONN_DENIED_FIPS = 8,
		USER_PRIVILEGES = 9,
		FRESH_CREDENTIALS_REQUIRED = 10,
		DISCONNECT_BY_USER = 11,

		/* section 16-31: license error set */
		LICENSE_INTERNAL = 16,
		LICENSE_NO_LICENSE_SERVER = 17,
		LICENSE_NO_LICENSE = 18,
		LICENSE_BAD_CLIENT_MSG = 19,
		LICENSE_HWID_DOESNT_MATCH = 20,
		LICENSE_BAD_CLIENT = 21,
		LICENSE_CANT_FINISH_PROTOCOL = 22,
		LICENSE_CLIENT_ENDED_PROTOCOL = 23,
		LICENSE_BAD_CLIENT_ENCRYPTION = 24,
		LICENSE_CANT_UPGRADE = 25,
		LICENSE_NO_REMOTE_CONNECTIONS = 26,

		/* section 32-127: RDP protocol error set */
		RDP = 32,

		/* section 128-254: xfreerdp specific exit codes */
		PARSE_ARGUMENTS = 128,
		MEMORY = 129,
		PROTOCOL = 130,
		CONN_FAILED = 131,
		AUTH_FAILURE = 132,
		NEGO_FAILURE = 133,
		LOGON_FAILURE = 134,
		ACCOUNT_LOCKED_OUT = 135,
		PRE_CONNECT_FAILED = 136,
		CONNECT_UNDEFINED = 137,
		POST_CONNECT_FAILED = 138,
		DNS_ERROR = 139,
		DNS_NAME_NOT_FOUND = 140,
		CONNECT_FAILED = 141,
		MCS_CONNECT_INITIAL_ERROR = 142,
		TLS_CONNECT_FAILED = 143,
		INSUFFICIENT_PRIVILEGES = 144,
		CONNECT_CANCELLED = 145,

		CONNECT_TRANSPORT_FAILED = 147,
		CONNECT_PASSWORD_EXPIRED = 148,
		CONNECT_PASSWORD_MUST_CHANGE = 149,
		CONNECT_KDC_UNREACHABLE = 150,
		CONNECT_ACCOUNT_DISABLED = 151,
		CONNECT_PASSWORD_CERTAINLY_EXPIRED = 152,
		CONNECT_CLIENT_REVOKED = 153,
		CONNECT_WRONG_PASSWORD = 154,
		CONNECT_ACCESS_DENIED = 155,
		CONNECT_ACCOUNT_RESTRICTION = 156,
		CONNECT_ACCOUNT_EXPIRED = 157,
		CONNECT_LOGON_TYPE_NOT_GRANTED = 158,
		CONNECT_NO_OR_MISSING_CREDENTIALS = 159,
		CONNECT_TARGET_BOOTING = 160,
		CONNECT_HYBRID_REQUIRED_BY_SERVER = 161,
		CONNECT_GFX_CODEC_STRICT = 162,   /* /gfx-codec-strict ended the session */
		CONNECT_NO_SAFE_ENCRYPTION = 163, /* only the old RDP encryption, not allowed (/sec:rdp) */
		CONNECT_ENDED_BY_SERVER = 164,    /* right after the login, and it gave no reason */

		UNKNOWN = 255,
	};

	[[nodiscard]] int errorToExitCode(DWORD error);
	[[nodiscard]] const char* errorToExitCodeTag(UINT32 error);
	[[nodiscard]] const char* exitCodeToTag(int code);
} // namespace sdl::error
