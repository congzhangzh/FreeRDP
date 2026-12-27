/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a name out of a server's certificate: one line, never too long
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

#include <cstdio>
#include <string>

#include "../sdl_cert_name.hpp"

using sdl::cert_name::line;

static int s_failed = 0;

static void check(bool ok, const char* what)
{
	if (ok)
		return;
	s_failed++;
	(void)fprintf(stderr, "FAIL  %s\n", what);
}

int main()
{
	check(line("server.example.com") == "server.example.com", "a usual name stays as it is");
	check(line(nullptr) == "(none)", "no name");
	check(line("") == "(none)", "an empty name");

	const auto longest = std::string(600, 'W');
	check(line(longest.c_str()).size() <= 100, "600 letters: one line");
	check(line(std::string(100, 'a').c_str()) == std::string(100, 'a'), "just fits");
	const auto hidden = "www.example.com" + std::string(600, '.') + "evil.example.net";
	const auto shown = line(hidden.c_str());
	check(shown.find("www.example.com") == 0, "a long name: its start is seen");
	check(shown.find(" [...] ") != std::string::npos, "and that something is missing");
	check(shown.size() >= 16 && shown.compare(shown.size() - 16, 16, "evil.example.net") == 0,
	      "and its end");

	check(line("a\nThis is fine.\r\tb") == "a?This is fine.??b", "no line of its own");
	check(line("a\x7F\x1B[0m") == "a??[0m", "no control characters");
	check(line("a\xC2\x85"
	           "b") == "a?b",
	      "nor those above 0x7F");
	check(line("a\xE2\x80\xAE"
	           "moc") == "a?moc",
	      "no text turned round");
	check(line("a\xE2\x80\xA8"
	           "b\xE2\x80\xA9"
	           "c") == "a?b?c",
	      "no line or paragraph separator");
	check(line("a\xE2\x80\x8B"
	           "b\xEF\xBB\xBF"
	           "c") == "a?b?c",
	      "nothing of no width");

	check(line("b\xC3\xBC"
	           "cher.example") == "b\xC3\xBC"
	                              "cher.example",
	      "other letters stay");
	check(line("\xE4\xBE\x8B\xE5\xAD\x90") == "\xE4\xBE\x8B\xE5\xAD\x90", "Chinese stays");
	check(line("a\xFF"
	           "b\xC3") == "a?b?",
	      "bytes that are no text");
	check(line("a\xE4\xBE") == "a??", "a character cut off");
	std::string wide;
	for (int x = 0; x < 200; x++)
		wide += "\xE4\xBE\x8B";
	const auto cut = line(wide.c_str());
	check(cut.size() <= 7 + (3 * 46), "wide letters count twice");
	check(cut.find("?") == std::string::npos, "and none is cut in two");

	using sdl::cert_name::server;
	check(server(nullptr, "server.example.com", 3389) == "server.example.com:3389",
	      "the question names the server");
	check(server("", "192.0.2.7", 3388) == "192.0.2.7:3388", "an empty title is none");
	check(server("office (482 913 007)", "482-913-007", 14321) == "office (482 913 007)",
	      "a computer behind a hub: its name and ID");
	check(server("a\nb", "h", 1) == "a?b", "a title is one line too");

	(void)fprintf(stderr, "%d failed\n", s_failed);
	return s_failed ? 1 : 0;
}
