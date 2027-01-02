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

#include <algorithm>
#include <array>
#include <cmath>
#include <cfloat>
#include <tuple>

#include "sdl_context.hpp"
#include "sdl_events_of.hpp"
#include "sdl_pointer_place.hpp"
#if defined(SDL_PLATFORM_IOS)
#include "sdl_ios.hpp"
#include "sdl_shell_model.hpp"
#endif
#include "sdl_quic_notice.hpp"
#include "sdl_config.hpp"
#include "sdl_channels.hpp"
#include "sdl_monitor.hpp"
#include "sdl_display_offsets.hpp"
#include "sdl_monitor_refresh.hpp"
#include "sdl_pointer.hpp"
#include "sdl_touch.hpp"
#include "sdl_prefs.hpp"
#include "sdl_not_asked.hpp"
#include "sdl_refused_login.hpp"
#include "sdl_session_end.hpp"
#include "sdl_stall.hpp"
#include "sdl_control.hpp"
#if defined(__EMSCRIPTEN__)
#include "sdl_web_devices.hpp"
#endif

#include <sdl_common_utils.hpp>
#include <scoped_guard.hpp>

#include "dialogs/sdl_dialogs.hpp"
#include "sdl_render_service.hpp"

#include <freerdp/client/aad_helper.h>
#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/certificate_data.h>
#include <freerdp/crypto/certificate_store.h>
#include <freerdp/client/geometry.h>
#include <freerdp/gdi/gdi.h>
#include <freerdp/channels/astats.h>
#include <freerdp/channels/rdpecam.h>
#include <freerdp/channels/urbdrc.h>
#include <freerdp/scancode.h>
#include <freerdp/client/cmdline.h>
#include <freerdp/client/monitor.h>
#include <freerdp/timer.h>

static_assert(sdl::session_end::STRICT_EXIT == sdl::error::CONNECT_GFX_CODEC_STRICT,
              "the strict exit code of sdl_session_end.hpp is sdl_utils.hpp's");

static constexpr auto sdl_allow_screensaver = "sdl-allow-screensaver";
static constexpr auto sdl_connection_dialog = "sdl-connection-dialog";
static constexpr auto sdl_info = "sdl-info";
static constexpr auto sdl_hidpi = "sdl-hidpi";
static constexpr auto sdl_view = "sdl-view";
static constexpr auto sdl_codec_keep = "sdl-codec-keep";
static constexpr auto sdl_astats = "sdl-astats";
static constexpr auto sdl_topbar = "sdl-topbar";
static constexpr auto server_screens = "server-screens";
static constexpr auto sdl_screen = "sdl-screen";
static constexpr auto sdl_finger = "sdl-finger";
#if !defined(__EMSCRIPTEN__)
static constexpr auto sdl_stats_ipc = "sdl-stats-ipc";
static constexpr auto sdl_control = "control";
#endif

#if defined(SDL_PLATFORM_IOS)
/* the certificate's SHA-256 as the list shows a pin: 64 lowercase hex digits */
static std::string sha256Of(const char* fingerprint, DWORD flags)
{
	if (!fingerprint)
		return {};
	std::string text = fingerprint;
	if ((flags & VERIFY_CERT_FLAG_FP_IS_PEM) != 0)
	{
		std::unique_ptr<rdpCertificate, decltype(&freerdp_certificate_free)> cert(
		    freerdp_certificate_new_from_pem(fingerprint), freerdp_certificate_free);
		if (!cert)
			return {};
		char* fp = freerdp_certificate_get_fingerprint_by_hash_ex(cert.get(), "sha256", FALSE);
		text = fp ? fp : "";
		free(fp);
	}
	std::string pin;
	if (!sdl::shell::normalPin(text, pin))
		return text;
	return pin;
}

/* a certificate no rule lets in: a pinned server showing another one (its kept certificate was
 * dropped in preConnect, so FreeRDP asks here) is refused; a server seen for the first time is
 * the user's to decide. Nobody else answers: the list gives no /cert rule without a pin. */
static DWORD ios_verify_certificate(freerdp* instance, const char* host, UINT16 port,
                                    WINPR_ATTR_UNUSED const char* common_name,
                                    WINPR_ATTR_UNUSED const char* subject,
                                    WINPR_ATTR_UNUSED const char* issuer, const char* fingerprint,
                                    DWORD flags)
{
	WINPR_ASSERT(instance);
	auto sdl = get_context(instance->context);
	const auto sha = sha256Of(fingerprint, flags);
	const char* pins = freerdp_settings_get_string(instance->context->settings,
	                                               FreeRDP_CertificateAcceptedFingerprints);
	const bool pinned = pins && (strnlen(pins, 2) > 0);
	if (pinned)
	{
		WLog_Print(sdl->getWLog(), WLOG_ERROR,
		           "the certificate of %s:%" PRIu16
		           " (SHA-256 %s) is not the pinned one: refused, no one is asked",
		           host ? host : "?", port, sha.c_str());
		sdl->refuseCertificate(
		    sdl::shell::certNotPinned(sha, sdl::shell::langOf(sdl::ios::language())));
		return 0;
	}
	/* nothing to compare: nothing to ask */
	if (!host || sha.empty())
		return 0;
	/* 1: trusted and kept (known_hosts2; over QUIC once the user is logged on) */
	return sdl->askCertificate(std::string(host) + ":" + std::to_string(port), sha) ? 1 : 0;
}

static DWORD ios_refuse_changed_certificate(
    freerdp* instance, const char* host, UINT16 port, WINPR_ATTR_UNUSED const char* common_name,
    WINPR_ATTR_UNUSED const char* subject, WINPR_ATTR_UNUSED const char* issuer,
    const char* fingerprint, WINPR_ATTR_UNUSED const char* old_subject,
    WINPR_ATTR_UNUSED const char* old_issuer, const char* old_fingerprint, DWORD flags)
{
	WINPR_ASSERT(instance);
	auto sdl = get_context(instance->context);
	const auto now = sha256Of(fingerprint, flags);
	const auto was = sha256Of(old_fingerprint, flags);
	WLog_Print(sdl->getWLog(), WLOG_ERROR,
	           "the certificate of %s:%" PRIu16
	           " changed (SHA-256 then %s, now %s): refused, no one is asked",
	           host ? host : "?", port, was.c_str(), now.c_str());
	sdl->refuseCertificate(
	    sdl::shell::certChanged(was, now, sdl::shell::langOf(sdl::ios::language())));
	return 0;
}
#endif

static const char* topBarHelp()
{
	if (sdl::panel::replacesTopBar)
		return "The round button at the edge of the session window. It opens a panel over the "
		       "picture: full screen, Ctrl+Alt+Del, disconnect (asked once), the server's screens "
		       "to pick, fit or actual size, how the connection runs, sound and microphone on or "
		       "off, USB and camera; Ctrl+Alt+0 "
		       "(the left Alt; on a Mac Ctrl+Option+0) opens it too. The button can be dragged "
		       "along both side edges. "
		       "on: the button. off: it is hidden, the key works. pin: it never fades. left or "
		       "right: the edge, e.g. pin,left.";
	return "The bar at the top of the session window: the server's screens to pick, fit or 1:1, "
	       "the codec pair in use (a click shows both ends' abilities), full screen, USB and "
	       "camera, Ctrl+Alt+Del and disconnect (asked once). Entering or leaving full screen "
	       "(Alt+Shift+Enter, the bar's own item, the window manager) shows it. Hidden, nothing of "
	       "it is drawn. on (default): hidden, and once shown it hides 3 s after the pointer left "
	       "it; its Pin keeps it shown. pin: shown and pinned from the start. off: no bar. left or "
	       "right puts the bar against that edge, e.g. pin,right; the top centre is the "
	       "default";
}

static uint32_t nextSession()
{
	static std::atomic<uint32_t> last = sdl::events::seen;
	return ++last;
}

SdlContext::SdlContext(rdpContext* context)
    : _context(context), _session(nextSession()), _log(WLog_Get(CLIENT_TAG("SDL"))),
      _cursor(nullptr, sdl_Pointer_FreeCopy), _rdpThreadRunning(false),
      _primary(nullptr, SDL_DestroySurface), _disp(this), _input(this), _clip(this), _devices(this),
      _rail(this), _dialog(_log)
{
#if defined(SDL_PLATFORM_IOS)
	/* no dialog window on an iPhone or iPad: its words show in the session's note */
	_dialog.setSink([this](SdlConnectionDialogWrapper::MsgType, const std::string& msg)
	                { topBarNote(msg); });
#endif
	WINPR_ASSERT(context);
	/* a phone or a tablet: the bar's Screens is its own view, also without /sdl-screen */
	if (sdl::hidpi::onMobile)
		_screenPick.enable(0);
	setMetadata();

	auto instance = _context->instance;
	WINPR_ASSERT(instance);

	instance->PreConnect = preConnect;
	instance->LoadChannels = loadChannels;
	instance->PostConnect = postConnect;
	instance->PostDisconnect = postDisconnect;
	instance->PostFinalDisconnect = postFinalDisconnect;
	instance->AuthenticateEx = sdl_authenticate_ex;
#if defined(SDL_PLATFORM_IOS)
	/* SDL's dialogs cannot open on an iPhone or iPad: a native page asks about a new server, a
	 * changed certificate is refused, with why */
	instance->VerifyCertificateEx = ios_verify_certificate;
	instance->VerifyChangedCertificateEx = ios_refuse_changed_certificate;
#else
	instance->VerifyCertificateEx = sdl_verify_certificate_ex;
	instance->VerifyChangedCertificateEx = sdl_verify_changed_certificate_ex;
#endif
	instance->LogonErrorInfo = sdl_logon_error_info;
	instance->PresentGatewayMessage = sdl_present_gateway_message;
	instance->ChooseSmartcard = sdl_choose_smartcard;
	instance->RetryDialog = sdl_retry_dialog;
	instance->GetAccessToken = client_failsafe_get_access_token;

	/* TODO: Client display set up */

	_args.push_back({ sdl_allow_screensaver, COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueFalse,
	                  nullptr, -1, nullptr,
	                  "Allow local screensaver to activate (default: on for RemoteApp)" });
	/* BoolValueTrue does not compile in C++, any non null default means on */
	_args.push_back({ sdl_connection_dialog, COMMAND_LINE_VALUE_BOOL, nullptr, "on", nullptr, -1,
	                  nullptr, "the connection dialog with progress and errors" });
	_args.push_back({ sdl_info, COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueFalse, nullptr, -1,
	                  nullptr,
	                  "the stats and info overlay from the start (its hotkey SDL_Info, default "
	                  "<modifier>+I, shows and hides it)" });
#if !defined(__EMSCRIPTEN__)
	_args.push_back({ sdl_stats_ipc, COMMAND_LINE_VALUE_OPTIONAL, "<path>", nullptr, nullptr, -1,
	                  nullptr,
	                  "Send the overlay's numbers once a second as one line of JSON to a local "
	                  "socket that only this user can read, on Windows a named pipe (default: "
	                  "sdl-freerdp-<pid>.stats.sock in XDG_RUNTIME_DIR or TMPDIR, on Windows "
	                  "\\\\.\\pipe\\sdl-freerdp-<pid>.stats; logged at start), whether the "
	                  "overlay shows or not" });
	/* main() takes it before the command line is read: here for /help only */
	_args.push_back({ sdl_control, COMMAND_LINE_VALUE_OPTIONAL, "<path>|stdio", nullptr, nullptr,
	                  -1, nullptr,
	                  "Start no session: wait for commands, one JSON line each, from a program of "
	                  "this user (codecs, state, stats, connect <arguments>, disconnect, quit), on "
	                  "a local socket (default: sdl-freerdp-<pid>.control.sock beside the "
	                  "/sdl-stats-ipc socket; on Windows the pipe "
	                  "\\\\.\\pipe\\sdl-freerdp-<pid>.control) or on stdin and stdout "
	                  "(stdio: the log then goes to stderr). A connect runs without a window or a "
	                  "dialog; its arguments are those of a normal start, after the other "
	                  "arguments given here" });
#endif

	_args.push_back(
	    { sdl_hidpi, COMMAND_LINE_VALUE_REQUIRED,
	      "points|pixels|scale:<N>[,<id>:points|pixels|scale:<N>...]", "points", nullptr, -1,
	      nullptr,
	      "How a window on a display with more pixels than points (a Retina Mac, a 2x "
	      "Wayland output) asks the server for its session. points (default): the window's "
	      "size in points at the display's own scale, which the system scales up (a quarter "
	      "of the pixels at 2x). pixels: every pixel, at the scale times the density (the "
	      "behaviour before this option). scale:<N> (50 to 400): the points times N/100 at "
	      "scale 100, which the client draws scaled to fit the window (e.g. scale:150). "
	      "<id>:<setting> gives the display of that /list:monitor id a setting of its own, "
	      "e.g. points,2:scale:150. A window keeps the setting of the display it was created "
	      "on when it moves. Where a window has one pixel per point (Windows, X11), points "
	      "and pixels are the same." });

	_args.push_back(
	    { sdl_codec_keep, COMMAND_LINE_VALUE_REQUIRED, "<file>", nullptr, nullptr, -1, nullptr,
	      "For a program that keeps connections and started this client from a saved one: the "
	      "round button's panel then has a button that keeps the codec, colour and depth chosen "
	      "in the session. The log says \"codec keep <number>: <codec> <420|444|0> <8|10|0>\" "
	      "(Automatic, 0: left open; -: not touched, stays as it is); the program saves it and "
	      "writes \"<number> kept\" or \"<number> failed\" "
	      "into <file>" });

	_args.push_back(
	    { sdl_view, COMMAND_LINE_VALUE_REQUIRED, "fit|actual", "fit", nullptr, -1, nullptr,
	      "How a session that is not the size the window asked for is shown: a server that "
	      "keeps its own size (a Windows or Mac shadow server: all its screens side by side), "
	      "or one without /dynamic-resolution. fit (default): the whole session, scaled with "
	      "its aspect kept, bars beside it. actual: 1:1, a session larger than the window "
	      "moves with the pointer (the pointer at an edge shows that edge of the session). "
	      "The hotkey SDL_View (default <modifier>+V) switches between the two. /smart-sizing "
	      "stretches the session instead; /multimon and RemoteApp are not changed." });

	_args.push_back(
	    { sdl_screen, COMMAND_LINE_VALUE_REQUIRED, "all|<n>", nullptr, nullptr, -1, nullptr,
	      "Show all of the server's screens, or only screen <n> (numbered from 1 as the overlay's "
	      "\"Server screens\" lists them), fitted to the window. Only here: the server is asked "
	      "for nothing and other clients keep their picture, unlike /server-screens. With it the "
	      "top bar's Screens picks the same way. A FreeRDP server only (the statistics channel, "
	      "/sdl-astats)." });

	_args.push_back(
	    { sdl_finger, COMMAND_LINE_VALUE_REQUIRED, "touch|pointer", "touch", nullptr, -1, nullptr,
	      "What one finger on a touch screen does. touch (default): it clicks where it taps. "
	      "pointer: it slides the pointer like a laptop's touchpad; a tap clicks where the "
	      "pointer is, a tap and a touch right after it that slides is a drag." });

	_args.push_back(
	    { sdl_astats, COMMAND_LINE_VALUE_BOOL, nullptr, "on", nullptr, -1, nullptr,
	      "the server's statistics channel (as /astats), over which a FreeRDP server tells "
	      "what it can encode, the encoder in use, its screens and its frame times, and takes "
	      "/server-screens; other servers ignore it" });

	_args.push_back(
	    { server_screens, COMMAND_LINE_VALUE_REQUIRED, "<n>[,<n>...][,windows]", nullptr, nullptr,
	      -1, nullptr,
	      "Show only these of the server's screens, numbered from 1 as the overlay's \"Server "
	      "screens\" lists them, e.g. 2 or 1,3; the server changes its picture without a "
	      "reconnect. A FreeRDP server only (the statistics channel, /sdl-astats); the "
	      "server's /monitors stays the limit. The overlay and the log say what the server "
	      "answered. windows: a window for each screen (1,3,windows; windows alone: each screen "
	      "the server shares); with /multimon each goes full screen on a client screen of its "
	      "own when there are enough." });

	_args.push_back({ sdl_topbar, COMMAND_LINE_VALUE_OPTIONAL, "[on|off|pin][,left|right]", nullptr,
	                  nullptr, -1, nullptr, topBarHelp() });

	/* Push a null element used as abort when iterating the array */
	_args.push_back({ nullptr, 0, nullptr, nullptr, nullptr, -1, nullptr, nullptr });

	const WINDOW_INFO_SOURCE source = { this, windowInfoGet, windowInfoSessionType };
	_context->windowInfoService = freerdp_client_window_info_service_new(&source);
	if (!_context->windowInfoService)
		WLog_Print(_log, WLOG_WARN, "no window info service: channels won't know our windows");
	_context->bitmapRenderService = sdl_render_service_new(this);
	if (!_context->bitmapRenderService)
		WLog_Print(_log, WLOG_WARN, "no bitmap render service: no redirected video");
}

/* Read by the microphone (channels/audin/client/sdl/audin_sdl.c) */
static constexpr const char* appBackgroundProperty = "FreeRDP.SDL.app.background";

SdlContext::~SdlContext()
{
	if (_lostTimer != 0)
		SDL_RemoveTimer(_lostTimer);
	if (_displayWatch)
		SDL_RemoveEventWatch(keepFullscreenDisplay, this);
	if (_backgroundWatch)
		SDL_RemoveEventWatch(appInBackground, this);
#if defined(SDL_PLATFORM_IOS)
	if (!_parked)
		sdl::ios::floatEnd();
#endif
	/* the channels, freed after us, may still hold the services */
	if (_context->windowInfoService)
	{
		freerdp_client_window_info_service_detach(_context->windowInfoService);
		_context->windowInfoService->Release();
		_context->windowInfoService = nullptr;
	}
	if (_context->bitmapRenderService)
	{
		sdl_render_service_detach(_context->bitmapRenderService);
		_context->bitmapRenderService->Release();
		_context->bitmapRenderService = nullptr;
	}
	/* renderers the channels didn't remove */
	std::scoped_lock lock(_rendererLock);
	for (auto& kv : _renderers)
	{
		if (kv.second.callback)
			kv.second.callback->Release();
	}
	_renderers.clear();
}

std::optional<bool> SdlContext::allowScreenSaver() const
{
	return _allowScreenSaver;
}

void SdlContext::setHasCursor(bool val)
{
	this->_cursor_visible = val;
}

bool SdlContext::hasCursor() const
{
	return _cursor_visible;
}

void SdlContext::setMetadata()
{
	auto wmclass = freerdp_settings_get_string(_context->settings, FreeRDP_WmClass);
	if (!wmclass || (strlen(wmclass) == 0))
		wmclass = SDL_CLIENT_UUID;

	SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING, wmclass);
#if !defined(__APPLE__)
	/* On macOS SDL names the application menu (About, Hide, Quit) after this. Leave it unset
	 * so SDL takes CFBundleName from the bundle's Info.plist, the name the user sees in the
	 * Dock and Finder. */
	SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING, SDL_CLIENT_NAME);
#endif
	SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_VERSION_STRING, SDL_CLIENT_VERSION);
	SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_CREATOR_STRING, SDL_CLIENT_VENDOR);
	SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_COPYRIGHT_STRING, SDL_CLIENT_COPYRIGHT);
	SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_URL_STRING, SDL_CLIENT_URL);
	SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_TYPE_STRING, SDL_CLIENT_TYPE);
}

int SdlContext::start()
{
	_thread = std::thread(rdpThreadRun, this);
	return 0;
}

int SdlContext::join()
{
	/* We do not want to use freerdp_abort_connect_context here.
	 * It would change the exit code and we do not want that. */
	_joining = true;
	HANDLE event = freerdp_abort_event(context());
	if (!SetEvent(event))
		return -1;

	_thread.join();
	return 0;
}

void SdlContext::decideGpuVideo()
{
	_gpuVideo.decide();
}

void SdlContext::drainGpuVideo()
{
	if (_gpuVideo.mode() == SdlGpuVideo::Mode::Off)
		return;
	/* the first window's renderer: one GL context (on: one window only, prepare()) */
	auto it = _windows.begin();
	if (it != _windows.end())
		_gpuVideo.drain(it->second.renderer());
}

void SdlContext::cleanup()
{
	std::unique_lock lock(_critical);
	{
		auto it = _windows.begin();
		_gpuVideo.shutdown((it != _windows.end()) ? it->second.renderer() : nullptr);
	}
	_lostUsable = false;
	/* a stop ends the event loop before it could take an open box away. Before its parent window */
	_certBox.destroy();
	_windows.clear();
	_dialog.destroy();
	_primary.reset();
}

bool SdlContext::shallAbort(bool ignoreDialogs)
{
	std::unique_lock lock(_critical, std::defer_lock);
	{
		const sdl::stall::Step step("waiting for the session's lock");
		lock.lock();
	}
	if (freerdp_shall_disconnect_context(context()) && (!_lostReturning || lostLeaving()))
	{
		if (ignoreDialogs)
			return true;
		if (_rdpThreadRunning)
			return false;
		return !getDialog().isRunning();
	}
	return false;
}

/* the server's measurements, on the session's thread */
BOOL SdlContext::networkCharacteristics(rdpAutoDetect* autodetect,
                                        WINPR_ATTR_UNUSED RDP_TRANSPORT_TYPE transport,
                                        WINPR_ATTR_UNUSED UINT16 sequenceNumber,
                                        const rdpNetworkCharacteristicsResult* result)
{
	WINPR_ASSERT(autodetect);
	WINPR_ASSERT(result);

	auto sdl = get_context(autodetect->context);
	if (const auto ms =
	        sdl->_slowLink.report(result->averageRTT, autodetect->netCharBaseRTT, SDL_GetTicks()))
	{
		const sdl::events::Of of(sdl->_session);
		std::ignore = sdl_push_user_event(SDL_EVENT_USER_SLOW_LINK, static_cast<int>(*ms));
	}
	return TRUE;
}

/* Called before a connection is established.
 * Set all configuration options to support and load channels here. */
BOOL SdlContext::loadChannels(freerdp* instance)
{
	WINPR_ASSERT(instance);
#if defined(__EMSCRIPTEN__)
	return sdl_web_devices_load(instance) ? TRUE : FALSE;
#else
	return get_context(instance->context)->_devices.load(instance) ? TRUE : FALSE;
#endif
}

BOOL SdlContext::preConnect(freerdp* instance)
{
	WINPR_ASSERT(instance);
	WINPR_ASSERT(instance->context);

	auto sdl = get_context(instance->context);

	auto settings = instance->context->settings;
	WINPR_ASSERT(settings);

	/* an automatic reconnect does not come through here: what was said stays said */
	sdl->_slowLink.reset();
	if (auto autodetect = instance->context->autodetect)
		autodetect->NetworkCharacteristicsResult = networkCharacteristics;

	if (!freerdp_settings_set_bool(settings, FreeRDP_CertificateCallbackPreferPEM, TRUE))
		return FALSE;

#if defined(SDL_PLATFORM_IOS)
	/* A pinned server (/cert:fingerprint:...: the list's certificate SHA-256) is let in by its
	 * pin only. FreeRDP takes a certificate it kept before (a first use without the pin) ahead
	 * of the pin (tls.c: a match in the store is accepted, even with deny), so a wrong pin would
	 * pass unseen: that server's kept certificate is dropped first, as the web client leaves it
	 * out of its store. Any other certificate then reaches ios_verify_certificate. */
	{
		const char* pins =
		    freerdp_settings_get_string(settings, FreeRDP_CertificateAcceptedFingerprints);
		const char* host = freerdp_settings_get_server_name(settings);
		const auto port =
		    static_cast<UINT16>(freerdp_settings_get_uint32(settings, FreeRDP_ServerPort));
		if (pins && (strnlen(pins, 2) > 0) && host)
		{
			std::unique_ptr<rdpCertificateStore, decltype(&freerdp_certificate_store_free)> store(
			    freerdp_certificate_store_new(settings), freerdp_certificate_store_free);
			if (store)
			{
				std::unique_ptr<rdpCertificateData, decltype(&freerdp_certificate_data_free)> kept(
				    freerdp_certificate_store_load_data(store.get(), host, port),
				    freerdp_certificate_data_free);
				if (kept)
				{
					if (freerdp_certificate_store_remove_data(store.get(), kept.get()))
						WLog_Print(sdl->getWLog(), WLOG_INFO,
						           "%s:%" PRIu16 " is pinned: the certificate kept for it before "
						           "is dropped, only the pin lets it in",
						           host, port);
					else
					{
						WLog_Print(sdl->getWLog(), WLOG_ERROR,
						           "%s:%" PRIu16 " is pinned, but the certificate kept for it "
						           "could not be dropped: not connecting",
						           host, port);
						return FALSE;
					}
				}
			}
		}
	}
#endif

	/* Optional OS identifier sent to server */
	if (!freerdp_settings_set_uint32(settings, FreeRDP_OsMajorType, OSMAJORTYPE_UNIX))
		return FALSE;
	if (!freerdp_settings_set_uint32(settings, FreeRDP_OsMinorType, OSMINORTYPE_NATIVE_SDL))
		return FALSE;
	/* OrderSupport is initialized at this point.
	 * Only override it if you plan to implement custom order
	 * callbacks or deactivate certain features. */
	/* Register the channel listeners.
	 * They are required to set up / tear down channels if they are loaded. */
	if (PubSub_SubscribeStateChanged(instance->context->pubSub, stateChanged) < 0)
		return FALSE;
	if (PubSub_SubscribeChannelConnected(instance->context->pubSub,
	                                     sdl_OnChannelConnectedEventHandler) < 0)
		return FALSE;
	if (PubSub_SubscribeChannelDisconnected(instance->context->pubSub,
	                                        sdl_OnChannelDisconnectedEventHandler) < 0)
		return FALSE;
	if (PubSub_SubscribeUserNotification(instance->context->pubSub,
	                                     sdl_OnUserNotificationEventHandler) < 0)
		return FALSE;

	/* the server's statistics channel, on by default (/sdl-astats): before LoadChannels */
#if defined(CHANNEL_ASTATS_CLIENT)
	if (sdl->_astats)
	{
		const char* const p[] = { ASTATS_CHANNEL_NAME };
		if (!freerdp_client_add_dynamic_channel(settings, ARRAYSIZE(p), p))
			return FALSE;
	}
#endif
	if (!freerdp_dynamic_channel_collection_find(settings, ASTATS_CHANNEL_NAME) &&
	    sdl->_overlay.wantsServerScreens())
		WLog_Print(sdl->getWLog(), WLOG_WARN,
		           "/%s needs the server's statistics channel (/sdl-astats or /astats): the "
		           "server's screens stay as they are",
		           server_screens);

	if (!freerdp_settings_get_bool(settings, FreeRDP_AuthenticationOnly))
	{
		UINT32 maxWidth = 0;
		UINT32 maxHeight = 0;

		if (!sdl_detect_monitors(sdl, &maxWidth, &maxHeight))
			return FALSE;

		/* The server takes the scale of a single monitor from the core data only, so put the
		 * display scale there too. Otherwise the session starts at 100% and is redone once the
		 * display channel sends the layout.
		 * Only when the session covers whole displays: a window of a fixed /size is sized in
		 * pixels, so at the display's scale everything in it would be twice as big. */
		const auto overrides = freerdp_settings_get_uint64(settings, FreeRDP_MonitorOverrideFlags);
		const bool coversDisplays = freerdp_settings_get_bool(settings, FreeRDP_Fullscreen) ||
		                            freerdp_settings_get_bool(settings, FreeRDP_UseMultimon);
		if (coversDisplays && ((overrides & FREERDP_MONITOR_OVERRIDE_DESKTOP_SCALE) == 0) &&
		    !freerdp_settings_get_bool(settings, FreeRDP_SmartSizing))
		{
			UINT32 scale = 0;
			for (UINT32 x = 0; x < freerdp_settings_get_uint32(settings, FreeRDP_MonitorCount); x++)
			{
				auto monitor = static_cast<const rdpMonitor*>(
				    freerdp_settings_get_pointer_array(settings, FreeRDP_MonitorDefArray, x));
				if (monitor && monitor->is_primary)
					scale = monitor->attributes.desktopScaleFactor;
			}
			if ((scale == 0) && !sdl->monitorIds().empty())
			{
				auto monitor = sdl->getDisplay(sdl->monitorIds().front());
				sdl->applyMonitorScaleOverride(monitor);
				scale = monitor.attributes.desktopScaleFactor;
			}
			if ((scale >= 100) && (scale <= 500))
			{
				if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopScaleFactor, scale))
					return FALSE;
				const auto device = sdl::hidpi::deviceScaleFactor(scale);
				if (((overrides & FREERDP_MONITOR_OVERRIDE_DEVICE_SCALE) == 0) &&
				    !freerdp_settings_set_uint32(settings, FreeRDP_DeviceScaleFactor, device))
					return FALSE;
				WLog_Print(sdl->getWLog(), WLOG_DEBUG,
				           "core data scale %" PRIu32 " device %" PRIu32, scale,
				           freerdp_settings_get_uint32(settings, FreeRDP_DeviceScaleFactor));
			}

			/* With /multimon the server also takes each monitor's own scale from the monitor
			 * attributes ([MS-RDPBCGR] 2.2.1.3.10), unless an override forces one value on all. */
			if ((overrides == 0) &&
			    !freerdp_settings_set_bool(settings, FreeRDP_HasMonitorAttributes, TRUE))
				return FALSE;
		}

		if ((maxWidth != 0) && (maxHeight != 0) &&
		    !freerdp_settings_get_bool(settings, FreeRDP_SmartSizing))
		{
			WLog_Print(sdl->getWLog(), WLOG_INFO, "Update size to %ux%u", maxWidth, maxHeight);
			if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, maxWidth))
				return FALSE;
			if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, maxHeight))
				return FALSE;
		}

		/**
		 * If /f is specified in combination with /smart-sizing:widthxheight then
		 * we run the session in the /smart-sizing dimensions scaled to full screen
		 */

		const uint32_t sw = freerdp_settings_get_uint32(settings, FreeRDP_SmartSizingWidth);
		const uint32_t sh = freerdp_settings_get_uint32(settings, FreeRDP_SmartSizingHeight);
		const BOOL sm = freerdp_settings_get_bool(settings, FreeRDP_SmartSizing);
		if (sm && (sw > 0) && (sh > 0))
		{
			const BOOL mm = freerdp_settings_get_bool(settings, FreeRDP_UseMultimon);
			if (mm)
				WLog_Print(sdl->getWLog(), WLOG_WARN,
				           "/smart-sizing and /multimon are currently not supported, ignoring "
				           "/smart-sizing!");
			else
			{
				sdl->_windowWidth = freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);
				sdl->_windowHeight = freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);

				if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, sw))
					return FALSE;
				if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, sh))
					return FALSE;
			}
		}

		/* the size the core data asks for: a session of another size is fitted (/sdl-view) */
		sdl->noteAskedSize(
		    static_cast<int32_t>(freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth)),
		    static_cast<int32_t>(freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight)));
	}
	else
	{
		/* Check +auth-only has a username and password. */
		if (!freerdp_settings_get_string(settings, FreeRDP_Password))
		{
			WLog_Print(sdl->getWLog(), WLOG_INFO,
			           "auth-only, but no password set. Please provide one.");
			return FALSE;
		}

		if (!freerdp_settings_set_bool(settings, FreeRDP_DeactivateClientDecoding, TRUE))
			return FALSE;

		WLog_Print(sdl->getWLog(), WLOG_INFO, "Authentication only. Don't connect SDL.");
	}

	if (!sdl->getInputChannelContext().initialize())
		return FALSE;

	sdl->_credentialsRead = false;

	/* Settings are consistent at this point, the dialog can be created. */
	auto prefs = SdlPref::instance();
	auto dialog = prefs->get_bool("SDL_ConnectionDialog", true);
	if (sdl->_connectionDialog && prefs->is_commandline_override_allowed())
		dialog = *sdl->_connectionDialog;
	if (dialog && !freerdp_settings_get_bool(settings, FreeRDP_AuthenticationOnly))
	{
		sdl->getDialog().create(instance->context);
		/* Name the server as the session window will (/t), when one was given. Through a
		 * local proxy the server name is only the proxy's address. */
		const char* title = freerdp_settings_get_string(settings, FreeRDP_WindowTitle);
		if (!title || (strlen(title) == 0))
			title = freerdp_settings_get_server_name(settings);
		sdl->getDialog().setTitle("Connecting to '%s'", title);
		sdl->getDialog().showInfo("The connection is being established\n\nPlease wait...");
	}

	/* TODO: Any code your client requires */
	return TRUE;
}

