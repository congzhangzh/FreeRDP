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

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <freerdp/config.h>

#include <freerdp/codec/av1.h>
#include <freerdp/codec/h264.h>
#if defined(WITH_GFX_AV2)
#include <freerdp/codec/av2.h>
#endif
#include <freerdp/codec/decode_order.h>
#include <freerdp/utils/signal.h>
#include <winpr/wlog.h>

#include "sdl_context.hpp"
#include "sdl_control.hpp"
#include "sdl_stats_ipc.hpp"
#include "sdl_utils.hpp"

#define TAG CLIENT_TAG("SDL.control")

namespace sdl::control
{
	namespace
	{
		/* Wipe a string that may hold a password before it is freed. */
		void wipe(std::string& s)
		{
			volatile char* p = s.data();
			for (size_t x = 0; x < s.size(); x++)
				p[x] = '\0';
			s.clear();
		}

		void wipe(std::vector<std::string>& v)
		{
			for (auto& s : v)
				wipe(s);
			v.clear();
		}

		/* /control:stdio: replies on the real stdout, which nothing else may write to any more,
		 * commands from stdin on a thread of their own. */
		class StdioDoor
		{
		  public:
			using Handler = std::function<void(uint64_t reader, std::string line)>;
			using EndHandler = std::function<void()>;

			/* make fd 1 stderr, keep the real stdout for the replies */
			bool open(std::string& error)
			{
				(void)fflush(stdout);
#if defined(_WIN32)
				HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
				HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
				if ((out == nullptr) || (out == INVALID_HANDLE_VALUE) || (in == nullptr) ||
				    (in == INVALID_HANDLE_VALUE))
				{
					error = "no stdin or stdout to take commands on";
					return false;
				}
				HANDLE self = GetCurrentProcess();
				if (!DuplicateHandle(self, out, self, &_out, 0, FALSE, DUPLICATE_SAME_ACCESS))
				{
					error = "stdout could not be kept: error " + std::to_string(GetLastError());
					return false;
				}
				_in = in;
				(void)SetStdHandle(STD_OUTPUT_HANDLE, GetStdHandle(STD_ERROR_HANDLE));
				(void)_dup2(_fileno(stderr), _fileno(stdout));
#else
				_out = dup(STDOUT_FILENO);
				if (_out < 0)
				{
					error = std::string("stdout could not be kept: ") + strerror(errno);
					return false;
				}
				if (dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
				{
					error = std::string("stdout could not be turned to stderr: ") + strerror(errno);
					return false;
				}
#endif
				return true;
			}

			void start(Handler handler, EndHandler onEnd)
			{
				auto shared = _shared;
				{
					std::scoped_lock lock(shared->mutex);
					shared->handler = std::move(handler);
					shared->onEnd = std::move(onEnd);
				}
				/* never joined: a read of stdin cannot be cancelled; the shared part outlives
				 * this door and is emptied when it goes */
				std::thread(
				    [shared, in = _in]()
				    {
					    std::string buffer;
					    char chunk[4096];
					    for (;;)
					    {
#if defined(_WIN32)
						    DWORD n = 0;
						    if (!ReadFile(in, chunk, sizeof(chunk), &n, nullptr) || (n == 0))
							    break;
#else
						    WINPR_UNUSED(in);
						    const auto n = read(STDIN_FILENO, chunk, sizeof(chunk));
						    if (n < 0)
						    {
							    if (errno == EINTR)
								    continue;
							    break;
						    }
						    if (n == 0)
							    break;
#endif
						    buffer.append(chunk, static_cast<size_t>(n));
						    size_t start = 0;
						    for (;;)
						    {
							    const auto end = buffer.find('\n', start);
							    if (end == std::string::npos)
								    break;
							    std::scoped_lock lock(shared->mutex);
							    if (shared->handler)
								    shared->handler(0, buffer.substr(start, end - start));
							    start = end + 1;
						    }
						    buffer.erase(0, start);
						    if (buffer.size() > SdlStatsIpc::maxLineIn)
						    {
							    std::scoped_lock lock(shared->mutex);
							    if (shared->handler)
								    shared->handler(0, buffer); /* refused as too long */
							    wipe(buffer);
						    }
					    }
					    wipe(buffer);
					    std::scoped_lock lock(shared->mutex);
					    if (shared->onEnd)
						    shared->onEnd();
				    })
				    .detach();
			}

			void write(const std::string& line)
			{
				std::scoped_lock lock(_writeMutex);
				const std::string out = line + "\n";
				size_t done = 0;
				while (done < out.size())
				{
#if defined(_WIN32)
					DWORD n = 0;
					if (!WriteFile(_out, out.data() + done, static_cast<DWORD>(out.size() - done),
					               &n, nullptr) ||
					    (n == 0))
						return;
#else
					const auto n = ::write(_out, out.data() + done, out.size() - done);
					if (n < 0)
					{
						if (errno == EINTR)
							continue;
						return;
					}
#endif
					done += static_cast<size_t>(n);
				}
			}

			~StdioDoor()
			{
				std::scoped_lock lock(_shared->mutex);
				_shared->handler = nullptr;
				_shared->onEnd = nullptr;
			}

		  private:
			struct Shared
			{
				std::mutex mutex;
				Handler handler;
				EndHandler onEnd;
			};
			std::shared_ptr<Shared> _shared = std::make_shared<Shared>();
			std::mutex _writeMutex;
#if defined(_WIN32)
			HANDLE _out = nullptr;
			HANDLE _in = nullptr;
#else
			int _out = -1;
			int _in = -1;
#endif
		};

