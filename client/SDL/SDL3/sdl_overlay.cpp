/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the stats and info overlay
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

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstring>
#include <future>
#include <mutex>
#include <optional>
#include <system_error>
#include <string>
#include <tuple>
#include <utility>

#include <freerdp/client.h>
#include <freerdp/client/codec.h>
#include <freerdp/client/rdpgfx.h>
#include <freerdp/codecs.h>
#include <freerdp/codec/codec_system.h>
#include <freerdp/gdi/gdi.h>
#include <freerdp/log.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include "sdl_overlay.hpp"
#include "sdl_stats_json.hpp"
#include "sdl_context.hpp"
#include "sdl_utils.hpp"
#include "sdl_events_of.hpp"
#if defined(SDL_PLATFORM_IOS)
#include "sdl_ios.hpp"
#endif
#include "dialogs/res/sdl3_resource_manager.hpp"

#define TAG CLIENT_TAG("SDL.overlay")

/* The first reading comes soon after the overlay shows, then one a second. */
static constexpr uint64_t firstIntervalNS = 100ull * 1000ull * 1000ull;
static constexpr uint64_t intervalNS = 1000ull * 1000ull * 1000ull;

/* What the overlay reads of the libraries, all of it: the client's runtime statistics, its
 * information strings and the graphics channel's decoder backends. Keep it the only place that
 * knows them. */
static std::vector<std::string> statsNames()
{
	std::vector<std::string> names;
	const size_t count = freerdp_client_stats_max_index();
	names.reserve(count);
	for (size_t x = 0; x < count; x++)
	{
		const char* name = freerdp_client_stats_name_for_index(x);
		names.emplace_back(name ? name : "");
	}
	return names;
}

/* On the session thread, which owns what is read */
static void statsRead(rdpContext* context, sdl::overlay::Reading& reading)
{
	const size_t count = freerdp_client_stats_max_index();
	reading.values.resize(count);
	for (size_t x = 0; x < count; x++)
		reading.values.at(x) = freerdp_client_stats_value_for_index(context, x);

	for (size_t x = 0; x < freerdp_client_stats_string_max_index(); x++)
	{
		const char* name = freerdp_client_stats_string_name_for_index(x);
		const char* value = freerdp_client_stats_string_value_for_index(context, x);
		if (name && value)
			reading.strings.emplace_back(name, value);
	}

	RdpgfxClientContext* gfx = context->gdi ? context->gdi->gfx : nullptr;
	if (!gfx)
		return;
	/* AV1's codec ID does not exist in a build without AV1 and AV2 */
	const std::vector<std::pair<const char*, UINT16>> ids = {
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
		{ "AV1", RDPGFX_CODECID_AV1 },
#endif
		{ "AVC420", RDPGFX_CODECID_AVC420 },     { "AVC444", RDPGFX_CODECID_AVC444 },
		{ "AVC444v2", RDPGFX_CODECID_AVC444v2 },
#if defined(WITH_GFX_AZURE)
		{ "HEVC420", RDPGFX_CODECID_HEVC420 },   { "HEVC444", RDPGFX_CODECID_HEVC444 },
#endif
	};
	for (const auto& [label, codecId] : ids)
	{
		const char* backend = rdpgfx_stats_decoder_backend(gfx, codecId);
		if (backend)
			reading.backends.emplace_back(label, backend);
		const char* note = rdpgfx_stats_decoder_note(gfx, codecId);
		if (note)
			reading.notes.emplace_back(label, note);
	}
}

/* What this client can decode, by video codec, as the server names them (ASTATS_PDU_ENCODER):
 * the flags a build has and freerdp_codec_supported() opens. H.264, AV1 and AV2 decode 8 bits
 * only (av1.c refuses a picture of more); HEVC has a flag per depth. */
static std::vector<sdl::overlay::Ability> clientCodecFlags(rdpContext* context)
{
	struct Codec
	{
		FreeRDP_CodecFlags flag;
		const char* codec;
		uint32_t chroma;
		uint32_t depth;
	};
	/* the flags of codecs a build leaves out do not exist */
	const std::vector<Codec> codecs = {
		{ FREERDP_CODEC_AVC420, "H.264", 420, 8 },
		{ FREERDP_CODEC_AVC444, "H.264", 444, 8 },
#if defined(WITH_GFX_AZURE)
		{ FREERDP_CODEC_HEVC_I420, "HEVC", 420, 8 },
		{ FREERDP_CODEC_HEVC_I444, "HEVC", 444, 8 },
		{ FREERDP_CODEC_HEVC_I420_10BIT, "HEVC", 420, 10 },
		{ FREERDP_CODEC_HEVC_I444_10BIT, "HEVC", 444, 10 },
#endif
#if defined(WITH_GFX_AV1)
		{ FREERDP_CODEC_AV1_I420, "AV1", 420, 8 },
		{ FREERDP_CODEC_AV1_I444, "AV1", 444, 8 },
#endif
#if defined(WITH_GFX_AV2)
		{ FREERDP_CODEC_AV2_I420, "AV2", 420, 8 },
		{ FREERDP_CODEC_AV2_I444, "AV2", 444, 8 },
#endif
	};
	std::vector<sdl::overlay::Ability> can;
	for (const auto& c : codecs)
	{
		if (freerdp_codec_supported(context, c.flag, FALSE))
			can.push_back({ c.codec, c.chroma, c.depth, "", "", false });
	}
	return can;
}