/* Called after a RDP connection was successfully established.
 * Settings might have changed during negotiation of client / server feature
 * support.
 *
 * Set up local framebuffers and paing callbacks.
 * If required, register pointer callbacks to change the local mouse cursor
 * when hovering over the RDP window
 */
BOOL SdlContext::postConnect(freerdp* instance)
{
	WINPR_ASSERT(instance);

	auto context = instance->context;
	WINPR_ASSERT(context);

	auto sdl = get_context(context);
	sdl->setLoginCertDeclined(false);
	sdl->setNotAsked(sdl::not_asked::Question::None);

	// Retry was successful, discard dialog
	sdl->getDialog().show(false);

	if (freerdp_settings_get_bool(context->settings, FreeRDP_AuthenticationOnly))
	{
		/* Check +auth-only has a username and password. */
		if (!freerdp_settings_get_string(context->settings, FreeRDP_Password))
		{
			WLog_Print(sdl->getWLog(), WLOG_INFO,
			           "auth-only, but no password set. Please provide one.");
			return FALSE;
		}

		WLog_Print(sdl->getWLog(), WLOG_INFO, "Authentication only. Don't connect to X.");
		return TRUE;
	}

	if (!sdl->waitForWindowsCreated())
		return FALSE;

	/* asked for QUIC, took TCP: said, never silent */
	if (context->metrics)
	{
		const auto mode = freerdp_settings_get_uint32(context->settings, FreeRDP_TransportMode);
		const std::string notice = sdl_quic_fallback_notice(
		    (mode == FREERDP_TRANSPORT_MODE_AUTO) ||
		        ((mode == FREERDP_TRANSPORT_MODE_UNSET) &&
		         freerdp_settings_get_bool(context->settings, FreeRDP_QuicTransport)),
		    context->metrics->Transport);
		if (!notice.empty())
		{
			WLog_Print(sdl->getWLog(), WLOG_INFO, "%s", notice.c_str());
			sdl->getDialog().setTitle("Connected over TCP");
			sdl->getDialog().showNotice(notice);
		}
	}

	sdl->_sdlPixelFormat = SDL_PIXELFORMAT_BGRA32;
	if (!gdi_init(instance, PIXEL_FORMAT_BGRA32))
		return FALSE;

	if (!sdl->_gpuVideo.attach(instance->context->gdi))
		return FALSE;

	if (!sdl->createPrimary())
		return FALSE;

	if (!sdl_register_pointer(instance->context->graphics))
		return FALSE;

	WINPR_ASSERT(context->update);

	context->update->BeginPaint = beginPaint;
	context->update->EndPaint = endPaint;
	context->update->PlaySound = playSound;
	context->update->DesktopResize = desktopResize;
	context->update->SetKeyboardIndicators = sdlInput::keyboard_set_indicators;
	context->update->SetKeyboardImeStatus = sdlInput::keyboard_set_ime_status;

	if (!sdl->setResizeable(false))
		return FALSE;
	if (!sdl->setFullscreen(freerdp_settings_get_bool(context->settings, FreeRDP_Fullscreen) ||
	                            freerdp_settings_get_bool(context->settings, FreeRDP_UseMultimon),
	                        true))
		return FALSE;
	sdl->setConnected(true);
	/* also after a reconnect: the overlay's rates and totals are this connection's. An overlay
	 * that can't show is no reason to fail the connection. */
	if (!sdl->_overlay.connected())
		WLog_Print(sdl->getWLog(), WLOG_WARN, "the overlay could not start, the session goes on");
	if (sdl->_control)
		sdl->_control->connected();
	return TRUE;
}

/* This function is called whether a session ends by failure or success.
 * Clean up everything allocated by pre_connect and post_connect.
 */
void SdlContext::postDisconnect(freerdp* instance)
{
	if (!instance)
		return;

	if (!instance->context)
		return;

	auto sdl = get_context(instance->context);
	sdl->setConnected(false);

	/* _primary is a surface over gdi->primary_buffer, which gdi_free() frees: drop it first,
	 * under the lock the main thread draws with (drawToWindow), as a desktop resize does.
	 * Without it a draw still queued when the session ends (e.g. a +gfx-codec-strict refusal
	 * right after the first updates) copies from freed memory. */
	std::unique_lock lock(sdl->_critical);
	sdl->_primary.reset();
	gdi_free(instance);
}

void SdlContext::postFinalDisconnect(freerdp* instance)
{
	if (!instance)
		return;

	if (!instance->context)
		return;

	PubSub_UnsubscribeStateChanged(instance->context->pubSub, stateChanged);
	PubSub_UnsubscribeChannelConnected(instance->context->pubSub,
	                                   sdl_OnChannelConnectedEventHandler);
	PubSub_UnsubscribeChannelDisconnected(instance->context->pubSub,
	                                      sdl_OnChannelDisconnectedEventHandler);
	PubSub_UnsubscribeUserNotification(instance->context->pubSub,
	                                   sdl_OnUserNotificationEventHandler);
}

/* Create a SDL surface from the GDI buffer */
bool SdlContext::createPrimary()
{
	auto gdi = context()->gdi;
	WINPR_ASSERT(gdi);

	_primary = SDLSurfacePtr(
	    SDL_CreateSurfaceFrom(static_cast<int>(gdi->width), static_cast<int>(gdi->height),
	                          pixelFormat(), gdi->primary_buffer, static_cast<int>(gdi->stride)),
	    SDL_DestroySurface);
	if (!_primary)
		return false;

	SDL_SetSurfaceBlendMode(_primary.get(), SDL_BLENDMODE_NONE);
	SDL_Rect surfaceRect = { 0, 0, gdi->width, gdi->height };
	SDL_FillSurfaceRect(_primary.get(), &surfaceRect,
	                    SDL_MapSurfaceRGBA(_primary.get(), 0, 0, 0, 0xff));

	return true;
}

bool SdlContext::createWindows()
{
	auto settings = context()->settings;
	const auto& title = windowTitle();

	ScopeGuard guard1([&]() { _windowsCreatedEvent.set(); });

	_windowsWanted = true;
	/* the user is in another session, which has the phone's one window: show() makes it */
	if (_parked)
		return true;

	UINT32 windowCount = freerdp_settings_get_uint32(settings, FreeRDP_MonitorCount);

	/* The monitor definitions are sorted (primary first), so they need not be in the same
	 * order as the monitor IDs. Match them by display, fall back to the index. */
	auto monitorFor = [&](UINT32 index, int64_t id)
	{
		for (UINT32 y = 0; y < windowCount; y++)
		{
			auto cur = static_cast<rdpMonitor*>(
			    freerdp_settings_get_pointer_array_writable(settings, FreeRDP_MonitorDefArray, y));
			if (cur && (static_cast<int64_t>(cur->orig_screen) == id))
				return cur;
		}
		return static_cast<rdpMonitor*>(
		    freerdp_settings_get_pointer_array_writable(settings, FreeRDP_MonitorDefArray, index));
	};

	Sint32 originX = 0;
	Sint32 originY = 0;
	for (UINT32 x = 0; x < windowCount; x++)
	{
		auto id = monitorId(x);
		if (id < 0)
			return false;

		auto monitor = monitorFor(x, id);

		originX = std::min<Sint32>(monitor->x, originX);
		originY = std::min<Sint32>(monitor->y, originY);
	}

	for (UINT32 x = 0; x < windowCount; x++)
	{
		auto id = monitorId(x);
		if (id < 0)
			return false;

		auto monitor = monitorFor(x, id);

		Uint32 w = WINPR_ASSERTING_INT_CAST(Uint32, monitor->width);
		Uint32 h = WINPR_ASSERTING_INT_CAST(Uint32, monitor->height);
		if (!(freerdp_settings_get_bool(settings, FreeRDP_UseMultimon) ||
		      freerdp_settings_get_bool(settings, FreeRDP_Fullscreen)))
		{
			if (_windowWidth > 0)
				w = _windowWidth;
			else
				w = freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);

			if (_windowHeight > 0)
				h = _windowHeight;
			else
				h = freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);
		}

		Uint32 flags = SDL_WINDOW_HIGH_PIXEL_DENSITY;

		if (freerdp_settings_get_bool(settings, FreeRDP_Fullscreen) &&
		    !freerdp_settings_get_bool(settings, FreeRDP_UseMultimon))
		{
			flags |= SDL_WINDOW_FULLSCREEN;
		}

		if (freerdp_settings_get_bool(settings, FreeRDP_UseMultimon))
		{
			flags |= SDL_WINDOW_BORDERLESS;
		}

		if (!freerdp_settings_get_bool(settings, FreeRDP_Decorations))
			flags |= SDL_WINDOW_BORDERLESS;

		/* RemoteApp: the desktop only shows when needed (drawToWindows). */
		if (freerdp_settings_get_bool(settings, FreeRDP_RemoteApplicationMode))
			flags |= SDL_WINDOW_HIDDEN;

		/* /control: never shown, never full screen */
		if (headless())
		{
			flags |= SDL_WINDOW_HIDDEN;
			flags &= ~static_cast<Uint32>(SDL_WINDOW_FULLSCREEN);
		}

		auto did = WINPR_ASSERTING_INT_CAST(SDL_DisplayID, id);
		auto window = SdlWindow::create(did, title, flags, w, h);

		if (freerdp_settings_get_bool(settings, FreeRDP_UseMultimon))
		{
			/* the windows are one desktop: SDL drops the click that moves the focus to another
			 * window, so the first one on each monitor, the bar's too, would do nothing */
			if (!SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1"))
				WLog_Print(getWLog(), WLOG_WARN,
				           "SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH) failed: %s",
				           SDL_GetError());
			window.setOffsetX(originX - monitor->x);
			window.setOffsetY(originY - monitor->y);
			/* the part of the session the window shows: what scale:N draws it from, not the
			 * size the window had before it was placed on its display */
			window.setMonitor(*monitor);
		}

		_windows.insert({ window.id(), std::move(window) });
	}

	/* the bar starts on the first window; it moves to the one the pointer enters */
	if (sdl::panel::replacesTopBar)
	{
		if (!_rail.enabled() && !_windows.empty())
		{
#if defined(SDL_PLATFORM_IOS)
			_barLang = sdl::shell::langOf(sdl::ios::language());
#endif
			panelCreate();
			if (sdl::panel::showsLost)
				lostCreate();
		}
	}
	else if ((_topBarMode != TopBarMode::Off) && !_rail.enabled() && !_windows.empty())
	{
		if (!_topBar)
#if defined(SDL_PLATFORM_IOS)
			_barLang = sdl::shell::langOf(sdl::ios::language());
#endif
		_topBar =
		    std::make_unique<sdl::topbar::TopBar>(_topBarMode == TopBarMode::Pinned, _topBarPlace);
		topBarAttach(_windows.begin()->first);
		topBarSpread();
	}

	/* /multimon on Wayland: a window stays fullscreen on its own display (keepFullscreenDisplay) */
	if (freerdp_settings_get_bool(settings, FreeRDP_UseMultimon) && sdl::utils::isWaylandDriver() &&
	    !_displayWatch)
		_displayWatch = SDL_AddEventWatch(keepFullscreenDisplay, this);

	if (sdl::hidpi::onMobile && !_backgroundWatch)
	{
		/* a session starts in front, whatever the last one left */
		std::ignore =
		    SDL_SetBooleanProperty(SDL_GetGlobalProperties(), appBackgroundProperty, false);
		_backgroundWatch = SDL_AddEventWatch(appInBackground, this);
	}

#if defined(SDL_PLATFORM_IOS)
	if (!_windows.empty())
	{
		sdl::ios::floatReady(_windows.begin()->second.window());
		sdl::ios::watchSwipe(_windows.begin()->second.window());
	}
#endif

	/* the core data asked for these monitors; a Display Control layout replaces them */
	if (_sentLayout.empty())
	{
		std::vector<sdl_server_layout::Rect> sent;
		for (UINT32 x = 0; x < windowCount; x++)
		{
			auto cur = static_cast<const rdpMonitor*>(
			    freerdp_settings_get_pointer_array(settings, FreeRDP_MonitorDefArray, x));
			if (cur)
				sent.push_back({ cur->x, cur->y, cur->width, cur->height });
		}
		noteSentLayout(std::move(sent));
	}
	/* a Reset Graphics may have come before the windows */
	if (_serverLayout)
		applyServerLayout();

	/* what draws: same renderer or not, read from the log, every mode */
	{
		auto it = _windows.begin();
		if (it != _windows.end())
		{
			SdlGpuVideo::logRenderer(_log, it->second.renderer());
			/* before gdi_init() and attach(): what the GPU's video cannot be shown in yet */
			const char* unsupported = nullptr;
			if (_rail.enabled())
				unsupported = "a RemoteApp session draws its windows from the CPU";
			else if (_windows.size() > 1)
				unsupported = "more than one window (a GL context each)";
			else if (useLocalScale() && !sdl::hidpi::isOneToOne(localFit(
			                                it->second,
			                                static_cast<int32_t>(freerdp_settings_get_uint32(
			                                    settings, FreeRDP_DesktopWidth)),
			                                static_cast<int32_t>(freerdp_settings_get_uint32(
			                                    settings, FreeRDP_DesktopHeight)))))
				unsupported = "the session is scaled to the window";
			_gpuVideo.prepare(it->second.renderer(), unsupported);
		}
	}

	updateWindowInfo();
	return true;
}

void SdlContext::wrapGfx(RdpgfxClientContext* gfx)
{
	WINPR_ASSERT(gfx);
	/* The channel can connect again for the same context (a reactivation): a slot that already
	 * holds ours keeps the handler saved before, so it never calls itself. */
	if (gfx->ResetGraphics == resetGraphics)
		return;
	_gdiResetGraphics = gfx->ResetGraphics;
	gfx->ResetGraphics = resetGraphics;
}

void SdlContext::unwrapGfx()
{
	/* The channel closed: no server list until the next Reset Graphics. An empty layout takes the
	 * place of any not yet taken (that one is freed), and tells SDL's thread to drop its own. */
	(void)_serverLayoutInbox.post(sdl_server_layout::Layout{});
	const sdl::events::Of of(_session);
	if (!sdl_push_user_event(SDL_EVENT_USER_SERVER_LAYOUT))
		WLog_Print(getWLog(), WLOG_WARN, "server layout: the end of the session not posted");
}

UINT SdlContext::resetGraphics(RdpgfxClientContext* gfx,
                               const RDPGFX_RESET_GRAPHICS_PDU* resetGraphics)
{
	WINPR_ASSERT(gfx);
	WINPR_ASSERT(resetGraphics);
	auto gdi = static_cast<rdpGdi*>(gfx->custom);
	auto sdl = (gdi && gdi->context) ? get_context(gdi->context) : nullptr;
	if (!sdl || !sdl->_gdiResetGraphics)
		return ERROR_INTERNAL_ERROR;

	const UINT rc = sdl->_gdiResetGraphics(gfx, resetGraphics);
	if (rc != CHANNEL_RC_OK)
		return rc;

	/* copied here, on the channel's thread: the PDU is gone when SDL's thread runs */
	const bool replaced = sdl->_serverLayoutInbox.post(
	    sdl_server_layout::copyOf(resetGraphics->width, resetGraphics->height,
	                              resetGraphics->monitorCount, resetGraphics->monitorDefArray));
	WLog_Print(sdl->getWLog(), WLOG_DEBUG,
	           "server layout: Reset Graphics %" PRIu32 "x%" PRIu32 ", %" PRIu32 " monitor(s)%s",
	           resetGraphics->width, resetGraphics->height, resetGraphics->monitorCount,
	           replaced ? ", replaces one not yet taken" : "");
	/* a layout not woken for stays in the inbox for the next event: never fatal */
	const sdl::events::Of of(sdl->_session);
	if (!sdl_push_user_event(SDL_EVENT_USER_SERVER_LAYOUT))
		WLog_Print(sdl->getWLog(), WLOG_WARN, "server layout: event not posted");
	return CHANNEL_RC_OK;
}

void SdlContext::takeServerLayout()
{
	auto layout = _serverLayoutInbox.take();
	/* an extra event (the newest replaced older ones) finds nothing */
	if (!layout)
		return;
	if (layout->monitors.empty())
	{
		/* the session ended, or a Reset Graphics without monitors: no server list */
		_serverLayout.reset();
		WLog_Print(getWLog(), WLOG_DEBUG, "server layout: none");
		applyServerLayout();
		return;
	}
	for (size_t x = 0; x < layout->monitors.size(); x++)
	{
		const auto& m = layout->monitors[x];
		WLog_Print(getWLog(), WLOG_DEBUG,
		           "server layout: monitor %" PRIuz " %" PRId32 ",%" PRId32 " to %" PRId32
		           ",%" PRId32 "%s",
		           x, m.left, m.top, m.right, m.bottom,
		           ((m.flags & MONITOR_PRIMARY) != 0) ? " primary" : "");
	}
	_serverLayout = std::move(layout);
	applyServerLayout();
}

void SdlContext::noteSentLayout(std::vector<sdl_server_layout::Rect> sent)
{
	_sentLayout = std::move(sent);
}

void SdlContext::noteAskedSize(int32_t width, int32_t height)
{
	_askedWidth = width;
	_askedHeight = height;
}

bool SdlContext::followsServer() const
{
	return _followsServer;
}

void SdlContext::applyScreenWindows()
{
	auto pool = screenWindows();
	if (pool.empty())
		return;
	SdlWindow* main = pool.front();

	const auto display = SDL_GetDisplayForWindow(main->window());
	SDL_Rect usable = {};
	if (!SDL_GetDisplayUsableBounds(display, &usable))
		usable = {};
	const auto plan =
	    sdl_server_layout::planWindows(_serverLayout, { usable.x, usable.y, usable.w, usable.h });
	WLog_Print(getWLog(), plan.warn ? WLOG_WARN : WLOG_INFO, "server layout: %s (%s)",
	           plan.windows.empty() ? "one window" : "windows", plan.reason.c_str());

	/* the screens the user closed get no window, even while the server still sends them */
	const auto numbers = monitorNumbers();
	std::vector<sdl_server_layout::ScreenWindow> wanted;
	for (const auto& w : plan.windows)
	{
		const auto n = (w.monitor < numbers.size()) ? numbers[w.monitor] : 0;
		if ((n != 0) &&
		    (std::find(_closedScreens.begin(), _closedScreens.end(), n) != _closedScreens.end()))
		{
			WLog_Print(getWLog(), WLOG_INFO,
			           "server layout: monitor %" PRIuz " is screen %" PRIu32 ", closed: no window",
			           w.monitor, n);
			continue;
		}
		wanted.push_back(w);
	}
	if (wanted.empty() && !plan.windows.empty())
		wanted = plan.windows; /* never no window at all */

	const auto title = windowTitle();
	const bool was = _followsServer;
	std::vector<bool> open;
	for (const auto* w : pool)
		open.push_back(!w->closed());
	const auto picks = sdl_server_layout::pickWindows(open, std::max<size_t>(wanted.size(), 1));
	std::vector<SDL_WindowID> used;
	_screenMonitors.clear();
	for (size_t x = 0; x < wanted.size(); x++)
	{
		const auto& w = wanted[x];
		SdlWindow* window = (picks[x] < pool.size()) ? pool[picks[x]] : nullptr;
		if (!window)
		{
			auto made = SdlWindow::create(display, title, 0, static_cast<Uint32>(w.width),
			                              static_cast<Uint32>(w.height));
			if (!made.window())
			{
				WLog_Print(getWLog(), WLOG_WARN, "server layout: window %" PRIuz " not made", x);
				continue;
			}
			const auto id = made.id();
			std::unique_lock lock(_critical);
			_windows.emplace(id, std::move(made));
			window = getWindowForId(id);
			if (!window)
				continue;
		}
		if (window->closed())
			window->setClosed(false); /* its screen is back */
		used.push_back(window->id());
		_screenMonitors.emplace_back(window->id(), w.monitor);
		const bool changed = !window->serverSource() || !(*window->serverSource() == w.source);
		window->setServerSource(w.source);
		window->park(false);
		if (changed && !fullscreen() && !window->resizeToPixels(w.width, w.height))
			WLog_Print(getWLog(), WLOG_DEBUG, "server layout: window %" PRIuz " not resized", x);
		WLog_Print(getWLog(), WLOG_INFO,
		           "server layout: window %" PRIuz " <- monitor %" PRIuz " %" PRId32 ",%" PRId32
		           " %" PRId32 "x%" PRId32 ", window %" PRId32 "x%" PRId32,
		           x, w.monitor, w.source.x, w.source.y, w.source.w, w.source.h, w.width, w.height);
	}
	if (wanted.empty())
	{
		/* one window: the session's own, open again if it was closed */
		if (main->closed())
			main->setClosed(false);
		used.push_back(main->id());
	}

	/* the windows no screen needs any more: the extras go, the session's own stays closed */
	std::vector<SDL_WindowID> extras;
	for (auto* w : pool)
	{
		const auto id = w->id();
		const bool inUse = std::find(used.begin(), used.end(), id) != used.end();
		if (w == main)
		{
			if (!inUse && !main->closed())
				main->setClosed(true);
			continue;
		}
		if (inUse)
		{
			extras.push_back(id);
			continue;
		}
		if (_topBarWindow == id)
			_topBarWindow = 0;
		std::unique_lock lock(_critical);
		_windows.erase(id);
	}
	for (const auto id : used)
	{
		if ((id != main->id()) && (std::find(extras.begin(), extras.end(), id) == extras.end()))
			extras.push_back(id); /* made just now */
	}
	_extraWindows = extras;
	if ((_topBar || _panel) && (!topBarHost() || topBarHost()->closed()))
	{
		_topBarWindow = 0;
		topBarAttach(used.empty() ? main->id() : used.front());
	}
	topBarSpread(); /* a new window knows the bar */
	lostWindows();

	_followsServer = !wanted.empty();
	if (!_followsServer)
	{
		main->setServerSource(std::nullopt);
		std::ignore = SDL_SetWindowTitle(main->window(), title.c_str());
		if (was && context()->gdi)
		{
			if (!main->fill())
				WLog_Print(getWLog(), WLOG_WARN, "server layout: window not cleared");
			push({ { 0, 0, static_cast<int>(context()->gdi->width),
			         static_cast<int>(context()->gdi->height) } });
			if (!requestUpdate())
				WLog_Print(getWLog(), WLOG_WARN, "server layout: no redraw asked");
		}
		return;
	}
	nameScreenWindows();
	/* all of each window now: a picture the server sent before this layout was taken comes
	 * no second time (a still screen sends nothing more). The whole desktop, not an empty
	 * list: drawToWindows draws nothing for that */
	if (context()->gdi)
		push({ { 0, 0, static_cast<int>(context()->gdi->width),
		         static_cast<int>(context()->gdi->height) } });
	if (!requestUpdate())
		WLog_Print(getWLog(), WLOG_WARN, "server layout: no redraw asked");
}

std::vector<SdlWindow*> SdlContext::screenWindows()
{
	std::vector<SdlWindow*> list;
	for (auto& entry : _windows)
	{
		if (std::find(_extraWindows.begin(), _extraWindows.end(), entry.first) ==
		    _extraWindows.end())
		{
			list.push_back(&entry.second);
			break;
		}
	}
	for (const auto id : _extraWindows)
	{
		auto* w = getWindowForId(id);
		if (w)
			list.push_back(w);
	}
	return list;
}

std::vector<uint32_t> SdlContext::monitorNumbers()
{
	if (!_serverLayout)
		return {};
	/* the screens the server says it shares, matched by place */
	std::vector<std::pair<uint32_t, sdl_server_layout::Rect>> shared;
	for (const auto& s : _overlay.barInfo().screens)
	{
		if (s.shared)
			shared.push_back({ s.number,
			                   { s.left, s.top, static_cast<int32_t>(s.width),
			                     static_cast<int32_t>(s.height) } });
	}
	return sdl_server_layout::screenNumbers(*_serverLayout, shared);
}

std::vector<uint32_t> SdlContext::shownScreens()
{
	const auto numbers = monitorNumbers();
	std::vector<uint32_t> shown;
	for (const auto& [id, monitor] : _screenMonitors)
	{
		const auto* w = getWindowForId(id);
		if (w && !w->closed())
			shown.push_back((monitor < numbers.size()) ? numbers[monitor] : 0);
	}
	return shown;
}

void SdlContext::nameScreenWindows()
{
	if (!_screenWindows || !_serverLayout || !_followsServer)
		return;
	const auto numbers = monitorNumbers();
	const auto title = windowTitle();
	for (size_t x = 0; x < _screenMonitors.size(); x++)
	{
		auto* window = getWindowForId(_screenMonitors[x].first);
		if (!window)
			continue;
		const auto monitor = _screenMonitors[x].second;
		const auto number = (monitor < numbers.size()) ? numbers[monitor] : 0;
		/* not told yet (the list comes after Reset Graphics): a plain title until it is */
		const auto name = (number != 0) ? title + " - screen " + std::to_string(number) : title;
		const char* now = SDL_GetWindowTitle(window->window());
		if (now && (name == now))
			continue;
		std::ignore = SDL_SetWindowTitle(window->window(), name.c_str());
		if (number != 0)
			WLog_Print(getWLog(), WLOG_INFO, "server layout: window %" PRIuz " is screen %" PRIu32,
			           x, number);
	}
}

bool SdlContext::pickScreen(uint32_t number)
{
	if (severalPicks())
	{
		/* on several displays only the one whose bar was used changes; "all" is every display
		 * back to what it showed. It lasts as long as this full screen: another line, which
		 * freerdp-tk does not keep */
		if (number == 0)
			_monitorPicks.clear();
		else
			_monitorPicks[_topBarWindow] = number;
		const auto* window = getWindowForId(_topBarWindow);
		WLog_Print(_log, WLOG_INFO, "screen view: display %" PRIu32 " picked %s",
		           window ? window->displayId() : 0, sdl::view::screenWord(number).c_str());
	}
	else
	{
		/* freerdp-tk reads this line to remember the pick: keep it stable */
		WLog_Print(_log, WLOG_INFO, "screen view: picked %s",
		           sdl::view::screenWord(number).c_str());
		_screenPick.pick(number);
#if defined(SDL_PLATFORM_IOS)
		sdl::ios::rememberScreen(number);
#endif
	}
	const bool changed = updateScreenView();
	if (const auto line = _screenPick.news(); !line.empty())
		WLog_Print(_log, WLOG_INFO, "%s", line.c_str());
	return !changed || redrawView();
}

bool SdlContext::ownView() const
{
	/* a window for each screen and RemoteApp have their own places for them */
	return _screenPick.enabled() && !_screenWindows && !_rail.enabled();
}

bool SdlContext::perMonitor() const
{
	return freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon) &&
	       !_multimonWindowed;
}

bool SdlContext::severalPicks() const
{
	return perMonitor() && (_windows.size() > 1);
}

bool SdlContext::holdsSize() const
{
	return ownView() && !severalPicks() && _screenPick.holdsSize();
}

void SdlContext::dropPicks()
{
	_monitorPicks.clear();
	_screenPick.pick(0);
	std::ignore = updateScreenView();
}

