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

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <mutex>
#include <optional>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <freerdp/client/astats.h>
#include <freerdp/freerdp.h>
#include <freerdp/timer.h>

#include "sdl_codec_model.hpp"
#include "sdl_overlay_model.hpp"
#include "sdl_screens_answer.hpp"
#if !defined(__EMSCRIPTEN__)
#include "sdl_stats_ipc.hpp"
#endif

class SdlContext;

/** The stats and info overlay: off by default, a hotkey shows and hides it.
 *
 * The client's runtime statistics are read once a second on the session thread, by a FreeRDP
 * timer that runs only while the overlay shows (or /sdl-stats-ipc is on), and drawn on SDL's
 * thread over the picture, never into it: the session's size and picture do not change. Off,
 * nothing runs.
 *
 * With /sdl-stats-ipc the same rows, and the statistics they come from, also go to a local
 * socket as one line of JSON per reading (sdl_stats_json.hpp), whether the overlay shows or not:
 * a program measures the real client the way the overlay shows it.
 *
 * Shown or not, a second timer (1 s, outside the browser) writes the abilities to the client log
 * at INFO, each line once: what this client can decode, that the server does not tell its own,
 * and the live encoder → decoder pair when it changes (sdl::overlay::AbilityLog). */
class SdlOverlay
{
  public:
	explicit SdlOverlay(SdlContext* sdl);
	SdlOverlay(const SdlOverlay& other) = delete;
	SdlOverlay(SdlOverlay&& other) = delete;
	~SdlOverlay();
	SdlOverlay& operator=(const SdlOverlay& other) = delete;
	SdlOverlay& operator=(SdlOverlay&& other) = delete;

	[[nodiscard]] bool visible() const;

	/** Before the session starts: send every reading to a socket at path (nullptr or empty:
	 * the default path). @return false when the socket could not open, the reason logged */
	[[nodiscard]] bool openIpc(const char* path);

	/** a /sdl-stats-ipc line and the transport it names ("QUIC", "TCP ..."), for /control */
	using Sink = std::function<void(const std::string& json, const std::string& transport)>;

	/** Before the session starts: hand every reading to sink as well, as a socket's reader
	 * gets it (/control) */
	void setSink(Sink sink);

	/** SDL's thread: show or hide. Shown before the session connects, it starts with it. */
	[[nodiscard]] bool show(bool on);

	/** Before the session starts (/server-screens): the server's screens to show, numbered
	 * from 1. The same timer as the ability log asks the server for them, list by list
	 * (sdl::overlay::ScreenPicker), over the statistics channel. */
	void setServerScreens(std::vector<uint32_t> numbers);
	[[nodiscard]] bool wantsServerScreens() const;

	/** What the top bar shows of the server: its screens (the newest list) and the live pair,
	 * as the ability timer last read them (empty in the browser, which has no timer) */
	struct BarInfo
	{
		std::vector<sdl::overlay::ServerScreen> screens;
		bool silent = false; /**< no list, and none will come: an old server */
		std::string live;
		std::vector<sdl::panel::Form> codecs; /**< what both ends can */
		uint32_t decoder = 0;                 /**< FREERDP_DECODE_HARDWARE of the pictures now */
	};
	/** Any thread */
	[[nodiscard]] BarInfo barInfo() const;
	/** Any thread, the top bar: show these screens from now on, as /server-screens would; the
	 * ability timer asks the server at its next tick, and a reconnect keeps them */
	void requestScreens(std::vector<uint32_t> numbers, std::vector<uint32_t> dropped = {});

	/** Any thread: the statistics channel's interface when it connects, nullptr when it goes;
	 * the picks are sent over it. */
	void setAstats(AstatsClientContext* astats);

	/** The session thread, when a connection (or a reconnect) is up: rows start again. */
	[[nodiscard]] bool connected();
	/** The session thread: the server drew something */
	void painted();