/* every form's two rounds at this client (docs/codec-system.md), the answer of its /codec-list:
 * the decoder a session would use in each round, with its GPU, or why none */
static std::vector<sdl::overlay::Ability> probeClientForms()
{
	std::vector<sdl::overlay::Ability> can;
	const FREERDP_CODEC_FORM* forms = nullptr;
	const size_t count = freerdp_codec_forms(&forms);
	for (size_t f = 0; forms && (f < count); f++)
	{
		const FREERDP_CODEC_FORM& form = forms[f];
		std::array<FREERDP_CODEC_ROUND_ANSWER, 2> answers{};
		if (!freerdp_codec_form_rounds(&form, FREERDP_CODEC_DECODE, answers.data()))
			continue;
		sdl::overlay::Ability a;
		switch (form.profile.codec)
		{
			case FREERDP_VIDEO_CODEC_H264:
				a.codec = "H.264";
				break;
			case FREERDP_VIDEO_CODEC_HEVC:
				a.codec = "HEVC";
				break;
			case FREERDP_VIDEO_CODEC_AV1:
				a.codec = "AV1";
				break;
			case FREERDP_VIDEO_CODEC_AV2:
				a.codec = "AV2";
				break;
			default:
				continue;
		}
		/* AVC444 is H.264 4:4:4, as the server's list names it */
		a.chroma = form.avc444 ? 444 : form.profile.chroma;
		a.depth = form.profile.bitDepth;
		for (size_t r = 0; r < answers.size(); r++)
		{
			auto& round = (r == 0) ? a.hardwareRound : a.softwareRound;
			round.told = true;
			if (answers.at(r).takes)
				round.backend = answers.at(r).backend;
			round.detail = answers.at(r).text;
		}
		can.push_back(std::move(a));
	}
	return can;
}

/* freerdp_codec_supported() has its answers, asking it opens nothing more */
static std::atomic<bool> codecFlagsKnown = false;

/* What this client can decode: every form's two rounds once their probe ended, before that the
 * flags of clientCodecFlags. The probe opens the real decoders (a GPU's too), so it runs once a
 * process, in its own thread, started at the first ask: no frame and no connection waits on it.
 * The flags open decoders too, for the first who asks, and who asks meanwhile waits (over 2 s on
 * a GPU): the window's thread never does, it gets no answer (mayWait false) until they are there.
 */
static std::optional<std::vector<sdl::overlay::Ability>> clientAbilities(rdpContext* context,
                                                                         bool mayWait)
{
	static std::once_flag once;
	static std::shared_future<std::vector<sdl::overlay::Ability>> probe;
	std::call_once(once,
	               []
	               {
		               try
		               {
			               probe = std::async(std::launch::async,
			                                  []
			                                  {
				                                  std::ignore = freerdp_codec_supported(
				                                      nullptr, FREERDP_CODEC_PLANAR, FALSE);
				                                  codecFlagsKnown = true;
				                                  return probeClientForms();
			                                  })
			                           .share();
		               }
		               catch (const std::system_error&)
		               {
			               /* no thread for it: the flags alone, asked where they are needed */
			               codecFlagsKnown = true;
		               }
	               });
	if (probe.valid() && (probe.wait_for(std::chrono::seconds(0)) == std::future_status::ready))
		return probe.get();
	if (!mayWait && !codecFlagsKnown)
		return std::nullopt;
	return clientCodecFlags(context);
}

/* the decoders that are no video codec */
static std::string otherDecoders(rdpContext* context)
{
	struct Codec
	{
		FreeRDP_CodecFlags flag;
		const char* label;
	};
	const std::vector<Codec> codecs = {
		{ FREERDP_CODEC_REMOTEFX, "RemoteFX" },
		{ FREERDP_CODEC_PROGRESSIVE, "Progressive" },
		{ FREERDP_CODEC_CLEARCODEC, "ClearCodec" },
		{ FREERDP_CODEC_PLANAR, "Planar" },
	};
	std::string list;
	for (const auto& codec : codecs)
	{
		if (!freerdp_codec_supported(context, codec.flag, FALSE))
			continue;
		list += list.empty() ? codec.label : std::string(", ") + codec.label;
	}
	return list;
}

static std::string version(int v)
{
	return std::to_string(SDL_VERSIONNUM_MAJOR(v)) + "." + std::to_string(SDL_VERSIONNUM_MINOR(v)) +
	       "." + std::to_string(SDL_VERSIONNUM_MICRO(v));
}

