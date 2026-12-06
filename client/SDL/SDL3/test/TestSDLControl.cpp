/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: /control's words, and its two-way socket on Linux and macOS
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

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../sdl_control_model.hpp"

#if defined(TEST_SDL_CONTROL_SOCKET)
#include <atomic>
#include <chrono>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

#include "../sdl_stats_ipc.hpp"
#endif

using namespace sdl::control;

static int failures = 0;

#define CHECK(cond)                                                                        \
	do                                                                                     \
	{                                                                                      \
		if (!(cond))                                                                       \
		{                                                                                  \
			(void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++;                                                                    \
		}                                                                                  \
	} while (0)

static bool contains(const std::string& s, const std::string& part)
{
	return s.find(part) != std::string::npos;
}

static void testJson()
{
	std::string id;
	std::string error;
	auto c = parse(R"({"id":7,"cmd":"connect","args":["/v:host","/p:se cret"]})", id, error);
	CHECK(c.has_value());
	if (c)
	{
		CHECK(c->id == "7");
		CHECK(c->name == "connect");
		CHECK(c->args.size() == 2);
		CHECK(c->args.size() == 2 && c->args[1] == "/p:se cret");
	}

	/* a string id comes back quoted, the command in lower case, unknown keys skipped */
	c = parse(R"( { "cmd" : "STATE", "x":[1,"a",true,null,[2]], "id":"a\"b", "y":-1.5e3 } )", id,
	          error);
	CHECK(c.has_value());
	if (c)
	{
		CHECK(c->id == R"("a\"b")");
		CHECK(c->name == "state");
		CHECK(c->args.empty());
	}

	/* escapes, a surrogate pair */
	c = parse(R"({"cmd":"state","args":["😀","a\\b\/c\n"]})", id, error);
	CHECK(c.has_value());
	if (c)
	{
		CHECK(c->name == "state");
		CHECK(c->id == "null");
		CHECK(c->args.size() == 2 && c->args[0] == "\xF0\x9F\x98\x80");
		CHECK(c->args.size() == 2 && c->args[1] == "a\\b/c\n");
	}

	/* "args" as one string is split as text */
	c = parse(R"({"cmd":"connect","args":"/v:h '/p:a b'"})", id, error);
	CHECK(c.has_value() && c->args.size() == 2 && c->args[1] == "/p:a b");

	/* refused, the id kept for the error reply */
	CHECK(!parse(R"({"id":3})", id, error));
	CHECK(id == "3");
	CHECK(contains(error, "cmd"));
	CHECK(!parse(R"({"cmd":1})", id, error));
	CHECK(!parse(R"({"cmd":"state"} x)", id, error));
	CHECK(!parse(R"({"cmd":"state")", id, error));
	CHECK(!parse(R"({"cmd":"state","args":[1]})", id, error));
	CHECK(!parse(R"({"cmd":"st\ud800"})", id, error));
	CHECK(!parse("{\"cmd\":\"a\tb\"}", id, error)); /* a raw control character */
	CHECK(!parse("", id, error));
	CHECK(!parse("   ", id, error));
	CHECK(!parse(std::string(maxLine + 1, 'a'), id, error));
	CHECK(id == "null");
}

static void testText()
{
	std::string id;
	std::string error;
	auto c = parse("connect /v:host \"/p:a \\\"b\\\" c\" /u:me\r", id, error);
	CHECK(c.has_value());
	if (c)
	{
		CHECK(c->name == "connect");
		CHECK(c->id == "null");
		CHECK(c->args.size() == 3);
		CHECK(c->args.size() == 3 && c->args[1] == "/p:a \"b\" c");
		CHECK(c->args.size() == 3 && c->args[2] == "/u:me");
	}
	c = parse("  QUIT  ", id, error);
	CHECK(c.has_value() && c->name == "quit" && c->args.empty());
	CHECK(!parse("connect '/p:open", id, error));
	CHECK(contains(error, "quote"));

	auto split = splitArgs("a\\ b '' \"\" c", error);
	CHECK(split.has_value() && split->size() == 4);
	CHECK(split.has_value() && split->size() == 4 && (*split)[0] == "a b" && (*split)[1].empty());
}