bool SdlContext::updateScreenView()
{
	const auto gdi = context()->gdi;
	if (!ownView() || !gdi)
		return false;
	const auto info = _overlay.barInfo();
	const sdl::view::Size session{ static_cast<int32_t>(gdi->width),
		                           static_cast<int32_t>(gdi->height) };
	/* a kept pick is for one window or one display */
	const bool several = severalPicks();
	if (several)
		_screenPick.pick(0);
	bool changed = _screenPick.update(info.screens, session, info.silent);

	/* on one display of /multimon the pick is that window's source too; out of full screen no
	 * window has one */
	const bool sources = perMonitor();
	for (auto& [id, window] : _windows)
	{
		auto shown = sources ? _screenPick.shown() : sdl::view::Shown{};
		if (const auto pick = _monitorPicks.find(id); several && (pick != _monitorPicks.end()))
			shown = sdl::view::shownScreen(info.screens, pick->second, session);
		std::optional<sdl_server_layout::Rect> source;
		if (const auto& part = shown.part)
			source = { part->x, part->y, part->size.width, part->size.height };
		if (!window.setOwnSource(source))
			continue;
		changed = true;
		if (several)
			WLog_Print(
			    _log, WLOG_INFO, "screen view: display %" PRIu32 " shows %s", window.displayId(),
			    source ? sdl::view::shownText(shown, shown.number).c_str() : "its usual screen");
	}
	_partShown = !sources && _screenPick.shown().part.has_value();
	if (changed)
	{
		/* another part: shown whole first, the bars of the last one cleared */
		_zoom.reset();
		_viewChanged = true;
	}
	return changed;
}

sdl::view::Part SdlContext::viewPart(int32_t sessionWidth, int32_t sessionHeight) const
{
	const sdl::view::Size session{ sessionWidth, sessionHeight };
	const auto& shown = _screenPick.shown();
	if (_partShown && shown.part && (_screenPick.session() == session))
		return *shown.part;
	return { 0, 0, session };
}

void SdlContext::screenListChanged()
{
	const bool held = holdsSize();
	if (updateScreenView() && !redrawView())
		WLog_Print(_log, WLOG_WARN, "the picked screen could not be drawn");
	/* the kept pick is no screen of this server: the window's size is told now, as without it */
	if (held && !holdsSize())
		std::ignore = _disp.tellSize();
	if (const auto line = _screenPick.news(); !line.empty())
		WLog_Print(_log, WLOG_INFO, "%s", line.c_str());
	if (_screenWindows && _followsServer && !_closedScreens.empty())
		applyScreenWindows();
	else
		nameScreenWindows();
}

bool SdlContext::closeScreenWindow(SDL_WindowID id)
{
	if (!_screenWindows || !_followsServer || _screenMonitors.empty())
		return false;
	const auto numbers = monitorNumbers();
	std::vector<uint32_t> shown;
	size_t index = SIZE_MAX;
	for (const auto& [wid, monitor] : _screenMonitors)
	{
		const auto* w = getWindowForId(wid);
		if (!w || w->closed())
			continue;
		if (wid == id)
			index = shown.size();
		shown.push_back((monitor < numbers.size()) ? numbers[monitor] : 0);
	}
	if (index == SIZE_MAX)
		return false; /* not a screen's window */
	const auto c = sdl_server_layout::closeWindow(shown, index);
	WLog_Print(getWLog(), WLOG_INFO, "%s", c.line.c_str());
	if (c.end)
		return false;

	auto* window = getWindowForId(id);
	window->setClosed(true);
	_closedScreens.push_back(c.screen);
	if (_topBarWindow == id)
	{
		/* the bar goes to a window still open */
		_topBarWindow = 0;
		for (const auto& [wid, monitor] : _screenMonitors)
		{
			const auto* w = getWindowForId(wid);
			if (w && !w->closed())
			{
				topBarAttach(wid);
				break;
			}
		}
	}
	_overlay.requestScreens(c.keep, { c.screen });
	return true;
}

void SdlContext::applyServerLayout()
{
	/* RemoteApp windows are the server's own */
	if (_rail.enabled())
		return;
	/* /server-screens:...,windows in a window: a window for each monitor */
	if (_screenWindows && !freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon))
	{
		applyScreenWindows();
		return;
	}

	std::vector<sdl_server_layout::Display> displays;
	displays.reserve(_windows.size());
	for (const auto& entry : _windows)
	{
		const auto& m = entry.second.assignedMonitor();
		displays.push_back(
		    { entry.second.displayId(), { m.x, m.y, m.width, m.height }, m.is_primary != 0 });
	}
	/* /multimon only, not /span (sdl_server_layout::mayFollow) */
	const bool span = freerdp_settings_get_bool(context()->settings, FreeRDP_SpanMonitors);
	const bool multimon = sdl_server_layout::mayFollow(
	    freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon), span);
	const auto plan = sdl_server_layout::plan(multimon, _serverLayout, _sentLayout, displays);

	/* one line per decision while a server list is there (tools and tests grep it) */
	if (span && _serverLayout)
		WLog_Print(getWLog(), WLOG_INFO, "server layout: no follow (/span)");
	if (multimon && _serverLayout)
		WLog_Print(getWLog(), plan.warn ? WLOG_WARN : WLOG_INFO, "server layout: %s (%s)",
		           plan.follow ? "follow" : "no follow", plan.reason.c_str());

	const bool was = _followsServer;
	_followsServer = plan.follow;
	size_t index = 0;
	for (auto& entry : _windows)
	{
		auto& window = entry.second;
		const auto found = std::find_if(
		    plan.windows.begin(), plan.windows.end(), [&](const sdl_server_layout::Window& w)
		    { return plan.follow && (w.display == window.displayId()); });
		if (found == plan.windows.end())
		{
			window.setServerSource(std::nullopt);
			window.park(plan.follow);
			continue;
		}
		window.setServerSource(found->source);
		window.park(false);
		if (window.ownSource())
			continue; /* the user's pick stays (updateScreenView() tells it) */
		const auto& src = found->source;
		/* where it is drawn: in the window's pixels once it has them (a high density display has
		 * more than the monitor's size), else as planned */
		const auto [drawn, drawnScale] = window.serverTarget();
		const bool sized = (drawn.w > 0) && (drawn.h > 0);
		const auto& dst = sized ? drawn : found->target;
		const float scale = sized ? drawnScale : found->scale;
		WLog_Print(getWLog(), WLOG_INFO,
		           "server layout: window %" PRIuz " <- monitor %" PRIuz " %" PRId32 ",%" PRId32
		           " %" PRId32 "x%" PRId32 " on display %" PRIu32 " at %" PRId32 ",%" PRId32
		           " %" PRId32 "x%" PRId32 " scale %.4f",
		           index++, found->monitor, src.x, src.y, src.w, src.h, found->display, dst.x,
		           dst.y, dst.w, dst.h, static_cast<double>(scale));
	}

	/* back to the client's own windows: each shows its part again, all of it */
	if (was && !plan.follow && context()->gdi)
	{
		for (auto& entry : _windows)
		{
			if (!entry.second.fill())
				WLog_Print(getWLog(), WLOG_WARN, "server layout: window not cleared");
		}
		push({ { 0, 0, static_cast<int>(context()->gdi->width),
		         static_cast<int>(context()->gdi->height) } });
		if (!requestUpdate())
			WLog_Print(getWLog(), WLOG_WARN, "server layout: no redraw asked");
	}
	else if (plan.follow && context()->gdi)
	{
		/* each window shows its new part now, all of it: drawToWindows draws nothing for an
		 * empty list, and a still screen sends no second picture */
		push({ { 0, 0, static_cast<int>(context()->gdi->width),
		         static_cast<int>(context()->gdi->height) } });
		if (!requestUpdate())
			WLog_Print(getWLog(), WLOG_WARN, "server layout: no redraw asked");
	}
}

const std::optional<sdl_server_layout::Layout>& SdlContext::serverLayout() const
{
	return _serverLayout;
}

/* SDL 3.4 on Wayland: a compositor may report a fullscreen window's surface on another output for
 * a moment (wl_surface.enter, then back, weston does). SDL takes that for a move: its MOVED event
 * clears the window's pending display, its DISPLAY_CHANGED makes the window fullscreen on the other
 * display, and SDL_UpdateFullscreenMode minimizes the window that is fullscreen there. With
 * /multimon that is the client's other window: the compositor hides it, its screen stays black for
 * the whole session, and Wayland has no request to bring a minimized window back. A /multimon
 * window belongs to its display, so it gets that display's desktop mode as an explicit fullscreen
 * mode: an event watch runs before SDL's own handling of the event, and the explicit mode both
 * keeps SDL on the window's display and ends the display change there. Wayland only: mode switches
 * are emulated there, so the mode changes nothing else (elsewhere an explicit mode is a real mode
 * switch, which SDL minimizes on focus loss). */
bool SDLCALL SdlContext::appInBackground(void* userdata, SDL_Event* event)
{
	/* SDL tells only the watches about these: they never come through the event queue */
	if (!event)
		return true;
#if defined(SDL_PLATFORM_IOS)
	/* not at WILL_ENTER_FOREGROUND: iOS doesn't close it yet */
	if (event->type == SDL_EVENT_DID_ENTER_FOREGROUND)
		sdl::ios::floatStop();
#endif
	if ((event->type != SDL_EVENT_DID_ENTER_BACKGROUND) &&
	    (event->type != SDL_EVENT_WILL_ENTER_FOREGROUND))
		return true;
	const bool background = event->type == SDL_EVENT_DID_ENTER_BACKGROUND;
	const auto sdl = static_cast<SdlContext*>(userdata);
	if (!SDL_SetBooleanProperty(SDL_GetGlobalProperties(), appBackgroundProperty, background))
		WLog_Print(sdl->getWLog(), WLOG_WARN, "SDL_SetBooleanProperty: %s", SDL_GetError());
	WLog_Print(sdl->getWLog(), WLOG_INFO, "the app is in the %s",
	           background ? "background: a sound that plays goes on" : "foreground again");
	return true;
}

bool SDLCALL SdlContext::keepFullscreenDisplay(void* userdata, SDL_Event* event)
{
	/* SDL calls watches on the thread that sends an event: the client's own events come from
	 * other threads, so nothing is touched before the type is known */
	if (!event || (event->type != SDL_EVENT_WINDOW_DISPLAY_CHANGED))
		return true;
	auto sdl = static_cast<SdlContext*>(userdata);
	if (!sdl)
		return true;
	auto window = sdl->getWindowForId(event->window.windowID);
	if (!window || !window->window())
		return true;
	const SDL_DisplayID own = window->displayId();
	const auto to = static_cast<SDL_DisplayID>(event->window.data1);
	if ((own == 0) || (to == 0) || (to == own))
		return true;
	if ((SDL_GetWindowFlags(window->window()) & SDL_WINDOW_FULLSCREEN) == 0)
		return true;
	const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(own);
	if (!mode || !SDL_SetWindowFullscreenMode(window->window(), mode))
	{
		WLog_Print(sdl->getWLog(), WLOG_WARN,
		           "window %" PRIu32 " reported on display %" PRIu32
		           ", could not keep it on display %" PRIu32 ": %s",
		           event->window.windowID, to, own, SDL_GetError());
		return true;
	}
	WLog_Print(sdl->getWLog(), WLOG_DEBUG,
	           "window %" PRIu32 " reported on display %" PRIu32
	           " for a moment, kept on display %" PRIu32,
	           event->window.windowID, to, own);
	return true;
}

#if defined(__EMSCRIPTEN__)
/* in sdl_monitors_emscripten.js */
extern "C" int freerdp_web_monitors_js(int32_t* edges, int max);

/* A browser has one canvas, so one window. The page may show it across several screens and
 * split it into monitors (sdl_monitors_emscripten.js): the server then places its windows,
 * panels and maximized windows on each, as on separate physical screens. canvas is the
 * window's monitor; returns the monitors it is split into, or none. */
static std::vector<rdpMonitor> sdl_web_monitors(const rdpMonitor& canvas)
{
	constexpr int max = 16;
	std::array<int32_t, 5 * max> edges{};
	const auto n = freerdp_web_monitors_js(edges.data(), max);
	if ((n < 2) || (n > max))
		return {};

	const auto at = [](int32_t edge, int32_t size)
	{ return static_cast<INT32>(static_cast<int64_t>(edge) * size / 10000); };
	std::vector<rdpMonitor> list;
	for (int i = 0; i < n; i++)
	{
		const int32_t* e = &edges.at(5 * static_cast<size_t>(i));
		const auto left = at(e[0], canvas.width);
		const auto top = at(e[1], canvas.height);
		const auto right = at(e[2], canvas.width);
		const auto bottom = at(e[3], canvas.height);
		if ((right <= left) || (bottom <= top))
			return {};

		rdpMonitor m = canvas;
		m.x = left;
		m.y = top;
		m.width = right - left;
		m.height = bottom - top;
		m.is_primary = (e[4] != 0);
		m.attributes.physicalWidth =
		    static_cast<UINT32>(static_cast<uint64_t>(canvas.attributes.physicalWidth) *
		                        static_cast<UINT32>(m.width) / static_cast<UINT32>(canvas.width));
		m.attributes.physicalHeight =
		    static_cast<UINT32>(static_cast<uint64_t>(canvas.attributes.physicalHeight) *
		                        static_cast<UINT32>(m.height) / static_cast<UINT32>(canvas.height));
		list.push_back(m);
	}
	return list;
}
#endif

bool SdlContext::updateWindowList()
{
	/* The windows only know their own size: keep the layout from connect. */
	if (freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon))
		return true;

	/* No window (not created yet, or already gone): nothing to measure. An empty list would
	 * clear the monitor array, and the display channel's timer would then send a layout
	 * without any monitor. Keep the layout there is. */
	if (_windows.empty())
		return true;

	std::vector<rdpMonitor> list;
	list.reserve(_windows.size());
	for (const auto& win : _windows)
	{
		auto monitor = win.second.monitor(_windows.size() == 1);
		applyMonitorScaleOverride(monitor);
		list.push_back(monitor);
	}

#if defined(__EMSCRIPTEN__)
	if ((list.size() == 1) && (list.at(0).width > 0) && (list.at(0).height > 0))
	{
		auto split = sdl_web_monitors(list.at(0));
		if (!split.empty())
			list = std::move(split);
	}
#endif

	// /monitors: subset may exclude the SDL primary. The library requires
	// the array to mark one monitor as primary, so promote the first when
	// none of the kept windows cover the original primary.
	if (!list.empty() &&
	    std::none_of(list.cbegin(), list.cend(), [](const rdpMonitor& m) { return m.is_primary; }))
		list.at(0).is_primary = true;

	return freerdp_settings_set_monitor_def_array_sorted(context()->settings, list.data(),
	                                                     list.size());
}

bool SdlContext::updateWindow(SDL_WindowID id)
{
	/* In fullscreen the monitor kept the size measured with the probe window at startup and was
	 * never updated, so a session the server started at another size stayed that way. Only the
	 * window knows its real size, so ask it in fullscreen as well. */
	if (freerdp_settings_get_bool(_context->settings, FreeRDP_UseMultimon))
		return true;

	auto& w = _windows.at(id);
	auto m = w.monitor(true);
	applyMonitorScaleOverride(m);
	auto r = w.rect();
	m.width = r.w;
	m.height = r.h;
	/* The window may be on another display than the one it was created on; scale:N asks for
	 * scale 100 on any display */
	const bool scaled = (w.hiDpiSetting().mode == sdl::hidpi::Mode::Scale);
	m.attributes.desktopScaleFactor =
	    scaled ? 100 : static_cast<UINT32>(std::roundf(w.scale() * 100.0f));
	m.attributes.deviceScaleFactor = sdl::hidpi::deviceScaleFactor(m.attributes.desktopScaleFactor);
	w.setMonitor(m);
	return true;
}

std::string SdlContext::windowTitle() const
{
	const char* prefix = "FreeRDP:";

	const auto windowTitle = freerdp_settings_get_string(context()->settings, FreeRDP_WindowTitle);
	if (windowTitle)
		return windowTitle;

	const auto name = freerdp_settings_get_server_name(context()->settings);
	const auto port = freerdp_settings_get_uint32(context()->settings, FreeRDP_ServerPort);
	const auto addPort = (port != 3389);

	std::stringstream ss;
	ss << prefix << " " << name;

	if (addPort)
		ss << ":" << port;

	return ss.str();
}

bool SdlContext::waitForWindowsCreated()
{
	{
		std::unique_lock<CriticalSection> lock(_critical);
		_windowsCreatedEvent.clear();
		if (!sdl_push_user_event(SDL_EVENT_USER_CREATE_WINDOWS, this))
			return false;
	}

	HANDLE handles[] = { _windowsCreatedEvent.handle(), freerdp_abort_event(context()) };

	const DWORD rc = WaitForMultipleObjects(ARRAYSIZE(handles), handles, FALSE, INFINITE);
	switch (rc)
	{
		case WAIT_OBJECT_0:
			return true;
		default:
			return false;
	}
}

/* This function is called when the library completed composing a new
 * frame. Read out the changed areas and blit them to your output device.
 * The image buffer will have the format specified by gdi_init
 */
BOOL SdlContext::endPaint(rdpContext* context)
{
	auto sdl = get_context(context);
	WINPR_ASSERT(sdl);

	auto gdi = context->gdi;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(gdi->primary);

	HGDI_DC hdc = gdi->primary->hdc;
	WINPR_ASSERT(hdc);
	if (!hdc->hwnd)
		return TRUE;

	HGDI_WND hwnd = hdc->hwnd;
	WINPR_ASSERT(hwnd->invalid || (hwnd->ninvalid == 0));

	if (hwnd->invalid->null)
		return TRUE;
	sdl->_overlay.painted();
	sdl->_lostPicture = true;

	WINPR_ASSERT(hwnd->invalid);
	if (gdi->suppressOutput || hwnd->invalid->null)
		return TRUE;

	const INT32 ninvalid = hwnd->ninvalid;
	const GDI_RGN* cinvalid = hwnd->cinvalid;

	if (ninvalid < 1)
		return TRUE;

	std::vector<SDL_Rect> rects;
	for (INT32 x = 0; x < ninvalid; x++)
	{
		auto& rgn = cinvalid[x];
		rects.push_back({ rgn.x, rgn.y, rgn.w, rgn.h });
	}

	sdl->push(std::move(rects));
	return sdl->requestUpdate();
}

static_assert(sdl::refused_login::SESSION_CODE == sdl::error::USER_PRIVILEGES,
              "the refused login's exit codes are sdl::error's");
static_assert(sdl::refused_login::CONNECT_CODE == sdl::error::INSUFFICIENT_PRIVILEGES,
              "the refused login's exit codes are sdl::error's");

void SdlContext::sdl_client_cleanup(int exit_code, const std::string& error_msg)
{
	rdpSettings* settings = context()->settings;
	WINPR_ASSERT(settings);

	bool showError = false;
	/* a question that could not be shown: the user reads that first, then the code's text */
	const std::string notAskedText =
	    sdl::not_asked::message(notAsked(), (notAsked() == sdl::not_asked::Question::Gateway) &&
	                                             sdl::not_asked::zenityMissing(getenv("PATH")));
	/* A stop the user asked for ends the client without an error dialog, whatever the connect
	 * it cancelled failed with (the abort can turn into a connect or transport error), and the
	 * event loop ends with it: a dialog would keep the process waiting for a click. */
	if (stopRequested())
	{
		switch (exit_code)
		{
			case sdl::error::SUCCESS:
			case sdl::error::DISCONNECT:
			case sdl::error::LOGOFF:
			case sdl::error::DISCONNECT_BY_USER:
			case sdl::error::CONNECT_CANCELLED:
				break;
			default:
				WLog_Print(getWLog(), WLOG_INFO,
				           "stop requested: %s [%" PRId32
				           "] ends the client without an error dialog",
				           sdl::error::exitCodeToTag(exit_code), exit_code);
				exit_code = sdl::error::CONNECT_CANCELLED;
				break;
		}
		std::ignore = freerdp_abort_connect_context(context());
	}
	if (freerdp_settings_get_bool(settings, FreeRDP_AuthenticationOnly))
		WLog_Print(getWLog(), WLOG_INFO, "Authentication only, exit status %s [%" PRId32 "]",
		           sdl::error::exitCodeToTag(exit_code), exit_code);
	else
	{
		switch (exit_code)
		{
			case sdl::error::SUCCESS:
			case sdl::error::DISCONNECT:
			case sdl::error::LOGOFF:
			case sdl::error::DISCONNECT_BY_USER:
			case sdl::error::CONNECT_CANCELLED:
				break;
			default:
			{
				showError = true;
				/* a refused login (ERRINFO 0x9) says what to check, the code line below it */
				if (sdl::refused_login::matches(exit_code))
					WLog_Print(getWLog(), WLOG_ERROR, "%s (%s [%" PRId32 "])",
					           sdl::refused_login::TEXT, sdl::error::exitCodeToTag(exit_code),
					           exit_code);
				/* /control: the reason goes to the door, no dialog waits for a click */
				if (!_control)
				{
					const auto text = sdl::not_asked::withDetail(
					    notAskedText,
					    sdl::refused_login::message(
					        exit_code,
					        sdl::session_end::dialogText(
					            exit_code,
					            freerdp_settings_get_string(settings, FreeRDP_GfxCodecStrictReason),
					            error_msg)));
					/* nobody may be there when a session that ran for hours ends like this, and
					 * without this window nothing says why there was no picture */
					if (_lostRefused || (exit_code == sdl::error::CONNECT_ENDED_BY_SERVER))
						getDialog().showErrorStays(text);
					else
						getDialog().showError(text);
				}
				else
					showError = false;
			}
			break;
		}
	}

	if (!showError)
		getDialog().show(false);

	/* the reason in one line: for the /control door, and for the list a phone shows after a
	 * session that failed (no dialog opens there) */
	{
		std::string reason = sdl::session_end::dialogText(
		    exit_code, freerdp_settings_get_string(settings, FreeRDP_GfxCodecStrictReason),
		    error_msg);
		if (sdl::refused_login::matches(exit_code))
			reason = std::string(sdl::refused_login::TEXT) + " (" + reason + ")";
		/* a connection that broke says why first ("QUIC: nothing heard from the server for
		 * 30 s"), then the code's text */
		const char* transportEnd = freerdp_get_transport_end_reason(context());
		if (transportEnd && (exit_code != sdl::error::SUCCESS) &&
		    (exit_code != sdl::error::DISCONNECT_BY_USER) && (exit_code != sdl::error::LOGOFF))
			reason = std::string(transportEnd) + (reason.empty() ? "" : ": " + reason);
		if (!notAskedText.empty())
			reason = notAskedText + (reason.empty() ? "" : " (" + reason + ")");
		/* one line: the name, then what it means */
		for (auto& c : reason)
		{
			if ((c == '\n') || (c == '\r'))
				c = ' ';
		}
		if (reason.empty())
			reason = (exit_code == sdl::error::SUCCESS) ? "the session ended"
			                                            : sdl::error::exitCodeToTag(exit_code);
		switch (exit_code)
		{
			case sdl::error::SUCCESS:
			case sdl::error::DISCONNECT:
			case sdl::error::LOGOFF:
				/* a quiet end, unless it came before any picture */
				_endReason = _everConnected ? std::string() : reason;
				break;
			case sdl::error::DISCONNECT_BY_USER:
			case sdl::error::CONNECT_CANCELLED:
				_endReason.clear();
				break;
			default:
				/* a refused certificate's plain words beat the TLS code it ends with */
				_endReason = _certRefusal.empty() ? reason : _certRefusal;
				/* the user's own Cancel needs no telling */
				if (_certDeclined)
					_endReason.clear();
				break;
		}
		if (_control)
			_control->ended(exit_code, sdl::error::exitCodeToTag(exit_code), reason);
	}

	_exitCode = exit_code;
	/* Only now, with the window that says why in the dialog's queue: the event loop ends as soon as
	 * this is false and no dialog is there. */
	_rdpThreadRunning = false;
	std::ignore = sdl_push_user_event(SDL_EVENT_USER_QUIT);
	SDL_CleanupTLS();
}

int SdlContext::sdl_client_thread_connect(std::string& error_msg)
{
	auto instance = context()->instance;
	WINPR_ASSERT(instance);

	_rdpThreadRunning = true;
	BOOL rc = freerdp_connect(instance);

	rdpSettings* settings = context()->settings;
	WINPR_ASSERT(settings);

	int exit_code = sdl::error::SUCCESS;
	if (!rc)
	{
		UINT32 error = freerdp_get_last_error(context());
		exit_code = sdl::error::errorToExitCode(error);
	}

	if (freerdp_settings_get_bool(settings, FreeRDP_AuthenticationOnly))
	{
		DWORD code = freerdp_get_last_error(context());
		freerdp_abort_connect_context(context());
		WLog_Print(getWLog(), WLOG_ERROR, "Authentication only, %s [0x%08" PRIx32 "] %s",
		           freerdp_get_last_error_name(code), code, freerdp_get_last_error_string(code));
		return exit_code;
	}

	if (!rc)
	{
		DWORD code = freerdp_error_info(instance);
		if (exit_code == sdl::error::SUCCESS)
		{
			char* msg = nullptr;
			size_t len = 0;
			exit_code = error_info_to_error(&code, &msg, &len);
			if (msg)
				error_msg = msg;
			free(msg);
		}

		auto last = freerdp_get_last_error(context());
		if (error_msg.empty())
		{
			char* msg = nullptr;
			size_t len = 0;
			winpr_asprintf(&msg, &len, "%s [0x%08" PRIx32 "]\n%s",
			               freerdp_get_last_error_name(last), last,
			               freerdp_get_last_error_string(last));
			if (msg)
				error_msg = msg;
			free(msg);
		}

		if (exit_code == sdl::error::SUCCESS)
		{
			if (last == FREERDP_ERROR_AUTHENTICATION_FAILED)
				exit_code = sdl::error::AUTH_FAILURE;
			else if (code == ERRINFO_SUCCESS)
				exit_code = sdl::error::CONN_FAILED;
		}

		getDialog().show(false);
	}

	return exit_code;
}

int SdlContext::sdl_client_thread_run(std::string& error_msg)
{
	auto instance = context()->instance;
	WINPR_ASSERT(instance);

	int exit_code = sdl::error::SUCCESS;
	lostBegin();
	while (!freerdp_shall_disconnect_context(context()))
	{
		HANDLE handles[MAXIMUM_WAIT_OBJECTS] = {};
		/*
		 * win8 and server 2k12 seem to have some timing issue/race condition
		 * when a initial sync request is send to sync the keyboard indicators
		 * sending the sync event twice fixed this problem
		 */
		if (freerdp_focus_required(instance))
		{
			auto ctx = get_context(context());
			WINPR_ASSERT(ctx);

			auto& input = ctx->getInputChannelContext();
			if (!input.keyboard_focus_in())
				break;
			if (!input.keyboard_focus_in())
				break;
		}

		DWORD nCount = freerdp_get_event_handles(context(), handles, ARRAYSIZE(handles));

		if (nCount == 0)
		{
			WLog_Print(getWLog(), WLOG_ERROR, "freerdp_get_event_handles failed");
			break;
		}
		/* the overlay's reading where libfreerdp has no timers (the browser) */
		const HANDLE tick = _overlay.tickEvent();
		if (tick && (nCount < ARRAYSIZE(handles)))
			handles[nCount++] = tick;

		nCount += lostEvents(&handles[nCount], static_cast<DWORD>(ARRAYSIZE(handles)) - nCount);

		const DWORD status = WaitForMultipleObjects(nCount, handles, FALSE, lostWait());
		_overlay.sessionTick(context());

		if (status == WAIT_FAILED)
		{
			WLog_Print(getWLog(), WLOG_ERROR, "WaitForMultipleObjects WAIT_FAILED");
			break;
		}

		const bool there = (status == WAIT_TIMEOUT) || freerdp_check_event_handles(context());
		const auto next = there ? lostWatch() : lostClosed();
		if (next != LostNext::Go)
		{
			const bool plain = next == LostNext::Plain;
			if (plain)
				lostOver();
			/* the line broke: the panel closes, the button is there again afterwards */
			sessionChanged();
			if (plain && client_auto_reconnect(instance))
			{
				setLoginCertDeclined(false);
				setNotAsked(sdl::not_asked::Question::None);
				lostBegin();
				// Retry was successful, discard dialog
				getDialog().show(false);
				/* no dialog window (an iPhone): its last word was "connecting again" */
				if (!getDialog().windowed())
					getDialog().showInfo("Connected again");
				continue;
			}
			else
			{
				/*
				 * Indicate an unsuccessful connection attempt if reconnect
				 * did not succeed and no other error was specified.
				 */
				if (freerdp_error_info(instance) == 0)
					exit_code = sdl::error::errorToExitCode(freerdp_get_last_error(context()));
			}

			if (freerdp_get_last_error(context()) == FREERDP_ERROR_SUCCESS)
				WLog_Print(getWLog(), WLOG_ERROR, "WaitForMultipleObjects failed with %" PRIu32 "",
				           status);
			if (freerdp_get_last_error(context()) == FREERDP_ERROR_SUCCESS)
				WLog_Print(getWLog(), WLOG_ERROR, "Failed to check FreeRDP event handles");
			break;
		}
	}

	if (exit_code == sdl::error::SUCCESS)
	{
		DWORD code = 0;
		{
			char* emsg = nullptr;
			size_t elen = 0;
			exit_code = error_info_to_error(&code, &emsg, &elen);
			if (emsg)
				error_msg = emsg;
			free(emsg);
		}

		/* /gfx-codec-strict tripped after the connection completed: the server said nothing, the
		 * reason is the client's own last error (sdl_session_end.hpp) */
		const UINT32 last = freerdp_get_last_error(context());
		const int ended = sdl::session_end::exitCode(code, last, exit_code);
		if (ended != exit_code)
		{
			exit_code = ended;
			char* emsg = nullptr;
			size_t elen = 0;
			winpr_asprintf(&emsg, &elen, "%s [0x%08" PRIx32 "]\n%s",
			               freerdp_get_last_error_name(last), last,
			               freerdp_get_last_error_string(last));
			if (emsg)
				error_msg = emsg;
			free(emsg);
		}

		if ((code == ERRINFO_LOGOFF_BY_USER) &&
		    (freerdp_get_disconnect_ultimatum(context()) == Disconnect_Ultimatum_user_requested))
		{
			const char* msg = "Error info says user did not initiate but disconnect ultimatum says "
			                  "they did; treat this as a user logoff";

			char* emsg = nullptr;
			size_t elen = 0;
			winpr_asprintf(&emsg, &elen, "%s", msg);
			if (emsg)
				error_msg = emsg;
			free(emsg);

			/* This situation might be limited to Windows XP. */
			WLog_Print(getWLog(), WLOG_INFO, "%s", msg);
			exit_code = sdl::error::LOGOFF;
		}
	}

	if ((exit_code != sdl::error::SUCCESS) && error_msg.empty())
	{
		const auto last = freerdp_get_last_error(context());
		char* msg = nullptr;
		size_t len = 0;
		winpr_asprintf(&msg, &len, "%s [0x%08" PRIx32 "]\n%s", freerdp_get_last_error_name(last),
		               last, freerdp_get_last_error_string(last));
		if (msg)
			error_msg = msg;
		free(msg);
	}

	_lostKnock.reset();
	freerdp_disconnect(instance);

	return exit_code;
}