/* a scale the font and the panels were made for: the same unless it really changed */
static bool sameScale(float a, float b)
{
	return std::fabs(a - b) < 0.001F;
}

SdlOverlay::SdlOverlay(SdlContext* sdl) : _sdl(sdl)
{
	WINPR_ASSERT(_sdl);
#if defined(__EMSCRIPTEN__)
	/* made here, before the session thread can wait on it */
	_tick = CreateEvent(nullptr, TRUE, FALSE, nullptr);
#endif
}

SdlOverlay::~SdlOverlay()
{
#if defined(__EMSCRIPTEN__)
	if (_sdlTimer)
		std::ignore = SDL_RemoveTimer(_sdlTimer);
	if (_tick)
		(void)CloseHandle(_tick);
#endif
}

HANDLE SdlOverlay::tickEvent() const
{
#if defined(__EMSCRIPTEN__)
	return _tick;
#else
	return nullptr;
#endif
}

void SdlOverlay::sessionTick(rdpContext* context)
{
#if defined(__EMSCRIPTEN__)
	if (!_tick || (WaitForSingleObject(_tick, 0) != WAIT_OBJECT_0))
		return;
	(void)ResetEvent(_tick);
	if (wanted() && !read(context, winpr_GetTickCount64NS()))
		WLog_Print(_sdl->getWLog(), WLOG_WARN, "the overlay's reading was not passed on");
#else
	WINPR_UNUSED(context);
#endif
}

bool SdlOverlay::visible() const
{
	return _visible;
}

bool SdlOverlay::openIpc(const char* path)
{
#if defined(__EMSCRIPTEN__)
	WINPR_UNUSED(path);
	WLog_Print(_sdl->getWLog(), WLOG_ERROR, "the web client has no /sdl-stats-ipc");
	return false;
#else
	std::string error;
	std::string where = path ? path : "";
	if (where.empty())
		where = SdlStatsIpc::defaultPath(error);
	if (!where.empty())
		_ipc = SdlStatsIpc::open(where, error);
	if (!_ipc)
	{
		WLog_Print(_sdl->getWLog(), WLOG_ERROR, "/sdl-stats-ipc: %s", error.c_str());
		return false;
	}
	WLog_Print(_sdl->getWLog(), WLOG_INFO, "/sdl-stats-ipc: the statistics go to %s",
	           _ipc->path().c_str());
	return true;
#endif
}

void SdlOverlay::setSink(Sink sink)
{
#if defined(__EMSCRIPTEN__)
	WINPR_UNUSED(sink);
#else
	_sink = std::move(sink);
#endif
}

bool SdlOverlay::ipcOn() const
{
#if defined(__EMSCRIPTEN__)
	return false;
#else
	return (_ipc != nullptr) || static_cast<bool>(_sink);
#endif
}

/* the timer runs for the overlay or the socket */
bool SdlOverlay::wanted() const
{
	return _visible || ipcOn();
}

bool SdlOverlay::show(bool on)
{
	if (on && !_visible.exchange(true) && !ipcOn())
	{
		/* nothing was read while hidden: the averages start over, never across the gap (with
		 * the socket on, the readings went on) */
		std::scoped_lock lock(_mutex);
		_restart = true;
	}
	_visible = on;
	if (!on || !_sdl->isConnected())
		return true;
	return arm();
}

void SdlOverlay::painted()
{
#if !defined(__EMSCRIPTEN__)
	if (_pictureAt == 0)
		_pictureAt = std::chrono::steady_clock::now().time_since_epoch().count();
#endif
}

bool SdlOverlay::connected()
{
	{
		std::scoped_lock lock(_mutex);
		_since = std::chrono::steady_clock::now();
		_pending.reset();
		_restart = true;
		_connection++;
		_startedAt = sdl::stats::localIso8601(std::time(nullptr));
	}
#if !defined(__EMSCRIPTEN__)
	/* the abilities are logged whether the overlay shows or not; a new connection logs them
	 * again */
	_abilityLog = {};
	_screensTeller.start(_sdl->context()->metrics);
#if defined(SDL_PLATFORM_IOS)
	_screensSaid.reset();
	_screensHeard = false;
#endif
	_ticks.start(_sdl->context()->metrics);
	_pictureAt = 0;
	_picker = sdl::overlay::ScreenPicker(_serverScreens);
	if (!_abilityTimer)
	{
		_abilityTimer =
		    freerdp_timer_add(_sdl->context(), intervalNS, onAbilityTimer, this, true) != 0;
		if (!_abilityTimer)
			WLog_Print(_sdl->getWLog(), WLOG_WARN, "the abilities will not be logged: no timer");
	}
#endif
	if (!wanted())
		return true;
	return arm();
}

#if !defined(__EMSCRIPTEN__)
uint64_t SdlOverlay::onAbilityTimer(rdpContext* context, void* userdata,
                                    WINPR_ATTR_UNUSED FreeRDP_TimerID timerID, uint64_t timestamp,
                                    WINPR_ATTR_UNUSED uint64_t interval)
{
	auto overlay = static_cast<SdlOverlay*>(userdata);
	WINPR_ASSERT(overlay);
	overlay->logAbilities(context, timestamp);
	return intervalNS;
}