		/* what /codec-list prints, as data */
		std::string codecsNow()
		{
			std::vector<std::string> devices;
			std::vector<CodecDecoders> codecs;
#if defined(WITH_GFX_AV1)
			{
				size_t count = 0;
				char** list = freerdp_av1_hardware_list(FALSE, &count);
				for (size_t x = 0; list && (x < count); x++)
					devices.emplace_back(list[x] ? list[x] : "");
				if (list)
					freerdp_av1_hardware_list_free(list, count);
			}
			FREERDP_DECODE_PROBE_RESULT results[32] = {};
			const auto add = [&](const std::string& title, const char* codec, unsigned chroma,
			                     unsigned depth, size_t n)
			{
				CodecDecoders c;
				c.title = title;
				c.codec = codec;
				c.chroma = chroma;
				c.depth = depth;
				for (size_t x = 0; (x < n) && (x < ARRAYSIZE(results)); x++)
				{
					const auto& r = results[x];
					c.decoders.push_back({ r.entry.name ? r.entry.name : "",
					                       r.entry.hardware != FALSE, r.takes != FALSE, r.text });
				}
				codecs.push_back(std::move(c));
			};
#if defined(WITH_GFX_H264)
			add("H.264 (AVC420, AVC444)", "h264", 420, 8,
			    h264_decoder_probe_all(FALSE, FALSE, 8, results, ARRAYSIZE(results)));
#endif
#if defined(WITH_GFX_AZURE)
			for (unsigned x = 0; x < 4; x++)
			{
				const bool i444 = (x & 1) != 0;
				const unsigned depth = (x & 2) ? 10 : 8;
				add(std::string("HEVC") + (i444 ? " 4:4:4" : "") + ((depth > 8) ? " 10-bit" : ""),
				    "hevc", i444 ? 444 : 420, depth,
				    h264_decoder_probe_all(TRUE, i444 ? TRUE : FALSE, depth, results,
				                           ARRAYSIZE(results)));
			}
#endif
			for (unsigned x = 0; x < 4; x++)
			{
				const unsigned chroma = (x & 1) ? 444 : 420;
				const unsigned depth = (x & 2) ? 10 : 8;
				add(std::string("AV1") + ((chroma == 444) ? " 4:4:4" : "") +
				        ((depth > 8) ? " 10-bit" : ""),
				    "av1", chroma, depth,
				    freerdp_av1_decoder_probe_depth(chroma, depth, results, ARRAYSIZE(results)));
			}
#if defined(WITH_GFX_AV2)
			add("AV2", "av2", 420, 8,
			    freerdp_av2_decoder_probe_all(420, results, ARRAYSIZE(results)));
			add("AV2 4:4:4", "av2", 444, 8,
			    freerdp_av2_decoder_probe_all(444, results, ARRAYSIZE(results)));
#endif
#endif
			return codecFields(devices, codecs);
		}

