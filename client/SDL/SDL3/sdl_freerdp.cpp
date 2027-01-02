/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * FreeRDP SDL UI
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

#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <mutex>

#include <freerdp/config.h>

#if defined(__has_include)
#if __has_include(<version>)
#include <version>
#endif
#endif

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

#if defined(__cpp_lib_source_location) && (__cpp_lib_source_location >= 201907L)
#include <source_location>
#endif

#include <freerdp/constants.h>
#include <freerdp/freerdp.h>
#include <freerdp/gdi/gdi.h>
#include <freerdp/streamdump.h>
#include <freerdp/utils/signal.h>

#include <freerdp/channels/channels.h>
#include <freerdp/client/channels.h>
#include <freerdp/client/cliprdr.h>
#include <freerdp/client/cmdline.h>
#include <freerdp/client/file.h>

#include <freerdp/log.h>
#include <winpr/assert.h>
#include <winpr/config.h>
#include <winpr/crt.h>
#include <winpr/synch.h>

#include <SDL3/SDL.h>
#if !defined(__MINGW32__)
#include <SDL3/SDL_main.h>
#endif
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_oldnames.h>
#include <SDL3/SDL_video.h>

#include <sdl_config.hpp>

#include "dialogs/sdl_connection_dialog_hider.hpp"
#include "dialogs/sdl_dialogs.hpp"
#include "scoped_guard.hpp"
#include "sdl_channels.hpp"
#include "sdl_freerdp.hpp"
#include "sdl_context.hpp"
#include "sdl_control.hpp"
#include "sdl_monitor.hpp"
#include "sdl_nested.hpp"
#include "sdl_pointer.hpp"
#if defined(SDL_PLATFORM_IOS)
#include "sdl_ios.hpp"
#endif
#include "sdl_prefs.hpp"
#include "sdl_stall.hpp"
#if defined(_WIN32)
#include "sdl_win32_console.hpp"
#endif
#include "sdl_utils.hpp"
#include "sdl_events_of.hpp"

#if defined(_WIN32)
#define SDL_TAG CLIENT_TAG("SDL")
#endif

class ErrorMsg : public std::exception
{
  public:
	ErrorMsg(int rc, Uint32 type, const std::string& msg,
	         const std::string& sdlError = SDL_GetError()
#if defined(__cpp_lib_source_location) && (__cpp_lib_source_location >= 201907L)
	             ,
	         std::source_location loc = std::source_location::current()
#elif defined(__GNUC__)
	             ,
	         const std::string& file = __builtin_FILE(),
	         const std::string& fkt = __builtin_FUNCTION(), size_t line = __builtin_LINE(),
#if defined(__clang__)
	         size_t column = __builtin_COLUMN()
#else
	         size_t column = 0
#endif
#endif
	);

	[[nodiscard]] int rc() const;
	[[nodiscard]] const char* what() const noexcept override;

  private:
	int _rc;
	Uint32 _type;
	std::string _msg;
	std::string _sdlError;
	std::string _buffer;

	std::string _file;
	std::string _fkt;
	size_t _line = 0;
	size_t _column = 0;
};
const char* ErrorMsg::what() const noexcept
{
	return _buffer.c_str();
}

int ErrorMsg::rc() const
{
	return _rc;
}

ErrorMsg::ErrorMsg(int rc, Uint32 type, const std::string& msg, const std::string& sdlError
#if defined(__cpp_lib_source_location) && (__cpp_lib_source_location >= 201907L)
                   ,
                   std::source_location loc
#elif defined(__GNUC__)
                   ,
                   const std::string& file, const std::string& fkt, size_t line, size_t column
#endif
                   )
    : _rc(rc), _type(type), _msg(msg), _sdlError(sdlError)
#if defined(__cpp_lib_source_location) && (__cpp_lib_source_location >= 201907L)
      ,
      _file(loc.file_name()), _fkt(loc.function_name()), _line(loc.line()), _column(loc.column())
#elif defined(__GNUC__)
      ,
      _file(file), _fkt(fkt), _line(line), _column(column)
#endif
{
	std::stringstream ss;
	ss << _msg << " {" << sdl::utils::toString(_type) << "}{SDL:" << sdlError << "}";
	ss << "{" << _fkt << " [" << _file << ":" << _line << "-" << _column << "]}";
	_buffer = ss.str();
}

static void sdl_term_handler([[maybe_unused]] int signum, [[maybe_unused]] const char* signame,
                             void* context)
{
	/* remembered here, not only queued: an event can be lost before the event loop reads it */
	auto sdl = get_context(context);
	if (sdl)
		sdl->requestStop();
	std::ignore = sdl_push_quit();
}

/* One line for an event whose handling blocked the window thread for over a second: Windows calls
 * the client "not responding" after 5 s. The event's type and the step only, never its content. */
class EventWatch
{
  public:
	EventWatch(SdlContext* sdl, Uint32 type) : _sdl(sdl), _type(type)
	{
	}
	~EventWatch()
	{
		switch (_type)
		{
			/* these wait for the user, in an event loop of their own */
			case SDL_EVENT_USER_CERT_DIALOG:
			case SDL_EVENT_USER_SHOW_DIALOG:
			case SDL_EVENT_USER_SCARD_DIALOG:
			case SDL_EVENT_USER_AUTH_DIALOG:
				return;
			default:
				break;
		}
		const auto blocked = _watch.blocked();
		if (!blocked.empty())
			WLog_Print(_sdl->getWLog(), WLOG_WARN, "the window thread was blocked by %s for %s",
			           sdl::utils::toString(_type).c_str(), blocked.c_str());
	}
	EventWatch(const EventWatch&) = delete;
	EventWatch(EventWatch&&) = delete;
	EventWatch& operator=(const EventWatch&) = delete;
	EventWatch& operator=(EventWatch&&) = delete;

  private:
	SdlContext* _sdl;
	Uint32 _type;
	sdl::stall::Watch _watch;
};

/* SDL's thread is in the wait below, not in the middle of handling an event: SDL takes events there
 * too (SDL_SyncWindow, a dialog) */
static bool s_waits = false;

/* The next event is there, and the session goes on. The wait takes up to a second by itself.
 * Longer: the system's own messages, which SDL handles in there (a window moved by its title bar
 * too), or the computer slept. */