void SdlOverlay::logAbilities(rdpContext* context, uint64_t timestamp)
{
	if (!_sdl->isConnected())
		return;
	if (!_logNames)
		_logNames.emplace(statsNames());

	sdl::overlay::Reading reading;
	reading.ns = timestamp;
	statsRead(context, reading);

	const auto seconds = sessionSeconds();
	const auto can = *clientAbilities(context, true);
	for (const auto& line : _abilityLog.lines(*_logNames, reading, can, seconds))
		WLog_Print(_sdl->getWLog(), WLOG_INFO, "%s", line.c_str());
	pickScreens(context, reading);
	/* RDP Kit Client reads this line (sdl_screens_answer.hpp) */
	if (const char* did = _screensTeller.tell(context, pictureMs()))
	{
		WLog_Print(_sdl->getWLog(), WLOG_INFO, "screens on the server: %s", did);
#if defined(SDL_PLATFORM_IOS)
		_screensSaid = client_common_screens_answer(context, pictureMs().value_or(0));
		_screensHeard = true;
#endif
	}

	std::string screens;
	std::string abilities;
	for (const auto& [key, v] : reading.strings)
	{
		if (key == "SERVER_SCREENS")
			screens = v;
		else if (key == "SERVER_ABILITIES")
			abilities = v;
	}
#if defined(SDL_PLATFORM_IOS)
	const auto shownMs = pictureMs().value_or(0);
	if (!_screensHeard && (shownMs >= sdl::screens::answerMs))
	{
		/* with Auto a server answers only when it refused: the size is looked at all the same */
		_screensSaid = CLIENT_SCREENS_NOTHING;
		_screensHeard = true;
	}
	/* the size the server first draws may not be the one it makes: a moment later it is */
	if (_screensSaid && (shownMs >= 3000))
	{
		sdl::ios::screensTold(_sdl->session(), *_screensSaid,
		                      freerdp_settings_get_uint32(context->settings, FreeRDP_DesktopWidth),
		                      freerdp_settings_get_uint32(context->settings, FreeRDP_DesktopHeight),
		                      sdl::overlay::parseScreens(screens).size());
		_screensSaid.reset();
	}
#endif
	/* asked of the client's core too: it makes the offer, so no row fails before it is sent */
	auto codecs = sdl::codec::both(sdl::overlay::parseAbilities(abilities), can);
	codecs.erase(
	    std::remove_if(codecs.begin(), codecs.end(),
	                   [context](const sdl::panel::Form& form)
	                   {
		                   const FREERDP_CLIENT_FORM one = { static_cast<BYTE>(form.codec),
			                                                 static_cast<UINT16>(form.chroma),
			                                                 static_cast<BYTE>(form.depth) };
		                   return !freerdp_client_codec_decodes(context, &one);
	                   }),
	    codecs.end());
	bool changed = false;
	{
		std::scoped_lock lock(_barLock);
		const bool silent =
		    screens.empty() && sdl::overlay::serverSilent(*_logNames, reading, seconds);
		changed = (screens != _barScreens) || (silent != _barInfo.silent);
		_barScreens = screens;
		_barInfo.silent = silent;
		_barInfo.screens = sdl::overlay::parseScreens(screens);
		_barInfo.live = sdl::overlay::livePair(*_logNames, reading, "\xC2\xBB");
		_barInfo.codecs = std::move(codecs);
		_barInfo.decoder =
		    static_cast<uint32_t>(sdl::overlay::decoderHardware(*_logNames, reading));
	}
	/* a window per screen takes its name from the list */
	const sdl::events::Of of(_sdl->session());
	if (changed && !sdl_push_user_event(SDL_EVENT_USER_SCREENS))
		WLog_Print(_sdl->getWLog(), WLOG_DEBUG, "the new screen list was not passed on");
}

