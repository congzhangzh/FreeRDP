/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the control door's words (/control): commands in, replies out, one JSON line each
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

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

/* What /control reads and writes, without a session or a socket, so it is tested alone.
 *
 * A command is one line: a JSON object {"id": 7, "cmd": "connect", "args": ["/v:host", "/u:me"]}
 * ("id" a number or a string, given back in the reply; "args" a list of strings or one string
 * split as below), or plain text for a person at a terminal: "connect /v:host /u:me". Every
 * command gets one reply line {"id": 7, "ok": true, "cmd": "connect", ...} or
 * {"id": 7, "ok": false, "cmd": "connect", "error": "..."}. A reply never repeats the arguments:
 * they may hold a password. */
namespace sdl::control
{
	/** The schema's name and version. Adding a field keeps the version; renaming or removing
	 * one, or changing what a value means, raises it. */
	constexpr const char* schemaName = "freerdp-sdl-control";
	constexpr unsigned schemaVersion = 1;

	/** a line longer than this is refused (and on a socket, its reader closed) */
	constexpr size_t maxLine = 64 * 1024;

	struct Command
	{
		std::string id; /**< the id as JSON (a number or a quoted string), "null" without one */
		std::string name;
		std::vector<std::string> args;
	};

	/** Split text into arguments as a shell would for simple cases: blanks separate, "..." and
	 * '...' keep blanks, a backslash in "..." or outside quotes takes the next character as is.
	 * @return the arguments, or nullopt with the reason in error (an open quote) */
	[[nodiscard]] std::optional<std::vector<std::string>> splitArgs(const std::string& text,
	                                                                std::string& error);

	/** @return the command of one line (without its line end), or nullopt with the reason in
	 * error; id is set (or "null") even then, so the error reply carries it */
	[[nodiscard]] std::optional<Command> parse(const std::string& line, std::string& id,
	                                           std::string& error);

	enum class Phase
	{
		Idle,       /**< no session yet */
		Connecting, /**< a connect was taken, the session is not up */
		Connected,  /**< the session is up */
		Ended       /**< the last session ended: see the reason */
	};

	[[nodiscard]] const char* phaseName(Phase phase);

	struct State
	{
		Phase phase = Phase::Idle;
		uint64_t session = 0; /**< 1 for the first connect, one more per connect */
		uint64_t seconds = 0; /**< in this phase */
		std::string host;     /**< the server, never the user or the password */
		uint32_t port = 0;
		std::string transport; /**< as the stats name it ("QUIC", "TCP ..."), empty before */
		uint64_t statsLines = 0;
		/* Ended only */
		int exitCode = 0;
		std::string exitTag; /**< e.g. "CONNECT_TRANSPORT_FAILED" */
		std::string reason;  /**< one line for people: why it ended */
	};

	/** One decoder of a codec, as /codec-list prints it. */
	struct Decoder
	{
		std::string name;
		bool hardware = false;
		bool takes = false;
		std::string text;
	};

	struct CodecDecoders
	{
		std::string title; /**< "H.264 (AVC420, AVC444)", "HEVC 4:4:4 10-bit", "AV1", ... */
		std::string codec; /**< "h264", "hevc", "av1", "av2" */
		unsigned chroma = 420;
		unsigned depth = 8;
		std::vector<Decoder> decoders; /**< in the order a session tries them */
	};

	/** @return s as a JSON string, quotes included (sdl::stats::quote) */
	[[nodiscard]] std::string quote(const std::string& s);

	/** @return {"id":..,"ok":true,"cmd":..} with fields ("\"a\":1,\"b\":2", may be empty)
	 * added, as one line without its line end */
	[[nodiscard]] std::string okReply(const std::string& id, const std::string& cmd,
	                                  const std::string& fields = {});

	/** @return {"id":..,"ok":false,"cmd":..,"error":..} */
	[[nodiscard]] std::string errorReply(const std::string& id, const std::string& cmd,
	                                     const std::string& error);

	/** @return the state as fields for okReply */
	[[nodiscard]] std::string stateFields(const State& state);

	/** @return the codecs as fields for okReply: "devices" (the hardware list) and "codecs" */
	[[nodiscard]] std::string codecFields(const std::vector<std::string>& devices,
	                                      const std::vector<CodecDecoders>& codecs);

	/** @return the line a reader gets first: who answers and what it understands, with fields
	 * ("\"a\":1", may be empty) added */
	[[nodiscard]] std::string hello(uint64_t pid, const std::string& door,
	                                const std::string& fields = {});