		/* the termination signal's way in: a flag only (a signal handler may do no more) */
		std::atomic<bool> signalled = false;

		void onSignal([[maybe_unused]] int signum, [[maybe_unused]] const char* signame,
		              [[maybe_unused]] void* context)
		{
			signalled = true;
		}

		class Controller : public Session
		{
		  public:
			Controller(std::string program, std::vector<std::string> defaults)
			    : _program(std::move(program)), _defaults(std::move(defaults))
			{
			}

			~Controller() override
			{
				wipe(_defaults);
			}

			Controller(const Controller&) = delete;
			Controller(Controller&&) = delete;
			Controller& operator=(const Controller&) = delete;
			Controller& operator=(Controller&&) = delete;

			bool open(const Door& door, std::string& error)
			{
				const auto pid = static_cast<uint64_t>(
#if defined(_WIN32)
				    GetCurrentProcessId()
#else
				    getpid()
#endif
				);
				auto handler = [this](uint64_t reader, std::string line)
				{
					onLine(reader, line);
					wipe(line);
				};
				if (door.stdio)
				{
					_stdio = std::make_unique<StdioDoor>();
					if (!_stdio->open(error))
						return false;
					_where = "stdio";
					_stdio->write(hello(pid, _where));
					_stdio->start(handler,
					              [this]()
					              {
						              WLog_INFO(TAG, "/control: stdin ended, the client quits");
						              askQuit(std::nullopt);
					              });
					return true;
				}
				std::string path = door.path;
				if (path.empty())
					path = SdlStatsIpc::defaultPath(error, "control");
				if (path.empty())
					return false;
				_where = path;
				_ipc = SdlStatsIpc::open(path, error, handler, hello(pid, path));
				if (!_ipc)
					return false;
				_where = _ipc->path();
				return true;
			}

			[[nodiscard]] const std::string& where() const
			{
				return _where;
			}

			int loop(const Runner& runner)
			{
				for (;;)
				{
					Job job;
					{
						std::unique_lock lock(_mutex);
						if (signalled)
							_quit = true;
						while (_jobs.empty() && !_quit)
						{
							_wake.wait_for(lock, std::chrono::milliseconds(200));
							if (signalled)
							{
								WLog_INFO(TAG, "/control: a termination signal, the client quits");
								_quit = true;
							}
						}
						if (_quit)
							break;
						job = std::move(_jobs.front());
						_jobs.pop_front();
					}
					runJob(job, runner);
				}

				/* connects still queued never start */
				std::deque<Job> left;
				std::optional<Waiter> quitter;
				{
					std::scoped_lock lock(_mutex);
					left.swap(_jobs);
					quitter = _quitter;
				}
				for (auto& job : left)
				{
					send(job.waiter, errorReply(job.waiter.id, "connect", "the client quits"));
					wipe(job.args);
				}
				if (quitter)
					send(*quitter, okReply(quitter->id, "quit", "\"bye\":true"));
				if (_ipc && !_ipc->flush(2000))
					WLog_WARN(TAG, "/control: a reply was not read before the end");
				return 0;
			}

			/* Session, from the session's threads */
			void attach(SdlContext* sdl) override
			{
				std::scoped_lock lock(_mutex);
				_sdl = sdl;
				if (_sdl && _stopAsked)
					std::ignore = _sdl->abortConnect();
			}

			/* on the main thread, from the runner: the connect's reply */
			void starting(const std::string& host, uint32_t port) override
			{
				{
					std::scoped_lock lock(_mutex);
					_state.host = host;
					_state.port = port;
				}
				if (_onStart)
					_onStart();
			}

			void connected() override
			{
				std::scoped_lock lock(_mutex);
				setPhase(Phase::Connected);
				WLog_INFO(TAG, "/control: session %" PRIu64 " is up", _state.session);
			}