void SdlOverlay::pickScreens(rdpContext* context, const sdl::overlay::Reading& reading)
{
	{
		/* the bar's pick: the picker starts again with it, as with /server-screens */
		std::scoped_lock lock(_barLock);
		if (_requested)
		{
			_serverScreens = *_requested;
			_picker = sdl::overlay::ScreenPicker(_serverScreens);
			_ticks.picked(_serverScreens);
			_requested.reset();
			_closedDropped = std::move(_requestedDropped);
			_requestedDropped.clear();
			_closedList = 0;
		}
	}
	const auto& names = *_logNames;
	const auto value = [&](const char* name) { return names.get(reading, name).value_or(0); };

	/* the answer to a pick that left out screens whose window was closed: never silent */
	if (!_closedDropped.empty() && (_closedList != 0) &&
	    (value("SERVER_PICK_ANSWERS") != _closedAnswers) &&
	    (value("SERVER_PICK_LIST") == _closedList))
	{
		const auto result = value("SERVER_PICK_RESULT");
		const auto line = sdl_server_layout::closedAnswer(result, _closedDropped,
		                                                  sdl::overlay::pickResultText(result));
		if (!line)
			_closedList = 0; /* the list changed: the pick on the next one is answered */
		else
		{
			if (!line->empty())
				WLog_Print(_sdl->getWLog(), WLOG_WARN, "%s", line->c_str());
			_closedDropped.clear();
		}
	}

	for (const auto& line :
	     _picker.onResult(value("SERVER_PICK_LIST"), value("SERVER_PICK_RESULT")))
		WLog_Print(_sdl->getWLog(), WLOG_INFO, "%s", line.c_str());

	/* the list's own number (SERVER_SCREENS_LIST); a client_stats without it: the count of
	 * lists this client received, the same while the channel stays up */
	const uint64_t list = names.has("SERVER_SCREENS_LIST") ? value("SERVER_SCREENS_LIST")
	                                                       : value("SERVER_SCREENS_UPDATES");
	std::string screens;
	for (const auto& [key, v] : reading.strings)
	{
		if (key == "SERVER_SCREENS")
			screens = v;
	}
	const auto seconds = sessionSeconds();
	const auto answers = value("SERVER_PICK_ANSWERS");
	const auto told = sdl::overlay::parseScreens(screens);
	const auto step = _picker.onList(list, told);
	for (const auto& line : step.lines)
		WLog_Print(_sdl->getWLog(), WLOG_INFO, "%s", line.c_str());
	/* RDP Kit Client reads this line (sdl_screens_answer.hpp) */
	if (const char* ticks = _ticks.tell(value("SERVER_SCREENS_UPDATES"), told, answers,
	                                    value("SERVER_PICK_RESULT")))
		WLog_Print(_sdl->getWLog(), WLOG_INFO, "screens to show: %s", ticks);
	if (!step.ids.empty())
	{
		if (sendPick(context, list, step.ids))
		{
			_picker.noteSent(seconds, answers);
			if (!_closedDropped.empty())
			{
				_closedList = list;
				_closedAnswers = answers;
			}
		}
		else
			WLog_Print(_sdl->getWLog(), WLOG_WARN,
			           "/server-screens: the pick could not be sent (no statistics channel)");
	}
	for (const auto& line : _picker.onTick(seconds, answers))
		WLog_Print(_sdl->getWLog(), WLOG_WARN, "%s", line.c_str());
	for (const auto& line : _picker.onNoList(sdl::overlay::serverSilent(names, reading, seconds)))
		WLog_Print(_sdl->getWLog(), WLOG_WARN, "%s", line.c_str());
}
#endif

void SdlOverlay::setAstats(AstatsClientContext* astats)
{
	std::scoped_lock lock(_astatsLock);
	_astats = astats;
}

#if !defined(__EMSCRIPTEN__)
bool SdlOverlay::sendPick(WINPR_ATTR_UNUSED rdpContext* context, uint64_t list,
                          const std::vector<uint8_t>& ids)
{
	/* held while sending: the channel cannot go meanwhile (setAstats waits) */
	std::scoped_lock lock(_astatsLock);
	if (!_astats || !_astats->Pick || (list > UINT32_MAX))
		return false;
	const UINT rc = _astats->Pick(_astats, static_cast<UINT32>(list), ids.data(), ids.size());
	if (rc != CHANNEL_RC_OK)
		WLog_Print(_sdl->getWLog(), WLOG_WARN, "/server-screens: the pick failed: 0x%08" PRIx32,
		           rc);
	return rc == CHANNEL_RC_OK;
}

/* the ability timer's (the browser has none) */
std::optional<uint64_t> SdlOverlay::pictureMs() const
{
	const std::chrono::steady_clock::duration at(_pictureAt.load());
	if (at.count() == 0)
		return std::nullopt;
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
	                                 std::chrono::steady_clock::now().time_since_epoch() - at)
	                                 .count());
}

uint64_t SdlOverlay::sessionSeconds()
{
	std::chrono::steady_clock::time_point since;
	{
		std::scoped_lock lock(_mutex);
		since = _since;
	}
	return static_cast<uint64_t>(
	    std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - since)
	        .count());
}
#endif

void SdlOverlay::setServerScreens(std::vector<uint32_t> numbers)
{
	_serverScreens = std::move(numbers);
#if !defined(__EMSCRIPTEN__)
	_ticks.ask(_serverScreens);
#endif
}

bool SdlOverlay::wantsServerScreens() const
{
	return !_serverScreens.empty();
}

SdlOverlay::BarInfo SdlOverlay::barInfo() const
{
	std::scoped_lock lock(_barLock);
	return _barInfo;
}

void SdlOverlay::requestScreens(std::vector<uint32_t> numbers, std::vector<uint32_t> dropped)
{
	std::scoped_lock lock(_barLock);
	_requested = std::move(numbers);
	_requestedDropped = std::move(dropped);
}