	/** The commands, for hello and help. */
	[[nodiscard]] const std::vector<std::string>& commandNames();

	/** Where /control (or -control, --control) is in a command line, with the door's own options,
	 * each an argument of its own (a path may hold any character):
	 * on: given; stdio: /control:stdio; path: /control:<path> (empty: the default);
	 * defaultsFile: /control-defaults:<file>, more arguments for every connect, from a file only
	 * this user can read (passwords stay out of the command line and out of the agent's text);
	 * allow: each /control-allow:<host[:port]>[,<host[:port]>...] as given (no list: every
	 * connect is refused); lease: /control-lease:<minutes> as given */
	struct Door
	{
		bool on = false;
		bool stdio = false;
		std::string path;
		std::string defaultsFile;
		std::vector<std::string> allow;
		std::optional<std::string> lease;
	};

	/** @return the door, and in rest every argument but the program's name and the door's own */
	[[nodiscard]] Door findDoor(int argc, const char* const* argv, std::vector<std::string>& rest);

	/** A server a connect may go to. Names are compared as written (no DNS), case ignored. */
	struct Target
	{
		std::string host;  /**< without [] for IPv6 */
		uint32_t port = 0; /**< 0: any port */
	};

	/** @return the targets of every /control-allow: value ("host", "host:port", "[v6]:port"),
	 * or nullopt with the reason */
	[[nodiscard]] std::optional<std::vector<Target>>
	parseAllow(const std::vector<std::string>& texts, std::string& error);

	/** @return true when host:port is one of the targets */
	[[nodiscard]] bool allows(const std::vector<Target>& targets, const std::string& host,
	                          uint32_t port);

	/** @return "host:port" or "host" (any port), [] around IPv6 */
	[[nodiscard]] std::string targetText(const Target& target);

	/** without a controller for this long, a socket or pipe door ends its session and quits */
	constexpr std::chrono::minutes defaultLease{ 10 };

	/** @return the lease of /control-lease:<minutes> (decimals allowed; 0: never), or nullopt
	 * with the reason */
	[[nodiscard]] std::optional<std::chrono::milliseconds> parseLease(const std::string& text,
	                                                                  std::string& error);

	/** At most `most` connects in any `per`: an agent in a loop cannot hammer a server. */
	class RateCap
	{
	  public:
		explicit RateCap(size_t most = 6, std::chrono::seconds per = std::chrono::seconds(60));

		/** @return true when one more connect may go now (and counts it); false with the
		 * seconds until the next may go in retryIn */
		[[nodiscard]] bool take(std::chrono::steady_clock::time_point now, uint64_t& retryIn);

		[[nodiscard]] size_t most() const;

	  private:
		size_t _most;
		std::chrono::seconds _per;
		std::deque<std::chrono::steady_clock::time_point> _taken;
	};

	/** a disconnect (or quit, lease end, signal) that has not ended the session after this long
	 * ends the client: the only hard stop of a session running in this process */
	constexpr std::chrono::seconds stopLimit{ 10 };

	/** the exit code of that hard stop */
	constexpr int hardStopExitCode = 2;

	/** the longest "wait" */
	constexpr uint64_t maxWaitSeconds = 120;
	constexpr uint64_t defaultWaitSeconds = 30;

	/** @return true when arg carries a secret a normal start hides (/p:, /pth:, /gateway:...,p:) */
	[[nodiscard]] bool hasCredential(const std::string& arg);

	/** Overwrite the secrets in arg with '*' in place, as a normal start does to its command line
	 * (so `ps` shows stars): /p:, /smartcard-logon:, /pth:, /reconnect-cookie:, /assistance:,
	 * (/gp:, /gat:), and p: and access-token: inside /gateway: (/g:). */
	void maskCredentials(char* arg);

	/** The text of a /control-defaults file: one argument per line, taken verbatim (no quoting),
	 * empty lines and lines starting with # skipped, a line end of \r\n taken as \n.
	 * @return the arguments, or nullopt with the reason (a NUL byte) */
	[[nodiscard]] std::optional<std::vector<std::string>> parseDefaults(const std::string& text,
	                                                                    std::string& error);

	/** the largest /control-defaults file */
	constexpr size_t maxDefaults = 64 * 1024;

	/** @return true when an argument names a host to connect to (/v:, an .rdp file, ...): the
	 * door's own command line only takes defaults for its connects */
	[[nodiscard]] bool namesHost(const std::string& arg);
} // namespace sdl::control