/* RDP main loop.
 * Connects RDP, loops while running and handles event and dispatch, cleans up
 * after the connection ends. */
DWORD SdlContext::rdpThreadRun(SdlContext* sdl)
{
	WINPR_ASSERT(sdl);

	const sdl::events::Of of(sdl->_session);
	std::string error_msg;
	int exit_code = sdl->sdl_client_thread_connect(error_msg);
	if (exit_code == sdl::error::SUCCESS)
		exit_code = sdl->sdl_client_thread_run(error_msg);
	/* the transport mode the user named could not be kept (/transport): its reason is the
	 * dialog's, the error code's text says less */
	const rdpMetrics* metrics = sdl->context()->metrics;
	if ((exit_code != sdl::error::SUCCESS) && metrics && (metrics->TransportRefusal[0] != '\0'))
		error_msg = metrics->TransportRefusal;
	sdl->sdl_client_cleanup(exit_code, error_msg);

	return static_cast<DWORD>(exit_code);
}

int SdlContext::error_info_to_error(DWORD* pcode, char** msg, size_t* len) const
{
	const DWORD code = freerdp_error_info(context()->instance);
	const char* name = freerdp_get_error_info_name(code);
	const char* str = freerdp_get_error_info_string(code);
	const int exit_code = sdl::error::errorToExitCode(code);

	winpr_asprintf(msg, len, "Terminate with %s due to ERROR_INFO %s [0x%08" PRIx32 "]: %s",
	               sdl::error::errorToExitCodeTag(code), name, code, str);
	SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "%s", *msg);
	if (pcode)
		*pcode = code;
	return exit_code;
}

void SdlContext::applyMonitorOffset(SDL_WindowID window, float& x, float& y) const
{
	auto w = getWindowForId(window);
	if (!w)
		return;
	/* one screen of the session in one window: nothing beside it is reached */
	if (_partShown)
	{
		const auto in = sdl::view::inPart(*_screenPick.shown().part, { x, y });
		x = in.x;
		y = in.y;
		return;
	}
	/* /multimon out of full screen: the window shows the whole session, fitted */
	if (_multimonWindowed)
		return;
	if (!freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon))
	{
		/* /sdl-view:actual: the window shows the session from its pan on */
		const auto p = panOf(*w);
		x += static_cast<float>(p.x);
		y += static_cast<float>(p.y);
		return;
	}
	/* following the server: removeScaling divided by the window's scale, the letterbox and
	 * the monitor's place in the session follow here */
	if (w->serverSource())
	{
		const auto [target, scale] = w->serverTarget();
		std::tie(x, y) =
		    sdl_server_layout::toSession(x * scale, y * scale, *w->serverSource(), target, scale);
		return;
	}
	x -= static_cast<float>(w->offsetX());
	y -= static_cast<float>(w->offsetY());
}

void SdlContext::toDesktop(SDL_WindowID window, float& x, float& y) const
{
	removeScaling(window, x, y);
	applyMonitorOffset(window, x, y);
	const auto gdi = context()->gdi;
	if (!gdi || (gdi->width <= 0) || (gdi->height <= 0))
		return;
	const auto in = sdl::view::inPart(
	    { 0, 0, { static_cast<int32_t>(gdi->width), static_cast<int32_t>(gdi->height) } },
	    { x, y });
	x = in.x;
	y = in.y;
}

void SdlContext::updateMonitorDataFromOffsets()
{
	/* _windows is keyed by window, _displays by display */
	for (auto& entry : _windows)
	{
		const auto found = _displays.find(entry.second.displayIndex());
		if (found != _displays.end())
			entry.second.setMonitor(found->second);
	}
}

bool SdlContext::drawToWindow(SdlWindow& window, const std::vector<SDL_Rect>& rects, bool viewOnly)
{
	/* the lock first: postDisconnect() says "not connected", then frees the GDI and the
	 * surface over its buffer under this lock, so a session that ends during a draw is either
	 * seen as gone here or waits until the draw is done */
	std::unique_lock lock(_critical, std::defer_lock);
	{
		const sdl::stall::Step step("waiting for the session's lock");
		lock.lock();
	}
	if (!isConnected())
		return true;

	auto gdi = context()->gdi;
	auto surface = _primary.get();
	if (!gdi || !surface)
		return true;

	/* /multimon out of full screen: the window kept shows the whole session, the hidden ones
	 * nothing */
	if (_multimonWindowed && (window.id() != _multimonKept))
		return true;

	/* following the server: a screen without a server monitor shows nothing */
	if (!_multimonWindowed && window.parked())
		return true;

	auto size = window.rect();

	/* the session has another size: the picked screen's place in it, or all of it until the
	 * server's new list tells the place */
	const sdl::view::Size session{ static_cast<int32_t>(gdi->width),
		                           static_cast<int32_t>(gdi->height) };
	if (!(_screenPick.session() == session) && updateScreenView() && perMonitor())
		return redrawView(); /* every window, whole: more than this one may show another part */

	if (!_multimonWindowed && window.serverSource())
	{
		if (!surface)
			return true;
		if (!window.drawServerSource(surface, rects))
			return false;
		window.updateSurface((&window == overlayWindow()) ? &_overlay : nullptr);
		gpuVideoNotShown("a window shows a server screen as its source");
		return true;
	}

	if (useLocalScale())
	{
		/* a /multimon window keeps its place in the session for the way back */
		if (!_multimonWindowed)
		{
			window.setOffsetX(0);
			window.setOffsetY(0);
			if (gdi->width < size.w)
			{
				window.setOffsetX((size.w - gdi->width) / 2);
			}
			if (gdi->height < size.h)
			{
				window.setOffsetY((size.h - gdi->height) / 2);
			}
		}

		const auto part = viewPart(session.width, session.height);
		const auto f = localFit(window, session.width, session.height);
		/* a new fit (the session or the window changed size): clear the bars, which may hold
		 * the last fit's picture, and draw the whole session at its new place */
		const bool moved = _viewChanged || (f.scaleX != _localScale.x) ||
		                   (f.scaleY != _localScale.y) || (f.offsetX != _localOffset.x) ||
		                   (f.offsetY != _localOffset.y);
		if (viewOnly && !moved)
		{
			/* the picture stays, the pointer in it moved */
			if (_pointerDirty == window.id())
				drawPointer();
			return true;
		}
		_viewChanged = false;
		_localScale = { f.scaleX, f.scaleY };
		_localOffset = { f.offsetX, f.offsetY };
		const bool zoomed = viewOnly || _zoom.enlarged(wholeFit(window, part.size), part.size);
		if (moved && !window.fill())
			return false;
		/* the rest of the session lies beside the picked screen: it never shows in the bars */
		if (_partShown)
		{
			const auto at = sdl::view::shownAt(f, part, fitSize(window));
			if (!window.setClip(SDL_Rect{ at.x, at.y, at.size.width, at.size.height }))
				return false;
		}
		const std::vector<SDL_Rect> all; /* empty: the whole session */
		const auto& todo = moved ? all : rects;
		if (zoomed)
		{
			gpuVideoNotShown("the picture is enlarged");
			if (!window.drawWhole(surface, _localScale, _localOffset, rects, viewOnly))
				return false;
		}
		else if (sdl::hidpi::isOneToOne(f))
		{
			/* the window has the session's size (/size without /dynamic-resolution): pixel
			 * for pixel at the fit's place, the GPU's video too */
			const SDL_Point at = { static_cast<int>(f.offsetX), static_cast<int>(f.offsetY) };
			if (!window.drawRects(surface, at, todo))
				return false;
			_gpuVideo.blit(window.renderer(), window.renderTarget(), at, todo);
		}
		else
		{
			gpuVideoNotShown("the session is scaled to the window");
			if (!window.drawScaledRects(surface, _localScale, _localOffset, todo))
				return false;
		}
		if (!window.setClip(std::nullopt))
			return false;
	}
	else
	{
		const auto m = mapping(window);
		if ((m.scaleX == 1.0f) && (m.scaleY == 1.0f))
		{
			if (!window.drawRects(surface, SDL_Point{ m.offsetX, m.offsetY }, rects))
				return false;
			/* over the GDI's pixels, which miss what the GPU drew */
			_gpuVideo.blit(window.renderer(), window.renderTarget(),
			               SDL_Point{ m.offsetX, m.offsetY }, rects);
		}
		else
		{
			gpuVideoNotShown("the session is scaled in the window");
			if (!window.drawMappedRects(surface, m, rects))
				return false;
		}
	}

	placePointer(window);
	window.updateSurface((&window == overlayWindow()) ? &_overlay : nullptr);
	return true;
}

static Uint32 fingerTimer(void* userdata, SDL_TimerID /* id */, Uint32 /* interval */)
{
	const sdl::events::Of of(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(userdata)));
	std::ignore = sdl_push_user_event(SDL_EVENT_USER_FINGERS);
	return 0;
}

/* the session's place in the window as it is drawn next (the zoom may have moved on already) */
sdl::hidpi::Fit SdlContext::shownFit(SdlWindow& window)
{
	const auto gdi = context()->gdi;
	if (!gdi)
		return {};
	if (useLocalScale())
		return localFit(window, static_cast<int32_t>(gdi->width),
		                static_cast<int32_t>(gdi->height));
	const auto m = mapping(window);
	return { m.scaleX, m.scaleY, static_cast<float>(m.offsetX) * m.scaleX,
		     static_cast<float>(m.offsetY) * m.scaleY };
}

bool SdlContext::drawsPointer() const
{
	return sdl::hidpi::onMobile || (_finger == sdl::view::Finger::Pointer);
}

void SdlContext::pointerImage()
{
	const auto serial = _pointerImage.serial + 1;
	_pointerImage = {};
	if (_cursorType == CURSOR_IMAGE)
		_pointerImage = sdl_Pointer_Image(_cursor.get());
	if (_pointerImage.pixels.empty())
		_pointerImage = sdl::view::arrow();
	_pointerImage.serial = serial;
}

/* where the window draws the pointer, from its next present on */
void SdlContext::placePointer(SdlWindow& window)
{
	const auto gdi = context()->gdi;
	if (_pointerWindow == 0)
	{
		if (auto* first = overlayWindow())
			_pointerWindow = first->id();
	}
	/* hidden by the server's word only: one that told nothing yet has a pointer all the same */
	const bool hidden = _cursorTold && (_cursorType == CURSOR_NULL);
	const bool shows = !_mouseSystem && ((_finger == sdl::view::Finger::Pointer) || _mouseOwn);
	if (!shows || hidden || !gdi || (window.id() != _pointerWindow))
	{
		window.setPointer(nullptr, pixelFormat(), {});
		return;
	}
	const auto fit = shownFit(window);
	const auto at = _pointer.atOr(fit, fitSize(window));
	if (_pointerImage.pixels.empty())
		pointerImage();
	const float density = SDL_GetWindowPixelDensity(window.window());
	window.setPointer(&_pointerImage, pixelFormat(),
	                  sdl::view::pointerRect(sdl::view::toWindow(fit, at), _pointerImage.spot,
	                                         _pointerImage.size, fit.scaleX,
	                                         (density > 0.0F) ? density : 1.0F));
}

void SdlContext::drawPointer()
{
	auto* window = getWindowForId(_pointerWindow);
	if (!window || !isConnected())
		return;
	placePointer(*window);
	window->updateSurface((window == overlayWindow()) ? &_overlay : nullptr);
}

/* an enlarged picture goes where the pointer goes, a thumb's width from the edge */
void SdlContext::followPointer(SdlWindow& window)
{
	const auto gdi = context()->gdi;
	if (!gdi || !useLocalScale())
		return;
	const auto part = viewPart(static_cast<int32_t>(gdi->width), static_cast<int32_t>(gdi->height));
	const float density = SDL_GetWindowPixelDensity(window.window());
	constexpr float thumb = 60.0F;
	const auto at = _pointer.at();
	if (_zoom.follow(wholeFit(window, part.size), part.size, fitSize(window),
	                 { at.x - static_cast<float>(part.x), at.y - static_cast<float>(part.y) },
	                 thumb * ((density > 0.0F) ? density : 1.0F)))
		_zoomDirty = window.id();
}

void SdlContext::slidePointer(SDL_WindowID id, const SDL_FPoint& by)
{
	auto* window = getWindowForId(id);
	const auto gdi = context()->gdi;
	if (!window || !gdi)
		return;
	if (_pointerWindow != id)
	{
		if (auto* old = getWindowForId(_pointerWindow))
			old->setPointer(nullptr, pixelFormat(), {});
		_pointerWindow = id;
	}
	_pointer.slide({ by.x, by.y }, shownFit(*window),
	               viewPart(static_cast<int32_t>(gdi->width), static_cast<int32_t>(gdi->height)),
	               fitSize(*window), SDL_GetTicks());
	followPointer(*window);
	_pointerDirty = id;
}

sdl::view::Finger SdlContext::finger() const
{
	return _finger;
}

bool SdlContext::setFinger(sdl::view::Finger finger)
{
	if (finger == _finger)
		return true;
	/* what the fingers hold down is let go as they held it */
	const auto id = (_pointerWindow != 0) ? _pointerWindow : _topBarWindow;
	const auto rest = _touchGestures.cancel();
	if (isConnected() && !SdlTouch::run(this, id, rest))
		return false;
	_finger = finger;
	WLog_Print(_log, WLOG_INFO, "finger: %s", sdl::view::fingerWord(finger).c_str());
#if defined(SDL_PLATFORM_IOS)
	sdl::ios::rememberFinger(finger == sdl::view::Finger::Pointer);
#endif
	if (!isConnected())
		return true;
	if (!restoreCursor())
		return false;
	drawPointer();
	return true;
}

SDL_Point SdlContext::fingerPlace(SDL_WindowID id, const SDL_FPoint& pos)
{
	if (_finger == sdl::view::Finger::Touch)
	{
		/* the pointer is where the last tap was, should it be wanted */
		const auto p = touchToSession(id, pos);
		_pointer.place({ static_cast<float>(p.x), static_cast<float>(p.y) });
		return p;
	}
	return pointerPlace(id);
}

SDL_Point SdlContext::pointerPlace(SDL_WindowID id)
{
	/* a press before the first slide is where the pointer shows */
	if (auto* window = getWindowForId(id); window && !_pointer.placed())
		_pointer.place(_pointer.atOr(shownFit(*window), fitSize(*window)));
	const auto at = _pointer.at();
	SDL_Point p{ static_cast<int>(std::floor(at.x)), static_cast<int>(std::floor(at.y)) };
	const auto gdi = context()->gdi;
	if (gdi && (gdi->width > 0) && (gdi->height > 0))
	{
		p.x = std::clamp(p.x, 0, static_cast<int>(gdi->width) - 1);
		p.y = std::clamp(p.y, 0, static_cast<int>(gdi->height) - 1);
	}
	return p;
}

bool SdlContext::fingerTick()
{
	_fingerDue = 0;
	if (!runMouse(_mouse.tick(SDL_GetTicks())))
		return false;
	const auto actions = _touchGestures.tick(SDL_GetTicks());
	if (isConnected() &&
	    (!SdlTouch::run(this, _pointerWindow, actions) || !_input.repeatTick(SDL_GetTicks())))
		return false;
	fingerSchedule();
	return true;
}

void SdlContext::fingerSchedule()
{
	auto due = _touchGestures.deadline();
	const auto repeat = _input.repeatDue();
	if (repeat && (!due || (*repeat < *due)))
		due = repeat;
	const auto mouse = _mouse.deadline();
	if (mouse && (!due || (*mouse < *due)))
		due = mouse;
	if (!due || ((_fingerDue != 0) && (_fingerDue <= *due)))
		return;
	const uint64_t now = SDL_GetTicks();
	const auto wait = (*due > now) ? (*due - now) : 1;
	if (SDL_AddTimer(static_cast<Uint32>(wait), fingerTimer,
	                 reinterpret_cast<void*>(static_cast<uintptr_t>(_session))) != 0)
		_fingerDue = *due;
	else
		WLog_Print(_log, WLOG_WARN, "finger: no timer: %s", SDL_GetError());
}

bool SdlContext::sendRow(const std::vector<sdl::keys::Event>& events)
{
	bool rc = true;
	for (const auto& e : events)
	{
		_input.rowKey(e.code, e.down, SDL_GetTicks());
		if (isConnected())
			rc &= sdl::utils::inputSent(
			    context(), _log,
			    freerdp_input_send_keyboard_event_ex(context()->input, e.down, FALSE, e.code),
			    "key row");
	}
	fingerSchedule();
#if defined(SDL_PLATFORM_IOS)
	sdl::ios::keyRowLit(_keyRow.lit());
#endif
	return rc;
}

bool SdlContext::keyRowTouch(size_t index, bool down)
{
	if (!isConnected())
		return true;
	return sendRow(_keyRow.touch(index, down));
}

bool SdlContext::keyRowUsed()
{
	return (_keyRow.lit() == 0) || sendRow(_keyRow.used());
}

void SdlContext::mouseChanged()
{
#if defined(SDL_PLATFORM_IOS)
	auto* window = overlayWindow();
	if (!window || !sdl::ios::phone())
		return;
	_mousePhone = true;
	sdl::ios::watchMouse(window->window());
	if (SDL_HasMouse() != _mouseHere)
	{
		_mouseHere = SDL_HasMouse();
		_mouse.here(_mouseHere);
		_mouseFingers.clear();
		WLog_Print(_log, WLOG_INFO, "mouse: %s", _mouseHere ? "here" : "gone");
	}
	showMouse();
#endif
}

void SdlContext::showMouse()
{
	auto* window = overlayWindow();
	if (!_mousePhone || !window)
		return;
	if (_mouseSaid != _mouse.way())
	{
		_mouseSaid = _mouse.way();
		WLog_Print(_log, WLOG_INFO, "mouse: it comes as %s", sdl::mouse::word(_mouseSaid).c_str());
	}
	if (const auto& pair = _mouse.pair(); pair && (!_mousePair || (*_mousePair != pair->together)))
	{
		_mousePair = pair->together;
		if (!pair->together)
			WLog_Print(_log, WLOG_INFO, "mouse: a press came as a button only");
		else
			WLog_Print(_log, WLOG_INFO,
			           "mouse: a press came as a button and as a finger, the %s first, %" PRIu64
			           " ms apart: one press",
			           pair->buttonFirst ? "button" : "finger", pair->apart);
	}
	/* SDL asks iOS for the lock, and tells the movements, in its relative mode only. There it
	 * keeps the places to itself. */
	if (_mouse.wantsLock() != _mouseRelative)
	{
		_mouseRelative = _mouse.wantsLock();
		if (!SDL_SetWindowRelativeMouseMode(window->window(), _mouseRelative))
			WLog_Print(_log, WLOG_WARN, "mouse: relative mode: %s", SDL_GetError());
#if defined(SDL_PLATFORM_IOS)
		sdl::ios::watchMouse(window->window());
#endif
	}
	const bool system = _mouse.systemPointer();
	const bool own = _mouse.ownPointer();
	if (!_mouse.here() || own)
	{
		_mouseAt.reset();
		if (_barStrip > 0.0F)
			_zoomDirty = window->id();
		_barStrip = 0.0F;
	}
	if ((system == _mouseSystem) && (own == _mouseOwn))
		return;
	_mouseSystem = system;
	_mouseOwn = own;
	WLog_Print(_log, WLOG_INFO, "mouse: the pointer shown is %s",
	           system ? "the system's" : (own ? "the client's" : "the finger's"));
	/* SDL hides the system's over its view with its own cursor */
	if (system || (_finger != sdl::view::Finger::Pointer))
		std::ignore = SDL_ShowCursor();
	else
		std::ignore = SDL_HideCursor();
#if defined(SDL_PLATFORM_IOS)
	sdl::ios::pointerStyleChanged(window->window());
#endif
	drawPointer();
}

void SdlContext::mouseEdge(SdlWindow& window, const sdl::view::Point& at, bool left)
{
	const auto gdi = context()->gdi;
	if (!gdi || !useLocalScale())
		return;
	const float density = SDL_GetWindowPixelDensity(window.window());
	const float d = (density > 0.0F) ? density : 1.0F;
	constexpr float thumb = 60.0F;
	const float band = thumb * d;
	const auto size = fitSize(window);
	const auto width = static_cast<float>(size.width);
	const auto height = static_cast<float>(size.height);
	const sdl::view::Point was = _mouseAt.value_or(sdl::view::Point{ width / 2, height / 2 });
	sdl::view::Point now{ at.x * d, at.y * d };
	_mouseAt = now;

	float strip = 0.0F;
	int h = 0;
	SDL_Rect safe = {};
	if (SDL_GetWindowSafeArea(window.window(), &safe) &&
	    SDL_GetWindowSize(window.window(), nullptr, &h))
		strip = static_cast<float>(h - safe.y - safe.h) * d;
	if (left)
	{
		/* it went on over an edge, to where iOS does not tell it */
		if ((strip > 0.0F) && (now.y > height - strip - (band / 2)) && (_barStrip != strip))
		{
			WLog_Print(_log, WLOG_INFO, "mouse: gone at the home bar, the picture goes above it");
			_barStrip = strip;
			_zoomDirty = window.id();
		}
		const auto over = [band](float v, float end, float more)
		{
			if (v < band / 2)
				return 0.0F;
			return (v > end - more - (band / 2)) ? end : v;
		};
		now = { over(now.x, width, 0.0F), over(now.y, height, strip) };
	}
	else if ((_barStrip > 0.0F) && (now.y < height - _barStrip - (2 * band)))
	{
		_barStrip = 0.0F;
		_zoomDirty = window.id();
	}
	const auto part =
	    viewPart(static_cast<int32_t>(gdi->width), static_cast<int32_t>(gdi->height)).size;
	if (_zoom.edge(wholeFit(window, part), part, size, was, now, band))
		_zoomDirty = window.id();
}

bool SdlContext::mouseAct(const sdl::mouse::Action& action)
{
	using Kind = sdl::mouse::Action::Kind;
	auto* window = overlayWindow();
	if (!window)
		return true;
	const auto id = window->id();

	const auto own = [&](bool down)
	{
		const auto p = pointerPlace((_pointerWindow != 0) ? _pointerWindow : id);
		SDL_MouseButtonEvent ev = {};
		ev.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
		ev.windowID = id;
		ev.button = action.button;
		ev.down = down;
		ev.x = static_cast<float>(p.x);
		ev.y = static_cast<float>(p.y);
		/* a press first says where the pointer is (SdlTouch::run has why) */
		return sdl::utils::inputSent(
		           context(), _log,
		           freerdp_client_send_button_event(common(), FALSE, PTR_FLAGS_MOVE, p.x, p.y),
		           "mouse move") &&
		       SdlTouch::handleEvent(this, ev);
	};
	const auto moved = [&]()
	{
		SDL_Event ev = {};
		ev.motion.type = SDL_EVENT_MOUSE_MOTION;
		ev.motion.windowID = id;
		ev.motion.x = action.at.x;
		ev.motion.y = action.at.y;
		const bool rc = pointerMoved(ev.motion);
		/* the fingers of Pointer mode go on from here */
		if (eventToPixelCoordinates(id, ev))
		{
			const auto p = touchToSession(id, { ev.motion.x, ev.motion.y });
			_pointer.place({ static_cast<float>(p.x), static_cast<float>(p.y) });
		}
		return rc;
	};
	const auto pressed = [&](bool down)
	{
		SDL_MouseButtonEvent ev = {};
		ev.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
		ev.windowID = id;
		ev.button = action.button;
		ev.down = down;
		ev.x = action.at.x;
		ev.y = action.at.y;
		return (!down || moved()) && pointerPressed(ev);
	};

	switch (action.kind)
	{
		case Kind::Move:
			mouseEdge(*window, action.at, false);
			return flushZoom() && moved();
		case Kind::Jump:
		{
			const float density = SDL_GetWindowPixelDensity(window->window());
			const float d = (density > 0.0F) ? density : 1.0F;
			_mouseAt = sdl::view::Point{ action.at.x * d, action.at.y * d };
			return moved();
		}
		case Kind::Edge:
			mouseEdge(*window, action.at, true);
			return flushZoom();
		case Kind::Press:
			return pressed(true);
		case Kind::Release:
			return pressed(false);
		case Kind::Slide:
		{
			/* the moves are in points, the picture's place in pixels */
			const float density = SDL_GetWindowPixelDensity(window->window());
			const float d = (density > 0.0F) ? density : 1.0F;
			std::ignore = pointerPlace(id);
			slidePointer(id, { action.at.x * d, action.at.y * d });
			const auto p = pointerPlace(id);
			return sdl::utils::inputSent(
			           context(), _log,
			           freerdp_client_send_button_event(common(), FALSE, PTR_FLAGS_MOVE, p.x, p.y),
			           "mouse move") &&
			       flushZoom();
		}
		case Kind::PressOwn:
			return own(true);
		case Kind::ReleaseOwn:
			return own(false);
		case Kind::Replay:
		case Kind::Forget:
		{
			const auto held = std::move(_mouseFingers);
			_mouseFingers.clear();
			bool rc = true;
			for (const auto& ev : held)
			{
				if (static_cast<int64_t>(ev.fingerID) != action.finger)
					_mouseFingers.push_back(ev);
				else if (action.kind == Kind::Replay)
					rc &= fingerMoved(ev);
			}
			return rc;
		}
		case Kind::Lost:
			WLog_Print(_log, WLOG_INFO, "mouse: button %d outside the picture, not sent",
			           static_cast<int>(action.button));
			return true;
	}
	return true;
}

bool SdlContext::runMouse(const std::vector<sdl::mouse::Action>& actions)
{
	bool rc = true;
	if (isConnected())
	{
		for (const auto& action : actions)
			rc &= mouseAct(action);
	}
	showMouse();
	fingerSchedule();
	return ((_zoomDirty == 0) || flushZoom()) && rc;
}

bool SdlContext::mouseTold(const SDL_UserEvent& ev)
{
	const auto number = [](const void* data)
	{ return static_cast<float>(reinterpret_cast<intptr_t>(data)) / 64.0F; };
	const sdl::view::Point p{ number(ev.data1), number(ev.data2) };
	const auto now = SDL_GetTicks();
	switch (static_cast<sdl::mouse::Told>(ev.code))
	{
		case sdl::mouse::Told::HoverEnd:
			_mouse.hoverEnd(now);
			break;
		case sdl::mouse::Told::Hover:
			return runMouse(_mouse.hover(p, now));
		case sdl::mouse::Told::Moved:
			_mouse.told(p);
			break;
		case sdl::mouse::Told::Locked:
			if (!_mouseLock || (*_mouseLock != p.x))
				WLog_Print(_log, WLOG_INFO, "mouse: the system's pointer is %s",
				           (p.x > 0.0F) ? "locked"
				                        : ((p.x < 0.0F) ? "not lockable here" : "not locked"));
			_mouseLock = p.x;
			_mouse.locked(p.x > 0.0F, now);
			break;
	}
	return runMouse({});
}

void SdlContext::pressed(const SDL_Point& at)
{
	_pressed = at;
}

void SdlContext::coverView(SdlWindow& window)
{
	const auto gdi = context()->gdi;
	if (!gdi || !useLocalScale())
		return;
	const auto part = viewPart(static_cast<int32_t>(gdi->width), static_cast<int32_t>(gdi->height));
	const float density = SDL_GetWindowPixelDensity(window.window());
	const float d = (density > 0.0F) ? density : 1.0F;
	std::optional<sdl::view::Point> place;
	if (_pressed)
	{
		/* pressed on another of the server's screens: nothing to show of it here */
		const sdl::view::Point at{ static_cast<float>(_pressed->x),
			                       static_cast<float>(_pressed->y) };
		const auto in = sdl::view::inPart(part, at);
		if ((in.x == at.x) && (in.y == at.y))
			place = { at.x - static_cast<float>(part.x), at.y - static_cast<float>(part.y) };
	}
	constexpr float thumb = 60.0F;
	if (_zoom.cover(wholeFit(window, part.size), part.size, fitSize(window),
	                static_cast<float>(_keyboardPoints) * d, place, thumb * d))
		_zoomDirty = window.id();
	/* the pointer may be where the keyboard was: it stays in view */
	if ((_keyboardPoints == 0) && (_finger == sdl::view::Finger::Pointer) && _pointer.placed())
		followPointer(window);
}

bool SdlContext::keyboardCovers(int points)
{
	auto* window = overlayWindow();
	if (points == _keyboardPoints)
		return true;
	_keyboardPoints = points;
	if (!window)
		return true;
	/* the round buttons stand above it */
	if (_panel)
		topBarRedraw();
	coverView(*window);
	if (!flushZoom())
		return false;
	WLog_Print(
	    _log, WLOG_INFO,
	    "keyboard: covers %d points, the picture at %.0f,%.0f, %.2f pixels per session pixel",
	    points, static_cast<double>(_localOffset.x), static_cast<double>(_localOffset.y),
	    static_cast<double>(_localScale.x));
	return true;
}