	/** SDL's thread, on SDL_EVENT_USER_OVERLAY: take the newest reading, build the rows and
	 * send them to the socket, if any. rendererName may be nullptr (no window).
	 * @return true when there is something new to draw */
	[[nodiscard]] bool update(int windowWidth, int windowHeight, const char* rendererName,
	                          const std::string& hidpi = {});

	/** The rows to draw: client info on the left, the server under it, the real-time part on
	 * the right. A new generation means the rows changed. */
	[[nodiscard]] const std::vector<sdl::overlay::Row>& left() const;
	[[nodiscard]] const std::vector<sdl::overlay::Row>& server() const;
	[[nodiscard]] const std::vector<sdl::overlay::Row>& right() const;
	[[nodiscard]] uint64_t generation() const;

	/** The session thread: a handle its loop waits on as well, nullptr for none. In the browser,
	 * where libfreerdp has no freerdp_timer_* (libfreerdp/core/timer.c), SDL's timer sets it and
	 * the loop calls sessionTick(), so the reading is still taken on the session thread. */
	[[nodiscard]] HANDLE tickEvent() const;
	/** The session thread, after its wait: take a reading if SDL's timer asked for one */
	void sessionTick(rdpContext* context);

  private:
	[[nodiscard]] bool ipcOn() const;
	[[nodiscard]] bool wanted() const;
	[[nodiscard]] bool arm();
	void publish(const sdl::overlay::View& view, const sdl::overlay::Reading& reading);
	[[nodiscard]] static uint64_t onTimer(rdpContext* context, void* userdata,
	                                      FreeRDP_TimerID timerID, uint64_t timestamp,
	                                      uint64_t interval);
	[[nodiscard]] bool read(rdpContext* context, uint64_t timestamp);
	/** false: stop the timer (nothing wants a reading), true: go on */
	[[nodiscard]] bool keepTimer();
#if !defined(__EMSCRIPTEN__)
	[[nodiscard]] static uint64_t onAbilityTimer(rdpContext* context, void* userdata,
	                                             FreeRDP_TimerID timerID, uint64_t timestamp,
	                                             uint64_t interval);
	void logAbilities(rdpContext* context, uint64_t timestamp);
#endif
#if defined(__EMSCRIPTEN__)
	[[nodiscard]] static Uint64 SDLCALL onSdlTimer(void* userdata, SDL_TimerID timerID,
	                                               Uint64 interval);
	HANDLE _tick = nullptr;    /* set by SDL's timer, waited on by the session thread */
	SDL_TimerID _sdlTimer = 0; /* the last timer armed (one arm at a time, _armed) */
#endif
	void clientRows(const char* rendererName, const std::string& hidpi);

	SdlContext* _sdl;
	std::atomic<bool> _visible = false;
	std::atomic<bool> _armed = false;

	/* written on the session thread, taken on SDL's */
	std::mutex _mutex;
	std::optional<sdl::overlay::Reading> _pending;
	std::chrono::steady_clock::time_point _since;
	bool _restart = false;
	uint64_t _connection = 0;
	std::string _startedAt;

#if !defined(__EMSCRIPTEN__)
	/* opened before the session starts, closed with the overlay */
	std::unique_ptr<SdlStatsIpc> _ipc;
	Sink _sink;

