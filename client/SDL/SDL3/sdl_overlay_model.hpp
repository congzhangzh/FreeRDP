/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what the stats and info overlay shows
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
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

/* Turns readings of the client's runtime statistics into the overlay's rows. Nothing here
 * counts or touches a session, so it is tested without one. */
namespace sdl::overlay
{
	/** One reading of the statistics, taken on the session thread. */
	struct Reading
	{
		uint64_t ns = 0;              /**< when it was taken, in ns from any base */
		uint64_t wallMs = 0;          /**< the same moment by the wall clock, ms since 1970 (UTC) */
		std::vector<uint64_t> values; /**< by statistic index */
		uint32_t desktopWidth = 0;
		uint32_t desktopHeight = 0;
		/** decoder backend names, by codec label ("AVC420", "AV1"), empty if none decoded */
		std::vector<std::pair<std::string, std::string>> backends;
		/** the information strings by name (SERVER_HOSTNAME, ...), only those the session has */
		std::vector<std::pair<std::string, std::string>> strings;
	};

	/** The statistics' names, looked up once: an index means nothing from one version to the
	 * next, a name does. Unused slots and repeated names are left out, the first one wins. */
	class Names
	{
	  public:
		explicit Names(const std::vector<std::string>& names);

		/** @return the value of name in r, or nothing when this client has no such statistic */
		[[nodiscard]] std::optional<uint64_t> get(const Reading& r, const std::string& name) const;
		[[nodiscard]] bool has(const std::string& name) const;

		/** @return false for a name that is no statistic: empty, or an unused slot */
		[[nodiscard]] static bool used(const std::string& name);

	  private:
		std::unordered_map<std::string, size_t> _index;
	};

	struct Row
	{
		std::string label;
		std::string value;
	};

	/** What the overlay knows besides the statistics. */
	struct View
	{
		int windowWidth = 0;
		int windowHeight = 0;
		uint64_t sessionSeconds = 0;
	};

	/** The readings of the last five minutes, oldest first, to average the rates over 5 s,
	 * 1 min and 5 min. It keeps one reading older than five minutes as the base of that
	 * window and drops the rest. */
	class History
	{
	  public:
		static constexpr uint64_t longestNs = 300ull * 1000000000ull;

		/** a reading that is not newer than the last one starts the history over */
		void add(Reading reading);
		void clear();

		/** @return the newest reading, or nullptr */
		[[nodiscard]] const Reading* latest() const;
		/** @return the newest reading at least ageNs older than the newest one, or nullptr
		 * when the history does not reach that far back */
		[[nodiscard]] const Reading* before(uint64_t ageNs) const;

		[[nodiscard]] size_t size() const;

	  private:
		std::deque<Reading> _readings;
	};

	/** Rates over the last 1 s, 5 s, 1 min and 5 min: frames, network in and out. A window the
	 * history does not cover yet, or in which a counter went down (a new connection), shows
	 * "–". Nothing without a reading. */
	[[nodiscard]] std::vector<Row> averageRows(const Names& names, const History& history);

	/** The real-time part: picture, decoders, network and sound, as the web client's Info card
	 * shows them. prev: the reading before now, or nullptr; a counter that went down gives no
	 * rate. */
	[[nodiscard]] std::vector<Row> realtimeRows(const Names& names, const Reading& now,
	                                            const Reading* prev, const View& view);

	/** The server part, under the client part: what the server announced (RDP version, OS,
	 * the graphics caps it confirmed, its surfaces and their codecs) and where this client
	 * connected, with the names of the client statistics' name functions, as the web client's
	 * Info card shows them, and what a FreeRDP server measured in its last period (its
	 * statistics channel, /astats). A row the server has not told yet is left out. */
	[[nodiscard]] std::vector<Row> serverRows(const Names& names, const Reading& now);

	/** One thing an end can do with a video codec: the server encode, the client decode. */
	struct Ability
	{
		std::string codec;    /**< as ASTATS_PDU_ENCODER names it: "H.264", "HEVC", "AV1", "AV2" */
		uint32_t chroma = 0;  /**< 420 or 444 */
		uint32_t depth = 0;   /**< 8 or 10; 0: the client decodes any (no flag of its own) */
		std::string backend;  /**< "Kvazaar", "" when not known */
		std::string hardware; /**< "hardware", "software", "unknown" or "" */
		bool off = false;     /**< the server can, but its settings do not offer it */
	};