bool SdlContext::keyboardAdded()
{
	auto* window = overlayWindow();
	if (_panel && sdl::hidpi::onMobile)
		topBarRedraw();
	if (!sdl::hidpi::onMobile || !window || !SDL_TextInputActive(window->window()))
		return true;
	WLog_Print(_log, WLOG_INFO, "keyboard: a hardware keyboard is here");
	return toggleScreenKeyboard(window->id());
}

bool SdlContext::letGo()
{
	const auto rest = _touchGestures.cancel();
	const bool fingers = !isConnected() || SdlTouch::run(this, _pointerWindow, rest);
	const bool row = sendRow(_keyRow.release());
	const bool held = runMouse(_mouse.letGo());
	return _input.letGo() && row && fingers && held;
}

sdl::touch::Gestures& SdlContext::touchGestures()
{
	return _touchGestures;
}

SDL_Point SdlContext::touchToSession(SDL_WindowID id, const SDL_FPoint& pos) const
{
	float x = pos.x;
	float y = pos.y;
	toDesktop(id, x, y);
	return { static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)) };
}

void SdlContext::zoomView(SDL_WindowID id, const SDL_FPoint& from, const SDL_FPoint& to,
                          float factor)
{
	auto* window = getWindowForId(id);
	const auto gdi = context()->gdi;
	if (!window || !gdi || !useLocalScale())
		return;
	const auto size =
	    viewPart(static_cast<int32_t>(gdi->width), static_cast<int32_t>(gdi->height)).size;
	const auto whole = wholeFit(*window, size);
	if (_zoom.move(whole, size, fitSize(*window), { from.x, from.y }, { to.x, to.y }, factor))
	{
		_zoomDirty = id;
		_zoomLog = true;
	}
}

bool SdlContext::flushZoom()
{
	if ((_zoomDirty != 0) || (_pointerDirty != 0))
	{
		/* a phone tells 120 places a second for each finger: only the newest is drawn */
		if (SDL_HasEvent(SDL_EVENT_FINGER_MOTION))
			return true;
		auto* window = getWindowForId(_zoomDirty);
		/* the picture is drawn with the pointer in it */
		const bool pointerToo = _pointerDirty == _zoomDirty;
		if ((_pointerDirty != 0) && !pointerToo)
			drawPointer();
		_zoomDirty = 0;
		const bool ok = !window || drawToWindow(*window, {}, true);
		_pointerDirty = 0;
		if (!ok)
			return false;
	}
	if (_zoomLog && _touchGestures.idle())
	{
		_zoomLog = false;
		WLog_Print(_log, WLOG_INFO, "zoom: %.2f pixels per session pixel, the picture at %.0f,%.0f",
		           static_cast<double>(_localScale.x), static_cast<double>(_localOffset.x),
		           static_cast<double>(_localOffset.y));
	}
	return true;
}

bool SdlContext::toggleScreenKeyboard(SDL_WindowID id)
{
	auto* window = getWindowForId(id);
	if (!window && !_windows.empty())
		window = &_windows.begin()->second;
	if (!window)
		return true;
	auto* w = window->window();
	if (SDL_TextInputActive(w))
	{
		WLog_Print(_log, WLOG_INFO, "keyboard: hidden");
		return sendRow(_keyRow.release()) && SDL_StopTextInput(w);
	}
	/* typed as on a desktop keyboard: no capital letter or correction the user did not type,
	 * Return is a key (it does not close the keyboard) */
	auto props = SDL_CreateProperties();
	SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_TYPE_NUMBER, SDL_TEXTINPUT_TYPE_TEXT);
	SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_CAPITALIZATION_NUMBER, SDL_CAPITALIZE_NONE);
	SDL_SetBooleanProperty(props, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, false);
	SDL_SetBooleanProperty(props, SDL_PROP_TEXTINPUT_MULTILINE_BOOLEAN, true);
#if defined(SDL_PLATFORM_IOS)
	sdl::ios::watchKeyboard(w);
#endif
	const bool rc = SDL_StartTextInputWithProperties(w, props);
	SDL_DestroyProperties(props);
	if (!rc)
	{
		WLog_Print(_log, WLOG_WARN, "keyboard: %s", SDL_GetError());
		return true;
	}
#if defined(SDL_PLATFORM_IOS)
	/* raw keys only: the remote computer's own input method composes Chinese or Japanese */
	const auto language = sdl::ios::rawKeyboard(w);
	WLog_Print(_log, language.empty() ? WLOG_WARN : WLOG_INFO, "keyboard: shown, %s",
	           language.empty() ? "SDL's text field not found: the phone's own keyboard"
	                            : ("raw (ASCII), " + language).c_str());
#else
	WLog_Print(_log, WLOG_INFO, "keyboard: shown");
#endif
	return true;
}

SdlWindow* SdlContext::overlayWindow()
{
	/* RemoteApp windows are the server's, so v1 has no overlay there */
	if (_rail.enabled() || _windows.empty())
		return nullptr;
	/* /multimon out of full screen: the one window shown */
	if (_multimonWindowed)
	{
		if (auto kept = getWindowForId(_multimonKept))
			return kept;
	}
	/* following the server, a screen without a server monitor is hidden */
	for (auto& entry : _windows)
	{
		if (!entry.second.parked())
			return &entry.second;
	}
	return &_windows.begin()->second;
}

namespace
{
	Uint32 topBarTimer(void* userdata, SDL_TimerID /* id */, Uint32 /* interval */)
	{
		const sdl::events::Of of(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(userdata)));
		std::ignore = sdl_push_user_event(SDL_EVENT_USER_TOPBAR);
		return 0;
	}
} // namespace

SdlWindow* SdlContext::topBarHost()
{
	if ((!_topBar && !_panel) || (_topBarWindow == 0))
		return nullptr;
	return getWindowForId(_topBarWindow);
}

/* the bar goes to the window the pointer is in; the others draw nothing of it */
void SdlContext::topBarAttach(SDL_WindowID id)
{
	if ((!_topBar && !_panel) || (id == _topBarWindow) || !getWindowForId(id))
		return;
	_topBarWindow = id;
	topBarSpread();
}

/* every window knows the bar: the pointer's draws it, the others nothing, with a window of its own
 * per server screen (/server-screens:...,windows) or per client screen (/multimon). One bar
 * state for the whole client: shown or hidden, pinned or not. */
void SdlContext::topBarSpread()
{
	if (!_topBar && !_panel)
		return;
	for (auto& [id, window] : _windows)
	{
		const bool bars = (id == _topBarWindow);
		if (window.hasTopBar() && (window.barsWindow() == bars))
			continue;
		if (_panel)
			window.setPanel(_panel.get(), bars);
		else
			window.setTopBar(_topBar.get(), bars);
		if (!bars && isConnected())
			window.updateSurface((&window == overlayWindow()) ? &_overlay : nullptr);
	}
	topBarRedraw();
}

void SdlContext::topBarState()
{
	if (!_topBar)
		return;
	const auto* settings = context()->settings;
	const auto info = _overlay.barInfo();
	sdl::topbar::State state;
	state.fit = _partShown || (_view == sdl::hidpi::View::Fit);
	state.ownView = ownView();
	state.ownScreen = _screenPick.shown().number;
	if (severalPicks())
	{
		/* the bar's own display */
		const auto pick = _monitorPicks.find(_topBarWindow);
		const auto* window = getWindowForId(_topBarWindow);
		if (window && window->ownSource() && (pick != _monitorPicks.end()))
			state.ownScreen = pick->second;
	}
	state.fullscreen = fullscreen();
	state.info = _overlay.visible();
	state.usb = freerdp_dynamic_channel_collection_find(settings, URBDRC_CHANNEL_NAME) != nullptr;
	state.camera =
	    freerdp_dynamic_channel_collection_find(settings, RDPECAM_CHANNEL_NAME) != nullptr;
	state.live = sdl::topbar::shortPair(info.live);
	state.screens = info.screens;
	state.screensTold = !info.screens.empty();
	state.touch = sdl::hidpi::onMobile;
	state.lang = _barLang;
	state.pointer = _finger == sdl::view::Finger::Pointer;
#if defined(SDL_PLATFORM_IOS)
	state.files = sdl::ios::filesState() != sdl::ios::FilesState::Hidden;
	state.copying = sdl::ios::filesBusy();
	if (state.camera)
	{
		const auto now = sdl::ios::cameraLens();
		for (const auto& lens : sdl::ios::cameraLenses())
		{
			if (lens.id == now)
				state.lens = static_cast<uint32_t>(state.lenses.size());
			state.lenses.push_back(lens.name);
		}
	}
#endif
	if (auto* host = topBarHost())
		state.keyboard = SDL_TextInputActive(host->window());
	if (state.touch)
	{
		const auto fingers = fingerView();
		state.fit = fingers.fit;
		state.actual = fingers.actual;
		state.canActual = fingers.canActual;
	}
	_topBar->setState(std::move(state));
}

SdlContext::FingerView SdlContext::fingerView()
{
	FingerView view;
	auto* host = topBarHost();
	const auto gdi = context()->gdi;
	if (!host || !gdi)
		return view;
	const auto size =
	    viewPart(static_cast<int32_t>(gdi->width), static_cast<int32_t>(gdi->height)).size;
	const auto whole = wholeFit(*host, size);
	const auto now = _zoom.apply(whole, size, fitSize(*host));
	view.fit = !_zoom.enlarged(whole, size);
	view.actual = !view.fit && (std::fabs(now.scaleX - 1.0F) < 0.01F);
	view.canActual = whole.scaleX < 0.99F;
	return view;
}

void SdlContext::topBarRedraw()
{
	auto* host = topBarHost();
	if (!host || !isConnected())
		return;
	if (_panel)
		panelState();
	else
		topBarState();
	host->updateSurface((host == overlayWindow()) ? &_overlay : nullptr);
}

void SdlContext::topBarSchedule()
{
	const uint64_t now = SDL_GetTicks();
	auto due = _panel ? _panel->deadline() : (_topBar ? _topBar->deadline() : std::nullopt);
	/* an open bar or panel follows the session: the screens, the pair */
	if ((_topBar && _topBar->open()) || (_panel && _panel->open()))
		due = due ? std::min<uint64_t>(*due, now + 1000) : now + 1000;
	/* the answer comes in a file */
	if (_codecKeeper.waiting())
		due = due ? std::min<uint64_t>(*due, now + 100) : now + 100;
	barTimer(due);
}

void SdlContext::barTimer(std::optional<uint64_t> due)
{
	const uint64_t now = SDL_GetTicks();
	if (!due || ((_topBarDue != 0) && (_topBarDue <= *due)))
		return;
	const auto wait = (*due > now) ? (*due - now) : 1;
	if (SDL_AddTimer(static_cast<Uint32>(std::min<uint64_t>(wait, UINT32_MAX)), topBarTimer,
	                 reinterpret_cast<void*>(static_cast<uintptr_t>(_session))) != 0)
		_topBarDue = *due;
}

void SdlContext::slowLink(uint32_t averageMs)
{
	const auto text = sdl::slowlink::text(averageMs);
	WLog_Print(_log, WLOG_WARN, "%s", text.c_str());
	topBarNote(text, sdl::slowlink::noteMs);
}

void SdlContext::topBarNote(const std::string& text, uint64_t forMs)
{
	if (_parked)
		_parkedNote = text;
	if (_panel)
		_panel->note(text, SDL_GetTicks(), forMs);
	else if (_topBar)
		_topBar->note(text, SDL_GetTicks(), forMs);
	else
		return;
	topBarRedraw();
	topBarSchedule();
}

bool SdlContext::placeWindowed(SdlWindow& window)
{
	auto gdi = context()->gdi;
	if (!gdi)
		return false;
	SDL_Rect area = {};
	const auto display = SDL_GetDisplayForWindow(window.window());
	if (!SDL_GetDisplayUsableBounds(display, &area) || (area.w <= 0) || (area.h <= 0))
		std::ignore = SDL_GetDisplayBounds(display, &area);
	const auto [w, h] = sdl::hidpi::windowedSize(area.w, area.h, static_cast<int32_t>(gdi->width),
	                                             static_cast<int32_t>(gdi->height));
	if ((w <= 0) || (h <= 0) || !SDL_SetWindowSize(window.window(), w, h))
		return false;
	/* Wayland places windows itself and refuses this */
	std::ignore = SDL_SetWindowPosition(window.window(), area.x + (area.w - w) / 2,
	                                    area.y + (area.h - h) / 2);
	WLog_Print(_log, WLOG_INFO, "full screen: left, the window gets %dx%d of the display's %dx%d",
	           w, h, area.w, area.h);
	return true;
}

void SdlContext::firstWindowed(SdlWindow& window)
{
	const auto settings = context()->settings;
	if (sdl::hidpi::inBrowser || sdl::hidpi::onMobile || _rail.enabled() || !isConnected() ||
	    !freerdp_settings_get_bool(settings, FreeRDP_Fullscreen) ||
	    freerdp_settings_get_bool(settings, FreeRDP_UseMultimon) || window.hadWindowedSize())
		return;
	/* in full screen again already, or the window manager gave it a size of its own */
	if ((SDL_GetWindowFlags(window.window()) &
	     (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) != 0)
		return;
	if (!placeWindowed(window))
		return;
	window.setHadWindowedSize();
	window.resizeable(true);
}

void SdlContext::fullscreenChanged(SDL_WindowID id, bool enter)
{
	/* a lone window follows what the window manager did; the /multimon windows are the
	 * client's to move together */
	if (auto window = getWindowForId(id); window && (_windows.size() == 1))
	{
		_fullscreen = enter;
		if (!enter)
			firstWindowed(*window);
	}
	/* the window has its new size: its picture again, nothing waits for the server's next */
	std::ignore = redrawView();
	topBarReveal();
}

void SdlContext::topBarReveal()
{
	if (_panel && _panel->wake(SDL_GetTicks()))
		topBarRedraw();
	if (_panel)
		topBarSchedule();
	if (!_topBar)
		return;
	if (_topBar->reveal(SDL_GetTicks()))
	{
		WLog_Print(_log, WLOG_INFO, "top bar: shown on a full screen change");
		topBarRedraw();
	}
	topBarSchedule();
}

void SdlContext::topBarTick()
{
	_topBarDue = 0;
	if (_panel)
		panelTick();
	if (!_topBar)
		return;
	const bool changed = _topBar->tick(SDL_GetTicks());
	if (changed || _topBar->open())
		topBarRedraw();
	topBarSchedule();
}

bool SdlContext::topBarMotion(SDL_WindowID id, float x, float y)
{
	if (_panel)
		return panelMotion(id, x, y);
	if (!_topBar)
		return false;
	topBarAttach(id);
	if (id != _topBarWindow)
		return false;
	if (_topBar->motion(x, y, SDL_GetTicks()))
		topBarRedraw();
	topBarSchedule();
	/* a drag that started in the session stays the session's */
	if (_topBarButtons == 0 && (SDL_GetMouseState(nullptr, nullptr) != 0))
		return false;
	return _topBar->covers(x, y);
}

void SdlContext::topBarLeave(SDL_WindowID id)
{
	if (_panel && (id == _topBarWindow))
		panelLeave();
	if (!_topBar || (id != _topBarWindow))
		return;
	if (_topBar->leave(SDL_GetTicks()))
		topBarRedraw();
	topBarSchedule();
}

bool SdlContext::topBarButton(const SDL_MouseButtonEvent& ev)
{
	if (_panel)
		return panelButton(ev);
	if (!_topBar || (ev.windowID != _topBarWindow))
		return false;
	const auto mask = SDL_BUTTON_MASK(ev.button);
	if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP)
	{
		if ((_topBarButtons & mask) == 0)
			return false;
		_topBarButtons &= ~mask;
		return true;
	}
	if (!_topBar->takes(ev.x, ev.y))
	{
		/* a press on the session closes an open list or question, and goes on */
		if (_topBar->press(ev.x, ev.y, SDL_GetTicks()).redraw)
			topBarRedraw();
		return false;
	}
	_topBarButtons |= mask;
	sdl::topbar::TopBar::Click click;
	if (ev.button == SDL_BUTTON_LEFT)
		click = _topBar->press(ev.x, ev.y, SDL_GetTicks());
	const bool rc = topBarRun(click);
	topBarRedraw();
	topBarSchedule();
	return rc;
}

bool SdlContext::topBarFinger(const SDL_TouchFingerEvent& ev, float x, float y)
{
	if (_panel)
		return panelFinger(ev, x, y);
	if (!_topBar)
		return false;
	if (ev.type != SDL_EVENT_FINGER_DOWN)
	{
		const bool ours = _topBarFingers.count(ev.fingerID) != 0;
		if (ours && (ev.type != SDL_EVENT_FINGER_MOTION))
		{
			_topBarFingers.erase(ev.fingerID);
			if (_topBar->touch() && _topBarFingers.empty())
			{
				/* one that the system took (it is over the app's edge) presses nothing */
				const bool lifted = ev.type == SDL_EVENT_FINGER_UP;
				topBarClick(
				    _topBar->release(lifted ? x : -1.0F, lifted ? y : -1.0F, SDL_GetTicks()));
			}
		}
		return ours;
	}
	topBarAttach(ev.windowID);
	if (ev.windowID != _topBarWindow)
		return false;
	if (!_topBar->takes(x, y))
	{
		/* a touch on the session closes an open list or question, and goes on */
		if (_topBar->press(x, y, SDL_GetTicks()).redraw)
			topBarRedraw();
		return false;
	}
	const bool first = _topBarFingers.empty();
	_topBarFingers.insert(ev.fingerID);
	if (!_topBar->touch())
		topBarClick(_topBar->press(x, y, SDL_GetTicks()));
	else if (first && _topBar->hold(x, y))
		topBarRedraw();
	return true;
}

void SdlContext::topBarClick(const sdl::topbar::TopBar::Click& click)
{
	const bool rc = topBarRun(click);
	topBarRedraw();
	topBarSchedule();
	if (!rc)
		WLog_Print(_log, WLOG_WARN, "top bar: the touch's action failed");
}

/* A phone's two views: the whole picture, or enlarged to a pixel of the session for each of the
 * phone's. Both are the fingers' zoom, so two of them move it and an enlarged one follows the
 * pointer. */
bool SdlContext::viewPhone(bool fit)
{
	auto* window = topBarHost();
	const auto gdi = context()->gdi;
	if (!window || !gdi)
		return true;
	const auto size =
	    viewPart(static_cast<int32_t>(gdi->width), static_cast<int32_t>(gdi->height)).size;
	const auto whole = wholeFit(*window, size);
	const auto frame = fitSize(*window);
	if (fit)
		_zoom.reset();
	else
	{
		const auto now = _zoom.apply(whole, size, frame);
		if (!(now.scaleX > 0.0F))
			return true;
		sdl::view::Point at{ static_cast<float>(frame.width) / 2.0F,
			                 static_cast<float>(frame.height) / 2.0F };
		if (_finger == sdl::view::Finger::Pointer)
			at = sdl::view::toWindow(shownFit(*window), _pointer.atOr(shownFit(*window), frame));
		std::ignore = _zoom.move(whole, size, frame, at, at, 1.0F / now.scaleX);
	}
	WLog_Print(_log, WLOG_INFO, "view: %s", fit ? "fit" : "1:1");
	_zoomDirty = window->id();
	_zoomLog = true;
	return flushZoom();
}

bool SdlContext::sendCtrlAltDel()
{
	auto* input = context()->input;
	for (const auto& [down, code] : { std::pair<BOOL, UINT32>{ TRUE, RDP_SCANCODE_LCONTROL },
	                                  { TRUE, RDP_SCANCODE_LMENU },
	                                  { TRUE, RDP_SCANCODE_DELETE },
	                                  { FALSE, RDP_SCANCODE_DELETE },
	                                  { FALSE, RDP_SCANCODE_LMENU },
	                                  { FALSE, RDP_SCANCODE_LCONTROL } })
	{
		if (!freerdp_input_send_keyboard_event_ex(input, down, FALSE, code))
			return false;
	}
	return true;
}

bool SdlContext::topBarRun(const sdl::topbar::TopBar::Click& click)
{
	using sdl::topbar::Action;
	switch (click.action)
	{
		case Action::View:
			WLog_Print(_log, WLOG_INFO, "top bar: view");
			return sdl::hidpi::onMobile ? viewPhone(click.fit) : toggleView();
		case Action::Info:
			WLog_Print(_log, WLOG_INFO, "top bar: info");
			if (!toggleOverlay())
				WLog_Print(_log, WLOG_WARN, "the overlay could not be shown, the session goes on");
			return true;
		case Action::Fullscreen:
			WLog_Print(_log, WLOG_INFO, "top bar: full screen");
			return toggleFullscreen();
		case Action::CtrlAltDel:
			WLog_Print(_log, WLOG_INFO, "top bar: Ctrl+Alt+Del");
			if (!sendCtrlAltDel())
				WLog_Print(_log, WLOG_WARN, "top bar: Ctrl+Alt+Del could not be sent");
			return true;
		case Action::Disconnect:
			WLog_Print(_log, WLOG_INFO, "top bar: disconnect");
			std::ignore = abortConnect();
			return true;
		case Action::Pin:
			WLog_Print(_log, WLOG_INFO, "top bar: %s", _topBar->pinned() ? "pinned" : "unpinned");
			return true;
		case Action::Keyboard:
			WLog_Print(_log, WLOG_INFO, "top bar: keyboard");
			return toggleScreenKeyboard(_topBarWindow);
		case Action::Finger:
		{
			using sdl::view::Finger;
			const bool pointer = _finger != Finger::Pointer;
			if (!setFinger(pointer ? Finger::Pointer : Finger::Touch))
				return false;
			topBarNote(sdl::topbar::fingerNote(pointer, _barLang));
			return true;
		}
#if defined(SDL_PLATFORM_IOS)
		case Action::Files:
			WLog_Print(_log, WLOG_INFO, "top bar: files");
			sdl::ios::filesMenu();
			return true;
		case Action::Lens:
		{
			const auto& lenses = sdl::ios::cameraLenses();
			if (click.screen < lenses.size())
			{
				const auto lens = lenses.at(click.screen);
				WLog_Print(_log, WLOG_INFO, "top bar: camera %s", lens.name.c_str());
				sdl::ios::pickLens(lens.id);
			}
			return true;
		}
#endif
		case Action::Screen:
		{
			if (ownView())
				return pickScreen(click.screen);
			std::vector<uint32_t> numbers;
			if ((click.screen != 0) && _screenWindows && _followsServer)
				/* a window per screen: a closed or unshown screen comes back in its own
				 * window beside the others; a shown one is shown alone */
				numbers = sdl_server_layout::barPick(shownScreens(), click.screen);
			else if (click.screen != 0)
				numbers.push_back(click.screen);
			else
			{
				for (const auto& screen : _overlay.barInfo().screens)
					numbers.push_back(screen.number);
			}
			/* asked for again: no longer closed */
			_closedScreens.erase(
			    std::remove_if(
			        _closedScreens.begin(), _closedScreens.end(), [&](uint32_t n)
			        { return std::find(numbers.begin(), numbers.end(), n) != numbers.end(); }),
			    _closedScreens.end());
			std::string list;
			for (const auto n : numbers)
				list += (list.empty() ? "" : ",") + std::to_string(n);
			WLog_Print(_log, WLOG_INFO, "top bar: show the server's screens %s", list.c_str());
			if (!numbers.empty())
				_overlay.requestScreens(std::move(numbers));
			return true;
		}
		default:
			return true;
	}
}

bool SdlContext::toggleOverlay()
{
	return showOverlay(!_overlay.visible());
}

bool SdlContext::showOverlay(bool on)
{
	if (!_overlay.show(on))
		return false;
	if (on || !isConnected())
		return true;

	/* hidden: present the picture once without it */
	auto window = overlayWindow();
	if (window)
		window->updateSurface();
	return true;
}

bool SdlContext::updateOverlay()
{
	if (!isConnected())
		return true;

	/* without a window (RemoteApp) the rows still go to /sdl-stats-ipc */
	auto window = overlayWindow();
	int w = 0;
	int h = 0;
	if (window && !SDL_GetWindowSizeInPixels(window->window(), &w, &h))
		return true;
	/* the mode and the density of the window's display, for the overlay */
	float density = 1.0f;
	sdl::hidpi::Setting setting;
	if (window)
	{
		const auto display = SDL_GetDisplayForWindow(window->window());
		const auto* mode = SDL_GetCurrentDisplayMode(display);
		if (mode && (mode->pixel_density > 0.0f))
			density = mode->pixel_density;
		setting = window->hiDpiSetting();
	}
	const auto hidpi = sdl::hidpi::overlayText(setting, density);
	if (_overlay.update(w, h, window ? window->rendererName() : nullptr, hidpi) && window)
		window->updateSurface(&_overlay);
	return true;
}

bool SdlContext::minimizeAllWindows()
{
	for (auto& w : _windows)
		w.second.minimize();
	return true;
}

int SdlContext::exitCode() const
{
	return _exitCode;
}

std::string SdlContext::endReason() const
{
	return _endReason;
}

void SdlContext::refuseCertificate(const std::string& why)
{
	_certRefusal = why;
}

void SdlContext::setLoginCertDeclined(bool declined)
{
	_loginCertDeclined = declined;
}

bool SdlContext::loginCertDeclined() const
{
	return _loginCertDeclined;
}

void SdlContext::setNotAsked(sdl::not_asked::Question question)
{
	_notAsked = question;
}

sdl::not_asked::Question SdlContext::notAsked() const
{
	return _notAsked;
}

bool SdlContext::askCertificate(const std::string& server, const std::string& sha256)
{
#if defined(SDL_PLATFORM_IOS)
	const auto key = server + " " + sha256;
	const auto known = _certAnswers.find(key);
	if (known != _certAnswers.end())
	{
		setLoginCertDeclined(!known->second);
		return known->second;
	}

	WLog_Print(getWLog(), WLOG_INFO,
	           "the certificate of %s (SHA-256 %s) is new here: asking the user", server.c_str(),
	           sha256.c_str());
	const auto question = sdl::ios::askCertificate(server, sha256);
	while ((question->load() == sdl::ios::Answer::None) &&
	       !freerdp_shall_disconnect_context(context()))
		Sleep(20);
	const auto answer = question->load();
	if (answer == sdl::ios::Answer::None)
	{
		sdl::ios::dropCertificateQuestion();
		return false;
	}
	const bool trusted = answer == sdl::ios::Answer::Trust;
	WLog_Print(getWLog(), WLOG_INFO, "the user %s the certificate of %s",
	           trusted ? "trusts" : "does not trust", server.c_str());
	_certAnswers[key] = trusted;
	_certDeclined = !trusted;
	setLoginCertDeclined(!trusted);
	return trusted;
#else
	std::ignore = server;
	std::ignore = sha256;
	return false;
#endif
}

SDL_PixelFormat SdlContext::pixelFormat() const
{
	return _sdlPixelFormat;
}

bool SdlContext::addDisplayWindow(SDL_DisplayID id)
{
	const auto flags =
	    SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS;
	auto title = sdl::utils::windowTitle(context()->settings);
	auto w = SdlWindow::create(id, title, flags);
	_windows.emplace(w.id(), std::move(w));
	lostWindows();
	return true;
}

bool SdlContext::removeDisplayWindow(SDL_DisplayID id)
{
	/* the display the window was made for: SDL may already have moved it to another one. Erased
	 * by iterator: erasing the element a range-for stands on invalidates it */
	for (auto it = _windows.begin(); it != _windows.end();)
	{
		if ((it->second.displayId() == id) || (it->second.displayIndex() == id))
			it = _windows.erase(it);
		else
			++it;
	}
	lostWindows();
	return true;
}

static void logDisplayMode(wLog* log, SDL_DisplayID id, const char* what,
                           const SDL_DisplayMode* mode)
{
	if (!mode)
	{
		WLog_Print(log, WLOG_ERROR, "display %" PRIu32 " %s mode: none (%s)", id, what,
		           SDL_GetError());
		return;
	}
	WLog_Print(log, WLOG_ERROR,
	           "display %" PRIu32 " %s mode: %dx%d, pixel density %g, %g Hz, format %s", id, what,
	           mode->w, mode->h, static_cast<double>(mode->pixel_density),
	           static_cast<double>(mode->refresh_rate), SDL_GetPixelFormatName(mode->format));
}

/* What SDL knows of a display, when none could be measured */
static void logDisplay(wLog* log, SDL_DisplayID id)
{
	const char* name = SDL_GetDisplayName(id);
	WLog_Print(log, WLOG_ERROR, "display %" PRIu32 " '%s', primary %" PRIu32 ", content scale %g",
	           id, name ? name : "", SDL_GetPrimaryDisplay(),
	           static_cast<double>(SDL_GetDisplayContentScale(id)));
	SDL_Rect r = {};
	if (SDL_GetDisplayBounds(id, &r))
		WLog_Print(log, WLOG_ERROR, "display %" PRIu32 " bounds %d,%d %dx%d", id, r.x, r.y, r.w,
		           r.h);
	else
		WLog_Print(log, WLOG_ERROR, "display %" PRIu32 " bounds: none (%s)", id, SDL_GetError());
	if (SDL_GetDisplayUsableBounds(id, &r))
		WLog_Print(log, WLOG_ERROR, "display %" PRIu32 " usable bounds %d,%d %dx%d", id, r.x, r.y,
		           r.w, r.h);
	else
		WLog_Print(log, WLOG_ERROR, "display %" PRIu32 " usable bounds: none (%s)", id,
		           SDL_GetError());
	logDisplayMode(log, id, "desktop", SDL_GetDesktopDisplayMode(id));
	logDisplayMode(log, id, "current", SDL_GetCurrentDisplayMode(id));
}