bool SdlOverlay::arm()
{
	/* one timer at most: the one that sees _armed false adds it */
	bool expected = false;
	if (!_armed.compare_exchange_strong(expected, true))
		return true;

#if defined(__EMSCRIPTEN__)
	/* libfreerdp has no freerdp_timer_* in the browser: SDL's timer wakes the session thread,
	 * which takes the reading (sessionTick) */
	if (_tick)
		_sdlTimer = SDL_AddTimerNS(firstIntervalNS, onSdlTimer, this);
	const bool started = _tick && (_sdlTimer != 0);
#else
	const bool started =
	    freerdp_timer_add(_sdl->context(), firstIntervalNS, onTimer, this, true) != 0;
#endif
	if (!started)
	{
		_armed = false;
		WLog_Print(_sdl->getWLog(), WLOG_ERROR, "the overlay's timer could not start");
		return false;
	}
	return true;
}

bool SdlOverlay::keepTimer()
{
	if (wanted())
		return true;
	/* Stop, unless it was shown again meanwhile: then this timer goes on, or the one a show
	 * added does (the compare exchange lets only one go on). */
	_armed = false;
	if (!wanted())
		return false;
	bool expected = false;
	return _armed.compare_exchange_strong(expected, true);
}

#if defined(__EMSCRIPTEN__)
Uint64 SDLCALL SdlOverlay::onSdlTimer(void* userdata, WINPR_ATTR_UNUSED SDL_TimerID timerID,
                                      WINPR_ATTR_UNUSED Uint64 interval)
{
	auto overlay = static_cast<SdlOverlay*>(userdata);
	WINPR_ASSERT(overlay);
	if (!overlay->keepTimer())
		return 0;
	(void)SetEvent(overlay->_tick);
	return intervalNS;
}
#endif

uint64_t SdlOverlay::onTimer(rdpContext* context, void* userdata,
                             WINPR_ATTR_UNUSED FreeRDP_TimerID timerID, uint64_t timestamp,
                             WINPR_ATTR_UNUSED uint64_t interval)
{
	auto overlay = static_cast<SdlOverlay*>(userdata);
	WINPR_ASSERT(overlay);

	if (!overlay->keepTimer())
		return 0;

	if (!overlay->read(context, timestamp))
		WLog_Print(overlay->_sdl->getWLog(), WLOG_WARN, "the overlay's reading was not passed on");
	return intervalNS;
}

bool SdlOverlay::read(rdpContext* context, uint64_t timestamp)
{
	WINPR_ASSERT(context);

	sdl::overlay::Reading reading;
	reading.ns = timestamp;
	reading.wallMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
	                                           std::chrono::system_clock::now().time_since_epoch())
	                                           .count());
	reading.desktopWidth = freerdp_settings_get_uint32(context->settings, FreeRDP_DesktopWidth);
	reading.desktopHeight = freerdp_settings_get_uint32(context->settings, FreeRDP_DesktopHeight);
	statsRead(context, reading);

	{
		std::scoped_lock lock(_mutex);
		_pending = std::move(reading);
	}
	const sdl::events::Of of(_sdl->session());
	return sdl_push_user_event(SDL_EVENT_USER_OVERLAY);
}

void SdlOverlay::clientRows(const char* rendererName, const std::string& hidpi)
{
	_client.clear();
	_hidpi = hidpi;
	_client.emplace_back(
	    sdl::overlay::Row{ "FreeRDP", sdl::overlay::versionText(freerdp_get_version_string(),
	                                                            freerdp_get_build_revision()) });
	_client.emplace_back(
	    sdl::overlay::Row{ "Build", sdl::overlay::buildSummary(freerdp_get_build_config()) });
	_client.emplace_back(sdl::overlay::Row{ "SDL", version(SDL_GetVersion()) + ", SDL_ttf " +
	                                                   version(TTF_Version()) + ", renderer " +
	                                                   (rendererName ? rendererName : "unknown") });
	_clientChecked = codecFlagsKnown;
	_client.emplace_back(sdl::overlay::Row{ "Other decoders", _clientChecked
	                                                              ? otherDecoders(_sdl->context())
	                                                              : sdl::overlay::beingChecked });
	if (!hidpi.empty())
		_client.emplace_back(sdl::overlay::Row{ "HiDPI", hidpi });
}