	/** The server's SERVER_ABILITIES string, entries joined by "; ", each
	 * "<codec> <4:2:0|4:4:4> <8|10>-bit: <backend> (<hardware|software|unknown>[, off])". An
	 * entry that does not read that way is left out. */
	[[nodiscard]] std::vector<Ability> parseAbilities(const std::string& list);

	/** "HEVC 4:4:4 8-bit: Kvazaar (software, off)"; without a backend "HEVC 4:4:4 8-bit", and a
	 * depth of 0 is not named ("AV1 4:2:0") */
	[[nodiscard]] std::string abilityText(const Ability& a);

	/** @return whether one of client decodes what server encodes (codec, chroma, depth; a client
	 * depth of 0 decodes any) */
	[[nodiscard]] bool canDecode(const std::vector<Ability>& client, const Ability& server);

	/** The client part's "This client can" rows: one per decoder it can open (client, from
	 * freerdp_codec_supported), with the backend of the ones that worked and whether it runs in
	 * hardware (the decoder's own _HARDWARE counter: 0 unknown, 1 no, 2 yes). */
	[[nodiscard]] std::vector<Row> clientAbilityRows(const Names& names, const Reading& now,
	                                                 const std::vector<Ability>& client);

	/** The pair in use: "HEVC 4:4:4 8-bit: Kvazaar (software) → VideoToolbox (hardware)", the
	 * right side "no picture yet" before the client decoded one. "" while the server did not
	 * name its encoder. arrow: "→" for the log; the overlay's font (Open Sans) has no U+2192,
	 * it passes "»". */
	[[nodiscard]] std::string livePair(const Names& names, const Reading& now,
	                                   const char* arrow = "→");

	/** After this many seconds of a session without the server's statistics channel, the
	 * server does not tell its abilities. */
	constexpr uint64_t abilitiesWaitSeconds = 10;

	/** The server part's ability rows: "Live" (livePair) and "This server can", one row per
	 * entry, those this client cannot decode marked. A server that told nothing: "this server
	 * doesn't tell its abilities", once that is clear (its first statistics report came, or
	 * abilitiesWaitSeconds passed without its statistics channel); before that, no row. The
	 * live pair is drawn with "»" (see livePair). */
	[[nodiscard]] std::vector<Row> abilityRows(const Names& names, const Reading& now,
	                                           const std::vector<Ability>& client,
	                                           uint64_t sessionSeconds);

	/** The client log's ability lines, each once: what this client can, then on change the
	 * server's "doesn't tell" and the live pair. (The server's list itself is logged where it
	 * arrives, by the statistics channel.) A new connection: a new AbilityLog. */
	class AbilityLog
	{
	  public:
		[[nodiscard]] std::vector<std::string> lines(const Names& names, const Reading& now,
		                                             const std::vector<Ability>& client,
		                                             uint64_t sessionSeconds);

	  private:
		bool _client = false;
		bool _silent = false;
		std::string _live;
	};

	struct Box
	{
		float x = 0;
		float y = 0;
		float w = 0;
		float h = 0;
	};

	struct Layout
	{
		Box left;
		Box server;
		Box right;
	};

	/** Where the three parts go in a window width pixels wide: the client part at the top left,
	 * the server part under it, the real-time part at the top right, or under the other two when
	 * it does not fit beside them, so none covers another. A part that is wider than the window
	 * is cut at its edge. An empty part has the size 0. */
	[[nodiscard]] Layout layout(const Box& left, const Box& server, const Box& right, float width,
	                            float margin);

	/** The build lines of freerdp_get_build_config(): its type, compiler and architecture. */
	[[nodiscard]] std::string buildSummary(const char* config);

	/** The overlay's FreeRDP row: the version and the build's revision, "3.33.2 (8e629d271)".
	 * A revision that names a release (release-YYYYMMDD.N, written by a build into FreeRDP's
	 * .source_version) is shown alone: the version a release is built from is a development one
	 * ("3.33.2-dev0"), which the release's name replaces. No revision ("n/a", outside a git
	 * tree): the version alone. */
	[[nodiscard]] std::string versionText(const char* version, const char* revision);
} // namespace sdl::overlay