bool SdlContext::detectDisplays()
{
	int count = 0;
	auto display = SDL_GetDisplays(&count);
	if (!display)
	{
		WLog_Print(getWLog(), WLOG_ERROR, "SDL_GetDisplays failed: %s", SDL_GetError());
		return false;
	}
	for (int x = 0; x < count; x++)
	{
		const auto id = display[x];
		addOrUpdateDisplay(id);
	}

	/* The monitor setup needs at least one display. */
	const bool none = _displays.empty();
	if (none)
	{
		WLog_Print(getWLog(), WLOG_ERROR, "none of the %d displays has a usable size", count);
		for (int x = 0; x < count; x++)
			logDisplay(getWLog(), display[x]);
	}
	SDL_free(display);
	return !none;
}

rdpMonitor SdlContext::getDisplay(SDL_DisplayID id) const
{
	return _displays.at(id);
}

std::vector<SDL_DisplayID> SdlContext::getDisplayIds() const
{
	std::vector<SDL_DisplayID> keys;
	keys.reserve(_displays.size());
	for (const auto& entry : _displays)
	{
		keys.push_back(entry.first);
	}
	return keys;
}

const SdlWindow* SdlContext::getWindowForId(SDL_WindowID id) const
{
	auto it = _windows.find(id);
	if (it == _windows.end())
		return nullptr;
	return &it->second;
}

SdlWindow* SdlContext::getWindowForId(SDL_WindowID id)
{
	auto it = _windows.find(id);
	if (it == _windows.end())
		return nullptr;
	return &it->second;
}

bool SdlContext::allWindowsHidden() const
{
	return std::all_of(_windows.begin(), _windows.end(),
	                   [](const auto& entry)
	                   {
		                   const auto flags = SDL_GetWindowFlags(entry.second.window());
		                   return (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) != 0;
	                   });
}

bool SdlContext::pictureWanted() const
{
	if (_parked || _covered)
		return false;
#if defined(SDL_PLATFORM_IOS)
	if (sdl::ios::floating())
		return true;
#endif
	return !allWindowsHidden();
}

bool SdlContext::floatingChanged()
{
#if defined(SDL_PLATFORM_IOS)
	if (sdl::ios::floating())
		return redraw(false) && drawFloating(true);
	/* a pause first, even of no length: with it the server starts again with a key picture, for a
	 * decoder iOS took away meanwhile */
	if (!redraw(true) || !redraw(!pictureWanted()))
		return false;
	/* what went to the floating window is missing in the session's own */
	return allWindowsHidden() || redrawView();
#else
	return true;
#endif
}

bool SdlContext::drawFloating(bool changed)
{
#if defined(SDL_PLATFORM_IOS)
	static constexpr Uint64 pauseMs = 33;
	const bool waits = _floatDue;
	_floatDue = _floatDue || changed;
	if (!_floatDue)
		return true;
	const auto now = SDL_GetTicks();
	if (now - _floatTick < pauseMs)
		/* one timer for all that comes meanwhile */
		return waits || sdl_push_update_after(static_cast<Uint32>(pauseMs - (now - _floatTick)));
	std::unique_lock lock(_critical);
	if (!isConnected() || !_primary)
		return true;
	_floatTick = now;
	_floatDue = false;
	if (!sdl::ios::floatPicture(_primary.get()))
		WLog_Print(_log, WLOG_DEBUG, "a picture did not reach the floating window");
	return true;
#else
	WINPR_UNUSED(changed);
	return true;
#endif
}

SdlWindow* SdlContext::getFirstWindow()
{
	if (_windows.empty())
		return nullptr;
	return &_windows.begin()->second;
}

sdlDispContext& SdlContext::getDisplayChannelContext()
{
	return _disp;
}

sdlInput& SdlContext::getInputChannelContext()
{
	return _input;
}

SdlDevices& SdlContext::getDevices()
{
	return _devices;
}

sdlClip& SdlContext::getClipboardChannelContext()
{
	return _clip;
}

SdlRail& SdlContext::getRailChannelContext()
{
	return _rail;
}

SdlCertBox& SdlContext::certBox()
{
	return _certBox;
}

SdlConnectionDialogWrapper& SdlContext::getDialog()
{
	return _dialog;
}

wLog* SdlContext::getWLog()
{
	return _log;
}

bool SdlContext::showsPoint(const SdlWindow& window, const SDL_FPoint& pos) const
{
	auto part = window.serverSource();
	if (!part && !_followsServer)
	{
		const auto& m = window.assignedMonitor();
		part = { -window.offsetX(), -window.offsetY(), m.width, m.height };
	}
	return part && (pos.x >= static_cast<float>(part->x)) &&
	       (pos.y >= static_cast<float>(part->y)) &&
	       (pos.x < static_cast<float>(part->x + part->w)) &&
	       (pos.y < static_cast<float>(part->y + part->h));
}

bool SdlContext::moveMouseTo(const SDL_FPoint& pos)
{
	/* the pointer is the panel's while it is open */
	if (_panel && _panel->open())
		return true;
	if (drawsPointer())
	{
		if (_pointer.tell({ pos.x, pos.y }, SDL_GetTicks()) &&
		    (_finger == sdl::view::Finger::Pointer))
			drawPointer();
		return true;
	}
	/* several windows on one desktop: the one that shows the point, first the one the pointer is
	 * in (two may show the same screen) */
	if (_followsServer || perMonitor())
	{
		std::vector<SdlWindow*> order;
		for (auto& entry : _windows)
			order.push_back(&entry.second);
		std::stable_partition(order.begin(), order.end(), [focus = SDL_GetMouseFocus()](auto* w)
		                      { return w->window() == focus; });
		for (auto* window : order)
		{
			auto& w = *window;
			if (!showsPoint(w, pos))
				continue;
			const auto& src = w.serverSource();
			if (!src)
			{
				/* its own part of the layout: pixelToScreen() knows no offset */
				const auto own =
				    pixelToScreen(w.id(), SDL_FPoint{ pos.x + static_cast<float>(w.offsetX()),
				                                      pos.y + static_cast<float>(w.offsetY()) });
				SDL_WarpMouseInWindow(w.window(), own.x, own.y);
				return true;
			}
			const auto [target, scale] = w.serverTarget();
			const float rx =
			    static_cast<float>(target.x) + (pos.x - static_cast<float>(src->x)) * scale;
			const float ry =
			    static_cast<float>(target.y) + (pos.y - static_cast<float>(src->y)) * scale;
			SDL_FPoint spos{ rx, ry };
			if (w.renderer() &&
			    !SDL_RenderCoordinatesToWindow(w.renderer(), rx, ry, &spos.x, &spos.y))
				return true;
			SDL_WarpMouseInWindow(w.window(), spos.x, spos.y);
			return true;
		}
		return true;
	}

	auto window = SDL_GetMouseFocus();
	if (!window)
		return true;
	/* the server's pointer is on a screen this window doesn't show */
	if (_partShown)
	{
		const auto in = sdl::view::inPart(*_screenPick.shown().part, { pos.x, pos.y });
		if ((in.x != pos.x) || (in.y != pos.y))
			return true;
	}

	const auto id = SDL_GetWindowID(window);
	const auto spos = pixelToScreen(id, pos);
	SDL_WarpMouseInWindow(window, spos.x, spos.y);
	return true;
}

static bool onWindowEdge(SDL_WindowID id, float x, float y)
{
	int w = 0;
	int h = 0;
	auto* window = SDL_GetWindowFromID(id);
	if (!window || !SDL_GetWindowSize(window, &w, &h))
		return false;
	return (x <= 0.0f) || (y <= 0.0f) || (x >= static_cast<float>(w - 1)) ||
	       (y >= static_cast<float>(h - 1));
}

bool SdlContext::handleEvent(const SDL_MouseMotionEvent& ev)
{
	/* an iPhone's: its places come from mouseTold(), SDL has them only sometimes */
	if (_mousePhone)
		return !_mouseRelative || runMouse(_mouse.slide({ ev.xrel, ev.yrel }));
	return pointerMoved(ev);
}

bool SdlContext::pointerMoved(const SDL_MouseMotionEvent& ev)
{
	SDL_Event copy{};
	copy.motion = ev;
	/* SDL follows a release outside the window with a motion clamped to its edge: drop it. */
	if (_rail.enabled() && (ev.state == 0) && (ev.windowID == _lastRelease.window) &&
	    (ev.timestamp - _lastRelease.time < SDL_MS_TO_NS(2)) &&
	    onWindowEdge(ev.windowID, ev.x, ev.y))
		return true;
	/* WM owns the drag (#12447); backstop: button released but button-up swallowed by grab. */
	if (_rail.enabled() && _rail.suppressServerMotion(ev.windowID))
	{
		if (!(SDL_GetGlobalMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK))
			_rail.completeLocalMoveIfPending();
		return true;
	}
	if (_rail.enabled() && _rail.translateToServer(ev.windowID, copy.motion.x, copy.motion.y))
	{
		_lastMotion = {
			ev.windowID, { ev.x, ev.y }, { copy.motion.x, copy.motion.y }, _rail.pointerEpoch()
		};
		_rail.noteServerPointer(copy.motion.x, copy.motion.y);
		return SdlTouch::handleEvent(this, copy.motion);
	}

	if (!getWindowForId(ev.windowID))
		return true; /* Event for an untracked window (e.g. closed dialog) */
	if (!eventToPixelCoordinates(ev.windowID, copy))
		return true;
	if (lostMotion(ev.windowID, copy.motion.x, copy.motion.y) ||
	    topBarMotion(ev.windowID, copy.motion.x, copy.motion.y))
		return true;
	/* /sdl-view:actual: the window shows the part of a larger session under the pointer */
	if (updatePan(ev.windowID, copy.motion.x, copy.motion.y))
	{
		if (!redrawView())
			return false;
	}
	toDesktop(ev.windowID, copy.motion.x, copy.motion.y);
	removeScaling(ev.windowID, copy.motion.xrel, copy.motion.yrel, true);

	return SdlTouch::handleEvent(this, copy.motion);
}

bool SdlContext::handleEvent(const SDL_MouseWheelEvent& ev)
{
	SDL_Event copy{};
	copy.wheel = ev;
	if (_rail.enabled() &&
	    _rail.translateToServer(ev.windowID, copy.wheel.mouse_x, copy.wheel.mouse_y))
		return SdlTouch::handleEvent(this, copy.wheel);

	if (!getWindowForId(ev.windowID))
		return true;
	if (!eventToPixelCoordinates(ev.windowID, copy))
		return true;
	if ((_lost && _lost->takesInput()) || panelWheel(copy.wheel))
		return true;
	if (_topBar && (ev.windowID == _topBarWindow) &&
	    _topBar->covers(copy.wheel.mouse_x, copy.wheel.mouse_y))
		return true;
	removeScaling(ev.windowID, copy.wheel.mouse_x, copy.wheel.mouse_y);
	return SdlTouch::handleEvent(this, copy.wheel);
}

bool SdlContext::handleEvent(const SDL_WindowEvent& ev)
{
	if (!getDisplayChannelContext().handleEvent(ev))
		return false;
	/* a new window, or the app is back: AssistiveTouch may have been switched meanwhile */
	if (ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
	{
		_mouse.again();
		mouseChanged();
	}
	if ((ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED) || (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST))
	{
		_lostFront = (ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED);
		_lostWake.set();
	}
	/* like any menu: it closes when the user goes elsewhere, and the grab is as it was */
	if ((ev.type == SDL_EVENT_WINDOW_FOCUS_LOST) && _panel && _panel->open() &&
	    !panelKey(sdl::panel::Key::Close))
		return false;

	auto window = getWindowForId(ev.windowID);
	if (!window)
	{
		/* RAIL windows aren't in _windows; handle their events here. */
		if (_rail.enabled() && _rail.ownsWindow(ev.windowID))
		{
			switch (ev.type)
			{
				case SDL_EVENT_WINDOW_MOUSE_ENTER:
					/* Re-enter fires on move-grab end. */
					if (!(SDL_GetGlobalMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK))
						_rail.completeLocalMoveIfPending(); /* X11 */
					_rail.completeWaylandResize();          /* Wayland: compositor grab ended */
					/* Restore the cursor or the pointer stays hidden over RemoteApp windows. */
					return restoreCursor();
				case SDL_EVENT_WINDOW_MOUSE_LEAVE:
					/* Compositor took the pointer for the pending Wayland resize grab. */
					_rail.noteResizeGrab(ev.windowID);
					return true;
				case SDL_EVENT_WINDOW_EXPOSED:
					/* Force repaint for exposed windows; skip during local drag to avoid redundant
					 * frames. */
					if (!_rail.dragActive(ev.windowID))
						_rail.invalidateWindow(ev.windowID);
					return true;
				case SDL_EVENT_WINDOW_MAXIMIZED:
					/* Maximize must complete move first. */
					_rail.completeLocalMoveIfPending();
					_rail.handleMaximized(ev.windowID);
					return true;
				case SDL_EVENT_WINDOW_MINIMIZED:
					_rail.handleMinimized(ev.windowID);
					return true;
				case SDL_EVENT_WINDOW_RESTORED:
					_rail.handleRestored(ev.windowID);
					return true;
				case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
					/* Send SC_CLOSE, don't abort the session. */
					_rail.handleClose(ev.windowID);
					return true;
				case SDL_EVENT_WINDOW_FOCUS_GAINED:
					_rail.handleFocus(ev.windowID, true);
					return true;
				case SDL_EVENT_WINDOW_FOCUS_LOST:
					_rail.handleFocus(ev.windowID, false);
					return true;
				case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
					_rail.handleDisplayChanged(ev.windowID, static_cast<SDL_DisplayID>(ev.data1));
					return true;
				case SDL_EVENT_WINDOW_MOVED:
					_rail.notePopupMoved(ev.windowID);
					if (!_rail.dragActive(ev.windowID))
						_rail.syncGeometry(ev.windowID);
					return true;
				case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
					/* No server frame during the drag: repaint synchronously each configure step;
					 * also report the new size to catch a compositor snap/tile. */
					_rail.noteDragResize(ev.windowID, ev.data1, ev.data2);
					_rail.syncGeometry(ev.windowID);
					_rail.noteResizeGrab(ev.windowID);
					std::ignore = drawToWindows({});
					return true;
				default:
					break;
			}
		}
		return true;
	}

	{
		const auto& r = window->rect();
		const auto& b = window->bounds();
		const auto& scale = window->scale();
		const auto& orientation = window->orientation();
		SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
		             "%s: [%u] %dx%d-%dx%d {%dx%d-%dx%d}{scale=%f,orientation=%s}",
		             sdl::utils::toString(ev.type).c_str(), ev.windowID, r.x, r.y, r.w, r.h, b.x,
		             b.y, b.w, b.h, static_cast<double>(scale),
		             sdl::utils::toString(orientation).c_str());
	}

	switch (ev.type)
	{
		case SDL_EVENT_WINDOW_MOUSE_ENTER:
			return restoreCursor();
		case SDL_EVENT_WINDOW_MOUSE_LEAVE:
			topBarLeave(ev.windowID);
			return true;
		case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
			if (!resizeToScale(window))
				return false;
			updateWindowInfo();
			if (isConnected())
			{
				if (!window->fill())
					return false;
				if (!drawToWindow(*window))
					return false;
				if (!restoreCursor())
					return false;
			}
			break;
		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
			if (!resizeToScale(window))
				return false;
			if (!window->fill())
				return false;
			if (_keyboardPoints > 0)
				coverView(*window);
			if (!drawToWindow(*window))
				return false;
			if (!restoreCursor())
				return false;
			updateWindowInfo();
			/* following the server: the letterbox follows the new size, say where it is now */
			if (window->serverSource())
				applyServerLayout();
			break;
		case SDL_EVENT_WINDOW_EXPOSED:
			/* what covered the window may still show in it (X11 without a compositor), and the server
			 * sends only what changes: what the window showed last, once more */
			if (window->shown() && !window->parked())
				window->updateSurface((window == overlayWindow()) ? &_overlay : nullptr);
			break;
		case SDL_EVENT_WINDOW_RESTORED:
			/* SDL draws nothing into a hidden window on iOS and Android (an app in the
			 * background), the repaint of a resize it got meanwhile included: its picture from
			 * the client's own copy at once, the server's next frames follow */
			if (isConnected())
			{
				if (!window->fill())
					return false;
				if (!drawToWindow(*window))
					return false;
			}
			break;
		case SDL_EVENT_WINDOW_MOVED:
		{
			auto r = window->rect();
			auto id = window->id();
			SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "%u: %dx%d-%dx%d", id, r.x, r.y, r.w, r.h);
		}
		break;
		case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
		{
			/* a window per screen: closing one drops its screen, the others go on */
			if (closeScreenWindow(ev.windowID))
				break;
			SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "Window closed, terminating RDP session...");
			std::ignore = userLeaves(ev.windowID);
		}
		break;
		default:
			break;
	}
	return true;
}

bool SdlContext::handleEvent(const SDL_DisplayEvent& ev)
{
	if (!getDisplayChannelContext().handleEvent(ev))
		return false;
#if SDL_VERSION_ATLEAST(3, 3, 2)
	if (ev.type == SDL_EVENT_DISPLAY_USABLE_BOUNDS_CHANGED)
		_rail.noteUsableBoundsChanged(ev.displayID);
#endif

	switch (ev.type)
	{
		case SDL_EVENT_DISPLAY_REMOVED: // Can't show details for this one...
			break;
		default:
		{
			SDL_Rect r = {};
			if (!SDL_GetDisplayBounds(ev.displayID, &r))
				return false;
			const auto name = SDL_GetDisplayName(ev.displayID);
			if (!name)
				return false;
			const auto orientation = SDL_GetCurrentDisplayOrientation(ev.displayID);
			const auto scale = SDL_GetDisplayContentScale(ev.displayID);
			const auto mode = SDL_GetCurrentDisplayMode(ev.displayID);
			if (!mode)
				return false;

			SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
			             "%s: [%u, %s] %dx%d-%dx%d {orientation=%s, scale=%f}%s",
			             sdl::utils::toString(ev.type).c_str(), ev.displayID, name, r.x, r.y, r.w,
			             r.h, sdl::utils::toString(orientation).c_str(), static_cast<double>(scale),
			             sdl::utils::toString(mode).c_str());
		}
		break;
	}
	return true;
}

bool SdlContext::handleEvent(const SDL_MouseButtonEvent& ev)
{
	if (_mousePhone)
	{
		mouseChanged();
		return runMouse(
		    _mouse.button(ev.button, ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_GetTicks()));
	}
	return pointerPressed(ev);
}

bool SdlContext::pointerPressed(const SDL_MouseButtonEvent& ev)
{
	SDL_Event copy = {};
	copy.button = ev;
	if (_rail.enabled())
	{
		/* Suppress X11 raw button during WM op. */
		const bool suppress = _rail.dragActive(ev.windowID);
		if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP)
			_rail.completeLocalMoveIfPending();
		/* Backstop for a Wayland resize whose MOUSE_ENTER completion never arrived; a fresh press
		 * proves the old grab is over, so a no-op click grab is cancelled here too. */
		if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
			_rail.completeWaylandResize(true);
		/* activate the clicked window before forwarding, so the click routes to it. */
		if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
			_rail.ensureActive(ev.windowID);
		if (suppress)
			return true;
		if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP)
		{
			_lastRelease = { ev.windowID, ev.timestamp };
		}
		if (_rail.translateToServer(ev.windowID, copy.button.x, copy.button.y))
		{
			/* The window may have moved since the last motion: keep the server's position. */
			if ((ev.windowID == _lastMotion.window) &&
			    (_lastMotion.epoch == _rail.pointerEpoch()) &&
			    (fabsf(ev.x - _lastMotion.local.x) < FLT_EPSILON) &&
			    (fabsf(ev.y - _lastMotion.local.y) < FLT_EPSILON))
			{
				copy.button.x = _lastMotion.server.x;
				copy.button.y = _lastMotion.server.y;
			}
			/* Record the forwarded left press: it is the anchor of any server modal move/size
			 * loop this press starts (the loop moves the window by release - anchor). */
			if ((ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) && (ev.button == SDL_BUTTON_LEFT))
				_rail.noteLeftPress(copy.button.x, copy.button.y);
			return SdlTouch::handleEvent(this, copy.button);
		}
	}

	if (!getWindowForId(ev.windowID))
		return true;
	if (!eventToPixelCoordinates(ev.windowID, copy))
		return true;
	if (lostButton(copy.button) || topBarButton(copy.button))
		return true;
	toDesktop(ev.windowID, copy.button.x, copy.button.y);
	return SdlTouch::handleEvent(this, copy.button);
}

bool SdlContext::handleEvent(const SDL_TouchFingerEvent& ev)
{
	return handleFinger(ev) && flushZoom();
}

bool SdlContext::handleFinger(const SDL_TouchFingerEvent& ev)
{
	if (!_mousePhone)
		return fingerMoved(ev);
	/* iOS makes a finger of a mouse's press: one press, not two */
	int w = 0;
	int h = 0;
	auto* window = getWindowForId(ev.windowID);
	if (!window || !SDL_GetWindowSize(window->window(), &w, &h))
		return fingerMoved(ev);
	const auto phase = (ev.type == SDL_EVENT_FINGER_DOWN)     ? sdl::mouse::Finger::Down
	                   : (ev.type == SDL_EVENT_FINGER_MOTION) ? sdl::mouse::Finger::Motion
	                                                          : sdl::mouse::Finger::Up;
	auto verdict = sdl::mouse::Verdict::Pass;
	const auto actions = _mouse.finger(
	    static_cast<int64_t>(ev.fingerID), phase,
	    { ev.x * static_cast<float>(w), ev.y * static_cast<float>(h) }, SDL_GetTicks(), verdict);
	if (verdict == sdl::mouse::Verdict::Hold)
		_mouseFingers.push_back(ev);
	return runMouse(actions) && ((verdict != sdl::mouse::Verdict::Pass) || fingerMoved(ev));
}

bool SdlContext::fingerMoved(const SDL_TouchFingerEvent& ev)
{
	auto* window = getWindowForId(ev.windowID);
	if (!window)
		return true;
	SDL_Event copy{};
	copy.tfinger = ev;
	if (!eventToPixelCoordinates(ev.windowID, copy))
		return true;
	/* in the window's pixels, as the bar lays itself out */
	if (lostFinger(ev, copy.tfinger.x, copy.tfinger.y) ||
	    topBarFinger(ev, copy.tfinger.x, copy.tfinger.y))
		return true;
	/* a finger stays where it went down, also when the mode changes under it */
	const bool down = ev.type == SDL_EVENT_FINGER_DOWN;
	if (down && (_finger == sdl::view::Finger::Touch) && SdlTouch::touchChannel(this))
		_channelFingers.insert(ev.fingerID);
	if (_channelFingers.count(ev.fingerID) != 0)
	{
		if (!down && (ev.type != SDL_EVENT_FINGER_MOTION))
			_channelFingers.erase(ev.fingerID);
		if (!SdlTouch::touchChannel(this))
			return true;
		removeScaling(ev.windowID, copy.tfinger.dx, copy.tfinger.dy, true);
		toDesktop(ev.windowID, copy.tfinger.x, copy.tfinger.y);
		return SdlTouch::channel(this, copy.tfinger);
	}
	/* The gestures read the window's pixels: the session's move under the fingers while they
	 * zoom. Their distances are a finger's, in points: the window's pixels per point. */
	sdl::touch::Config config;
	const float density = SDL_GetWindowPixelDensity(window->window());
	config.pixelsPerPoint = (density > 0.0F) ? density : 1.0F;
	config.pointer = _finger == sdl::view::Finger::Pointer;
	const auto gdi = context()->gdi;
	if (sdl::hidpi::onMobile && gdi && useLocalScale())
	{
		const auto size =
		    viewPart(static_cast<int32_t>(gdi->width), static_cast<int32_t>(gdi->height)).size;
		config.zoom = true;
		const auto whole = wholeFit(*window, size);
		config.enlarged =
		    _zoom.enlarged(whole, size) || _zoom.covered(whole, size, fitSize(*window));
	}
	_touchGestures.setConfig(config);
	const bool rc = SdlTouch::gesture(this, copy.tfinger);
	fingerSchedule();
	return rc;
}

void SdlContext::addOrUpdateDisplay(SDL_DisplayID id)
{
	auto monitor = SdlWindow::query(id, false);
	if ((monitor.width <= 0) || (monitor.height <= 0))
	{
		WLog_Print(getWLog(), WLOG_WARN, "display %" PRIu32 " has no usable size, skipped", id);
		return;
	}
	_displays.emplace(id, monitor);

	/* The logical bounds and the primary are read here, on the thread SDL display functions
	 * must be called from; updateDisplayOffsets() also runs when the selection is set during
	 * connect, on another thread. */
	_displayBounds.clear();
	for (const auto& entry : _displays)
	{
		SDL_Rect bounds{};
		std::ignore = SDL_GetDisplayBounds(entry.first, &bounds);
		_displayBounds.emplace(entry.first, bounds);
	}
	_primaryDisplay = SDL_GetPrimaryDisplay();
	updateDisplayOffsets();
	updateMonitorDataFromOffsets();
}

void SdlContext::updateDisplayOffsets()
{
	/* Update actual display rectangles from the logical display bounds and the known pixel
	 * width and height of each display. */
	sdl_monitor_refresh::place(_displays, _displayBounds, _primaryDisplay, _monitorIds);
}

bool SdlContext::refreshDisplay(SDL_DisplayID id)
{
	/* /multimon only: a single window measures itself (updateWindow) */
	if (!freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon))
		return true;
	if (std::find(_monitorIds.begin(), _monitorIds.end(), id) == _monitorIds.end())
		return true; /* not part of the session */

	const auto monitor = SdlWindow::measureDisplay(id);
	if ((monitor.width <= 0) || (monitor.height <= 0))
	{
		WLog_Print(getWLog(), WLOG_WARN, "display %" PRIu32 " has no usable size, kept", id);
		return true;
	}
	_displays.insert_or_assign(id, monitor);
	if (!applyDisplays())
		return false;
	WLog_Print(getWLog(), WLOG_DEBUG,
	           "display %" PRIu32 " now %" PRId32 "x%" PRId32 " scale %" PRIu32 " device %" PRIu32,
	           id, monitor.width, monitor.height, monitor.attributes.desktopScaleFactor,
	           monitor.attributes.deviceScaleFactor);
	return true;
}

bool SdlContext::changeDisplaySet(SDL_DisplayID id, bool added)
{
	/* the display itself comes or goes whether or not the session shows it */
	if (added)
	{
		const auto monitor = SdlWindow::measureDisplay(id);
		if ((monitor.width <= 0) || (monitor.height <= 0))
		{
			WLog_Print(getWLog(), WLOG_WARN,
			           "display %" PRIu32 " plugged in: no usable size, not taken", id);
			return true;
		}
		_displays.insert_or_assign(id, monitor);
	}
	else
		_displays.erase(id);

	const auto ids =
	    sdl_monitor_refresh::sessionDisplays(_monitorIds, added, id, _followAllDisplays);
	if (ids == _monitorIds)
	{
		WLog_Print(getWLog(), WLOG_DEBUG, "display %" PRIu32 " %s: the session's displays stay", id,
		           added ? "plugged in" : "removed");
		return true;
	}
	_monitorIds = ids;

	/* another display may be the primary now, and each one's flag follows */
	for (auto display : _monitorIds)
	{
		const auto monitor = SdlWindow::measureDisplay(display);
		if ((monitor.width > 0) && (monitor.height > 0))
			_displays.insert_or_assign(display, monitor);
	}
	WLog_Print(getWLog(), WLOG_INFO,
	           "display %" PRIu32 " %s: the session has %" PRIuz " display(s), a new layout", id,
	           added ? "plugged in" : "removed", _monitorIds.size());
	/* a new display's window first, so it gets its part of the layout too */
	if (added && !addDisplayWindow(id))
		return false;
	return applyDisplays();
}

bool SdlContext::inSession(SDL_DisplayID id) const
{
	return std::find(_monitorIds.begin(), _monitorIds.end(), id) != _monitorIds.end();
}

void SdlContext::setFollowAllDisplays(bool follow)
{
	_followAllDisplays = follow;
}

bool SdlContext::followAllDisplays() const
{
	return _followAllDisplays;
}

bool SdlContext::applyDisplays()
{
	/* a new pixel size moves the displays beside it, and a display may have moved itself */
	_displayBounds.clear();
	for (const auto& entry : _displays)
	{
		SDL_Rect bounds{};
		std::ignore = SDL_GetDisplayBounds(entry.first, &bounds);
		_displayBounds.emplace(entry.first, bounds);
	}
	_primaryDisplay = SDL_GetPrimaryDisplay();
	updateDisplayOffsets();
	if (!sdl_apply_display_properties(this))
		return false;

	/* each window shows its display's part of the new layout */
	auto settings = context()->settings;
	const auto count = freerdp_settings_get_uint32(settings, FreeRDP_MonitorCount);
	auto array = static_cast<const rdpMonitor*>(
	    freerdp_settings_get_pointer(settings, FreeRDP_MonitorDefArray));
	if (!array)
		return true;
	const std::vector<rdpMonitor> layout(array, array + count);
	for (auto& entry : _windows)
	{
		auto& window = entry.second;
		const auto m = sdl_monitor_refresh::find(layout, window.displayIndex());
		if (!m)
			continue;
		const auto [x, y] = sdl_monitor_refresh::windowOffset(layout, *m);
		window.setOffsetX(x);
		window.setOffsetY(y);
		window.setMonitor(*m);
	}
	/* one display more or less: several picks, or one; their windows are drawn again below or
	 * with the session's new size */
	if (updateScreenView())
		return redrawView();
	return true;
}

void SdlContext::deleteDisplay(SDL_DisplayID id)
{
	_displays.erase(id);
}

bool SdlContext::eventToPixelCoordinates(SDL_WindowID id, SDL_Event& ev)
{
	auto w = getWindowForId(id);
	if (!w)
		return false;

	/* Ignore errors here, sometimes SDL has no renderer */
	auto renderer = w->renderer();
	if (!renderer)
		return true;
	return SDL_ConvertEventToRenderCoordinates(renderer, &ev);
}