static void testReplies()
{
	CHECK(okReply("7", "state") == R"({"id":7,"ok":true,"cmd":"state"})");
	CHECK(okReply("", "x", "\"a\":1") == R"({"id":null,"ok":true,"cmd":"x","a":1})");
	CHECK(errorReply("\"q\"", "connect", "no \"host\"") ==
	      R"({"id":"q","ok":false,"cmd":"connect","error":"no \"host\""})");

	State s;
	auto f = stateFields(s);
	CHECK(contains(f, "\"state\":\"idle\""));
	CHECK(!contains(f, "host"));
	CHECK(!contains(f, "reason"));

	s.phase = Phase::Ended;
	s.session = 2;
	s.host = "server";
	s.port = 3389;
	s.transport = "QUIC";
	s.exitCode = 131;
	s.exitTag = "CONNECT_TRANSPORT_FAILED";
	s.reason = "the server went away";
	f = stateFields(s);
	CHECK(contains(f, "\"state\":\"ended\""));
	CHECK(contains(f, "\"session\":2"));
	CHECK(contains(f, "\"transport\":\"QUIC\""));
	CHECK(contains(f, "\"exit_code\":131"));
	CHECK(contains(f, "\"reason\":\"the server went away\""));

	s.phase = Phase::Connecting;
	s.transport.clear();
	f = stateFields(s);
	CHECK(contains(f, "\"transport\":null"));
	CHECK(!contains(f, "reason"));

	const auto codecs = codecFields({ "0: Intel" }, { { "AV1 10-bit",
	                                                    "av1",
	                                                    420,
	                                                    10,
	                                                    { { "VA-API", true, false, "no 10-bit" },
	                                                      { "dav1d", false, true, "" } } } });
	CHECK(contains(codecs, R"("devices":["0: Intel"])"));
	CHECK(contains(codecs, R"("chroma":"4:2:0","depth":10)"));
	CHECK(
	    contains(codecs, R"({"name":"VA-API","hardware":true,"takes":false,"text":"no 10-bit"})"));

	const auto h = hello(42, "stdio", "\"started\":\"x\"");
	CHECK(contains(h, "\"schema\":\"freerdp-sdl-control\""));
	CHECK(contains(h, "\"wait\""));
	CHECK(contains(h, "],\"started\":\"x\"}"));
	CHECK(contains(h, "\"pid\":42"));
	CHECK(contains(h, "\"connect\""));
}

static void testDoor()
{
	std::vector<std::string> rest;
	const char* none[] = { "sdl-freerdp", "/v:host" };
	auto d = findDoor(2, none, rest);
	CHECK(!d.on);
	CHECK(rest.size() == 1);

	const char* stdio[] = { "sdl-freerdp", "/cert:ignore", "/control:stdio", "/log-level:info" };
	d = findDoor(4, stdio, rest);
	CHECK(d.on && d.stdio && d.path.empty());
	CHECK(rest.size() == 2 && rest[0] == "/cert:ignore" && rest[1] == "/log-level:info");

	const char* path[] = { "sdl-freerdp", "-control:/run/user/1/x.sock" };
	d = findDoor(2, path, rest);
	CHECK(d.on && !d.stdio && d.path == "/run/user/1/x.sock");

	const char* bare[] = { "sdl-freerdp", "--control" };
	d = findDoor(2, bare, rest);
	CHECK(d.on && !d.stdio && d.path.empty() && rest.empty());

	/* a longer name is no /control */
	const char* other[] = { "sdl-freerdp", "/controlx" };
	d = findDoor(2, other, rest);
	CHECK(!d.on);

	CHECK(namesHost("/v:host"));
	CHECK(namesHost("-v:host:3390"));
	CHECK(namesHost("/home/me/work.RDP"));
	CHECK(!namesHost("/cert:ignore"));
	CHECK(!namesHost("/vmconnect"));
}

