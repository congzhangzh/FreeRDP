/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the control door (/control): a program of the same user drives the client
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
#include <functional>
#include <string>
#include <vector>

#include "sdl_control_model.hpp"

class SdlContext;

/* sdl-freerdp /control[:<path>|stdio] starts no session: it opens a door and waits for commands
 * (sdl_control_model.hpp says their words). "connect <args>" runs one session with the normal
 * command line, without a visible window, without dialogs (what a dialog would ask fails the
 * connect with the reason) and without grabbing input; "disconnect" ends it, "state" says how it
 * stands and why it ended, "stats" gives its newest /sdl-stats-ipc line, "codecs" what
 * /codec-list prints, "quit" ends the client. One session at a time.
 *
 * The door: a local socket (Linux, macOS) or a named pipe (Windows) with the rules of
 * /sdl-stats-ipc (this user only; a path or name in use is refused), or stdin and stdout
 * (/control:stdio: stdout then carries only the replies, everything else that would go there goes
 * to stderr, and the end of stdin quits). */
namespace sdl::control
{
	/** What a session tells the door. Any thread. */
	class Session
	{
	  public:
		virtual ~Session() = default;

		/** the session's context from now on, until nullptr (before it is freed) */
		virtual void attach(SdlContext* sdl) = 0;

		/** May the session go to this server (its arguments, or a server's redirect)?
		 * @return false with the reason in why when it is not on the door's allow list */
		[[nodiscard]] virtual bool allows(const std::string& host, uint32_t port,
		                                  std::string& why) = 0;

		/** the arguments were taken, the session starts: to this server */
		virtual void starting(const std::string& host, uint32_t port) = 0;

		/** the session is up */
		virtual void connected() = 0;

		/** the session ended: its exit code, the code's name and one line saying why */
		virtual void ended(int exitCode, const std::string& tag, const std::string& reason) = 0;

		/** a /sdl-stats-ipc line of the session, and the transport it names */
		virtual void stats(const std::string& json, const std::string& transport) = 0;
	};

	/** Run one session with args (args[0] the program's name), headless, telling session.
	 * @return its exit code; when it never started, a code with the reason in error */
	using Runner =
	    std::function<int(std::vector<std::string>& args, Session& session, std::string& error)>;

	/** /control: open door, take commands until "quit", the end of stdin (stdio), a termination
	 * signal or (socket, pipe) the lease's end. defaults: the door's own command line without its
	 * own options, put before each connect's arguments after the /control-defaults file's
	 * (/cert:ignore, /log-level:..., never a host). A session that does not stop within
	 * stopLimit after it was asked to ends the process with hardStopExitCode.
	 * @return the process's exit code: 0 after a quit */
	[[nodiscard]] int run(const std::string& program, const Door& door,
	                      const std::vector<std::string>& defaults, const Runner& runner);
} // namespace sdl::control