SDL_FPoint SdlContext::applyLocalScaling(const SDL_FPoint& val) const
{
	if (!useLocalScale())
		return val;

	auto rval = val;
	rval.x = rval.x * _localScale.x + _localOffset.x;
	rval.y = rval.y * _localScale.y + _localOffset.y;
	return rval;
}

void SdlContext::removeLocalScaling(float& x, float& y, bool delta) const
{
	if (!useLocalScale())
		return;
	sdl::hidpi::Fit shown{ _localScale.x, _localScale.y, 0.0f, 0.0f };
	if (!delta)
	{
		shown.offsetX = _localOffset.x;
		shown.offsetY = _localOffset.y;
	}
	const auto p = sdl::view::toSession(shown, { x, y });
	x = p.x;
	y = p.y;
}

void SdlContext::removeScaling(SDL_WindowID id, float& x, float& y, bool delta) const
{
	if (useLocalScale())
	{
		removeLocalScaling(x, y, delta);
		return;
	}
	/* scale:N: window pixels to session pixels; the monitor offset follows in
	 * applyMonitorOffset() */
	const auto w = getWindowForId(id);
	if (!w)
		return;
	auto m = mapping(*w);
	m.offsetX = 0;
	m.offsetY = 0;
	std::tie(x, y) = sdl::hidpi::toSession(x, y, m);
}

std::optional<SDL_FPoint> SdlContext::screenToPixel(SDL_WindowID id, const SDL_FPoint& pos)
{
	using sdl::pointer::Under;

	auto w = getWindowForId(id);
	/* Ignore errors here, sometimes SDL has no renderer */
	auto renderer = w ? w->renderer() : nullptr;
	auto under = renderer ? Under::Session : Under::NoRenderer;
	/* RAIL windows are server-authoritative 1:1 (no local scaling) and not in _windows. */
	if (!w)
		under = (_rail.enabled() && _rail.ownsWindow(id)) ? Under::RemoteApp : Under::Nothing;

	const auto place =
	    sdl::pointer::place(under, pos,
	                        [renderer](const SDL_FPoint& window, SDL_FPoint& drawn)
	                        {
		                        return SDL_RenderCoordinatesFromWindow(renderer, window.x, window.y,
		                                                               &drawn.x, &drawn.y);
	                        });
	if (!place || (under != Under::Session))
		return place;

	auto rpos = *place;
	if (useLocalScale())
	{
		removeLocalScaling(rpos.x, rpos.y);
		if (_partShown)
		{
			const auto in = sdl::view::inPart(*_screenPick.shown().part, { rpos.x, rpos.y });
			return SDL_FPoint{ in.x, in.y };
		}
		return rpos;
	}
	/* the session pixel itself: its one caller, the pointer's place when a window gets the
	 * keyboard, adds no offset */
	if (w->serverSource())
	{
		const auto [target, scale] = w->serverTarget();
		const auto [x, y] =
		    sdl_server_layout::toSession(rpos.x, rpos.y, *w->serverSource(), target, scale);
		return SDL_FPoint{ x, y };
	}
	/* scale:N, then the window's part of the layout, or the pan */
	auto m = mapping(*w);
	m.offsetX = 0;
	m.offsetY = 0;
	const auto [x, y] = sdl::hidpi::toSession(rpos.x, rpos.y, m);
	const auto p = freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon)
	                   ? SDL_Point{ -w->offsetX(), -w->offsetY() }
	                   : panOf(*w);
	return SDL_FPoint{ x + static_cast<float>(p.x), y + static_cast<float>(p.y) };
}

SDL_FPoint SdlContext::pixelToScreen(SDL_WindowID id, const SDL_FPoint& pos)
{
	auto w = getWindowForId(id);
	if (!w)
	{
		if (_rail.enabled() && _rail.ownsWindow(id))
			return pos;
		return {};
	}

	/* Ignore errors here, sometimes SDL has no renderer */
	auto renderer = w->renderer();
	if (!renderer)
		return pos;

	SDL_FPoint rpos{};
	if (!SDL_RenderCoordinatesToWindow(renderer, pos.x, pos.y, &rpos.x, &rpos.y))
		return {};
	if (useLocalScale())
		return applyLocalScaling(rpos);
	/* scale:N; sizes and positions alike, as before without an offset; the pan of
	 * /sdl-view:actual moves positions (a size is the difference of two) */
	auto m = mapping(*w);
	const auto p = freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon) ? SDL_Point{}
	                                                                                   : panOf(*w);
	m.offsetX = -p.x;
	m.offsetY = -p.y;
	const auto [x, y] = sdl::hidpi::toWindow(rpos.x, rpos.y, m);
	return SDL_FPoint{ x, y };
}

SDL_FRect SdlContext::pixelToScreen(SDL_WindowID id, const SDL_FRect& pos, bool round)
{
	const auto cursor = sdl::view::cursorIn(
	    [&](sdl::view::Point p)
	    {
		    const auto w = pixelToScreen(id, SDL_FPoint{ p.x, p.y });
		    return sdl::view::Point{ w.x, w.y };
	    },
	    { pos.x, pos.y }, { pos.w, pos.h });
	SDL_FRect r{ cursor.spot.x, cursor.spot.y, cursor.size.x, cursor.size.y };
	if (round)
	{
		r.w = std::ceil(r.w);
		r.h = std::ceil(r.h);
		r.x = std::floor(r.x);
		r.y = std::floor(r.y);
	}
	return r;
}

bool SdlContext::handleEvent(const SDL_Event& ev)
{
	if ((ev.type >= SDL_EVENT_DISPLAY_FIRST) && (ev.type <= SDL_EVENT_DISPLAY_LAST))
	{
		const auto& dev = ev.display;
		return handleEvent(dev);
	}
	if ((ev.type >= SDL_EVENT_WINDOW_FIRST) && (ev.type <= SDL_EVENT_WINDOW_LAST))
	{
		const auto& wev = ev.window;
		return handleEvent(wev);
	}
	switch (ev.type)
	{
		case SDL_EVENT_MOUSE_ADDED:
		case SDL_EVENT_MOUSE_REMOVED:
			mouseChanged();
			break;
		case SDL_EVENT_RENDER_TARGETS_RESET:
		case SDL_EVENT_RENDER_DEVICE_RESET:
		case SDL_EVENT_WILL_ENTER_FOREGROUND:
			return redraw(!pictureWanted());
		default:
			break;
	}

	if (!isConnected())
	{
		/* a finger lifted while the connection is made again is never told: none is down */
		if ((ev.type >= SDL_EVENT_FINGER_DOWN) && (ev.type <= SDL_EVENT_FINGER_CANCELED))
		{
			std::ignore = _touchGestures.cancel();
			_channelFingers.clear();
		}
		return true;
	}

	switch (ev.type)
	{
		case SDL_EVENT_FINGER_DOWN:
		case SDL_EVENT_FINGER_UP:
		case SDL_EVENT_FINGER_MOTION:
		case SDL_EVENT_FINGER_CANCELED:
		{
			const auto& cev = ev.tfinger;
			return handleEvent(cev);
		}
		case SDL_EVENT_MOUSE_MOTION:

		{
			const auto& cev = ev.motion;
			return handleEvent(cev);
		}
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
		{
			const auto& cev = ev.button;
			return handleEvent(cev);
		}
		case SDL_EVENT_MOUSE_WHEEL:
		{
			const auto& cev = ev.wheel;
			return handleEvent(cev);
		}
		case SDL_EVENT_CLIPBOARD_UPDATE:
		{
			const auto& cev = ev.clipboard;
			/* a clipboard that fails never ends the session; a dead connection says so itself */
			if (!getClipboardChannelContext().handleEvent(cev))
				WLog_Print(getWLog(), WLOG_WARN, "the clipboard change was not handled");
			return true;
		}
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
		{
			const auto& cev = ev.key;
			return getInputChannelContext().handleEvent(cev);
		}
		case SDL_EVENT_WILL_ENTER_BACKGROUND:
			return letGo();
		case SDL_EVENT_MOUSE_REMOVED:
		case SDL_EVENT_KEYBOARD_REMOVED:
			if (_panel && sdl::hidpi::onMobile)
				topBarRedraw();
			/* gone with a key or button down: nobody tells its release */
			return !sdl::hidpi::onMobile || letGo();
#if SDL_VERSION_ATLEAST(3, 4, 0)
		case SDL_EVENT_SCREEN_KEYBOARD_HIDDEN:
			return sendRow(_keyRow.release());
#endif
		case SDL_EVENT_KEYBOARD_ADDED:
			return keyboardAdded();
		case SDL_EVENT_TEXT_INPUT:
		{
			/* a session window's own text input: the on-screen keyboard (not a dialog's) */
			if (!getWindowForId(ev.text.windowID))
				return true;
			return getInputChannelContext().handleEvent(ev.text);
		}
		default:
			return true;
	}
}

COMMAND_LINE_ARGUMENT_A* SdlContext::args()
{
	return _args.data();
}

size_t SdlContext::argsCount() const
{
	if (_args.size() <= 1)
		return 0;
	return _args.size() - 1;
}

int SdlContext::argumentHandler(const COMMAND_LINE_ARGUMENT_A* arg, void* custom)
{
	auto sdl = static_cast<SdlContext*>(custom);
	if (!sdl)
		return -1;

	if (arg->Name)
	{
		if (strcmp(arg->Name, sdl_allow_screensaver) == 0)
		{
			sdl->_allowScreenSaver = (arg->Value != nullptr);
			if (arg->Value != nullptr)
			{
				if (!SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1"))
				{
					SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
					             "SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER) failed with %s",
					             SDL_GetError());
					return -2;
				}
			}
		}
		else if (strcmp(arg->Name, sdl_connection_dialog) == 0)
			sdl->_connectionDialog = (arg->Value != nullptr);
		else if (strcmp(arg->Name, sdl_info) == 0)
		{
			if (!sdl->_overlay.show(arg->Value != nullptr))
				return -2;
		}
		else if (strcmp(arg->Name, sdl_hidpi) == 0)
		{
			const auto policy = sdl::hidpi::parsePolicy(arg->Value ? arg->Value : "");
			if (!policy)
			{
				WLog_Print(sdl->getWLog(), WLOG_ERROR,
				           "/%s:%s: points, pixels or scale:<50-400>, then <display id>:<that>",
				           sdl_hidpi, arg->Value ? arg->Value : "");
				return -2;
			}
			SdlWindow::setHiDpi(*policy);
		}
		else if (strcmp(arg->Name, sdl_astats) == 0)
			sdl->_astats = (arg->Value != nullptr);
		else if (strcmp(arg->Name, sdl_topbar) == 0)
		{
			const std::string value = arg->Value ? arg->Value : "";
			const auto option = sdl::topbar::parseOption(value);
			if (!option)
			{
				WLog_Print(
				    sdl->getWLog(), WLOG_ERROR,
				    "/%s:%s: on, off or pin, then left or right if you like (e.g. pin,right)",
				    sdl_topbar, value.c_str());
				return -2;
			}
			sdl->_topBarMode = !option->on      ? TopBarMode::Off
			                   : option->pinned ? TopBarMode::Pinned
			                                    : TopBarMode::On;
			sdl->_topBarPlace = option->place;
			sdl->_topBarOption = option;
		}
		else if (strcmp(arg->Name, server_screens) == 0)
		{
			const auto choice = sdl::overlay::parseServerScreens(arg->Value ? arg->Value : "");
			if (!choice)
			{
				WLog_Print(sdl->getWLog(), WLOG_ERROR,
				           "/%s:%s: screen numbers from 1 to 16, comma separated, none twice, "
				           "and \"windows\" once for a window each",
				           server_screens, arg->Value ? arg->Value : "");
				return -2;
			}
			sdl->_overlay.setServerScreens(choice->numbers);
			sdl->_screenWindows = choice->windows;
		}
		else if (strcmp(arg->Name, sdl_screen) == 0)
		{
			const auto screen = sdl::view::parseScreen(arg->Value ? arg->Value : "");
			if (!screen)
			{
				WLog_Print(sdl->getWLog(), WLOG_ERROR,
				           "/%s:%s: all, or a screen's number from 1 to 16", sdl_screen,
				           arg->Value ? arg->Value : "");
				return -2;
			}
			sdl->_screenPick.enable(*screen);
		}
		else if (strcmp(arg->Name, sdl_finger) == 0)
		{
			const auto finger = sdl::view::parseFinger(arg->Value ? arg->Value : "");
			if (!finger)
			{
				WLog_Print(sdl->getWLog(), WLOG_ERROR, "/%s:%s: touch or pointer", sdl_finger,
				           arg->Value ? arg->Value : "");
				return -2;
			}
			sdl->_finger = *finger;
		}
		else if (strcmp(arg->Name, sdl_view) == 0)
		{
			const auto view = sdl::hidpi::parseView(arg->Value ? arg->Value : "");
			if (!view)
			{
				WLog_Print(sdl->getWLog(), WLOG_ERROR, "/%s:%s: fit or actual", sdl_view,
				           arg->Value ? arg->Value : "");
				return -2;
			}
			sdl->_view = *view;
		}
		else if (strcmp(arg->Name, sdl_codec_keep) == 0)
			sdl->_codecKeepFile = arg->Value ? arg->Value : "";
#if !defined(__EMSCRIPTEN__)
		else if (strcmp(arg->Name, sdl_stats_ipc) == 0)
		{
			if (!sdl->_overlay.openIpc(arg->Value))
				return -2;
		}
		else if (strcmp(arg->Name, sdl_control) == 0)
		{
			/* main() takes /control before the command line is read; in a connect's own
			 * arguments it means nothing */
			WLog_Print(sdl->getWLog(), WLOG_ERROR, "/control comes first on the command line");
			return -2;
		}
#endif
	}
	return 0;
}

void SdlContext::applyMonitorScaleOverride(rdpMonitor& monitor) const
{
	freerdp_client_apply_monitor_scale(context()->settings, &monitor);
}

SdlOverlay& SdlContext::getOverlay()
{
	return _overlay;
}

CriticalSection& SdlContext::lock()
{
	return _critical;
}

std::vector<rdpPointer*>& SdlContext::pointers()
{
	return _valid_pointers;
}

bool SdlContext::contains(const rdpPointer* ptr) const
{
	for (const auto& cur : _valid_pointers)
	{
		if (cur == ptr)
			return true;
	}
	return false;
}

bool SdlContext::credentialsRead() const
{
	return _credentialsRead;
}

void SdlContext::setCredentialsRead()
{
	_credentialsRead = true;
}

SdlWheelAxis& SdlContext::wheelAxis(bool horizontal)
{
	return horizontal ? _wheelX : _wheelY;
}

bool SdlContext::resizeToScale(SdlWindow* window)
{
	/* only a window of a fixed size is set back to it. In a browser the page gives the canvas its
	 * size; SDL setting it would pin it with an inline CSS size */
	if (!sdl::hidpi::fixedSize(drawInput()))
		return true;
	if (!window)
		return false;
	return window->resizeToScale();
}

sdl::hidpi::Mapping SdlContext::mapping(const SdlWindow& window) const
{
	sdl::hidpi::Mapping m;
	if (useLocalScale())
	{
		/* smart-sizing and a fixed window: the whole session scaled, at its fit's offset (in
		 * session pixels here: toWindow adds it before scaling) */
		m.scaleX = _localScale.x;
		m.scaleY = _localScale.y;
		m.offsetX = static_cast<int32_t>(std::lround(_localOffset.x / _localScale.x));
		m.offsetY = static_cast<int32_t>(std::lround(_localOffset.y / _localScale.y));
		return m;
	}
	/* following the server: the letterbox's scale, its place in applyMonitorOffset() */
	if (window.serverSource())
	{
		const auto target = window.serverTarget();
		m.scaleX = target.second;
		m.scaleY = target.second;
		return m;
	}
	const auto settings = context()->settings;
	const bool multimon = freerdp_settings_get_bool(settings, FreeRDP_UseMultimon);
	if (multimon)
	{
		m.offsetX = window.offsetX();
		m.offsetY = window.offsetY();
	}
	else
	{
		/* /sdl-view:actual: the part of a larger session under the pointer */
		const auto p = panOf(window);
		m.offsetX = -p.x;
		m.offsetY = -p.y;
	}
	if (window.hiDpiSetting().mode != sdl::hidpi::Mode::Scale)
		return m;

	/* scale:N: the window's pixels per session pixel of what it shows */
	int w = 0;
	int h = 0;
	if (!SDL_GetWindowSizeInPixels(window.window(), &w, &h))
		return m;
	int sw = 0;
	int sh = 0;
	if (multimon)
	{
		sw = window.assignedMonitor().width;
		sh = window.assignedMonitor().height;
	}
	else if (context()->gdi)
	{
		sw = static_cast<int>(context()->gdi->width);
		sh = static_cast<int>(context()->gdi->height);
	}
	if ((sw > 0) && (sh > 0) && (w > 0) && (h > 0))
	{
		m.scaleX = static_cast<float>(w) / static_cast<float>(sw);
		m.scaleY = static_cast<float>(h) / static_cast<float>(sh);
	}
	return m;
}

bool SdlContext::useLocalScale() const
{
	return drawMode() != sdl::hidpi::Draw::Mapped;
}

sdl::view::Size SdlContext::fitSize(SdlWindow& window)
{
	/* On a desktop the window's real pixels: under /sdl-hidpi:scale:N rect() is the session's
	 * size the window asks for, not what it has. */
	const auto size = window.rect();
	auto fitW = size.w;
	auto fitH = size.h;
	if (!sdl::hidpi::inBrowser)
	{
		int pw = 0;
		int ph = 0;
		if (SDL_GetWindowSizeInPixels(window.window(), &pw, &ph) && (pw > 0) && (ph > 0))
		{
			fitW = pw;
			fitH = ph;
		}
	}
	return { fitW, fitH };
}

sdl::hidpi::Fit SdlContext::wholeFit(SdlWindow& window, sdl::view::Size shown) const
{
	/* the whole session (or the picked screen) in the window, the aspect kept and centred
	 * (/sdl-view:fit; in the browser the canvas following the page, setResizeable), or stretched
	 * (/smart-sizing) */
	const auto size = fitSize(window);
	return sdl::hidpi::fit(shown.width, shown.height, size.width, size.height,
	                       drawMode() == sdl::hidpi::Draw::Fit);
}

sdl::hidpi::Fit SdlContext::localFit(SdlWindow& window, int32_t sessionWidth,
                                     int32_t sessionHeight) const
{
	/* with the phone's zoom and the picked screen: the drawing and the taps both go by it */
	const auto part = viewPart(sessionWidth, sessionHeight);
	const auto size = fitSize(window);
	return sdl::view::ofPart(
	    sdl::view::lifted(_zoom.apply(wholeFit(window, part.size), part.size, size), part.size,
	                      size, _zoom.keyboard() ? 0.0F : _barStrip),
	    part);
}

/* Mainloop timer, so it runs on the RDP thread: the main thread must not send a PDU itself (a
 * redirect or reconnect there frees the transport, see sdl_rail.cpp) */
static uint64_t refreshSessionTimer(rdpContext* ctx, [[maybe_unused]] void* userdata,
                                    [[maybe_unused]] FreeRDP_TimerID timerID,
                                    [[maybe_unused]] uint64_t timestamp,
                                    [[maybe_unused]] uint64_t interval)
{
	if (!freerdp_is_active_state(ctx))
		return 0;
	const auto dw =
	    static_cast<UINT16>(freerdp_settings_get_uint32(ctx->settings, FreeRDP_DesktopWidth));
	const auto dh =
	    static_cast<UINT16>(freerdp_settings_get_uint32(ctx->settings, FreeRDP_DesktopHeight));
	const RECTANGLE_16 all = { 0, 0, dw, dh };
	if (ctx->update && ctx->update->RefreshRect)
		(void)ctx->update->RefreshRect(ctx, 1, &all);
	return 0;
}

void SdlContext::gpuVideoNotShown(const char* why)
{
	if (!_gpuVideo.notShown(why))
		return;
	/* GPU only until now: the video is in the GPU's textures, not in the GDI primary the
	 * scaled view draws from. The next pictures are read back, but only where they change. */
	if (freerdp_timer_add(context(), 1, refreshSessionTimer, nullptr, true) == 0)
		WLog_Print(_log, WLOG_WARN, "GPU video: could not ask for the whole session again");
}

sdl::hidpi::Draw SdlContext::drawMode() const
{
	/* /multimon out of full screen: all the screens in one window, scaled, the aspect kept */
	if (_multimonWindowed)
		return sdl::hidpi::Draw::Fit;
	/* one of the server's screens: never as large as the session the window asked for */
	if (_partShown)
		return sdl::hidpi::Draw::Fit;
	return sdl::hidpi::draw(drawInput());
}

sdl::hidpi::DrawInput SdlContext::drawInput() const
{
	const auto settings = context()->settings;
	sdl::hidpi::DrawInput in;
	in.smartSizing = freerdp_settings_get_bool(settings, FreeRDP_SmartSizing);
	/* In a browser the page sizes the canvas, and the session may not follow it: no
	 * /dynamic-resolution, a server without display control (the Mac shadow server keeps its
	 * screen's size), or the moment between a resize and the server's answer. The session is
	 * fitted to the canvas whatever its size: 1:1 when the two agree, scaled with the aspect
	 * kept when not, never cut. All screens (/multimon) places its parts as before. */
	in.inBrowser = sdl::hidpi::inBrowser;
	in.multimon = freerdp_settings_get_bool(settings, FreeRDP_UseMultimon);
	in.remoteApp = freerdp_settings_get_bool(settings, FreeRDP_RemoteApplicationMode);
	in.dynamicResolution = freerdp_settings_get_bool(settings, FreeRDP_DynamicResolutionUpdate);
	/* the setting stays what the start asked for; _fullscreen is what the window is now */
	in.fullscreen = freerdp_settings_get_bool(settings, FreeRDP_Fullscreen);
	in.leftFullscreen = in.fullscreen && !_fullscreen;
	in.displayControl = _disp.activated();
	in.view = _view;
	if (auto gdi = context()->gdi)
	{
		in.sessionWidth = static_cast<int32_t>(gdi->width);
		in.sessionHeight = static_cast<int32_t>(gdi->height);
	}
	in.askedWidth = _askedWidth;
	in.askedHeight = _askedHeight;
	return in;
}

bool SdlContext::drawToWindows(const std::vector<SDL_Rect>& rects)
{
	if (_parked)
		return true;
#if defined(SDL_PLATFORM_IOS)
	if (sdl::ios::floating())
	{
		if (!drawFloating(!rects.empty()))
			return false;
		/* behind the other app nothing of our own is drawn: iOS ends an app that uses the GPU
		 * there. In front again, while the floating window still closes, the session goes on. */
		if (allWindowsHidden())
			return true;
	}
	else
	{
		std::unique_lock lock(_critical);
		if (_primary)
			sdl::ios::floatShape(_primary->w, _primary->h);
	}
#endif
	/* RAIL damage is per-window (_gfxDamage), not in the rects queue: repaint every tick. */
	if (_rail.enabled())
	{
		for (auto& window : _windows)
		{
			if ((SDL_GetWindowFlags(window.second.window()) & SDL_WINDOW_HIDDEN) == 0)
				SDL_HideWindow(window.second.window());
		}

		std::unique_lock lock(_critical);
		_rail.paint(_primary.get(), pixelFormat(), rects);
		return true;
	}

	/* Non-RAIL mode (e.g. Non-Monitored Desktop during UAC / Consent UI): show the desktop window.
	 * Before the RemoteApp starts, only when the logon needs the user. */
	if (freerdp_settings_get_bool(context()->settings, FreeRDP_RemoteApplicationMode) &&
	    !_rail.desktopMayShow())
		return true;
	bool firstShow = false;
	for (auto& window : _windows)
	{
		/* a parked window (no server monitor, or closed by the user) stays hidden, and with
		 * /control every window */
		if ((SDL_GetWindowFlags(window.second.window()) & SDL_WINDOW_HIDDEN) &&
		    !window.second.parked() && !headless())
		{
			SDL_ShowWindow(window.second.window());
			SDL_RaiseWindow(window.second.window());
			firstShow = true;
		}
	}

	if (rects.empty() && !firstShow)
		return true;

	std::vector<SDL_Rect> drawRects = rects;
	{
		std::unique_lock lock(_critical);
		if ((drawRects.empty() || firstShow) && _primary)
			drawRects = { { 0, 0, _primary->w, _primary->h } };
	}

	for (auto& window : _windows)
	{
		if (!drawToWindow(window.second, drawRects))
			return false;
	}

	return true;
}

BOOL SdlContext::desktopResize(rdpContext* context)
{
	rdpGdi* gdi = nullptr;
	rdpSettings* settings = nullptr;
	auto sdl = get_context(context);

	WINPR_ASSERT(sdl);
	WINPR_ASSERT(context);

	settings = context->settings;
	WINPR_ASSERT(settings);

	std::unique_lock lock(sdl->_critical);
	gdi = context->gdi;
	if (!gdi_resize(gdi, freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth),
	                freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight)))
		return FALSE;
	if (!sdl->createPrimary())
		return FALSE;
	/* the picture starts black (createPrimary): the windows show all of it once, or a part
	 * no surface covers any more (a screen no longer shared, at the same desktop size) keeps
	 * its old pixels on screen */
	sdl->push({ { 0, 0, gdi->width, gdi->height } });
	if (!sdl->requestUpdate())
		WLog_Print(sdl->getWLog(), WLOG_WARN, "desktop resize: no redraw asked");
	return TRUE;
}

/* This function is called to output a System BEEP */
BOOL SdlContext::playSound(rdpContext* context, const PLAY_SOUND_UPDATE* play_sound)
{
	/* TODO: Implement */
	WINPR_UNUSED(context);
	WINPR_UNUSED(play_sound);
	return TRUE;
}

/* This function is called whenever a new frame starts.
 * It can be used to reset invalidated areas. */
BOOL SdlContext::beginPaint(rdpContext* context)
{
	auto gdi = context->gdi;
	WINPR_ASSERT(gdi);
	WINPR_ASSERT(gdi->primary);

	HGDI_DC hdc = gdi->primary->hdc;
	WINPR_ASSERT(hdc);
	if (!hdc->hwnd)
		return TRUE;

	HGDI_WND hwnd = hdc->hwnd;
	WINPR_ASSERT(hwnd->invalid);
	hwnd->invalid->null = TRUE;
	hwnd->ninvalid = 0;

	return TRUE;
}

bool SdlContext::redraw(bool suppress) const
{
	if (!_connected)
		return true;

	/* RemoteApp desktop windows are placeholders, hiding one must not stop server output. */
	if (suppress && freerdp_settings_get_bool(context()->settings, FreeRDP_RemoteApplicationMode))
		return true;

	auto gdi = context()->gdi;
	WINPR_ASSERT(gdi);
	/* the connection being made again (an iPhone app back from the background, its connection
	 * gone meanwhile): nothing to tell, the new connection starts with the screen on; the
	 * drawing goes by the window's state */
	if (freerdp_get_state(context()) < CONNECTION_STATE_ACTIVE)
	{
		gdi->suppressOutput = suppress;
		return true;
	}
	/* only a hint to save the link: a connection that cannot take it is the connection loop's
	 * to reconnect or end, never this window event's */
	if (!gdi_send_suppress_output(gdi, suppress))
		WLog_Print(_log, WLOG_WARN, "the server could not be told to %s the screen's updates",
		           suppress ? "stop" : "resume");
	return true;
}

void SdlContext::setConnected(bool val)
{
	_connected = val;
	if (val)
	{
		_everConnected = true;
		/* connected again while the user is elsewhere */
		if (_parked || _covered)
		{
			context()->gdi->suppressOutput = TRUE;
			_tellQuiet = true;
			const sdl::events::Of of(_session);
			std::ignore = sdl_push_update_after(50);
		}
	}
	sessionChanged();
}

/* /control: what a dialog would ask fails the connect, the reason logged */
static BOOL control_authenticate(freerdp* instance, char** username, char** password,
                                 WINPR_ATTR_UNUSED char** domain, rdp_auth_reason reason)
{
	WINPR_ASSERT(instance);
	const bool have = username && *username && (strlen(*username) > 0) && password && *password &&
	                  (strlen(*password) > 0);
	switch (reason)
	{
		case AUTH_TLS:
		case AUTH_RDP:
		case AUTH_RDSTLS:
			/* the server's own logon screen may ask */
			return TRUE;
		default:
			break;
	}
	if (have)
		return TRUE;
	WLog_Print(get_context(instance->context)->getWLog(), WLOG_ERROR,
	           "/control: the server asks for a user name and password: give /u and /p with "
	           "connect");
	return FALSE;
}

static DWORD control_verify_certificate(freerdp* instance, const char* host, UINT16 port,
                                        WINPR_ATTR_UNUSED const char* common_name,
                                        WINPR_ATTR_UNUSED const char* subject,
                                        WINPR_ATTR_UNUSED const char* issuer,
                                        WINPR_ATTR_UNUSED const char* fingerprint,
                                        WINPR_ATTR_UNUSED DWORD flags)
{
	WINPR_ASSERT(instance);
	WLog_Print(get_context(instance->context)->getWLog(), WLOG_ERROR,
	           "/control: the certificate of %s:%" PRIu16
	           " is not trusted, and no one may be asked: give /cert:ignore or /cert:tofu with "
	           "connect",
	           host ? host : "?", port);
	return 0;
}