[[nodiscard]] static bool waitForEvent(SdlContext* sdl, std::chrono::milliseconds timeout)
{
	const sdl::stall::Watch watch;
	s_waits = true;
	const bool got =
	    !sdl->shallAbort() && SDL_WaitEventTimeout(nullptr, static_cast<Sint32>(timeout.count()));
	s_waits = false;
	const auto blocked = watch.blocked(timeout + sdl::stall::LIMIT);
	if (!blocked.empty())
		WLog_Print(sdl->getWLog(), WLOG_WARN,
		           "the window thread was blocked in the wait for events for %s", blocked.c_str());
	return got;
}

#if defined(SDL_PLATFORM_IOS)
/* Several sessions run: the one this event is for, nullptr when it is done with */
[[nodiscard]] static SdlContext* sdl_session_for(SdlContext* sdl, const SDL_Event& event);
#endif

/* Takes the next event out of SDL's queue and handles it. Throws ErrorMsg. */
static void handleNextEvent(SdlContext* sdl)
{
	/* Only poll standard SDL events and SDL_EVENT_USERS meant to create
	 * dialogs. do not process the dialog return value events here.
	 */
	SDL_Event windowEvent = {};
	const int prc =
	    SDL_PeepEvents(&windowEvent, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_USER_RETRY_DIALOG);
	if (prc < 0)
	{
		if (sdl_log_error(prc, sdl->getWLog(), "SDL_PeepEvents"))
			return;
	}

#if defined(SDL_PLATFORM_IOS)
	sdl = sdl_session_for(sdl, windowEvent);
	if (!sdl)
		return;
#endif
	WLog_Print(sdl->getWLog(), WLOG_TRACE, "got event %s [0x%08" PRIx32 "]",
	           sdl::utils::toString(windowEvent.type).c_str(), windowEvent.type);
	/* The connection dialog paints on window events, so let it see them even
	 * after the session is gone: it may still show an error message. */
	const EventWatch watch(sdl, windowEvent.type);
	/* what this work sends is this session's */
	const sdl::events::Of of(sdl->session());
	/* the keyboard is the certificate box's while it is open, whichever window has it */
	if (sdl->certBox().handle(windowEvent))
		return;
	if (sdl->getDialog().handleEvent(windowEvent))
		return;

	/* Still handle a quit, it cancels the session */
	if (sdl->shallAbort(true) && (windowEvent.type != SDL_EVENT_QUIT))
		return;

	if (!sdl->handleEvent(windowEvent))
		throw ErrorMsg{ -1, windowEvent.type, "sdl->handleEvent" };

	switch (windowEvent.type)
	{
		case SDL_EVENT_QUIT:
			std::ignore = sdl->userLeaves();
			break;
		case SDL_EVENT_USER_CERT_DIALOG:
		{
			SDLConnectionDialogHider hider(sdl);
			auto title = static_cast<const char*>(windowEvent.user.data1);
			auto msg = static_cast<const char*>(windowEvent.user.data2);
			if (!sdl_cert_dialog_show(title, msg))
				throw ErrorMsg{ -1, windowEvent.type, "sdl_cert_dialog_show" };
		}
		break;
		case SDL_EVENT_USER_CERT_BOX:
			sdl->certBox().look();
			break;
		case SDL_EVENT_USER_SHOW_DIALOG:
		{
			SDLConnectionDialogHider hider(sdl);
			auto title = static_cast<const char*>(windowEvent.user.data1);
			auto msg = static_cast<const char*>(windowEvent.user.data2);
			if (!sdl_message_dialog_show(title, msg, windowEvent.user.code))
				throw ErrorMsg{ -1, windowEvent.type, "sdl_message_dialog_show" };
		}
		break;
		case SDL_EVENT_USER_SCARD_DIALOG:
		{
			SDLConnectionDialogHider hider(sdl);
			auto title = static_cast<const char*>(windowEvent.user.data1);
			auto msg = static_cast<const char**>(windowEvent.user.data2);
			if (!sdl_scard_dialog_show(title, windowEvent.user.code, msg))
				throw ErrorMsg{ -1, windowEvent.type, "sdl_scard_dialog_show" };
		}
		break;
		case SDL_EVENT_USER_AUTH_DIALOG:
		{
			SDLConnectionDialogHider hider(sdl);
			if (!sdl_auth_dialog_show(
			        reinterpret_cast<const SDL_UserAuthArg*>(windowEvent.padding)))
				throw ErrorMsg{ -1, windowEvent.type, "sdl_auth_dialog_show" };
		}
		break;
		case SDL_EVENT_USER_UPDATE:
		{
			/* before the drain: a batch pushed from now on asks for a new event */
			sdl->updateTaken();
			std::vector<SDL_Rect> rectangles;
			std::vector<SDL_Rect> cur;
			do
			{
				cur = sdl->pop();
				rectangles.insert(rectangles.end(), cur.begin(), cur.end());
			} while (!cur.empty());

			const auto passStart = std::chrono::steady_clock::now();
			sdl->drainGpuVideo();
			if (!sdl->drawToWindows(rectangles))
				throw ErrorMsg{ -1, windowEvent.type, "sdl->drawToWindows" };
			const auto drawn = std::chrono::steady_clock::now();

			/* geometry updates come with the session updates, not with the
			 * renderers' frames */
			if (sdl->hasRenderers() && !sdl->presentRenderers())
				throw ErrorMsg{ -1, windowEvent.type, "sdl->presentRenderers" };

			/* a slow pass caps the frame rate: where its time goes */
			const auto ms = [](auto d)
			{ return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
			const auto total = ms(std::chrono::steady_clock::now() - passStart);
			if (total >= 50)
				WLog_Print(sdl->getWLog(), WLOG_DEBUG,
				           "update pass: %" PRIuz " rects, %lld ms (draw %lld ms, "
				           "renderers %lld ms)",
				           rectangles.size(), static_cast<long long>(total),
				           static_cast<long long>(ms(drawn - passStart)),
				           static_cast<long long>(total - ms(drawn - passStart)));
		}
		break;
		case SDL_EVENT_USER_WINDOW_INFO:
			sdl->flushWindowInfo();
			break;
		case SDL_EVENT_USER_RENDERER:
			if (!sdl->presentRenderers())
				throw ErrorMsg{ -1, windowEvent.type, "sdl->presentRenderers" };
			break;
		case SDL_EVENT_USER_OVERLAY:
			if (!sdl->updateOverlay())
				throw ErrorMsg{ -1, windowEvent.type, "sdl->updateOverlay" };
			break;
		case SDL_EVENT_USER_TOPBAR:
			sdl->topBarTick();
			break;
		case SDL_EVENT_USER_LOST:
			sdl->lostTick();
			break;
		case SDL_EVENT_USER_SLOW_LINK:
			sdl->slowLink(static_cast<uint32_t>(windowEvent.user.code));
			break;
		case SDL_EVENT_USER_FINGERS:
			if (!sdl->fingerTick())
				throw ErrorMsg{ -1, windowEvent.type, "sdl->fingerTick" };
			break;
		case SDL_EVENT_USER_KEYROW:
			if (!sdl->keyRowTouch(static_cast<size_t>(windowEvent.user.code / 2),
			                      (windowEvent.user.code % 2) != 0))
				throw ErrorMsg{ -1, windowEvent.type, "sdl->keyRowTouch" };
			break;
		case SDL_EVENT_USER_FLOATING:
			if (!sdl->floatingChanged())
				throw ErrorMsg{ -1, windowEvent.type, "sdl->floatingChanged" };
			break;
		case SDL_EVENT_USER_KEYBOARD:
			if (!sdl->keyboardCovers(windowEvent.user.code))
				throw ErrorMsg{ -1, windowEvent.type, "sdl->keyboardCovers" };
			break;
		case SDL_EVENT_USER_MOUSE:
			if (!sdl->mouseTold(windowEvent.user))
				throw ErrorMsg{ -1, windowEvent.type, "sdl->mouseTold" };
			break;
		case SDL_EVENT_USER_SCREENS:
			sdl->screenListChanged();
			break;
		case SDL_EVENT_USER_DISPLAY_LAYOUT:
			/* a layout not sent is sent by the next check, as before */
			if (!sdl->getDisplayChannelContext().handleLayoutEvent(windowEvent.user.code))
				WLog_Print(sdl->getWLog(), WLOG_TRACE, "display layout not sent");
			break;
		case SDL_EVENT_USER_SERVER_LAYOUT:
			sdl->takeServerLayout();
			break;
		case SDL_EVENT_USER_CREATE_WINDOWS:
		{
			auto ctx = static_cast<SdlContext*>(windowEvent.user.data1);
			if (!ctx->createWindows())
				throw ErrorMsg{ -1, windowEvent.type, "sdl->createWindows" };
		}
		break;
		case SDL_EVENT_USER_WINDOW_RESIZEABLE:
		{
			auto window = static_cast<SdlWindow*>(windowEvent.user.data1);
			const bool use = windowEvent.user.code != 0;
			if (window)
				window->resizeable(use);
		}
		break;
		case SDL_EVENT_USER_WINDOW_FULLSCREEN:
		{
			auto window = static_cast<SdlWindow*>(windowEvent.user.data1);
			const bool enter = windowEvent.user.code != 0;
			const bool forceOriginalDisplay = windowEvent.user.data2 != nullptr;
			if (window)
				window->fullscreen(enter, forceOriginalDisplay);
			else
				sdl->multimonFullscreen(enter, forceOriginalDisplay);
			/* a full screen change shows the bar, hidden again 3 s later; SDL's
			 * own events (sdl_disp.cpp) show it too, for one the window manager
			 * made */
			sdl->topBarReveal();
		}
		break;
		case SDL_EVENT_USER_WINDOW_MINIMIZE:
			if (!sdl->minimizeAllWindows())
				throw ErrorMsg{ -1, windowEvent.type, "sdl->minimizeAllWindows" };
			break;
		case SDL_EVENT_USER_POINTER_NULL:
			if (!sdl->setCursor(SdlContext::CURSOR_NULL))
				throw ErrorMsg{ -1, windowEvent.type, "sdl->setCursor" };
			break;
		case SDL_EVENT_USER_POINTER_DEFAULT:
			if (!sdl->setCursor(SdlContext::CURSOR_DEFAULT))
				throw ErrorMsg{ -1, windowEvent.type, "sdl->setCursor" };
			break;
		case SDL_EVENT_USER_POINTER_POSITION:
		{
			const auto x = static_cast<INT32>(reinterpret_cast<uintptr_t>(windowEvent.user.data1));
			const auto y = static_cast<INT32>(reinterpret_cast<uintptr_t>(windowEvent.user.data2));
			if (!sdl->moveMouseTo({ static_cast<float>(x) * 1.0f, static_cast<float>(y) * 1.0f }))
				throw ErrorMsg{ -1, windowEvent.type, "sdl->moveMouseTo" };
		}
		break;
		case SDL_EVENT_USER_POINTER_SET:
			if (!sdl->setCursor(static_cast<rdpPointer*>(windowEvent.user.data1)))
				throw ErrorMsg{ -1, windowEvent.type, "sdl->setCursor" };
			break;
#if defined(SDL_PLATFORM_MACOS)
		case SDL_EVENT_USER_CLIPBOARD:
			sdl->getClipboardChannelContext().giveLate();
			break;
#endif
		case SDL_EVENT_USER_RAIL_MOVE:
		{
			const auto id =
			    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(windowEvent.user.data1));
			const auto moveType = static_cast<uint16_t>(windowEvent.user.code);
			sdl->getRailChannelContext().handleLocalMoveRequested(id, moveType);
		}
		break;
		case SDL_EVENT_USER_QUIT:
		default:
			break;
	}
}

