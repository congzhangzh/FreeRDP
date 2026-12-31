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
		/** codec id -> why its stream is not on the GPU (rdpgfx_stats_decoder_note) */
		std::vector<std::pair<std::string, std::string>> notes;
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

	/** One round of a form at one end (docs/codec-system.md: hardware first, then software):
	 * the backend a session would use in it, or none and why. */
	struct Round
	{
		bool told = false;   /**< this end said this round's answer */
		std::string backend; /**< "VA-API", "" when no backend of the round takes the form */
		std::string detail;  /**< with a backend: what it runs on (a GPU), else why none */
	};

	/** One thing an end can do with a video codec: the server encode, the client decode. */
	struct Ability
	{
		std::string codec;    /**< as ASTATS_PDU_ENCODER names it: "H.264", "HEVC", "AV1", "AV2" */
		uint32_t chroma = 0;  /**< 420 or 444 */
		uint32_t depth = 0;   /**< 8 or 10; 0: the client decodes any (no flag of its own) */
		std::string backend;  /**< "Kvazaar", "" when not known */
		std::string hardware; /**< "hardware", "software", "unknown" or "" */
		bool off = false;     /**< the server can, but its settings do not offer it */
		Round hardwareRound;  /**< both rounds told: the form's whole answer, as /codec-list */
		Round softwareRound;
	};

	/** @return whether a told both rounds (a server or client of 3.36.0 and later) */
	[[nodiscard]] bool hasRounds(const Ability& a);

	/** @return whether a backend takes a: its backend, or one of its rounds' */
	[[nodiscard]] bool canDo(const Ability& a);

	/** The server's SERVER_ABILITIES string, entries joined by "; ", each
	 * "<codec> <4:2:0|4:4:4> <8|10>-bit: <backend> (<hardware|software|unknown>[, off])"; a
	 * round's entry names its GPU, "...: VA-API (hardware, Intel UHD Graphics 770)", or says
	 * why it has no backend, "...: hardware: no — <why>". A form's two round entries make one
	 * Ability with both rounds. An entry that does not read that way is left out. */
	[[nodiscard]] std::vector<Ability> parseAbilities(const std::string& list);

	/** "HEVC 4:4:4 8-bit: Kvazaar (software, off)"; without a backend "HEVC 4:4:4 8-bit", and a
	 * depth of 0 is not named ("AV1 4:2:0"). With both rounds, the form's whole answer:
	 * "HEVC 4:2:0 8-bit: VA-API (hardware, Intel UHD Graphics 770) · Kvazaar (software)",
	 * "AV2 4:2:0 8-bit: hardware: no — <why> · libavm (software)", " · off" last when the
	 * server's settings do not offer it */
	[[nodiscard]] std::string abilityText(const Ability& a);

	/** @return whether one of client decodes what server encodes (codec, chroma, depth; a client
	 * depth of 0 decodes any; a client form that told its rounds only when one takes it) */
	[[nodiscard]] bool canDecode(const std::vector<Ability>& client, const Ability& server);

	/** The client part's "This client can" rows, one per form. With both rounds (the probe of
	 * the client's /codec-list, freerdp_codec_form_rounds): the form's whole answer, as
	 * abilityText. Without them (the probe has not ended): the decoders it can open
	 * (freerdp_codec_supported), with the backend of the ones that worked and whether it runs in
	 * hardware (the decoder's own _HARDWARE counter: 0 unknown, 1 no, 2 yes). Without a list
	 * (nullopt, not yet known): that it is being checked, never that it can't. */
	[[nodiscard]] std::vector<Row>
	clientAbilityRows(const Names& names, const Reading& now,
	                  const std::optional<std::vector<Ability>>& client);

	/** what a row says of this client's decoders before the answer is there */
	static constexpr const char* beingChecked = "being checked";

	/** The pair in use: "HEVC 4:4:4 8-bit: Kvazaar (software) → VideoToolbox (hardware)", the
	 * right side "no picture yet" before the client decoded one. "" while the server did not
	 * name its encoder. arrow: "→" for the log; the overlay's font (Open Sans) has no U+2192,
	 * it passes "»". */
	[[nodiscard]] std::string livePair(const Names& names, const Reading& now,
	                                   const char* arrow = "→");

	/** How this client decodes the pictures now, FREERDP_DECODE_HARDWARE: 0 before the first one,
	 * or unknown */
	[[nodiscard]] uint64_t decoderHardware(const Names& names, const Reading& now);

	/** After this many seconds of a session without the server's statistics channel, the
	 * server does not tell its abilities. */
	constexpr uint64_t abilitiesWaitSeconds = 10;

	/** The overlay's three parts, each with its title on its first line. */
	inline constexpr const char* liveTitle = "Live: this session now";
	inline constexpr const char* serverTitle = "Server: what it is and can";
	inline constexpr const char* clientTitle = "This client: what it is and can";

	/** The Live part's first row: the server's encoder » this client's decoder of the stream
	 *  now ("Encoder » decoder", "HEVC 4:4:4 10-bit: Kvazaar (software) » libavcodec
	 *  (software)"); none before the server tells its encoder. Then, when that decoder is not
	 *  on the GPU and says why, "Not on the GPU": "D3D11VA: <GPU> has no AV1 Profile 1 (4:4:4)
	 *  decoder". A 10-bit stream adds "10-bit": "smoother gradients, not HDR". */
	[[nodiscard]] std::vector<Row> liveRows(const Names& names, const Reading& now);

	/** The server part's ability rows: "This server can", one row per
	 * entry, those this client cannot decode marked (none while that is not known). A server that
	 * told nothing: "this server doesn't tell its abilities", once that is clear (its first
	 * statistics report came, or abilitiesWaitSeconds passed without its statistics channel);
	 * before that, no row. The live pair is drawn with "»" (see livePair). */
	[[nodiscard]] std::vector<Row> abilityRows(const Names& names, const Reading& now,
	                                           const std::optional<std::vector<Ability>>& client,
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
		std::string _client; /* the list logged last */
		bool _silent = false;
		std::string _live;
	};

	/** @return true once it is clear that the server tells nothing over the statistics channel
	 * (abilityRows' rule) */
	[[nodiscard]] bool serverSilent(const Names& names, const Reading& now,
	                                uint64_t sessionSeconds);

	/** One of the server's screens, as ASTATS_PDU_SCREENS tells it: in the pixels of the
	 * picture the server sends, at its place on the server's desktop. */
	struct ServerScreen
	{
		uint32_t number = 0; /**< from 1, as /server-screens names it (the server's id + 1) */
		int32_t left = 0;
		int32_t top = 0;
		uint32_t width = 0;
		uint32_t height = 0;
		bool primary = false;
		bool shared = false; /**< in this session's picture */
	};

	/** The server's SERVER_SCREENS string, entries joined by "; ", each
	 * "<n>: <w>x<h> at <left>,<top>[ (primary[, shared])]" ("(shared)" alone too). An entry that
	 * does not read that way is left out. */
	[[nodiscard]] std::vector<ServerScreen> parseScreens(const std::string& list);

	/** /server-screens' value, "1,2": the numbers, each 1 to 16, none twice; nothing for any
	 * other text */
	[[nodiscard]] std::optional<std::vector<uint32_t>> parseScreenNumbers(const std::string& value);

	/** /server-screens in full: numbers as parseScreenNumbers, and the word "windows" once,
	 * anywhere: a window for each screen. "windows" alone: a window for each screen the server
	 * shares, none asked for. */
	struct ScreenChoice
	{
		std::vector<uint32_t> numbers;
		bool windows = false;
	};
	[[nodiscard]] std::optional<ScreenChoice> parseServerScreens(const std::string& value);

	/** What the server answered a pick (ASTATS_PDU_PICKED): 0 "done", 1 "the list changed,
	 * asking again", 2 "no such screen", 3 "over the server's /monitors limit", 4 "this server
	 * can't change its screens live", 5 "another session shares this picture", any other
	 * "refused (<n>)". */
	[[nodiscard]] std::string pickResultText(uint64_t result);

	/** The server part's "Server screens" rows, one per screen: "1: 2560 × 1440 at 0,0 ·
	 * primary · shown", and "Screen pick" with the server's answer to the last pick; nothing
	 * before the server told its list. */
	[[nodiscard]] std::vector<Row> screenRows(const Names& names, const Reading& now);

	/** Which of the server's screens to ask for (/server-screens), list by list: the screens are
	 * numbered within one list only (a screen unplugged renumbers the ones after it), so each
	 * new list is looked at once, and a pick names the ids of that list. */
	class ScreenPicker
	{
	  public:
		/** after this many picks in a row that the server's next list did not show, stop */
		static constexpr unsigned maxTries = 3;

		struct Step
		{
			std::vector<uint8_t> ids;       /**< the ids (number - 1) to ask for, none: no pick */
			std::vector<std::string> lines; /**< what to log at INFO */
		};

		explicit ScreenPicker(std::vector<uint32_t> wanted = {});

		/** @param list the number of the newest list (0: none yet); a list already looked at
		 * gives an empty step */
		[[nodiscard]] Step onList(uint64_t list, const std::vector<ServerScreen>& screens);

		/** The server's answer to the pick made on list (SERVER_PICK_LIST, SERVER_PICK_RESULT;
		 * the statistics channel logs the answer itself), once per pick. "No such screen",
		 * "over the limit" and "can't change live" stop the asking (the line says so);
		 * "another session" waits for the next list; "the list changed" is followed by the new
		 * list, asked again. */
		[[nodiscard]] std::vector<std::string> onResult(uint64_t list, uint64_t result);

		/** after this many seconds without an answer to a pick, say so (an older server never
		 * answers) */
		static constexpr uint64_t answerWaitSeconds = 10;

		/** @return once, when /server-screens was asked and it is clear the server tells no
		 * list (silent: the same rule as its abilities, abilityRows), a line saying so */
		[[nodiscard]] std::vector<std::string> onNoList(bool silent);

		/** a pick was sent at seconds, when the server had given answers answers */
		void noteSent(uint64_t seconds, uint64_t answers);
		/** @return once per pick, a line when answerWaitSeconds passed without a new answer */
		[[nodiscard]] std::vector<std::string> onTick(uint64_t seconds, uint64_t answers);

	  private:
		std::vector<uint32_t> _wanted;
		uint64_t _list = 0;
		uint64_t _answered = 0;
		unsigned _tries = 0;
		bool _done = false;
		bool _stopped = false;
		bool _waiting = false;
		bool _noList = false;
		uint64_t _sentAt = 0;
		uint64_t _answersAtSend = 0;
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