	/* the session thread only: the ability log's timer (added once, it outlives a reconnect)
	 * and what it has logged of this connection */
	bool _abilityTimer = false;
	std::optional<sdl::overlay::Names> _logNames;
	sdl::overlay::AbilityLog _abilityLog;
	sdl::overlay::ScreenPicker _picker;
	sdl::screens::Teller _screensTeller;
#if defined(SDL_PLATFORM_IOS)
	/* what it told last, until the user is told too (sdl::ios::screensTold) */
	std::optional<CLIENT_SCREENS_ANSWER> _screensSaid;
	bool _screensHeard = false; /* anything, or that nothing will come */
#endif
	sdl::screens::Ticks _ticks;
	/* this connection's first picture on the steady clock; 0: none yet */
	std::atomic<std::chrono::steady_clock::rep> _pictureAt = 0;
	void pickScreens(rdpContext* context, const sdl::overlay::Reading& reading);
	/** milliseconds since this connection's first picture, nothing before it */
	[[nodiscard]] std::optional<uint64_t> pictureMs() const;
	/** seconds since the connection (or reconnect) came up */
	[[nodiscard]] uint64_t sessionSeconds();
	/** the session thread: send the pick over the statistics channel; false without one */
	[[nodiscard]] bool sendPick(rdpContext* context, uint64_t list,
	                            const std::vector<uint8_t>& ids);
#endif
	/* /server-screens, set before the session starts */
	std::vector<uint32_t> _serverScreens;
	/* the channel's thread sets it, the session thread sends with it */
	std::mutex _astatsLock;
	AstatsClientContext* _astats = nullptr;
	/* the ability timer writes it, SDL's thread reads it; the bar's request the other way */
	mutable std::mutex _barLock;
	BarInfo _barInfo;
	std::string _barScreens; /* the list _barInfo was read from */
	std::optional<std::vector<uint32_t>> _requested;
	std::vector<uint32_t> _requestedDropped; /* screens whose window the user closed */
	/* the ability timer's: the closed screens of the pick sent, and the server's answer count
	 * when it was sent (0 list: not sent yet), to say when the server still sends them */
	std::vector<uint32_t> _closedDropped;
	uint64_t _closedList = 0;
	uint64_t _closedAnswers = 0;

	/* SDL's thread only */
	std::vector<std::string> _statNames;
	std::optional<sdl::overlay::Names> _names;
	uint64_t _ipcSeq = 0;
	sdl::overlay::History _history;
	std::vector<sdl::overlay::Row> _client;
	std::string _hidpi; /* the HiDPI line the client rows were made with */
	bool _clientChecked = false; /* and whether the decoders were known then */
	std::vector<sdl::overlay::Row> _left;
	std::vector<sdl::overlay::Row> _server;
	std::vector<sdl::overlay::Row> _right;
	uint64_t _generation = 0;
};

/** Draws the overlay's rows with one window's renderer; the window owns it and frees it before
 * its renderer. */
class SdlOverlayPainter
{
  public:
	explicit SdlOverlayPainter(SDL_Renderer* renderer);
	SdlOverlayPainter(const SdlOverlayPainter& other) = delete;
	SdlOverlayPainter(SdlOverlayPainter&& other) = delete;
	~SdlOverlayPainter();
	SdlOverlayPainter& operator=(const SdlOverlayPainter& other) = delete;
	SdlOverlayPainter& operator=(SdlOverlayPainter&& other) = delete;

	/** Draw onto the renderer's current target, whose size is width x height pixels. */
	void draw(const SdlOverlay& overlay, int width, int height, float scale);

  private:
	struct Cell
	{
		TTF_Text* label = nullptr;
		TTF_Text* value = nullptr;
		bool title = false; /**< the part's title: label only, across the part */
	};

	void clear();
	[[nodiscard]] bool rebuild(const SdlOverlay& overlay, float scale);
	[[nodiscard]] std::vector<Cell> cells(const std::vector<sdl::overlay::Row>& rows,
	                                      const char* title);
	void drawPanel(const std::vector<Cell>& list, const sdl::overlay::Box& where);
	[[nodiscard]] SDL_FPoint panelSize(const std::vector<Cell>& list, float& labelWidth) const;

	SDL_Renderer* _renderer;
	TTF_TextEngine* _engine = nullptr;
	TTF_Font* _font = nullptr;
	float _scale = 0.0F;
	uint64_t _generation = UINT64_MAX;
	std::vector<Cell> _left;
	std::vector<Cell> _server;
	std::vector<Cell> _right;
};
