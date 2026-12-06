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
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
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
#include <winpr/string.h>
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

		/* Test builds only (BUILD_TESTING): FREERDP_SDL_CONTROL_TEST_STUCK_STOP=1 passes no stop
		 * to the session, as if it hung, so the hard stop can be proven. Never in a release. */
		bool stuckForTest()
		{
#if defined(SDL_CONTROL_TEST_HOOKS)
			static const bool stuck = []()
			{
				const char* v = std::getenv("FREERDP_SDL_CONTROL_TEST_STUCK_STOP");
				const bool on = v && (strcmp(v, "1") == 0);
				if (on)
					WLog_WARN(TAG, "/control: TEST HOOK: a stop is not passed to the session");
				return on;
			}();
			return stuck;
#else
			return false;
#endif
		}

		/* the termination signal's way in: a flag only (a signal handler may do no more) */
		std::atomic<bool> signalled = false;
		std::atomic<bool> signalSeen = false; /* stays: a session it ended says so */

		void onSignal([[maybe_unused]] int signum, [[maybe_unused]] const char* signame,
		              [[maybe_unused]] void* context)
		{
			signalSeen = true;
			signalled = true;
		}

		constexpr const char* signalReason = "a termination signal: the client quits";

		/* now, as an ISO 8601 UTC time */
		std::string utcNow()
		{
			const auto t = std::time(nullptr);
			std::tm tm = {};
#if defined(_WIN32)
			(void)gmtime_s(&tm, &t);
#else
			(void)gmtime_r(&t, &tm);
#endif
			char buf[32] = {};
			(void)std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
			return buf;
		}

		/* what the door was started with */
		struct Options
		{
			std::vector<std::string> defaults; /**< the file's, then the command line's */
			std::vector<Target> allow;
			std::chrono::milliseconds lease{ 0 }; /**< 0: never (and always on stdio) */
		};

		class Controller : public Session
		{
		  public:
			Controller(std::string program, Options options)
			    : _program(std::move(program)), _defaults(std::move(options.defaults)),
			      _allow(std::move(options.allow)), _lease(options.lease)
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

			/* the stdio door's stdout, taken before anything is logged (see run) */
			void adopt(std::unique_ptr<StdioDoor> stdio)
			{
				_stdio = std::move(stdio);
			}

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
				std::string allow = "\"allow\":[";
				for (size_t x = 0; x < _allow.size(); x++)
					allow += (x ? "," : "") + quote(targetText(_allow[x]));
				allow += "]";
				const std::string started = "\"started\":" + quote(utcNow());
				if (door.stdio)
				{
					if (!_stdio)
					{
						_stdio = std::make_unique<StdioDoor>();
						if (!_stdio->open(error))
							return false;
					}
					_where = "stdio";
					_lease = std::chrono::milliseconds(0); /* the end of stdin ends it */
					_stdio->write(
					    hello(pid, _where, started + "," + allow + ",\"lease_seconds\":null"));
					_stdio->start(handler,
					              [this]()
					              {
						              WLog_INFO(TAG, "/control: stdin ended, the client quits");
						              askQuit(std::nullopt, "stdin ended: the client quits");
					              });
					return true;
				}
				std::string path = door.path;
				if (path.empty())
					path = SdlStatsIpc::defaultPath(error, "control");
				if (path.empty())
					return false;
				_where = path;
				const std::string lease =
				    "\"lease_seconds\":" +
				    std::to_string(
				        std::chrono::duration_cast<std::chrono::seconds>(_lease).count());
				_ipc = SdlStatsIpc::open(path, error, handler,
				                         hello(pid, path, started + "," + allow + "," + lease));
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
				std::atomic<bool> stopWatch = false;
				std::thread watchdog(
				    [this, &stopWatch]()
				    {
					    while (!stopWatch)
					    {
						    std::this_thread::sleep_for(std::chrono::milliseconds(100));
						    watch();
					    }
				    });

				for (;;)
				{
					Job job;
					{
						std::unique_lock lock(_mutex);
						while (_jobs.empty() && !_quit)
							_wake.wait_for(lock, std::chrono::milliseconds(200));
						if (_quit)
							break;
						job = std::move(_jobs.front());
						_jobs.pop_front();
					}
					runJob(job, runner);
				}
				stopWatch = true;
				watchdog.join();

				/* connects still queued never start */
				std::deque<Job> left;
				std::optional<Waiter> quitter;
				{
					std::scoped_lock lock(_mutex);
					left.swap(_jobs);
					quitter = _quitter;
					answerWaits(true);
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
				if (_sdl && _stopAsked && !stuckForTest())
					std::ignore = _sdl->abortConnect();
			}

			bool allows(const std::string& host, uint32_t port, std::string& why) override
			{
				if (sdl::control::allows(_allow, host, port))
					return true;
				std::string list;
				for (const auto& t : _allow)
					list += (list.empty() ? "" : ", ") + targetText(t);
				why = targetText({ host, port }) + " is not on the door's allow list (" +
				      (list.empty() ? std::string("empty") : list) + ")";
				WLog_WARN(TAG, "/control: refused: %s", why.c_str());
				return false;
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
				answerWaits(false);
			}

			void ended(int exitCode, const std::string& tag, const std::string& reason) override
			{
				std::scoped_lock lock(_mutex);
				_state.exitCode = exitCode;
				_state.exitTag = tag;
				/* a signal may end the session itself before the door hears of it */
				_state.reason = _stopAsked ? _stopWhy : signalSeen ? signalReason : reason;
				_ended = true;
				setPhase(Phase::Ended);
				answerWaits(false);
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

			struct Wait
			{
				Waiter waiter;
				Phase phase = Phase::Connected;
				std::chrono::steady_clock::time_point until;
			};

			/* under _mutex: answer the waits whose phase came, whose session ended before it
			 * could come, or whose time ran out (or every one: the client quits) */
			void answerWaits(bool all)
			{
				const auto now = std::chrono::steady_clock::now();
				for (auto it = _waits.begin(); it != _waits.end();)
				{
					const bool reached = _state.phase == it->phase;
					const bool never =
					    (it->phase == Phase::Connected) && (_state.phase == Phase::Ended);
					const bool timeout = now >= it->until;
					if (!(all || reached || never || timeout))
					{
						++it;
						continue;
					}
					std::string fields =
					    stateFields(stateNow()) + ",\"reached\":" + (reached ? "true" : "false");
					if (!reached && timeout)
						fields += ",\"timeout\":true";
					if (!reached && all)
						fields += ",\"quits\":true";
					send(it->waiter, okReply(it->waiter.id, "wait", fields));
					it = _waits.erase(it);
				}
			}

			/* the watchdog, every 100 ms: signals, waits, the lease, the hard stop */
			void watch()
			{
				if (signalled.exchange(false))
				{
					WLog_INFO(TAG, "/control: a termination signal, the client quits");
					askQuit(std::nullopt, signalReason);
				}
				const auto now = std::chrono::steady_clock::now();
				bool leaseEnded = false;
				bool hard = false;
				{
					std::scoped_lock lock(_mutex);
					answerWaits(false);
					if (_ipc && (_lease.count() > 0) && !_leaseEnded)
					{
						if (_ipc->readers() > 0)
							_alone.reset();
						else if (!_alone)
							_alone = now;
						else if (now - *_alone >= _lease)
							leaseEnded = _leaseEnded = true;
					}
					hard = _running && _stopDeadline && (now >= *_stopDeadline);
				}
				if (leaseEnded)
				{
					const auto s = std::chrono::duration_cast<std::chrono::seconds>(_lease).count();
					WLog_WARN(TAG,
					          "/control: no controller for %" PRId64
					          " s: the lease ran out, the client quits",
					          static_cast<int64_t>(s));
					askQuit(std::nullopt, "no controller for " + std::to_string(s) +
					                          " s: the door's lease ran out, the client quits");
				}
				if (hard)
					hardStop();
			}

			/* The session did not stop: it runs on this process's threads, so the only hard stop
			 * is the process's end. Answer who waits, take the socket away, go. */
			[[noreturn]] void hardStop()
			{
				const auto limit = static_cast<int64_t>(stopLimit.count());
				const std::string reason = "the session did not stop within " +
				                           std::to_string(limit) +
				                           " s: the client ends itself (exit code " +
				                           std::to_string(hardStopExitCode) + ")";
				WLog_ERR(TAG, "/control: %s", reason.c_str());
				{
					std::scoped_lock lock(_mutex);
					_state.exitCode = hardStopExitCode;
					_state.exitTag = "HARD_STOP";
					_state.reason = reason;
					setPhase(Phase::Ended);
					const auto fields = stateFields(stateNow()) + ",\"hard\":true";
					for (const auto& who : _disconnecters)
						send(who, okReply(who.id, "disconnect", fields));
					_disconnecters.clear();
					if (_quitter)
						send(*_quitter,
						     okReply(_quitter->id, "quit", "\"bye\":true,\"hard\":true"));
					answerWaits(true);
				}
				if (_ipc)
				{
					(void)_ipc->flush(1000);
#if !defined(_WIN32)
					(void)std::remove(_ipc->path().c_str());
#endif
				}
				std::_Exit(hardStopExitCode);
			}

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
			void stopSession(const std::string& why)
			{
				if (!_stopAsked)
				{
					_stopAsked = true;
					_stopWhy = why;
					_stopDeadline = std::chrono::steady_clock::now() + stopLimit;
				}
				if (_sdl && !stuckForTest())
				{
					std::ignore = _sdl->abortConnect();
					std::ignore = sdl_push_quit();
				}
			}

			void askQuit(const std::optional<Waiter>& who, const std::string& why)
			{
				std::scoped_lock lock(_mutex);
				if (who && !_quitter)
					_quitter = who;
				_quit = true;
				if (busy())
					stopSession(why);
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
						                      "e.g. connect /v:<host> (the user and password "
						                      "best in the door's /control-defaults file)"));
					else if (_allow.empty())
						send(from, errorReply(id, name,
						                      "no server is allowed: the door was started without "
						                      "/control-allow:<host[:port]>"));
					else if (uint64_t retryIn = 0;
					         !_rate.take(std::chrono::steady_clock::now(), retryIn))
						send(from, errorReply(id, name,
						                      "too many connects: at most " +
						                          std::to_string(_rate.most()) +
						                          " a minute, try again in " +
						                          std::to_string(retryIn) + " s"));
					else
					{
						/* the reply comes once the arguments were read (runJob) */
						_state = State{ Phase::Connecting, _state.session + 1 };
						setPhase(Phase::Connecting);
						_latestStats.clear();
						_ended = false;
						_stopAsked = false;
						_stopWhy.clear();
						_stopDeadline.reset();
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
						stopSession("the control door asked to disconnect");
					}
				}
				else if (name == "wait")
				{
					const auto& args = command->args;
					std::optional<Phase> phase;
					if (!args.empty() && (args[0] == "connected"))
						phase = Phase::Connected;
					else if (!args.empty() && (args[0] == "ended"))
						phase = Phase::Ended;
					uint64_t seconds = defaultWaitSeconds;
					bool good = phase.has_value() && (args.size() <= 2);
					if (good && (args.size() == 2))
					{
						seconds = 0;
						good = !args[1].empty() && (args[1].size() <= 4);
						for (const char c : args[1])
						{
							if (!std::isdigit(static_cast<unsigned char>(c)))
								good = false;
							else
								seconds = seconds * 10 + static_cast<uint64_t>(c - '0');
						}
					}
					if (!good)
						send(from, errorReply(id, name,
						                      "wait connected|ended [seconds, at most " +
						                          std::to_string(maxWaitSeconds) + ", default " +
						                          std::to_string(defaultWaitSeconds) + "]"));
					else if (seconds > maxWaitSeconds)
						send(from, errorReply(id, name,
						                      "at most " + std::to_string(maxWaitSeconds) +
						                          " s: wait again for longer"));
					else
					{
						std::scoped_lock lock(_mutex);
						_waits.push_back(
						    { from, *phase,
						      std::chrono::steady_clock::now() + std::chrono::seconds(seconds) });
						answerWaits(_quit);
					}
				}
				else if (name == "quit")
					askQuit(from, "the client quits");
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
				{
					std::scoped_lock lock(_mutex);
					_running = true;
				}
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
					_running = false;
					if (!_ended)
					{
						_state.exitCode = rc;
						_state.exitTag = started ? "ENDED" : "NOT_STARTED";
						_state.reason = _stopAsked      ? _stopWhy
						                : signalSeen    ? signalReason
						                : error.empty() ? "the session ended"
						                                : error;
						_ended = true;
						setPhase(Phase::Ended);
					}
					disconnecters.swap(_disconnecters);
					answerWaits(false);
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
			std::vector<Target> _allow;
			std::chrono::milliseconds _lease;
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
			std::string _stopWhy;
			std::optional<std::chrono::steady_clock::time_point> _stopDeadline;
			bool _running = false;
			std::vector<Wait> _waits;
			RateCap _rate;
			std::optional<std::chrono::steady_clock::time_point> _alone;
			bool _leaseEnded = false;
			SdlContext* _sdl = nullptr;
			std::function<void()> _onStart;
		};
	} // namespace

	namespace
	{
		/* The /control-defaults file, read only when no one but this user can read or change it:
		 * a regular file (not a link) of this user, without access for the group or others
		 * (POSIX); owned by this user and readable by no one but this user, SYSTEM and the
		 * administrators (Windows). */
		std::optional<std::vector<std::string>> readDefaultsFile(const std::string& path,
		                                                         std::string& error)
		{
			std::string text;
#if defined(_WIN32)
			WCHAR* wpath = ConvertUtf8ToWCharAlloc(path.c_str(), nullptr);
			if (!wpath)
			{
				error = path + ": not a usable file name";
				return std::nullopt;
			}
			HANDLE h = CreateFileW(wpath, GENERIC_READ | READ_CONTROL, FILE_SHARE_READ, nullptr,
			                       OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
			free(wpath);
			if (h == INVALID_HANDLE_VALUE)
			{
				error = path + ": cannot open: error " + std::to_string(GetLastError());
				return std::nullopt;
			}
			const auto fail = [&](const std::string& why)
			{
				error = path + ": " + why;
				(void)CloseHandle(h);
				return std::nullopt;
			};
			BY_HANDLE_FILE_INFORMATION info = {};
			if (!GetFileInformationByHandle(h, &info))
				return fail("cannot read its information");
			if ((info.dwFileAttributes &
			     (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0)
				return fail("a link or a folder, not a file: refused");
			if ((info.nFileSizeHigh != 0) || (info.nFileSizeLow > maxDefaults))
				return fail("larger than " + std::to_string(maxDefaults) + " bytes: refused");

			/* who we are */
			HANDLE token = nullptr;
			if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
				return fail("cannot read this process's user");
			BYTE userBuf[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)] = {};
			DWORD userLen = 0;
			const BOOL haveUser =
			    GetTokenInformation(token, TokenUser, userBuf, sizeof(userBuf), &userLen);
			(void)CloseHandle(token);
			if (!haveUser)
				return fail("cannot read this process's user");
			PSID me = reinterpret_cast<TOKEN_USER*>(userBuf)->User.Sid;

			PSID owner = nullptr;
			PACL dacl = nullptr;
			PSECURITY_DESCRIPTOR sd = nullptr;
			if (GetSecurityInfo(h, SE_FILE_OBJECT,
			                    OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
			                    nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS)
				return fail("cannot read who may read it");
			BYTE systemBuf[SECURITY_MAX_SID_SIZE] = {};
			BYTE adminsBuf[SECURITY_MAX_SID_SIZE] = {};
			DWORD systemLen = sizeof(systemBuf);
			DWORD adminsLen = sizeof(adminsBuf);
			(void)CreateWellKnownSid(WinLocalSystemSid, nullptr, systemBuf, &systemLen);
			(void)CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, adminsBuf, &adminsLen);
			std::string why;
			/* an elevated administrator's files belong to Administrators (the token's default
			 * owner), who may read it anyway: the access list below trusts them too */
			if (!owner || (!EqualSid(owner, me) && !EqualSid(owner, adminsBuf)))
				why = "owned by neither this user nor Administrators: refused";
			else if (!dacl)
				why = "everyone may read it (no access list): refused";
			else
			{
				for (DWORD x = 0; why.empty() && (x < dacl->AceCount); x++)
				{
					void* ace = nullptr;
					if (!GetAce(dacl, x, &ace))
					{
						why = "cannot read its access list";
						break;
					}
					const auto* header = static_cast<ACE_HEADER*>(ace);
					if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
						continue;
					PSID sid = &static_cast<ACCESS_ALLOWED_ACE*>(ace)->SidStart;
					if (!EqualSid(sid, me) && !EqualSid(sid, systemBuf) &&
					    !EqualSid(sid, adminsBuf))
					{
						char* name = nullptr;
						(void)ConvertSidToStringSidA(sid, &name);
						why = std::string("readable by ") + (name ? name : "another user") +
						      ": give access to this user only";
						if (name)
							LocalFree(name);
					}
				}
			}
			LocalFree(sd);
			if (!why.empty())
				return fail(why);
			text.resize(info.nFileSizeLow);
			DWORD got = 0;
			const BOOL read =
			    text.empty() ||
			    ReadFile(h, text.data(), static_cast<DWORD>(text.size()), &got, nullptr);
			(void)CloseHandle(h);
			if (!read)
			{
				wipe(text);
				error = path + ": cannot read it";
				return std::nullopt;
			}
			text.resize(got);
#else
			const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY);
			if (fd < 0)
			{
				error = path + ": cannot open: " + strerror(errno) +
				        ((errno == ELOOP) ? " (a link: refused)" : "");
				return std::nullopt;
			}
			struct stat st = {};
			std::string why;
			if (fstat(fd, &st) != 0)
				why = std::string("cannot read its information: ") + strerror(errno);
			else if (!S_ISREG(st.st_mode))
				why = "not a regular file: refused";
			else if (st.st_uid != geteuid())
				why = "not owned by this user: refused";
			else if ((st.st_mode & 077) != 0)
			{
				char mode[8] = {};
				(void)snprintf(mode, sizeof(mode), "%03o",
				               static_cast<unsigned>(st.st_mode & 0777));
				why = std::string("mode ") + mode + ": the group or others may use it, chmod 600";
			}
			else if (static_cast<uint64_t>(st.st_size) > maxDefaults)
				why = "larger than " + std::to_string(maxDefaults) + " bytes: refused";
			if (!why.empty())
			{
				(void)close(fd);
				error = path + ": " + why;
				return std::nullopt;
			}
			char chunk[4096];
			for (;;)
			{
				const auto n = ::read(fd, chunk, sizeof(chunk));
				if ((n < 0) && (errno == EINTR))
					continue;
				if (n <= 0)
					break;
				text.append(chunk, static_cast<size_t>(n));
				if (text.size() > maxDefaults)
					break;
			}
			volatile char* c = chunk;
			for (size_t x = 0; x < sizeof(chunk); x++)
				c[x] = '\0';
			(void)close(fd);
			if (text.size() > maxDefaults)
			{
				wipe(text);
				error = path + ": larger than " + std::to_string(maxDefaults) + " bytes: refused";
				return std::nullopt;
			}
#endif
			std::string why2;
			auto args = parseDefaults(text, why2);
			wipe(text);
			if (!args)
			{
				error = path + ": " + why2;
				return std::nullopt;
			}
			return args;
		}
	} // namespace

	int run(const std::string& program, const Door& door, const std::vector<std::string>& defaults,
	        const Runner& runner)
	{
		Options options;
		std::string error;
		/* stdout carries replies only: take it before the first log line */
		std::unique_ptr<StdioDoor> stdio;
		if (door.stdio)
		{
			stdio = std::make_unique<StdioDoor>();
			if (!stdio->open(error))
			{
				WLog_ERR(TAG, "/control: %s", error.c_str());
				return -1;
			}
		}
		if (!door.defaultsFile.empty())
		{
			auto file = readDefaultsFile(door.defaultsFile, error);
			if (!file)
			{
				WLog_ERR(TAG, "/control-defaults: %s", error.c_str());
				return -1;
			}
			options.defaults = std::move(*file);
			WLog_INFO(TAG, "/control-defaults: %" PRIuz " arguments from %s",
			          options.defaults.size(), door.defaultsFile.c_str());
		}
		for (const auto& arg : defaults)
		{
			if (hasCredential(arg))
				WLog_WARN(TAG, "/control: a password on the command line: give it in "
				               "/control-defaults:<file> (on Windows other programs can read the "
				               "command line)");
			options.defaults.push_back(arg);
		}
		for (const auto& arg : options.defaults)
		{
			if (namesHost(arg))
			{
				WLog_ERR(TAG, "/control takes no host on its own command line or in its "
				              "defaults: give it with connect");
				wipe(options.defaults);
				return -1;
			}
		}
		auto allow = parseAllow(door.allow, error);
		if (!allow)
		{
			WLog_ERR(TAG, "%s", error.c_str());
			wipe(options.defaults);
			return -1;
		}
		options.allow = std::move(*allow);
		if (options.allow.empty())
			WLog_WARN(TAG, "/control: no /control-allow:<host[:port]>: every connect is refused");
		options.lease = defaultLease;
		if (door.lease)
		{
			auto lease = parseLease(*door.lease, error);
			if (!lease)
			{
				WLog_ERR(TAG, "%s", error.c_str());
				wipe(options.defaults);
				return -1;
			}
			options.lease = *lease;
		}

		/* a termination signal ends the door (and the session under way) */
		if (freerdp_handle_signals() != 0)
			WLog_WARN(TAG, "/control: the termination signals are not caught");

		Controller controller(program, std::move(options));
		controller.adopt(std::move(stdio));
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