static void testOptions()
{
	std::vector<std::string> rest;
	const char* all[] = { "sdl-freerdp",
		                  "/control:/run/user/1/a,b.sock",
		                  "/control-defaults:/home/me/.ctl",
		                  "/control-allow:nuc:3389,192.0.2.5",
		                  "-control-allow:[::1]:3390",
		                  "--control-lease:0.5",
		                  "/cert:ignore" };
	auto d = findDoor(7, all, rest);
	CHECK(d.on && !d.stdio && d.path == "/run/user/1/a,b.sock");
	CHECK(d.defaultsFile == "/home/me/.ctl");
	CHECK(d.allow.size() == 2);
	CHECK(d.lease.has_value() && *d.lease == "0.5");
	CHECK(rest.size() == 1 && rest[0] == "/cert:ignore");

	std::string error;
	auto t = parseAllow(d.allow, error);
	CHECK(t.has_value() && t->size() == 3);
	if (t && t->size() == 3)
	{
		CHECK((*t)[0].host == "nuc" && (*t)[0].port == 3389);
		CHECK((*t)[1].host == "192.0.2.5" && (*t)[1].port == 0);
		CHECK((*t)[2].host == "::1" && (*t)[2].port == 3390);
		CHECK(allows(*t, "NUC", 3389));
		CHECK(!allows(*t, "nuc", 3388));
		CHECK(allows(*t, "192.0.2.5", 12345));
		CHECK(!allows(*t, "192.0.2.50", 3389));
		CHECK(allows(*t, "[::1]", 3390));
		CHECK(allows(*t, "::1", 3390));
		CHECK(!allows(*t, "nuc.example", 3389));
		CHECK(targetText((*t)[2]) == "[::1]:3390");
		CHECK(targetText((*t)[1]) == "192.0.2.5");
	}
	CHECK(allows({}, "nuc", 3389) == false);
	CHECK(parseAllow({ "fe80::1" }, error).has_value()); /* a bare IPv6 address: any port */
	CHECK(!parseAllow({ "nuc:" }, error));
	CHECK(!parseAllow({ "nuc:0" }, error));
	CHECK(!parseAllow({ "nuc:65536" }, error));
	CHECK(!parseAllow({ "nuc:33a" }, error));
	CHECK(!parseAllow({ "" }, error));
	CHECK(!parseAllow({ "a,,b" }, error));
	CHECK(!parseAllow({ "[::1" }, error));
	CHECK(!parseAllow({ "[::1]3389" }, error));

	auto l = parseLease("10", error);
	CHECK(l && (*l == std::chrono::minutes(10)));
	l = parseLease("0.1", error);
	CHECK(l && (*l == std::chrono::seconds(6)));
	l = parseLease("0", error);
	CHECK(l && (l->count() == 0));
	CHECK(!parseLease("", error));
	CHECK(!parseLease("-1", error));
	CHECK(!parseLease("1.2.3", error));
	CHECK(!parseLease("ten", error));
	CHECK(!parseLease(".", error));
}

static void testRateCap()
{
	RateCap cap(6, std::chrono::seconds(60));
	const auto t0 = std::chrono::steady_clock::time_point{} + std::chrono::hours(1);
	uint64_t retry = 0;
	for (int x = 0; x < 6; x++)
		CHECK(cap.take(t0 + std::chrono::seconds(x), retry));
	CHECK(!cap.take(t0 + std::chrono::seconds(10), retry));
	CHECK(retry == 51); /* the first ends at 60 s */
	CHECK(!cap.take(t0 + std::chrono::seconds(59), retry));
	CHECK(cap.take(t0 + std::chrono::seconds(60), retry)); /* the first left the minute */
	CHECK(!cap.take(t0 + std::chrono::seconds(60), retry));
}

static void testMask()
{
	const auto masked = [](const char* in)
	{
		std::string s = in;
		maskCredentials(s.data());
		return s;
	};
	CHECK(masked("/p:secret") == "/p:******");
	CHECK(masked("-p:a b") == "-p:***");
	CHECK(masked("--p:x") == "--p:*");
	CHECK(masked("/pth:abc") == "/pth:***");
	CHECK(masked("/reconnect-cookie:zz") == "/reconnect-cookie:**");
	CHECK(masked("/assistance:pw") == "/assistance:**");
	CHECK(masked("/smartcard-logon:pin") == "/smartcard-logon:***");
	CHECK(masked("/gateway:g:gw,u:me,p:pw1,access-token:tok") ==
	      "/gateway:g:gw,u:me,p:***,access-token:***");
	CHECK(masked("/g:gw,p:x") == "/g:gw,p:*");
	CHECK(masked("/port:3389") == "/port:3389");
	CHECK(masked("/print") == "/print");
	CHECK(masked("/p:") == "/p:");
	CHECK(masked("/u:me") == "/u:me");
	CHECK(masked("/v:host") == "/v:host");
	CHECK(hasCredential("/p:x"));
	CHECK(!hasCredential("/p:"));
	CHECK(!hasCredential("/cert:ignore"));
	maskCredentials(nullptr);
}