/* What failed in sdl_run_while(): SDL's own code is between it and sdl_run(), no exception may
 * cross that */
static std::unique_ptr<ErrorMsg> s_failed;
static sdl::nested::Loops s_loops;

bool sdl_can_run_while()
{
	return SDL_IsMainThread() && s_waits && !s_failed && s_loops.room();
}

bool sdl_run_while(SdlContext* sdl, const std::function<bool()>& waiting, Uint64 ms)
{
	WINPR_ASSERT(sdl);
	constexpr Uint64 slice = 250;
	const sdl::stall::Loop loop;
	const sdl::nested::Loops::Running running(s_loops);
	const Uint64 start = SDL_GetTicks();

	s_waits = false;
	try
	{
		while (waiting() && !s_failed && !sdl->shallAbort(true))
		{
			const Uint64 passed = SDL_GetTicks() - start;
			if (passed >= ms)
				break;
			if (waitForEvent(sdl, std::chrono::milliseconds(std::min(slice, ms - passed))))
				handleNextEvent(sdl);
		}
	}
	catch (const ErrorMsg& msg)
	{
		s_failed = std::make_unique<ErrorMsg>(msg);
	}
	s_waits = true; /* back in the wait that called us */
	return !s_failed && !sdl->shallAbort(true);
}