bool SdlOverlay::update(int windowWidth, int windowHeight, const char* rendererName,
                        const std::string& hidpi)
{
	std::optional<sdl::overlay::Reading> reading;
	std::chrono::steady_clock::time_point since;
	bool restart = false;
	{
		std::scoped_lock lock(_mutex);
		reading.swap(_pending);
		since = _since;
		restart = _restart;
		_restart = false;
	}
	if (restart)
		_history.clear();
	if (!reading || !wanted())
		return false;

	if (!_names)
	{
		_statNames = statsNames();
		_names.emplace(_statNames);
	}
	const auto& names = *_names;
	const auto can = clientAbilities(_sdl->context(), false);
	/* without a window there is no renderer to name yet */
	if (_client.empty() || !rendererName || (_hidpi != hidpi) || !_clientChecked)
		clientRows(rendererName, hidpi);

	sdl::overlay::View view;
	view.windowWidth = windowWidth;
	view.windowHeight = windowHeight;
	view.sessionSeconds = static_cast<uint64_t>(
	    std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - since)
	        .count());

	/* This client and Server: what each end is and can */
	_left = _client;
	const auto decoders = sdl::overlay::clientAbilityRows(names, *reading, can);
	_left.insert(_left.end(), decoders.begin(), decoders.end());
	_server = sdl::overlay::abilityRows(names, *reading, can, view.sessionSeconds);
	const auto screens = sdl::overlay::screenRows(names, *reading);
	_server.insert(_server.end(), screens.begin(), screens.end());
	const auto server = sdl::overlay::serverRows(names, *reading);
	_server.insert(_server.end(), server.begin(), server.end());
	/* Live: the pair in use, then the numbers of now and the averages */
	_right = sdl::overlay::liveRows(names, *reading);
	for (auto& row : sdl::overlay::realtimeRows(names, *reading, _history.latest(), view))
		_right.push_back(std::move(row));
	_history.add(std::move(*reading));
	const sdl::overlay::Reading* latest = _history.latest();
	for (auto& row : sdl::overlay::averageRows(names, _history))
		_right.push_back(std::move(row));
	_generation++;
	if (latest)
		publish(view, *latest);
	return _visible;
}

void SdlOverlay::publish(const sdl::overlay::View& view, const sdl::overlay::Reading& reading)
{
#if defined(__EMSCRIPTEN__)
	WINPR_UNUSED(view);
	WINPR_UNUSED(reading);
#else
	if (!_ipc && !_sink)
		return;
	sdl::stats::Snapshot snapshot;
	snapshot.seq = ++_ipcSeq;
	{
		std::scoped_lock lock(_mutex);
		snapshot.connection = _connection;
		snapshot.startedAt = _startedAt;
	}
	snapshot.sessionSeconds = view.sessionSeconds;
	snapshot.windowWidth = view.windowWidth;
	snapshot.windowHeight = view.windowHeight;
	snapshot.names = &_statNames;
	snapshot.reading = &reading;
	snapshot.client = &_left;
	snapshot.server = &_server;
	snapshot.realtime = &_right;
	auto json = sdl::stats::toJson(snapshot);
	if (_sink)
	{
		std::string transport;
		for (const auto& [key, v] : reading.strings)
		{
			if (key == "TRANSPORT")
				transport = v;
		}
		_sink(json, transport);
	}
	if (_ipc)
		_ipc->publish(std::move(json));
#endif
}

const std::vector<sdl::overlay::Row>& SdlOverlay::left() const
{
	return _left;
}

const std::vector<sdl::overlay::Row>& SdlOverlay::server() const
{
	return _server;
}

const std::vector<sdl::overlay::Row>& SdlOverlay::right() const
{
	return _right;
}

uint64_t SdlOverlay::generation() const
{
	return _generation;
}

SdlOverlayPainter::SdlOverlayPainter(SDL_Renderer* renderer)
    : _renderer(renderer), _engine(TTF_CreateRendererTextEngine(renderer))
{
	if (!_engine)
		WLog_WARN(TAG, "TTF_CreateRendererTextEngine: %s", SDL_GetError());
}

SdlOverlayPainter::~SdlOverlayPainter()
{
	clear();
	if (_font)
		TTF_CloseFont(_font);
	if (_engine)
		TTF_DestroyRendererTextEngine(_engine);
}

void SdlOverlayPainter::clear()
{
	for (auto* list : { &_left, &_server, &_right })
	{
		for (auto& cell : *list)
		{
			if (cell.label)
				TTF_DestroyText(cell.label);
			if (cell.value)
				TTF_DestroyText(cell.value);
		}
		list->clear();
	}
}

std::vector<SdlOverlayPainter::Cell>
SdlOverlayPainter::cells(const std::vector<sdl::overlay::Row>& rows, const char* title)
{
	std::vector<Cell> list;
	/* a part with rows starts with its title, across the part, brighter than its labels */
	if (!rows.empty() && title)
	{
		Cell cell;
		cell.title = true;
		cell.label = TTF_CreateText(_engine, _font, title, 0);
		if (cell.label)
			std::ignore = TTF_SetTextColor(cell.label, 0x8C, 0xD2, 0xFF, 0xFF);
		list.push_back(cell);
	}
	for (const auto& row : rows)
	{
		Cell cell;
		if (!row.label.empty())
			cell.label = TTF_CreateText(_engine, _font, row.label.c_str(), row.label.size());
		if (!row.value.empty())
			cell.value = TTF_CreateText(_engine, _font, row.value.c_str(), row.value.size());
		for (auto* text : { cell.label, cell.value })
		{
			if (text)
				std::ignore = TTF_SetTextColor(text, 0xFF, 0xFF, 0xFF, 0xFF);
		}
		/* the labels a little dimmer than the values */
		if (cell.label)
			std::ignore = TTF_SetTextColor(cell.label, 0xB8, 0xC4, 0xD0, 0xFF);
		list.push_back(cell);
	}
	return list;
}

