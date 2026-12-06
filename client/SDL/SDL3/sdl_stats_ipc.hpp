/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the overlay's numbers on a local socket (/sdl-stats-ipc)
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
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

/** A read-only stream of lines for a program of the same user that measures the client: a local
 * stream socket (AF_UNIX) on Linux and macOS (sdl_stats_ipc.cpp), a named pipe on Windows
 * (sdl_stats_ipc_win32.cpp), with the same rules.
 *
 * A reader that connects gets the newest line at once, then each new line, until it closes.
 * What it sends is ignored. A reader that reads slower than lines come gets the newest one when
 * it is ready, never a queue. Only the user that runs the client may connect: the socket file is
 * 0600 in a directory only that user may change and each reader's user is checked; the pipe has a
 * DACL of this user and SYSTEM, rejects remote clients, and each reader's process token is checked.
 * One thread of its own does all the work; publish() only hands it a line.
 *
 * Opened with a handler it is a two-way door instead (/control): each reader gets the greeting,
 * then the replies meant for it, and each line it sends goes to the handler; publish() is not
 * used then. The same rules decide who may connect. */
class SdlStatsIpc
{
  public:
	static constexpr size_t maxReaders = 8;

	/** a two-way door's reader that sends a longer line without its end is closed */
	static constexpr size_t maxLineIn = 64 * 1024 + 2;

	/** A line a reader of a two-way door sent (without its line end) and the reader's number,
	 * on the door's own thread: answer with reply(), from any thread, at once or later. */
	using Handler = std::function<void(uint64_t reader, std::string line)>;

	/** Open the socket at path (on Windows: the pipe "\\.\pipe\<name>", a bare name gets
	 * that prefix). An existing socket file is replaced only when it is a socket of this user that
	 * nobody listens on; a pipe name in use is refused.
	 * @return the server, or nullptr with the reason in error */
	[[nodiscard]] static std::unique_ptr<SdlStatsIpc> open(const std::string& path,
	                                                       std::string& error);

	/** As open(path, error), as a two-way door: handler gets each line a reader sends, a reader
	 * gets greeting (without its line end) first */
	[[nodiscard]] static std::unique_ptr<SdlStatsIpc>
	open(const std::string& path, std::string& error, Handler handler, std::string greeting);

	/** The path used without one: per user and per process.
	 * @param kind "stats" or "control", in the name
	 * @return the path, or an empty string with the reason in error */
	[[nodiscard]] static std::string defaultPath(std::string& error, const char* kind = "stats");

	SdlStatsIpc(const SdlStatsIpc& other) = delete;
	SdlStatsIpc(SdlStatsIpc&& other) = delete;
	SdlStatsIpc& operator=(const SdlStatsIpc& other) = delete;
	SdlStatsIpc& operator=(SdlStatsIpc&& other) = delete;

	/** Closes every reader and the socket and removes the socket file. */
	~SdlStatsIpc();

	/** Any thread: send line (without its line end) to every reader. */
	void publish(std::string line);

	/** Any thread: send line (without its line end) to one reader of a two-way door; dropped
	 * when that reader has left. */
	void reply(uint64_t reader, std::string line);

	/** Wait at most ms until every reply was written or its reader left (the last reply before
	 * the door closes). @return true when nothing is left to write */
	bool flush(uint32_t ms);

	[[nodiscard]] const std::string& path() const;

	/** @return the readers connected now (on Windows a reader that left is noticed at the next
	 * line: a pipe tells nothing before a write) */
	[[nodiscard]] size_t readers() const;

  private:
	struct Impl;

	explicit SdlStatsIpc(std::string path);
	static std::unique_ptr<SdlStatsIpc> openWith(const std::string& path, std::string& error,
	                                             Handler handler, std::string greeting);
	void run();
	void wake();
	/* a two-way door: the replies waiting for reader, empty when none (under _mutex) */
	std::string takeReplies(uint64_t reader);
	/* a two-way door: hand each whole line in buffer to the handler; false when a line is too
	 * long */
	bool lines(uint64_t reader, std::string& buffer);

	std::string _path;
	std::unique_ptr<Impl> _impl;
	std::atomic<bool> _stop = false;
	std::atomic<size_t> _readers = 0;

	std::mutex _mutex;
	std::string _latest; /* with its line end, empty before the first */
	uint64_t _latestSeq = 0;

	Handler _handler;
	std::string _greeting;                    /* with its line end */
	std::map<uint64_t, std::string> _replies; /* by reader, with line ends, under _mutex */
	uint64_t _nextReader = 1;
	std::atomic<size_t> _unsent = 0; /* bytes the readers still have to get */

	std::thread _thread;
};