[[nodiscard]] static int sdl_run(SdlContext* sdl)
{
	int rc = -1;
	WINPR_ASSERT(sdl);

	try
	{
		while (!sdl->shallAbort())
		{
			while (waitForEvent(sdl, std::chrono::milliseconds(1000)))
			{
				if (s_failed)
					break;
				handleNextEvent(sdl);
			}
			if (s_failed)
				throw ErrorMsg(*s_failed);
		}
		rc = 1;
	}
	catch (ErrorMsg& msg)
	{
		WLog_Print(sdl->getWLog(), WLOG_ERROR, "[exception] %s", msg.what());
		rc = msg.rc();
	}

	return rc;
}

/* Optional global initializer.
 * Here we just register a signal handler to print out stack traces
 * if available. */
[[nodiscard]] static BOOL sdl_client_global_init()
{
#if defined(_WIN32)
	WSADATA wsaData = {};
	const DWORD wVersionRequested = MAKEWORD(1, 1);
	const int rc = WSAStartup(wVersionRequested, &wsaData);
	if (rc != 0)
	{
		WLog_ERR(SDL_TAG, "WSAStartup failed with %s [%d]", gai_strerrorA(rc), rc);
		return FALSE;
	}
#endif

	return (freerdp_handle_signals() == 0);
}

/* Optional global tear down */
static void sdl_client_global_uninit()
{
#if defined(_WIN32)
	WSACleanup();
#endif
}

[[nodiscard]] static BOOL sdl_client_new(freerdp* instance, rdpContext* context)
{
	auto sdl = reinterpret_cast<sdl_rdp_context*>(context);

	if (!instance || !context)
		return FALSE;

#if defined(SDL_PLATFORM_IOS)
	/* an iPhone app sent to the background loses its connection there: back, it connects
	 * again (as iFreeRDP does); /-auto-reconnect still says no. Before the command line. */
	if (!freerdp_settings_set_bool(context->settings, FreeRDP_AutoReconnectionEnabled, TRUE))
		return FALSE;
#endif
	sdl->sdl = new SdlContext(context);
	return sdl->sdl != nullptr;
}

static void sdl_client_free([[maybe_unused]] freerdp* instance, rdpContext* context)
{
	auto sdl = reinterpret_cast<sdl_rdp_context*>(context);

	if (!context)
		return;

	delete sdl->sdl;
}

[[nodiscard]] static int sdl_client_start(rdpContext* context)
{
	auto sdl = get_context(context);
	WINPR_ASSERT(sdl);
	return sdl->start();
}

[[nodiscard]] static int sdl_client_stop(rdpContext* context)
{
	const int rc = freerdp_client_common_stop(context);
	auto sdl = get_context(context);
	WINPR_ASSERT(sdl);
	const int rc2 = sdl->join();
	if (rc < 0)
		return rc;
	return rc2;
}

static void RdpClientEntry(RDP_CLIENT_ENTRY_POINTS* pEntryPoints)
{
	WINPR_ASSERT(pEntryPoints);

	ZeroMemory(pEntryPoints, sizeof(RDP_CLIENT_ENTRY_POINTS));
	pEntryPoints->Version = RDP_CLIENT_INTERFACE_VERSION;
	pEntryPoints->Size = sizeof(RDP_CLIENT_ENTRY_POINTS_V1);
	pEntryPoints->GlobalInit = sdl_client_global_init;
	pEntryPoints->GlobalUninit = sdl_client_global_uninit;
	pEntryPoints->ContextSize = sizeof(sdl_rdp_context);
	pEntryPoints->ClientNew = sdl_client_new;
	pEntryPoints->ClientFree = sdl_client_free;
	pEntryPoints->ClientStart = sdl_client_start;
	pEntryPoints->ClientStop = sdl_client_stop;
}

static void context_free(sdl_rdp_context* sdl)
{
	if (sdl)
		freerdp_client_context_free(&sdl->common.context);
}

[[nodiscard]] static const char* category2str(int category)
{
	switch (category)
	{
		case SDL_LOG_CATEGORY_APPLICATION:
			return "SDL_LOG_CATEGORY_APPLICATION";
		case SDL_LOG_CATEGORY_ERROR:
			return "SDL_LOG_CATEGORY_ERROR";
		case SDL_LOG_CATEGORY_ASSERT:
			return "SDL_LOG_CATEGORY_ASSERT";
		case SDL_LOG_CATEGORY_SYSTEM:
			return "SDL_LOG_CATEGORY_SYSTEM";
		case SDL_LOG_CATEGORY_AUDIO:
			return "SDL_LOG_CATEGORY_AUDIO";
		case SDL_LOG_CATEGORY_VIDEO:
			return "SDL_LOG_CATEGORY_VIDEO";
		case SDL_LOG_CATEGORY_RENDER:
			return "SDL_LOG_CATEGORY_RENDER";
		case SDL_LOG_CATEGORY_INPUT:
			return "SDL_LOG_CATEGORY_INPUT";
		case SDL_LOG_CATEGORY_TEST:
			return "SDL_LOG_CATEGORY_TEST";
		case SDL_LOG_CATEGORY_GPU:
			return "SDL_LOG_CATEGORY_GPU";
		case SDL_LOG_CATEGORY_RESERVED2:
			return "SDL_LOG_CATEGORY_RESERVED2";
		case SDL_LOG_CATEGORY_RESERVED3:
			return "SDL_LOG_CATEGORY_RESERVED3";
		case SDL_LOG_CATEGORY_RESERVED4:
			return "SDL_LOG_CATEGORY_RESERVED4";
		case SDL_LOG_CATEGORY_RESERVED5:
			return "SDL_LOG_CATEGORY_RESERVED5";
		case SDL_LOG_CATEGORY_RESERVED6:
			return "SDL_LOG_CATEGORY_RESERVED6";
		case SDL_LOG_CATEGORY_RESERVED7:
			return "SDL_LOG_CATEGORY_RESERVED7";
		case SDL_LOG_CATEGORY_RESERVED8:
			return "SDL_LOG_CATEGORY_RESERVED8";
		case SDL_LOG_CATEGORY_RESERVED9:
			return "SDL_LOG_CATEGORY_RESERVED9";
		case SDL_LOG_CATEGORY_RESERVED10:
			return "SDL_LOG_CATEGORY_RESERVED10";
		case SDL_LOG_CATEGORY_CUSTOM:
		default:
			return "SDL_LOG_CATEGORY_CUSTOM";
	}
}

