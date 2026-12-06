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

#include <cstdint>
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

	/** @return the line a reader gets first: who answers and what it understands */
	[[nodiscard]] std::string hello(uint64_t pid, const std::string& door);

	/** The commands, for hello and help. */
	[[nodiscard]] const std::vector<std::string>& commandNames();

	/** Where /control (or -control, --control) is in a command line.
	 * on: given; stdio: /control:stdio; path: /control:<path> (empty: the default) */
	struct Door
	{
		bool on = false;
		bool stdio = false;
		std::string path;
	};

	/** @return the door, and in rest every argument but the program's name and /control */
	[[nodiscard]] Door findDoor(int argc, const char* const* argv, std::vector<std::string>& rest);

	/** @return true when an argument names a host to connect to (/v:, an .rdp file, ...): the
	 * door's own command line only takes defaults for its connects */
	[[nodiscard]] bool namesHost(const std::string& arg);
} // namespace sdl::control