static void testDefaults()
{
	std::string error;
	auto a = parseDefaults(
	    "# my server\n/u:me\r\n/p:a b \"c\" # not a comment\n\n   \n/cert:ignore", error);
	CHECK(a.has_value() && a->size() == 3);
	if (a && a->size() == 3)
	{
		CHECK((*a)[0] == "/u:me");
		CHECK((*a)[1] == "/p:a b \"c\" # not a comment");
		CHECK((*a)[2] == "/cert:ignore");
	}
	a = parseDefaults("", error);
	CHECK(a && a->empty());
	CHECK(!parseDefaults(std::string("/p:a\0b", 6), error));
}

/* R7: whatever a line holds, the parser answers without a crash, and no error repeats a
 * password it carried */
static void testFuzz()
{
	const std::string secret = "Pw-fuzz-7Qx";
	const std::vector<std::string> pieces = { "{",
		                                      "}",
		                                      "[",
		                                      "]",
		                                      ",",
		                                      ":",
		                                      "\"",
		                                      "\\",
		                                      "\\u",
		                                      "\\ud83d",
		                                      "\"id\"",
		                                      "\"cmd\"",
		                                      "\"args\"",
		                                      "\"connect\"",
		                                      "\"p\"",
		                                      "1",
		                                      "-1e9",
		                                      "null",
		                                      "true",
		                                      " ",
		                                      "'",
		                                      "/p:" + secret,
		                                      "\"/p:" + secret + "\"",
		                                      "/p:" + secret + "'",
		                                      "\"/p:" + secret,
		                                      "connect",
		                                      "\xff",
		                                      "\x01",
		                                      "\xF0\x9F\x98",
		                                      "/gateway:p:" + secret,
		                                      "\n",
		                                      "\t" };
	uint64_t state = 0x9E3779B97F4A7C15ULL;
	const auto next = [&]()
	{
		state ^= state << 13;
		state ^= state >> 7;
		state ^= state << 17;
		return state;
	};
	size_t parsed = 0;
	for (int round = 0; round < 50000; round++)
	{
		std::string line;
		const auto n = 1 + (next() % 24);
		for (uint64_t x = 0; x < n; x++)
		{
			if ((next() % 8) == 0)
				line.push_back(static_cast<char>(next() & 0xFF));
			else
				line += pieces[next() % pieces.size()];
		}
		std::string id;
		std::string error;
		auto c = parse(line, id, error);
		if (c)
			parsed++;
		else
		{
			CHECK(!contains(error, secret));
			CHECK(!contains(errorReply("null", "", error), secret));
		}
		std::string e2;
		auto split = splitArgs(line, e2);
		if (!split)
			CHECK(!contains(e2, secret));
		std::string e3;
		(void)parseDefaults(line, e3);
		CHECK(!contains(e3, secret));
		std::string copy = line;
		maskCredentials(copy.data());
		CHECK(copy.size() == line.size());
	}
	CHECK(parsed > 0); /* some lines were commands */

	/* the shapes a person gets wrong */
	for (const auto& bad : { "connect '/p:" + secret, "connect \"/p:" + secret,
	                         "{\"cmd\":\"connect\",\"args\":[\"/p:" + secret + "\"",
	                         "{\"cmd\":\"connect\",\"args\":[\"/p:" + secret + "\",1]}",
	                         "{\"cmd\":\"connect\",\"/p:" + secret + "\":[}",
	                         "{\"cmd\":\"connect\",\"args\":\"/p:" + secret + "\\\"}" })
	{
		std::string id;
		std::string error;
		CHECK(!parse(bad, id, error));
		CHECK(!contains(error, secret));
	}
}