[[nodiscard]] static SDL_LogPriority wloglevel2dl(DWORD level)
{
	switch (level)
	{
		case WLOG_TRACE:
			return SDL_LOG_PRIORITY_VERBOSE;
		case WLOG_DEBUG:
			return SDL_LOG_PRIORITY_DEBUG;
		case WLOG_INFO:
			return SDL_LOG_PRIORITY_INFO;
		case WLOG_WARN:
			return SDL_LOG_PRIORITY_WARN;
		case WLOG_ERROR:
			return SDL_LOG_PRIORITY_ERROR;
		case WLOG_FATAL:
			return SDL_LOG_PRIORITY_CRITICAL;
		case WLOG_OFF:
		default:
			return SDL_LOG_PRIORITY_VERBOSE;
	}
}

[[nodiscard]] static DWORD sdlpriority2wlog(SDL_LogPriority priority)
{
	DWORD level = WLOG_OFF;
	switch (priority)
	{
		case SDL_LOG_PRIORITY_VERBOSE:
			level = WLOG_TRACE;
			break;
		case SDL_LOG_PRIORITY_DEBUG:
			level = WLOG_DEBUG;
			break;
		case SDL_LOG_PRIORITY_INFO:
			level = WLOG_INFO;
			break;
		case SDL_LOG_PRIORITY_WARN:
			level = WLOG_WARN;
			break;
		case SDL_LOG_PRIORITY_ERROR:
			level = WLOG_ERROR;
			break;
		case SDL_LOG_PRIORITY_CRITICAL:
			level = WLOG_FATAL;
			break;
		default:
			break;
	}

	return level;
}

static void SDLCALL winpr_LogOutputFunction(void* userdata, int category, SDL_LogPriority priority,
                                            const char* message)
{
	/* the log outlives every session */
	auto log = static_cast<wLog*>(userdata);
	WINPR_ASSERT(log);

	const DWORD level = sdlpriority2wlog(priority);
	if (!WLog_IsLevelActive(log, level))
		return;

	WLog_PrintTextMessage(log, level, __LINE__, __FILE__, __func__, "[%s] %s",
	                      category2str(category), message);
}

static void sdl_quit()
{
	const auto cat = SDL_LOG_CATEGORY_APPLICATION;
	SDL_Event ev = {};
	ev.type = SDL_EVENT_QUIT;
	if (!SDL_PushEvent(&ev))
	{
		SDL_LogError(cat, "An error occurred: %s", SDL_GetError());
	}
}

static void SDLCALL rdp_file_cb(void* userdata, const char* const* filelist,
                                WINPR_ATTR_UNUSED int filter)
{
	auto rdp = static_cast<std::string*>(userdata);

	const auto cat = SDL_LOG_CATEGORY_APPLICATION;
	if (!filelist)
	{
		SDL_LogError(cat, "An error occurred: %s", SDL_GetError());
		sdl_quit();
		return;
	}
	else if (!*filelist)
	{
		SDL_LogError(cat, "The user did not select any file.");
		SDL_LogError(cat, "Most likely, the dialog was canceled.");
		sdl_quit();
		return;
	}

	while (*filelist)
	{
		SDL_LogError(cat, "Full path to selected file: '%s'", *filelist);
		*rdp = *filelist;
		filelist++;
	}

	sdl_quit();
}

[[nodiscard]] static std::string getRdpFile()
{
	const auto flags = SDL_INIT_VIDEO | SDL_INIT_EVENTS;
	SDL_DialogFileFilter filters[] = { { "RDP files", "rdp;rdpw" } };
	std::string rdp;

	bool running = true;
	if (!SDL_Init(flags))
	{
		SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL_Init failed: %s", SDL_GetError());
		return {};
	}

	auto props = SDL_CreateProperties();
	SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING,
	                      "SDL Freerdp - Open a RDP file");
	SDL_SetBooleanProperty(props, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN, false);
	SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, filters);
	SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, ARRAYSIZE(filters));
	SDL_ShowFileDialogWithProperties(SDL_FILEDIALOG_OPENFILE, rdp_file_cb, &rdp, props);
	SDL_DestroyProperties(props);

	do
	{
		SDL_Event event = {};
		std::ignore = SDL_PollEvent(&event);

		switch (event.type)
		{
			case SDL_EVENT_QUIT:
				running = false;
				break;
			default:
				break;
		}
	} while (running);
	SDL_Quit();
	return rdp;
}

using ClientPtr = std::unique_ptr<sdl_rdp_context, void (*)(sdl_rdp_context*)>;

/* sessions that use SDL: an iPhone runs several, the last one ends SDL */
static size_t s_open = 0;

static void sdl_client_cleanup(SdlContext* sdl, sdl::control::Session* control)
{
	if (control)
		control->attach(nullptr);
	sdl->cleanup();
	freerdp_del_signal_cleanup_handler(sdl->context(), sdl_term_handler);
	WINPR_ASSERT(s_open > 0);
	if (--s_open > 0)
		return;
	sdl_dialogs_uninit();
	SDL_Quit();
}