			void ended(int exitCode, const std::string& tag, const std::string& reason) override
			{
				std::scoped_lock lock(_mutex);
				_state.exitCode = exitCode;
				_state.exitTag = tag;
				_state.reason = _stopAsked ? "the control door asked to disconnect" : reason;
				_ended = true;
				setPhase(Phase::Ended);
			}

			void stats(const std::string& json, const std::string& transport) override
			{
				std::scoped_lock lock(_mutex);
				_latestStats = json;
				if (!transport.empty())
					_state.transport = transport;
				_state.statsLines++;
			}

		  private:
			struct Waiter
			{
				uint64_t reader = 0;
				std::string id = "null";
			};

			struct Job
			{
				Waiter waiter;
				std::vector<std::string> args;
			};

			void send(const Waiter& to, const std::string& line)
			{
				if (_stdio)
					_stdio->write(line);
				else if (_ipc)
					_ipc->reply(to.reader, line);
			}

			/* under _mutex */
			void setPhase(Phase phase)
			{
				_state.phase = phase;
				_since = std::chrono::steady_clock::now();
			}

			/* under _mutex */
			State stateNow() const
			{
				State s = _state;
				s.seconds = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
				                                      std::chrono::steady_clock::now() - _since)
				                                      .count());
				return s;
			}

			/* under _mutex: a session is under way or about to be */
			bool busy() const
			{
				return (_state.phase == Phase::Connecting) || (_state.phase == Phase::Connected);
			}

			/* under _mutex: end the session under way, if any */
			void stopSession()
			{
				_stopAsked = true;
				if (_sdl)
				{
					std::ignore = _sdl->abortConnect();
					std::ignore = sdl_push_quit();
				}
			}

			void askQuit(const std::optional<Waiter>& who)
			{
				std::scoped_lock lock(_mutex);
				if (who && !_quitter)
					_quitter = who;
				_quit = true;
				if (busy())
					stopSession();
				_wake.notify_all();
			}

			void onLine(uint64_t reader, const std::string& line)
			{
				std::string id;
				std::string error;
				auto command = parse(line, id, error);
				Waiter from{ reader, id };
				if (!command)
				{
					send(from, errorReply(id, "", error));
					return;
				}
				const auto& name = command->name;
				if (name == "help")
				{
					std::string fields = "\"commands\":[";
					const auto& names = commandNames();
					for (size_t x = 0; x < names.size(); x++)
						fields += (x ? "," : "") + quote(names[x]);
					fields += "]";
					send(from, okReply(id, name, fields));
				}
				else if (name == "state")
				{
					std::string fields;
					{
						std::scoped_lock lock(_mutex);
						fields = stateFields(stateNow());
					}
					send(from, okReply(id, name, fields));
				}
				else if (name == "stats")
				{
					std::string latest;
					{
						std::scoped_lock lock(_mutex);
						latest = _latestStats;
					}
					send(from,
					     okReply(id, name, "\"stats\":" + (latest.empty() ? "null" : latest)));
				}
				else if (name == "codecs")
					send(from, okReply(id, name, codecsNow()));
				else if (name == "connect")
				{
					std::scoped_lock lock(_mutex);
					if (_quit)
						send(from, errorReply(id, name, "the client quits"));
					else if (busy())
						send(from,
						     errorReply(id, name, "a session is under way: disconnect first"));
					else if (command->args.empty())
						send(from, errorReply(id, name,
						                      "connect needs the arguments of a normal start, "
						                      "e.g. connect /v:<host> /u:<user> /p:<password>"));
					else
					{
						/* the reply comes once the arguments were read (runJob) */
						_state = State{ Phase::Connecting, _state.session + 1 };
						setPhase(Phase::Connecting);
						_latestStats.clear();
						_ended = false;
						_stopAsked = false;
						_jobs.push_back({ from, std::move(command->args) });
						_wake.notify_all();
					}
				}
				else if (name == "disconnect")
				{
					std::scoped_lock lock(_mutex);
					if (!busy())
						send(from, errorReply(id, name, "no session is under way"));
					else
					{
						/* the reply comes once the session has ended (runJob) */
						_disconnecters.push_back(from);
						stopSession();
					}
				}
				else if (name == "quit")
					askQuit(from);
				else
					send(from, errorReply(id, name, "unknown command: try help"));
				wipe(command->args);
			}