#if defined(TEST_SDL_CONTROL_SOCKET)
static int connectTo(const std::string& path)
{
	const int s = socket(AF_UNIX, SOCK_STREAM, 0);
	sockaddr_un address = {};
	address.sun_family = AF_UNIX;
	(void)strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
	if (connect(s, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
	{
		close(s);
		return -1;
	}
	return s;
}

/* one line, waiting at most 3 s; empty when the socket ended */
static std::string readLine(int s, std::string& buffer)
{
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	for (;;)
	{
		const auto end = buffer.find('\n');
		if (end != std::string::npos)
		{
			std::string line = buffer.substr(0, end);
			buffer.erase(0, end + 1);
			return line;
		}
		if (std::chrono::steady_clock::now() >= until)
			return {};
		pollfd fd = { s, POLLIN, 0 };
		if (poll(&fd, 1, 100) <= 0)
			continue;
		char chunk[512];
		const auto n = recv(s, chunk, sizeof(chunk), 0);
		if (n <= 0)
			return {};
		buffer.append(chunk, static_cast<size_t>(n));
	}
}

static void sendAll(int s, const std::string& data)
{
	size_t done = 0;
	while (done < data.size())
	{
		const auto n = send(s, data.data() + done, data.size() - done, MSG_NOSIGNAL);
		if (n <= 0)
			return;
		done += static_cast<size_t>(n);
	}
}

static void testSocket()
{
	char dir[] = "/tmp/TestSDLControl-XXXXXX";
	if (!mkdtemp(dir))
	{
		CHECK(!"mkdtemp");
		return;
	}
	const std::string path = std::string(dir) + "/c.sock";

	std::string error;
	SdlStatsIpc* raw = nullptr;
	std::atomic<uint64_t> lastReader = 0;
	auto ipc = SdlStatsIpc::open(
	    path, error,
	    [&raw, &lastReader](uint64_t reader, std::string line)
	    {
		    lastReader = reader;
		    raw->reply(reader, "echo:" + line);
	    },
	    "{\"event\":\"hello\"}");
	CHECK(ipc != nullptr);
	if (!ipc)
	{
		(void)fprintf(stderr, "open: %s\n", error.c_str());
		rmdir(dir);
		return;
	}
	raw = ipc.get();

	/* this user only */
	struct stat st = {};
	CHECK(stat(path.c_str(), &st) == 0);
	CHECK((st.st_mode & 0777) == 0600);

	/* a path in use is refused */
	std::string error2;
	CHECK(!SdlStatsIpc::open(path, error2, [](uint64_t, std::string) {}, "x"));
	CHECK(contains(error2, "listens"));

	const int a = connectTo(path);
	const int b = connectTo(path);
	CHECK((a >= 0) && (b >= 0));
	std::string bufA;
	std::string bufB;
	CHECK(readLine(a, bufA) == "{\"event\":\"hello\"}");
	CHECK(readLine(b, bufB) == "{\"event\":\"hello\"}");

	/* a line in two pieces, two lines in one; each reader gets its own replies only */
	sendAll(a, "sta");
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	sendAll(a, "te\nquit\n");
	CHECK(readLine(a, bufA) == "echo:state");
	CHECK(readLine(a, bufA) == "echo:quit");
	const uint64_t readerA = lastReader;
	sendAll(b, "codecs\n");
	CHECK(readLine(b, bufB) == "echo:codecs");
	CHECK(lastReader != readerA);
	CHECK(ipc->flush(2000));

	/* a reply sent later, from another thread (the probe of the path in use was a reader too,
	 * so the numbers are learnt, not guessed) */
	std::thread([&] { ipc->reply(readerA, "later"); }).join();
	CHECK(readLine(a, bufA) == "later");

	/* a line without an end longer than the limit closes the reader */
	sendAll(b, std::string(SdlStatsIpc::maxLineIn + 10, 'x'));
	std::string none;
	CHECK(readLine(b, bufB).empty());

	/* the other reader goes on */
	sendAll(a, "again\n");
	CHECK(readLine(a, bufA) == "echo:again");

	close(a);
	close(b);
	ipc.reset();
	CHECK(access(path.c_str(), F_OK) != 0); /* the socket file is gone */
	rmdir(dir);
}
#endif

int main()
{
	testJson();
	testText();
	testReplies();
	testDoor();
	testOptions();
	testRateCap();
	testMask();
	testDefaults();
	testFuzz();
#if defined(TEST_SDL_CONTROL_SOCKET)
	testSocket();
#endif
	if (failures != 0)
	{
		(void)fprintf(stderr, "%d checks failed\n", failures);
		return EXIT_FAILURE;
	}
	(void)printf("TestSDLControl: all checks passed\n");
	return EXIT_SUCCESS;
}