[[nodiscard]] static ClientPtr sdl_client_make(std::string& error)
{
	RDP_CLIENT_ENTRY_POINTS clientEntryPoints = {};

	/* Allocate the RDP context first, we need to pass it to SDL */
	RdpClientEntry(&clientEntryPoints);
	ClientPtr sdl_rdp(
	    reinterpret_cast<sdl_rdp_context*>(freerdp_client_context_new(&clientEntryPoints)),
	    context_free);

	if (!sdl_rdp)
		error = "the client could not be made";
	return sdl_rdp;
}

/* Starts a session, from the command line in args (args[0] the program's name). control: a session
 * of /control (no window shows, no dialog, nothing printed for a refused command line), with the
 * reason in error when it never started.
 * @param runs set when it runs: sdl_client_close() ends it. Else the return value is the client's
 */
[[nodiscard]] static int sdl_client_open(ClientPtr& sdl_rdp, std::vector<char*>& args,
                                         sdl::control::Session* control, std::string& error,
                                         bool& runs)
{
	int rc = -1;
	runs = false;
	auto sdl = sdl_rdp->sdl;

	auto settings = sdl->context()->settings;
	WINPR_ASSERT(settings);

	const auto argc = WINPR_ASSERTING_INT_CAST(int, args.size());
	auto status = freerdp_client_settings_parse_command_line_ex(settings, argc, args.data(), FALSE,
	                                                            sdl->args(), sdl->argsCount(),
	                                                            &SdlContext::argumentHandler, sdl);
	sdl_rdp->sdl->setMetadata();
	if (control)
	{
		/* the door says why; nothing is printed, stdout may be the door */
		if (status)
		{
			error =
			    "the arguments were refused (" + std::to_string(status) + "): the log says which";
			return (status < 0) ? status : -1;
		}
		if (freerdp_settings_get_bool(settings, FreeRDP_RemoteApplicationMode))
		{
			error = "a RemoteApp (/app) does not run under /control";
			return -1;
		}
		const char* host = freerdp_settings_get_string(settings, FreeRDP_ServerHostname);
		if (!host || (strlen(host) == 0))
		{
			error = "no host: give /v:<host>";
			return -1;
		}
		/* a server off the allow list: refused before anything else starts (SDL, a window) */
		if (!control->allows(host, freerdp_settings_get_uint32(settings, FreeRDP_ServerPort),
		                     error))
			return -1;
		/* nothing shows: no full screen either */
		if (!freerdp_settings_set_bool(settings, FreeRDP_Fullscreen, FALSE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_UseMultimon, FALSE))
			return -1;
		sdl->setControl(control);
	}
	else if (status)
	{
		if (status < 0)
			error = "the arguments were refused (" + std::to_string(status) + ")";
		rc = freerdp_client_settings_command_line_status_print_ex(settings, status, argc,
		                                                          args.data(), sdl->args());
		if (freerdp_settings_get_bool(settings, FreeRDP_ListMonitors))
		{
			if (sdl_list_monitors(sdl) != 0)
				return -1;
		}
		else
		{
			switch (status)
			{
				case COMMAND_LINE_STATUS_PRINT:
				case COMMAND_LINE_STATUS_PRINT_VERSION:
				case COMMAND_LINE_STATUS_PRINT_BUILDCONFIG:
					break;
				case COMMAND_LINE_STATUS_PRINT_HELP:
					SdlPref::print_config_file_help(3);
					break;
				default:
					break;
			}
		}
		return rc;
	}

	if (!SDL_SetHint(SDL_HINT_ALLOW_ALT_TAB_WHILE_GRABBED, "0"))
		return -1;
	if (!SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0"))
		return -1;
	if (!SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0"))
		return -1;
	if (!SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0"))
		return -1;
	if (!SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "1"))
		return -1;
	if (!SDL_SetHint(SDL_HINT_TRACKPAD_IS_TOUCH_ONLY, "1"))
		return -1;
	if (!SDL_SetHint(SDL_HINT_SCREENSAVER_INHIBIT_ACTIVITY_NAME, "RDP session running"))
		return -1;
#if SDL_VERSION_ATLEAST(3, 4, 0)
	if (!SDL_SetHint(SDL_HINT_MOUSE_DPI_SCALE_CURSORS, "1"))
		return -1;
#endif
	/* /f enters fullscreen with SDL_SetWindowFullscreen, and SDL's "auto" then hides the macOS menu
	 * bar for good: no menu, no title bar, no way out. Fails if the environment variable is set,
	 * which then wins, so the result is ignored. */
	std::ignore = SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_MENU_VISIBILITY, "1");

#if defined(_WIN32)
	/* Without vsync D3D11 drops a frame while one is still queued (DXGI_PRESENT_DO_NOT_WAIT). */
	if (freerdp_settings_get_bool(settings, FreeRDP_RemoteApplicationMode) &&
	    !SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1"))
		return -1;
#endif

	/* the video drawn from the GPU needs SDL on EGL and GL, decided before any window */
	sdl->decideGpuVideo();

	/* Basic SDL initialization; /control without a display draws off screen */
	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
	{
		if (!control)
		{
			WLog_Print(sdl->getWLog(), WLOG_ERROR, "SDL_Init failed: %s", SDL_GetError());
			return -1;
		}
		WLog_Print(sdl->getWLog(), WLOG_INFO,
		           "/control: no display (%s), the session draws off screen", SDL_GetError());
		if (!SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen") ||
		    !SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
		{
			error = std::string("SDL_Init failed: ") + SDL_GetError();
			return -1;
		}
	}

#if defined(WITH_SDL_AUDIO)
	/* Keeps the audio channels from initializing or quitting SDL audio
	 * while this thread pumps events. */
	if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
		WLog_Print(sdl->getWLog(), WLOG_WARN, "SDL_InitSubSystem(SDL_INIT_AUDIO): %s",
		           SDL_GetError());
#endif

#if defined(__APPLE__)
	/* macOS has no num lock state, SDL_KMOD_NUM always starts off and we would turn num lock
	 * off on the server with every sync. Start with it on, the server LEDs take over from there. */
	SDL_SetModState(SDL_GetModState() | SDL_KMOD_NUM);
#endif

	/* Redirect SDL log messages to wLog */
	SDL_SetLogOutputFunction(winpr_LogOutputFunction, sdl->getWLog());
	auto level = WLog_GetLogLevel(sdl->getWLog());
	SDL_SetLogPriorities(wloglevel2dl(level));

	auto backend = SDL_GetCurrentVideoDriver();
	WLog_Print(sdl->getWLog(), WLOG_DEBUG, "client is using backend '%s'", backend);
	if (s_open++ == 0)
		sdl_dialogs_init();

	/* SDL cleanup code if it does not start */
	ScopeGuard guard(
	    [&]()
	    {
		    if (!runs)
			    sdl_client_cleanup(sdl, control);
	    });
	if (!freerdp_add_signal_cleanup_handler(sdl->context(), sdl_term_handler))
		return -1;
	if (!sdl->detectDisplays())
		return -1;

	/* Initialize RDP */
	auto context = sdl->context();
	WINPR_ASSERT(context);

	if (!stream_dump_register_handlers(context, CONNECTION_STATE_MCS_CREATE_REQUEST, FALSE))
		return -1;

	if (control)
	{
		control->attach(sdl);
		control->starting(freerdp_settings_get_string(settings, FreeRDP_ServerHostname),
		                  freerdp_settings_get_uint32(settings, FreeRDP_ServerPort));
	}

	if (freerdp_client_start(context) != 0)
		return -1;
	runs = true;
	return 0;
}

/* @param rc how its event loop ended
 * @return the exit code */
[[nodiscard]] static int sdl_client_close(SdlContext* sdl, sdl::control::Session* control, int rc,
                                          std::string& error)
{
	ScopeGuard guard([&]() { sdl_client_cleanup(sdl, control); });

	if (freerdp_client_stop(sdl->context()) != 0)
		return -1;

	if (sdl->exitCode() != 0)
		rc = sdl->exitCode();
	/* the door says the reason through its own reply; others get it here (a phone's list) */
	if (!control && error.empty())
		error = sdl->endReason();

	return rc;
}

/* One session, from its start to its end */
[[nodiscard]] static int sdl_client_main(std::vector<char*>& args, sdl::control::Session* control,
                                         std::string& error)
{
	auto sdl_rdp = sdl_client_make(error);
	if (!sdl_rdp)
		return -1;
	bool runs = false;
	int rc = sdl_client_open(sdl_rdp, args, control, error, runs);
	if (!runs)
		return rc;
	rc = sdl_run(sdl_rdp->sdl);
	return sdl_client_close(sdl_rdp->sdl, control, rc, error);
}

#if defined(SDL_PLATFORM_IOS)
/* Several sessions at once. Each has its own thread and its own SdlContext; SDL's thread runs here
 * for all of them. The phone has one window: the session the user sees has it, the others are
 * parked (SdlContext::park). The list of computers lies over the seen one. Main thread only. */
namespace sdl::sessions
{
	struct One
	{
		ClientPtr client;
		std::string title;
		std::vector<SDL_Event> later; /* what it asks while the user is elsewhere */
		int rc = 1;                   /* below 0: an event of it failed, it ends */
		bool leaving =
		    false; /* the user ended it: gone from the list, its thread may need a while */

		[[nodiscard]] SdlContext* sdl() const
		{
			return client->sdl;
		}
	};

	static std::vector<std::unique_ptr<One>> s_all;
	static One* s_seen = nullptr;
	static One* s_working = nullptr; /* whose event is being handled */
	static bool s_list = false;
	static std::string s_note; /* for the list, when it shows next */

	[[nodiscard]] static One* find(const std::function<bool(const One&)>& is)
	{
		const auto it =
		    std::find_if(s_all.begin(), s_all.end(), [&](const auto& one) { return is(*one); });
		return (it == s_all.end()) ? nullptr : it->get();
	}

	static void noteMore(const std::string& line)
	{
		if (line.empty())
			return;
		WLog_INFO(CLIENT_TAG("SDL"), "back to the list: %s", line.c_str());
		s_note += (s_note.empty() ? "" : "\n") + line;
	}

	static void openList()
	{
		if (s_seen)
			s_seen->sdl()->cover(true);
		std::vector<std::string> titles;
		for (const auto& one : s_all)
		{
			if (!one->leaving)
				titles.push_back(one->title);
		}
		sdl::ios::listOpen(std::exchange(s_note, {}), titles, s_seen ? s_seen->title : "");
		s_list = true;
	}

	static void closeList()
	{
		s_list = false;
		sdl::ios::listClose();
	}

	static void leave()
	{
		if (!s_seen)
			return;
		const sdl::events::Of of(s_seen->sdl()->session());
		s_seen->sdl()->park();
		s_seen = nullptr;
	}

	static void go(One& one)
	{
		if (&one != s_seen)
			leave();
		s_seen = &one;
		auto* sdl = one.sdl();
		const sdl::events::Of of(sdl->session());
		sdl::ios::sessionSeen(sdl->session());
		if (!sdl->show())
		{
			WLog_Print(sdl->getWLog(), WLOG_ERROR, "the session could not be shown again");
			one.rc = -1;
		}
		for (auto& event : std::exchange(one.later, {}))
			std::ignore = sdl::events::push(event);
		closeList();
	}

	static void start(const char* program)
	{
		std::vector<std::string> picked;
		auto one = std::make_unique<One>(One{ { nullptr, context_free }, {}, {}, 1 });
		sdl::ios::listTake(picked, one->title);
		leave();
		closeList();

		picked.insert(picked.begin(), program);
		std::vector<char*> ptrs;
		ptrs.reserve(picked.size());
		for (auto& arg : picked)
			ptrs.push_back(arg.data());
		std::string error;
		bool runs = false;
		int rc = -1;
		uint32_t session = sdl::events::seen;
		one->client = sdl_client_make(error);
		if (one->client)
		{
			session = one->sdl()->session();
			const sdl::events::Of of(session);
			sdl::ios::sessionStarts(session);
			rc = sdl_client_open(one->client, ptrs, nullptr, error, runs);
		}
		/* the command line held the password */
		for (auto& arg : picked)
			std::fill(arg.begin(), arg.end(), '\0');
		if (runs)
		{
			s_seen = one.get();
			s_all.push_back(std::move(one));
			return;
		}
		/* it never ran: no way back without a word */
		if (error.empty())
			error = "the session could not start (" + std::to_string(rc) + ")";
		noteMore(sdl::ios::endedNote(session, one->title, error));
		one->client.reset();
		sdl::ios::sessionEnded(session);
	}

	static void close(One& one)
	{
		auto* sdl = one.sdl();
		const auto session = sdl->session();
		const bool seen = &one == s_seen;
		std::string error;
		{
			const sdl::events::Of of(session);
			const int rc = sdl_client_close(sdl, nullptr, one.rc, error);
			if ((rc < 0) && error.empty())
				error = "the session could not go on (" + std::to_string(rc) + ")";
			if (seen)
				s_seen = nullptr;
			one.client.reset();
		}
		auto line = error.empty() ? std::string() : sdl::ios::endedNote(session, one.title, error);
		const auto files = sdl::ios::filesLost();
		if (!line.empty() && !files.empty())
			line += "\n";
		line += files;
		sdl::ios::sessionEnded(session);
		if (s_working == &one)
			s_working = nullptr;
		s_all.erase(std::find_if(s_all.begin(), s_all.end(),
		                         [&](const auto& have) { return have.get() == &one; }));
		/* the user works in another one: a line there, the whole in the list */
		if (!line.empty() && s_seen && !s_list)
		{
			const sdl::events::Of of(s_seen->sdl()->session());
			s_seen->sdl()->topBarNote(line);
		}
		noteMore(line);
	}

	static void closeEnded()
	{
		bool ended = false;
		while (auto* one =
		           find([](const One& have) { return (have.rc < 0) || have.sdl()->shallAbort(); }))
		{
			close(*one);
			ended = true;
		}
		if (s_seen && s_seen->sdl()->leaving())
		{
			s_seen->leaving = true;
			leave();
		}
		if (!s_all.empty() && !s_seen && (ended || !s_list))
			openList();
		else if (ended && s_list)
			openList();
	}

	static void takeChoices(const char* program)
	{
		using What = sdl::ios::ListChoice::What;
		for (auto choice = sdl::ios::listChoice(); choice.what != What::None;
		     choice = sdl::ios::listChoice())
		{
			auto* one = find([&](const One& have)
			                 { return !have.leaving && (have.title == choice.title); });
			switch (choice.what)
			{
				case What::Open:
					if (!s_list)
						openList();
					break;
				case What::Back:
					if (s_seen)
						go(*s_seen);
					break;
				case What::Go:
					if (one)
						go(*one);
					break;
				case What::End:
					if (one)
					{
						/* the same computer can be connected again at once */
						one->leaving = true;
						if (one == s_seen)
							leave();
						std::ignore = one->sdl()->abortConnect();
						openList();
					}
					break;
				case What::Connect:
					start(program);
					if (!s_seen && !s_all.empty())
						openList();
					break;
				default:
					break;
			}
		}
	}

	[[nodiscard]] static int run(const char* program)
	{
		for (;;)
		{
			if (s_all.empty())
			{
				s_list = false;
				if (!sdl::ios::shell(std::exchange(s_note, {})))
					return -1;
				start(program);
				continue;
			}

			s_working = s_seen ? s_seen : s_all.front().get();
			try
			{
				auto* sdl = s_working->sdl();
				if (waitForEvent(sdl, std::chrono::milliseconds(250)))
					handleNextEvent(sdl);
				if (const auto failed = std::move(s_failed))
					throw ErrorMsg(*failed);
			}
			catch (const ErrorMsg& msg)
			{
				WLog_ERR(CLIENT_TAG("SDL"), "[exception] %s", msg.what());
				if (s_working)
					s_working->rc = std::min(msg.rc(), -1);
			}
			closeEnded();
			takeChoices(program);
		}
	}
} // namespace sdl::sessions

static SdlContext* sdl_session_for(SdlContext* sdl, const SDL_Event& event)
{
	using namespace sdl::sessions;
	/* a session of a command line is alone */
	if (s_all.empty())
		return sdl;
	const auto from = sdl::events::ownerOf(event);
	auto* owner = find([from](const One& one) { return one.sdl()->session() == from; });
	const auto seen = s_seen ? s_seen->sdl()->session() : sdl::events::seen;
	switch (sdl::events::route(event, owner != nullptr, seen, s_list))
	{
		case sdl::events::To::Seen:
			s_working = s_seen;
			break;
		case sdl::events::To::Owner:
			s_working = owner;
			break;
		case sdl::events::To::Later:
			owner->later.push_back(event);
			return nullptr;
		default:
			return nullptr;
	}
	return s_working->sdl();
}
#endif

int main(int argc, char* argv[])
{
#if defined(_WIN32)
	sdl::win32::release_transient_console();
#endif

#if !defined(__EMSCRIPTEN__)
	/* /control: no session now, a door that takes commands (the web client has no door: no pipe,
	 * no socket, so sdl_control.cpp is not built there) */
	std::vector<std::string> rest;
	const auto door = sdl::control::findDoor(argc, argv, rest);
	if (door.on)
	{
		/* as a normal start does: `ps` shows stars, not the password (the door keeps a copy) */
		for (int x = 1; x < argc; x++)
			sdl::control::maskCredentials(argv[x]);
		return sdl::control::run(
		    argv[0], door, rest,
		    [](std::vector<std::string>& args, sdl::control::Session& session, std::string& why)
		    {
			    std::vector<char*> ptrs;
			    ptrs.reserve(args.size());
			    for (auto& arg : args)
				    ptrs.push_back(arg.data());
			    return sdl_client_main(ptrs, &session, why);
		    });
	}
#endif

#if defined(SDL_PLATFORM_IOS)
	/* an iPhone or iPad app starts with no arguments: its list of computers picks the sessions */
	if (argc == 1)
		return sdl::sessions::run(argv[0]);
#endif

	std::string rdp_file;
	std::vector<char*> args;
	args.reserve(WINPR_ASSERTING_INT_CAST(size_t, argc));
	for (auto x = 0; x < argc; x++)
		args.push_back(argv[x]);

	if (argc == 1)
	{
		rdp_file = getRdpFile();
		if (!rdp_file.empty())
		{
			args.push_back(rdp_file.data());
		}
	}

	std::string error;
	return sdl_client_main(args, nullptr, error);
}