static DWORD control_verify_changed_certificate(
    freerdp* instance, const char* host, UINT16 port, WINPR_ATTR_UNUSED const char* common_name,
    WINPR_ATTR_UNUSED const char* subject, WINPR_ATTR_UNUSED const char* issuer,
    WINPR_ATTR_UNUSED const char* fingerprint, WINPR_ATTR_UNUSED const char* old_subject,
    WINPR_ATTR_UNUSED const char* old_issuer, WINPR_ATTR_UNUSED const char* old_fingerprint,
    WINPR_ATTR_UNUSED DWORD flags)
{
	WINPR_ASSERT(instance);
	WLog_Print(get_context(instance->context)->getWLog(), WLOG_ERROR,
	           "/control: the certificate of %s:%" PRIu16
	           " changed, and no one may be asked: give /cert:ignore with connect",
	           host ? host : "?", port);
	return 0;
}

static BOOL control_gateway_message(freerdp* instance, WINPR_ATTR_UNUSED UINT32 type,
                                    WINPR_ATTR_UNUSED BOOL isDisplayMandatory,
                                    BOOL isConsentMandatory, WINPR_ATTR_UNUSED size_t length,
                                    WINPR_ATTR_UNUSED const WCHAR* message)
{
	if (!isConsentMandatory)
		return TRUE;
	WLog_Print(get_context(instance->context)->getWLog(), WLOG_ERROR,
	           "/control: the gateway asks for consent, and no one may give it");
	return FALSE;
}

static BOOL control_choose_smartcard(freerdp* instance, WINPR_ATTR_UNUSED SmartcardCertInfo** list,
                                     WINPR_ATTR_UNUSED DWORD count, WINPR_ATTR_UNUSED DWORD* choice,
                                     WINPR_ATTR_UNUSED BOOL gateway)
{
	WLog_Print(get_context(instance->context)->getWLog(), WLOG_ERROR,
	           "/control: a smart card would have to be chosen, and no one may choose");
	return FALSE;
}

/* sdl_retry_dialog without its dialog */
static SSIZE_T control_retry(freerdp* instance, const char* what, size_t current,
                             WINPR_ATTR_UNUSED void* userarg)
{
	WINPR_ASSERT(instance);
	auto settings = instance->context->settings;
	if (!freerdp_settings_get_bool(settings, FreeRDP_AutoReconnectionEnabled))
		return -1;
	const char* kind = what ? what : "connection";
	const UINT32 max = client_common_retry_max(settings, kind);
	if ((max > 0) && (current >= max)) /* 0: unlimited */
		return -1;
	const size_t delay = client_common_retry_delay(settings, kind, current);
	WLog_Print(get_context(instance->context)->getWLog(), WLOG_INFO,
	           "/control: [%s] retry %" PRIuz ", in %" PRIuz " ms", what ? what : "?", current + 1,
	           delay);
	return WINPR_ASSERTING_INT_CAST(SSIZE_T, delay);
}

/* a server's redirect goes only where the door allows */
static BOOL control_redirect(freerdp* instance)
{
	WINPR_ASSERT(instance);
	auto sdl = get_context(instance->context);
	auto control = sdl->control();
	if (!control)
		return TRUE;
	auto settings = instance->context->settings;
	const char* host = freerdp_settings_get_string(settings, FreeRDP_ServerHostname);
	std::string why;
	if (control->allows(host ? host : "", freerdp_settings_get_uint32(settings, FreeRDP_ServerPort),
	                    why))
		return TRUE;
	WLog_Print(sdl->getWLog(), WLOG_ERROR, "/control: the server redirects: %s", why.c_str());
	freerdp_set_last_error_if_not(instance->context, FREERDP_ERROR_CONNECT_CANCELLED);
	return FALSE;
}

void SdlContext::setControl(sdl::control::Session* control)
{
	_control = control;
	if (!_control)
		return;
	_connectionDialog = false;
	auto instance = context()->instance;
	WINPR_ASSERT(instance);
	instance->AuthenticateEx = control_authenticate;
	instance->VerifyCertificateEx = control_verify_certificate;
	instance->VerifyChangedCertificateEx = control_verify_changed_certificate;
	instance->PresentGatewayMessage = control_gateway_message;
	instance->ChooseSmartcard = control_choose_smartcard;
	instance->RetryDialog = control_retry;
	instance->Redirect = control_redirect;
	_overlay.setSink([control](const std::string& json, const std::string& transport)
	                 { control->stats(json, transport); });
}

bool SdlContext::headless() const
{
	return _control != nullptr;
}

sdl::control::Session* SdlContext::control() const
{
	return _control;
}

bool SdlContext::isConnected() const
{
	return _connected;
}

/* Stop requested by the user. Overwrite any earlier error with CONNECT_CANCELLED,
 * otherwise an auto reconnect ignores the stop. */
bool SdlContext::abortConnect() const
{
	_leaving = true;
	requestStop();
	freerdp_set_last_error(context(), FREERDP_ERROR_CONNECT_CANCELLED);
	return freerdp_abort_connect_context(context());
}

void SdlContext::requestStop() const
{
	_stopRequested = true;
}

bool SdlContext::stopRequested() const
{
	return _stopRequested;
}

rdpContext* SdlContext::context() const
{
	WINPR_ASSERT(_context);
	return _context;
}

rdpClientContext* SdlContext::common() const
{
	return reinterpret_cast<rdpClientContext*>(context());
}

bool SdlContext::setCursor(CursorType type)
{
	_cursorType = type;
	_cursorTold = true;
	return restoreCursor();
}

bool SdlContext::setCursor(const rdpPointer* cursor)
{
	std::unique_lock lock(_critical);
	if (!contains(cursor))
		return true;

	_cursor = { sdl_Pointer_Copy(cursor), sdl_PointerFreeCopyAll };
	return setCursor(CURSOR_IMAGE);
}

rdpPointer* SdlContext::cursor() const
{
	return _cursor.get();
}

bool SdlContext::restoreCursor()
{
	WLog_Print(getWLog(), WLOG_TRACE, "restore cursor: %d", _cursorType);
	/* over the button and the panel this computer's own arrow, also when the server hides its */
	if (_panelCursor || _lostCursor)
		return SDL_SetCursor(SDL_GetDefaultCursor()) && SDL_ShowCursor();
	if (drawsPointer())
	{
		/* a phone's SDL makes no cursor of a picture, with a Bluetooth mouse either */
		setHasCursor(_cursorType != CURSOR_NULL);
		pointerImage();
		if ((_finger == sdl::view::Finger::Pointer) && !_mouseSystem)
			std::ignore = SDL_HideCursor();
		if ((_finger == sdl::view::Finger::Pointer) || _mouseOwn)
			drawPointer();
		return true;
	}
	switch (_cursorType)
	{
		case CURSOR_NULL:
			if (!SDL_HideCursor())
			{
				WLog_Print(getWLog(), WLOG_ERROR, "SDL_HideCursor failed");
				return false;
			}

			setHasCursor(false);
			return true;

		case CURSOR_DEFAULT:
		{
			auto def = SDL_GetDefaultCursor();
			if (!SDL_SetCursor(def))
			{
				WLog_Print(getWLog(), WLOG_ERROR, "SDL_SetCursor(default=%p) failed",
				           static_cast<void*>(def));
				return false;
			}
			if (!SDL_ShowCursor())
			{
				WLog_Print(getWLog(), WLOG_ERROR, "SDL_ShowCursor failed");
				return false;
			}
			setHasCursor(true);
			return true;
		}
		case CURSOR_IMAGE:
			setHasCursor(true);
			return sdl_Pointer_Set_Process(this);
		default:
			WLog_Print(getWLog(), WLOG_ERROR, "Unknown cursorType %s",
			           sdl::utils::toString(_cursorType).c_str());
			return false;
	}
}

void SdlContext::setMonitorIds(const std::vector<SDL_DisplayID>& ids)
{
	_monitorIds.clear();
	for (auto id : ids)
	{
		_monitorIds.push_back(id);
	}
	/* Only the selected displays are sent, so only they need to fit together. This runs during
	 * connect, outside the thread that owns the windows; they are not touched here and are
	 * created from the updated displays. */
	updateDisplayOffsets();
}

const std::vector<SDL_DisplayID>& SdlContext::monitorIds() const
{
	return _monitorIds;
}

int64_t SdlContext::monitorId(uint32_t index) const
{
	if (index >= _monitorIds.size())
	{
		return -1;
	}
	return _monitorIds.at(index);
}

void SdlContext::push(std::vector<SDL_Rect>&& rects)
{
	std::unique_lock lock(_queue_mux);
	_queue.emplace(std::move(rects));
}

bool SdlContext::requestUpdate()
{
	/* One event per frame piled up whenever a pass is slower than the frames come (the kit's
	 * CI: 16.5 frames/s, a pass of ~98 ms on three software-rendered windows): SDL's queue is
	 * FIFO, so a display removed waited 3.6 s behind 36 of them, and 18 s in rounds that failed
	 * the hotplug check; keys and the pointer wait the same way. One pending event is enough. */
	if (_updatePending.exchange(true))
		return true;
	const sdl::events::Of of(_session);
	if (!sdl_push_user_event(SDL_EVENT_USER_UPDATE))
	{
		_updatePending = false;
		return false;
	}
	return true;
}

void SdlContext::updateTaken()
{
	_updatePending = false;
	if (_tellQuiet.exchange(false) && !tellQuiet())
	{
		_tellQuiet = true;
		std::ignore = sdl_push_update_after(50);
	}
}

std::vector<SDL_Rect> SdlContext::pop()
{
	std::unique_lock lock(_queue_mux);
	if (_queue.empty())
	{
		return {};
	}
	auto val = std::move(_queue.front());
	_queue.pop();
	return val;
}

bool SdlContext::setFullscreen(bool enter, bool forceOriginalDisplay)
{
	/* /multimon with a window on each of several displays: they go together, on SDL's thread
	 * (no window: the whole set) */
	const auto settings = context()->settings;
	if (freerdp_settings_get_bool(settings, FreeRDP_UseMultimon) &&
	    !freerdp_settings_get_bool(settings, FreeRDP_SpanMonitors) && !_rail.enabled() &&
	    (_windows.size() > 1))
	{
		if (!sdl_push_user_event(SDL_EVENT_USER_WINDOW_FULLSCREEN, nullptr, enter,
		                         forceOriginalDisplay))
			return false;
		_fullscreen = enter;
		return true;
	}
	for (const auto& window : _windows)
	{
		if (!sdl_push_user_event(SDL_EVENT_USER_WINDOW_FULLSCREEN, &window.second, enter,
		                         forceOriginalDisplay))
			return false;
	}
	_fullscreen = enter;
	return true;
}

bool SdlContext::multimonWindowed() const
{
	return _multimonWindowed;
}

bool SdlContext::confinesPointer() const
{
	return !(freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon) &&
	         !_multimonWindowed && (_windows.size() > 1));
}

void SdlContext::multimonFullscreen(bool enter, bool forceOriginalDisplay)
{
	if (enter)
	{
		const bool was = _multimonWindowed;
		_multimonWindowed = false;
		if (was)
		{
			dropPicks(); /* the one window's pick: every display shows its usual screen */
			if (auto kept = getWindowForId(_multimonKept))
				kept->resizeable(false);
			for (auto& entry : _windows)
				std::ignore = SDL_ShowWindow(entry.second.window());
			WLog_Print(_log, WLOG_INFO,
			           "full screen: back on all %" PRIuz
			           " displays, the server's layout as it was",
			           _windows.size());
		}
		/* each window on its own display again, as at the start */
		for (auto& entry : _windows)
			entry.second.fullscreen(true, forceOriginalDisplay || was);
		_viewChanged = true;
		if (was)
		{
			/* the keys stay with the window they were in: a window shown again may take them */
			if (auto kept = getWindowForId(_multimonKept))
				kept->raise();
			std::ignore = getInputChannelContext().regrab(_multimonKept);
			std::ignore = redrawView();
		}
		return;
	}
	if (_multimonWindowed)
		return;

	/* the window with the keyboard stays, on its display (focus follows the click: the screen the
	 * user works on), else the pointer's: hiding the one with the keys would leave the next
	 * Alt+Shift+Enter nowhere to go (Wayland gives no focus back on request) */
	SDL_WindowID keep = 0;
	for (auto* w : { SDL_GetKeyboardFocus(), SDL_GetMouseFocus() })
	{
		const auto id = w ? SDL_GetWindowID(w) : 0;
		if ((keep == 0) && (id != 0) && getWindowForId(id))
			keep = id;
	}
	if (keep == 0)
		keep = _windows.begin()->first;

	_multimonWindowed = true;
	_multimonKept = keep;
	_viewChanged = true;
	dropPicks(); /* the displays' picks: the one window shows the usual screens side by side */
	for (auto& entry : _windows)
	{
		entry.second.fullscreen(false, false);
		if (entry.first != keep)
			std::ignore = SDL_HideWindow(entry.second.window());
	}

	/* a normal window: framed, resizable, the whole session's shape in most of its display */
	auto& kept = _windows.at(keep);
	kept.setBordered(true);
	kept.resizeable(true);
	const auto display = SDL_GetDisplayForWindow(kept.window());
	int sw = 0;
	int sh = 0;
	if (auto gdi = context()->gdi)
	{
		sw = static_cast<int>(gdi->width);
		sh = static_cast<int>(gdi->height);
	}
	if (placeWindowed(kept))
		std::ignore = SDL_SyncWindow(kept.window());
	WLog_Print(_log, WLOG_INFO,
	           "full screen: left, one window on display %" PRIu32 " shows the session's %dx%d "
	           "scaled, %" PRIuz " other window(s) hidden; the server's layout stays",
	           display, sw, sh, _windows.size() - 1);
	/* the keys go to the window kept: the hidden one may have had them, and then nothing would
	 * (Wayland: the next Alt+Shift+Enter never came) */
	kept.raise();
	topBarAttach(keep);
	std::ignore = getInputChannelContext().regrab(keep);
	std::ignore = redrawView();
}

bool SdlContext::setMinimized()
{
	return sdl_push_user_event(SDL_EVENT_USER_WINDOW_MINIMIZE);
}

bool SdlContext::grabMouse() const
{
	return _grabMouse;
}

bool SdlContext::toggleGrabMouse()
{
	return setGrabMouse(!grabMouse());
}

bool SdlContext::setGrabMouse(bool enter)
{
	_grabMouse = enter;
	return true;
}

bool SdlContext::grabKeyboard() const
{
	return _grabKeyboard;
}

bool SdlContext::toggleGrabKeyboard()
{
	return setGrabKeyboard(!grabKeyboard());
}

bool SdlContext::setGrabKeyboard(bool enter)
{
	_grabKeyboard = enter;
	return true;
}

bool SdlContext::setResizeable(bool enable)
{
	const auto settings = context()->settings;
	const bool dyn = freerdp_settings_get_bool(settings, FreeRDP_DynamicResolutionUpdate);
	const bool smart = freerdp_settings_get_bool(settings, FreeRDP_SmartSizing);
	/* In a browser the canvas always follows the page: SDL's Emscripten backend sizes its
	 * backing store to the CSS size times devicePixelRatio only for a resizable window
	 * (SDL_emscriptenevents.c Emscripten_HandleResize). Not resizable, a session that keeps its
	 * size (no /dynamic-resolution, a server that refuses layouts) left the store at its first
	 * size, and the browser scaled that stale picture to the canvas; now drawToWindow() fits
	 * the session to the canvas's own pixels. */
	bool use = (dyn && enable) || smart || sdl::hidpi::inBrowser;

	for (const auto& window : _windows)
	{
		if (!sdl_push_user_event(SDL_EVENT_USER_WINDOW_RESIZEABLE, &window.second, use))
			return false;
	}
	_resizeable = use;

	return true;
}

bool SdlContext::resizeable() const
{
	return _resizeable;
}

bool SdlContext::toggleResizeable()
{
	return setResizeable(!resizeable());
}

bool SdlContext::toggleView()
{
	const auto view =
	    (_view == sdl::hidpi::View::Fit) ? sdl::hidpi::View::Actual : sdl::hidpi::View::Fit;
	_view = view;
	_panX = 0;
	_panY = 0;
	WLog_Print(_log, WLOG_INFO, "view: %s", sdl::hidpi::describe(view));
	return redrawView();
}

SDL_Point SdlContext::panOf(const SdlWindow& window) const
{
	if (_partShown || (_view != sdl::hidpi::View::Actual) ||
	    (window.hiDpiSetting().mode == sdl::hidpi::Mode::Scale))
		return {};
	auto gdi = context()->gdi;
	if (!gdi)
		return {};
	int w = 0;
	int h = 0;
	if (!SDL_GetWindowSizeInPixels(window.window(), &w, &h))
		return {};
	/* the pan as it was last moved, inside what the session and the window allow now */
	const auto maxX = std::max(0, static_cast<int>(gdi->width) - w);
	const auto maxY = std::max(0, static_cast<int>(gdi->height) - h);
	return { std::clamp(static_cast<int>(_panX), 0, maxX),
		     std::clamp(static_cast<int>(_panY), 0, maxY) };
}

bool SdlContext::updatePan(SDL_WindowID id, float x, float y)
{
	auto w = getWindowForId(id);
	auto gdi = context()->gdi;
	if (!w || !gdi || (_view != sdl::hidpi::View::Actual) ||
	    freerdp_settings_get_bool(context()->settings, FreeRDP_UseMultimon) ||
	    (drawMode() != sdl::hidpi::Draw::Mapped) ||
	    (w->hiDpiSetting().mode == sdl::hidpi::Mode::Scale))
		return false;
	int pw = 0;
	int ph = 0;
	if (!SDL_GetWindowSizeInPixels(w->window(), &pw, &ph))
		return false;
	const auto nx = sdl::hidpi::pan(x, pw, static_cast<int32_t>(gdi->width));
	const auto ny = sdl::hidpi::pan(y, ph, static_cast<int32_t>(gdi->height));
	const auto old = panOf(*w);
	_panX = nx;
	_panY = ny;
	return (nx != old.x) || (ny != old.y);
}

bool SdlContext::redrawView()
{
	/* the next fit counts as new (drawToWindow clears its bars), and a 1:1 picture at a new
	 * place leaves nothing of the old one beside it */
	_viewChanged = true;
	for (auto& window : _windows)
	{
		if (!window.second.parked() && !window.second.fill())
			return false;
	}
	/* the whole session: drawToWindows() draws nothing for no rect */
	SDL_Rect all = {};
	{
		std::unique_lock lock(_critical);
		if (!_primary)
			return true;
		all = { 0, 0, _primary->w, _primary->h };
	}
	return drawToWindows({ all });
}

bool SdlContext::fullscreen() const
{
	return _fullscreen;
}

bool SdlContext::toggleFullscreen()
{
	return setFullscreen(!fullscreen());
}

/* ---- rdpContext::windowInfoService ---- */

static bool window_info_equal(const WTS_WINDOW_INFO& a, const WTS_WINDOW_INFO& b)
{
	const bool scale = fabsf(a.scale - b.scale) <= FLT_EPSILON;
	return (a.hwnd == b.hwnd) && (a.remoteWidth == b.remoteWidth) &&
	       (a.remoteHeight == b.remoteHeight) && (a.viewWidth == b.viewWidth) &&
	       (a.viewHeight == b.viewHeight) && (a.scrollX == b.scrollX) && (a.scrollY == b.scrollY) &&
	       scale;
}

/** @brief the handle for WTS_WINDOW_INFO::hwnd: the HWND, the X11 Window, nullptr on Wayland */
static HWND native_window(SDL_Window* window)
{
	if (!window)
		return nullptr;
	auto props = SDL_GetWindowProperties(window);
#if defined(_WIN32)
	return static_cast<HWND>(
	    SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
#else
	return reinterpret_cast<HWND>(
	    static_cast<uintptr_t>(SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0)));
#endif
}

void SdlContext::updateWindowInfo()
{
	WTS_WINDOW_INFO info{};
	auto window = getFirstWindow();
	if (window && window->window())
	{
		auto settings = _context->settings;
		info.hwnd = native_window(window->window());
		info.remoteWidth =
		    static_cast<INT32>(freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth));
		info.remoteHeight =
		    static_cast<INT32>(freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight));
		int w = 0;
		int h = 0;
		if (SDL_GetWindowSizeInPixels(window->window(), &w, &h))
		{
			info.viewWidth = w;
			info.viewHeight = h;
		}
		/* session pixels to native pixels */
		const float density = SDL_GetWindowPixelDensity(window->window());
		const auto p0 = pixelToScreen(window->id(), SDL_FPoint{ 0, 0 });
		const auto p1 = pixelToScreen(window->id(), SDL_FPoint{ 1000, 1000 });
		const float scale = (p1.x - p0.x) * density / 1000.0f;
		info.scale = (scale > 0.0f) ? scale : 1.0f;
	}

	{
		std::scoped_lock lock(_windowInfoLock);
		if (window_info_equal(info, _desktopWindowInfo))
			return;
		_desktopWindowInfo = info;
	}
	if (!_rail.enabled())
		freerdp_client_window_info_service_changed(_context->windowInfoService, 0);
}

void SdlContext::railWindowInfoChanged(uint64_t remoteId)
{
	bool first = false;
	{
		std::scoped_lock lock(_windowInfoLock);
		first = _railWindowInfoPending.empty();
		_railWindowInfoPending.insert(remoteId);
	}
	const sdl::events::Of of(_session);
	if (first)
		std::ignore = sdl_push_user_event(SDL_EVENT_USER_WINDOW_INFO);
}

void SdlContext::flushWindowInfo()
{
	std::set<uint64_t> pending;
	{
		std::scoped_lock lock(_windowInfoLock);
		pending.swap(_railWindowInfoPending);
	}

	for (const auto id : pending)
	{
		WTS_WINDOW_INFO info{};
		SDL_Window* window = nullptr;
		/* RemoteApp windows are drawn 1:1: the same remote and view size, scale left at 0 */
		if (_rail.windowGeometry(id, window, info.viewWidth, info.viewHeight))
		{
			info.hwnd = native_window(window);
			info.remoteWidth = info.viewWidth;
			info.remoteHeight = info.viewHeight;
		}
		{
			std::scoped_lock lock(_windowInfoLock);
			if (info.viewWidth > 0)
				_railWindowInfo[id] = info;
			else
				_railWindowInfo.erase(id);
		}
		if (info.viewWidth > 0)
			freerdp_client_window_info_service_changed(_context->windowInfoService, id);
	}
}

HRESULT SdlContext::windowInfoGet(void* custom, UINT64 remoteHwnd, WTS_WINDOW_INFO* info)
{
	auto sdl = static_cast<SdlContext*>(custom);
	WINPR_ASSERT(sdl);
	WINPR_ASSERT(info);

	std::scoped_lock lock(sdl->_windowInfoLock);
	if (!sdl->_rail.enabled())
	{
		/* remoteHwnd only means something in RemoteApp */
		if (!sdl->_desktopWindowInfo.hwnd && (sdl->_desktopWindowInfo.viewWidth == 0))
			return E_UNEXPECTED; /* no window yet */
		*info = sdl->_desktopWindowInfo;
		return S_OK;
	}
	auto it = sdl->_railWindowInfo.find(remoteHwnd);
	if (it == sdl->_railWindowInfo.end())
		return E_INVALIDARG;
	*info = it->second;
	return S_OK;
}

UINT32 SdlContext::windowInfoSessionType(void* custom)
{
	auto sdl = static_cast<SdlContext*>(custom);
	WINPR_ASSERT(sdl);
	return sdl->_rail.enabled() ? WTS_RDP_SESSION_TYPE_REMOTEAPP : WTS_RDP_SESSION_TYPE_DESKTOP;
}

/* ---- mapped renderers (rdpContext::bitmapRenderService): the channels' calls come from their
 * threads, the textures are the main thread's ---- */

Uint64 SdlContext::rendererAdd(UINT64 mappingId, IWTSBitmapRendererCallback* callback)
{
	std::scoped_lock lock(_rendererLock);
	const auto id = _nextRenderer++;
	auto& r = _renderers[id];
	r.mappingId = mappingId;
	r.callback = callback;
	if (callback)
		callback->AddRef();
	return id;
}

bool SdlContext::rendererFrame(Uint64 id, const BYTE* data, UINT32 width, UINT32 height,
                               LONG stride)
{
	if (stride <= 0)
		return false;

	{
		std::scoped_lock lock(_rendererLock);
		auto it = _renderers.find(id);
		if (it == _renderers.end())
			return false;
		auto& r = it->second;
		/* Render's buffer is the caller's for the call only */
		const size_t row = static_cast<size_t>(width) * 4;
		r.pixels.resize(row * height);
		for (UINT32 y = 0; y < height; y++)
		{
			const auto offset = row * y;
			const auto end = offset + row;
			const auto dataoffset = 1ull * y * static_cast<size_t>(stride);

			try
			{
				auto& ptr = r.pixels.at(offset);
				std::ignore = r.pixels.at(end);
				memcpy(&ptr, &data[dataoffset], row);
			}
			catch (std::out_of_range& ex)
			{
				SDL_Log("failed to render: %s", ex.what());
				return false;
			}
		}
		r.pitch = static_cast<int>(row);
		r.width = static_cast<int>(width);
		r.height = static_cast<int>(height);
		r.dirty = true;
	}
	renderersChanged();
	return true;
}

void SdlContext::rendererRemove(Uint64 id)
{
	IWTSBitmapRendererCallback* callback = nullptr;
	{
		std::scoped_lock lock(_rendererLock);
		auto it = _renderers.find(id);
		if (it == _renderers.end())
			return;
		callback = it->second.callback;
		_renderers.erase(it);
	}
	if (callback)
		callback->Release();
	renderersChanged();
}

bool SdlContext::hasRenderers()
{
	std::scoped_lock lock(_rendererLock);
	return !_renderers.empty();
}

void SdlContext::renderersChanged()
{
	/* one pending event at a time: frames coming faster than we draw are coalesced */
	const sdl::events::Of of(_session);
	if (!_renderersPending.exchange(true))
		std::ignore = sdl_push_user_event(SDL_EVENT_USER_RENDERER);
}

bool SdlContext::presentRenderers()
{
	_renderersPending = false;
	if (!isConnected())
		return true;

	/* OnTargetSizeChanged() calls, made once _rendererLock is released */
	std::vector<std::pair<IWTSBitmapRendererCallback*, WTS_RECT>> targets;
	{
		std::scoped_lock lock(_rendererLock);

		/* a renderer is placed by its mapping's geometry (MS-RDPEGT), hidden without one */
		struct Placement
		{
			bool visible = false;
			SDL_Rect rect{};
			std::vector<SDL_Rect> region; /* the visible parts, empty: all of it */
		};
		std::map<Uint64, Placement> placements;
		rdpGdi* gdi = _context->gdi;
		GeometryClientContext* geometry = gdi ? gdi->geometry : nullptr;
		if (geometry && geometry->geometries)
		{
			HashTable_Lock(geometry->geometries);
			for (auto& kv : _renderers)
			{
				auto g = static_cast<const MAPPED_GEOMETRY*>(
				    HashTable_GetItemValue(geometry->geometries, &kv.second.mappingId));
				if (!g)
					continue;
				Placement p;
				p.rect = { static_cast<int>(g->topLevelLeft + g->left),
					       static_cast<int>(g->topLevelTop + g->top),
					       static_cast<int>(std::max<INT64>(0, g->right - g->left)),
					       static_cast<int>(std::max<INT64>(0, g->bottom - g->top)) };
				p.visible = (p.rect.w > 0) && (p.rect.h > 0);
				/* the region's rectangles are relative to the tracked rectangle */
				INT64 area = 0;
				for (UINT32 i = 0; g->geometry.rects && (i < g->geometry.nRectCount); i++)
				{
					const RDP_RECT& r = g->geometry.rects[i];
					const int left = std::max(0, static_cast<int>(r.x));
					const int top = std::max(0, static_cast<int>(r.y));
					const int right = std::min(p.rect.w, r.x + r.width);
					const int bottom = std::min(p.rect.h, r.y + r.height);
					if ((right <= left) || (bottom <= top))
						continue;
					area += static_cast<INT64>(right - left) * (bottom - top);
					p.region.push_back(
					    { p.rect.x + left, p.rect.y + top, right - left, bottom - top });
				}
				if (area >= static_cast<INT64>(p.rect.w) * p.rect.h)
					p.region.clear();
				placements[kv.first] = std::move(p);
			}
			HashTable_Unlock(geometry->geometries);
		}

		for (auto& kv : _renderers)
		{
			auto& r = kv.second;
			const auto& p = placements[kv.first];
			if (p.visible && r.callback && !SDL_RectsEqual(&p.rect, &r.target))
			{
				r.target = p.rect;
				r.callback->AddRef();
				targets.emplace_back(r.callback, WTS_RECT{ p.rect.x, p.rect.y, p.rect.x + p.rect.w,
				                                           p.rect.y + p.rect.h });
			}
		}

		for (auto& w : _windows)
		{
			auto& window = w.second;
			window.pruneVideoOverlays([this](Uint64 id) { return _renderers.count(id) != 0; });
			for (auto& kv : _renderers)
			{
				auto& r = kv.second;
				const auto& p = placements[kv.first];
				/* where the session is drawn in the window: as drawToWindow() does */
				const auto m = mapping(window);
				auto toWindow = [&](const SDL_Rect& rc)
				{
					const auto [x, y] =
					    sdl::hidpi::toWindow(static_cast<float>(rc.x), static_cast<float>(rc.y), m);
					return SDL_FRect{ x, y, static_cast<float>(rc.w) * m.scaleX,
						              static_cast<float>(rc.h) * m.scaleY };
				};
				const SDL_FRect dst = toWindow(p.rect);
				std::vector<SDL_FRect> clip;
				clip.reserve(p.region.size());
				for (const auto& rc : p.region)
					clip.push_back(toWindow(rc));
				const bool visible = p.visible && !r.pixels.empty();
				if (!window.setVideoOverlay(kv.first, r.dirty ? r.pixels.data() : nullptr, r.pitch,
				                            r.width, r.height, dst, clip, visible))
					continue;
			}
			window.updateSurface();
		}
		for (auto& kv : _renderers)
			kv.second.dirty = false;
	}

	for (auto& t : targets)
	{
		std::ignore = t.first->OnTargetSizeChanged(t.second);
		t.first->Release();
	}
	return true;
}