			void runJob(Job& job, const Runner& runner)
			{
				std::vector<std::string> args;
				args.push_back(_program);
				args.insert(args.end(), _defaults.begin(), _defaults.end());
				args.insert(args.end(), job.args.begin(), job.args.end());
				wipe(job.args);
				WLog_INFO(TAG, "/control: connect, session %" PRIu64 " (%" PRIuz " arguments)",
				          _state.session, args.size() - 1);

				std::string error;
				bool started = false;
				_onStart = [&]()
				{
					/* the arguments were read: the connect's reply */
					std::string fields;
					{
						std::scoped_lock lock(_mutex);
						fields = stateFields(stateNow());
					}
					send(job.waiter, okReply(job.waiter.id, "connect", fields));
					started = true;
				};
				const int rc = runner(args, *this, error);
				wipe(args);
				_onStart = nullptr;

				std::vector<Waiter> disconnecters;
				{
					std::scoped_lock lock(_mutex);
					_sdl = nullptr;
					if (!_ended)
					{
						_state.exitCode = rc;
						_state.exitTag = started ? "ENDED" : "NOT_STARTED";
						_state.reason = _stopAsked      ? "the control door asked to disconnect"
						                : error.empty() ? "the session ended"
						                                : error;
						_ended = true;
						setPhase(Phase::Ended);
					}
					disconnecters.swap(_disconnecters);
				}
				if (!started)
					send(job.waiter,
					     errorReply(job.waiter.id, "connect",
					                error.empty() ? "the session did not start" : error));
				std::string fields;
				{
					std::scoped_lock lock(_mutex);
					fields = stateFields(stateNow());
				}
				for (const auto& who : disconnecters)
					send(who, okReply(who.id, "disconnect", fields));
				WLog_INFO(TAG, "/control: session %" PRIu64 " ended, exit code %d", _state.session,
				          rc);
			}

			std::string _program;
			std::vector<std::string> _defaults;
			std::string _where;
			std::unique_ptr<StdioDoor> _stdio;
			std::unique_ptr<SdlStatsIpc> _ipc;

			mutable std::mutex _mutex;
			std::condition_variable _wake;
			std::deque<Job> _jobs;
			bool _quit = false;
			std::optional<Waiter> _quitter;
			std::vector<Waiter> _disconnecters;
			State _state;
			std::chrono::steady_clock::time_point _since = std::chrono::steady_clock::now();
			std::string _latestStats;
			bool _ended = false;
			bool _stopAsked = false;
			SdlContext* _sdl = nullptr;
			std::function<void()> _onStart;
		};
	} // namespace

	int run(const std::string& program, const Door& door, const std::vector<std::string>& defaults,
	        const Runner& runner)
	{
		for (const auto& arg : defaults)
		{
			if (namesHost(arg))
			{
				WLog_ERR(TAG, "/control takes no host on its own command line: give it with "
				              "connect");
				return -1;
			}
		}

		/* a termination signal ends the door (and the session under way) */
		if (freerdp_handle_signals() != 0)
			WLog_WARN(TAG, "/control: the termination signals are not caught");

		Controller controller(program, defaults);
		std::string error;
		if (!controller.open(door, error))
		{
			WLog_ERR(TAG, "/control: %s", error.c_str());
			return -1;
		}
		if (!freerdp_add_signal_cleanup_handler(&controller, onSignal))
			WLog_WARN(TAG, "/control: a termination signal would not end the door");
		WLog_INFO(TAG, "/control: waiting for commands on %s", controller.where().c_str());

		const Runner wrapped = [&](std::vector<std::string>& args, Session& session,
		                           std::string& why) { return runner(args, session, why); };
		const int rc = controller.loop(wrapped);
		std::ignore = freerdp_del_signal_cleanup_handler(&controller, onSignal);
		return rc;
	}
} // namespace sdl::control