bool SdlOverlayPainter::rebuild(const SdlOverlay& overlay, float scale)
{
	if (!_engine)
		return false;

	constexpr float points = 13.0F;
	if (!_font)
	{
		auto ops = SDL3ResourceManager::get(SDLResourceManager::typeFonts(),
		                                    "OpenSans-VariableFont_wdth,wght.ttf");
		if (!ops)
			return false;
		_font = TTF_OpenFontIO(ops, true, points * scale);
		if (!_font)
		{
			WLog_WARN(TAG, "TTF_OpenFontIO: %s", SDL_GetError());
			return false;
		}
	}
	else if (!sameScale(scale, _scale))
		std::ignore = TTF_SetFontSize(_font, points * scale);

	clear();
	_left = cells(overlay.left(), sdl::overlay::clientTitle);
	_server = cells(overlay.server(), sdl::overlay::serverTitle);
	_right = cells(overlay.right(), sdl::overlay::liveTitle);
	_scale = scale;
	_generation = overlay.generation();
	return true;
}

SDL_FPoint SdlOverlayPainter::panelSize(const std::vector<Cell>& list, float& labelWidth) const
{
	labelWidth = 0;
	float valueWidth = 0;
	float titleWidth = 0;
	for (const auto& cell : list)
	{
		int w = 0;
		int h = 0;
		if (cell.title)
		{
			if (cell.label && TTF_GetTextSize(cell.label, &w, &h))
				titleWidth = std::max(titleWidth, static_cast<float>(w));
			continue;
		}
		if (cell.label && TTF_GetTextSize(cell.label, &w, &h))
			labelWidth = std::max(labelWidth, static_cast<float>(w));
		if (cell.value && TTF_GetTextSize(cell.value, &w, &h))
			valueWidth = std::max(valueWidth, static_cast<float>(w));
	}
	const float gap = 12.0F * _scale;
	const float pad = 8.0F * _scale;
	const auto lines = static_cast<float>(list.size());
	return { pad + std::max(labelWidth + gap + valueWidth, titleWidth) + pad,
		     pad + (lines * static_cast<float>(TTF_GetFontLineSkip(_font))) + pad };
}

void SdlOverlayPainter::drawPanel(const std::vector<Cell>& list, const sdl::overlay::Box& where)
{
	if (list.empty())
		return;

	float labelWidth = 0;
	std::ignore = panelSize(list, labelWidth);
	const float x = where.x;
	const float y = where.y;

	const SDL_FRect box = { where.x, where.y, where.w, where.h };
	std::ignore = SDL_SetRenderDrawColor(_renderer, 0x10, 0x14, 0x18, 0xA8);
	std::ignore = SDL_RenderFillRect(_renderer, &box);

	const float gap = 12.0F * _scale;
	const float pad = 8.0F * _scale;
	const auto skip = static_cast<float>(TTF_GetFontLineSkip(_font));
	float line = y + pad;
	for (const auto& cell : list)
	{
		if (cell.label)
			std::ignore = TTF_DrawRendererText(cell.label, x + pad, line);
		if (cell.value)
			std::ignore = TTF_DrawRendererText(cell.value, x + pad + labelWidth + gap, line);
		line += skip;
	}
}

void SdlOverlayPainter::draw(const SdlOverlay& overlay, int width, int height, float scale)
{
	if ((scale <= 0.0F) || (width <= 0) || (height <= 0))
		return;
	if ((overlay.generation() != _generation) || !sameScale(scale, _scale))
	{
		if (!rebuild(overlay, scale))
			return;
	}

	SDL_BlendMode mode = SDL_BLENDMODE_NONE;
	Uint8 r = 0;
	Uint8 g = 0;
	Uint8 b = 0;
	Uint8 a = 0;
	std::ignore = SDL_GetRenderDrawBlendMode(_renderer, &mode);
	std::ignore = SDL_GetRenderDrawColor(_renderer, &r, &g, &b, &a);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, SDL_BLENDMODE_BLEND);

	float labelWidth = 0;
	const auto size = [&](const std::vector<Cell>& list)
	{
		const auto s = list.empty() ? SDL_FPoint{ 0, 0 } : panelSize(list, labelWidth);
		return sdl::overlay::Box{ 0, 0, s.x, s.y };
	};
	const auto where = sdl::overlay::layout(size(_left), size(_server), size(_right),
	                                        static_cast<float>(width), 12.0F * _scale);
	drawPanel(_left, where.left);
	drawPanel(_server, where.server);
	drawPanel(_right, where.right);

	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, mode);
	std::ignore = SDL_SetRenderDrawColor(_renderer, r, g, b, a);
}
