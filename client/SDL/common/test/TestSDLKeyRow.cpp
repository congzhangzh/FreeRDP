/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the key row of a phone, without a phone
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

#include "../../SDL3/sdl_key_row.hpp"

#include <cstdio>
#include <string>
#include <vector>

#include <freerdp/scancode.h>

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

using namespace sdl::keys;

static size_t at(const std::string& label)
{
	for (size_t i = 0; i < row().size(); i++)
	{
		if (row()[i].label == label)
			return i;
	}
	return row().size();
}

/* "+1d -1d": what is sent, in order */
static std::string sent(const std::vector<Event>& events)
{
	std::string s;
	for (const auto& e : events)
	{
		char buffer[16] = {};
		(void)snprintf(buffer, sizeof(buffer), "%s%c%x", s.empty() ? "" : " ", e.down ? '+' : '-',
		               static_cast<unsigned>(e.code));
		s += buffer;
	}
	return s;
}

static int checkOrder()
{
	std::string labels;
	for (const auto& k : row())
		labels += k.label + " ";
	CHECK(labels ==
	      "Esc Tab Ctrl Alt Shift Win \xE2\x86\x90 \xE2\x86\x91 \xE2\x86\x93 \xE2\x86\x92 Del "
	      "Home End PgUp PgDn F1 F2 F3 F4 F5 F6 F7 F8 F9 F10 F11 F12 ");
	CHECK(row().size() <= 32);
	CHECK(row()[rowFirst - 1].label == "Del");
	return 0;
}

static int checkPress()
{
	Row r;
	CHECK(sent(r.touch(at("Esc"), true)) == "+1 -1");
	CHECK(r.touch(at("Esc"), false).empty());
	CHECK(r.touch(row().size(), true).empty());

	/* Ctrl stays for the next key, the row's or the keyboard's */
	CHECK(sent(r.touch(at("Ctrl"), true)) == "+1d");
	CHECK(r.lit() == (1u << at("Ctrl")));
	CHECK(sent(r.used()) == "-1d");
	CHECK(r.lit() == 0);
	CHECK(r.used().empty());

	/* a second tap lets go: Win twice is Windows's Start */
	CHECK(sent(r.touch(at("Win"), true)) == "+15b");
	CHECK(sent(r.touch(at("Win"), true)) == "-15b");
	CHECK(r.lit() == 0);

	/* Ctrl+Shift+Esc */
	CHECK(sent(r.touch(at("Ctrl"), true)) == "+1d");
	CHECK(sent(r.touch(at("Shift"), true)) == "+2a");
	CHECK(sent(r.touch(at("Esc"), true)) == "+1 -1 -1d -2a");
	return 0;
}

static int checkRepeat()
{
	Row r;
	const auto left = at("\xE2\x86\x90");
	const auto right = at("\xE2\x86\x92");
	/* Shift+Left held: Shift goes up after the arrow */
	CHECK(sent(r.touch(at("Shift"), true)) == "+2a");
	CHECK(sent(r.touch(left, true)) == "+14b");
	CHECK(r.touch(left, true).empty());
	CHECK(sent(r.touch(left, false)) == "-14b -2a");
	CHECK(r.touch(left, false).empty());
	/* two arrows: the first goes up once */
	CHECK(sent(r.touch(left, true)) == "+14b");
	CHECK(sent(r.touch(right, true)) == "-14b +14d");
	CHECK(r.touch(left, false).empty());
	/* the app is left with an arrow and Alt down */
	CHECK(sent(r.touch(at("Alt"), true)) == "+38");
	CHECK(sent(r.release()) == "-14d -38");
	CHECK(r.release().empty());
	CHECK(r.touch(right, false).empty());

	Repeat k;
	CHECK(!k.deadline());
	k.down(RDP_SCANCODE_LCONTROL, 0);
	CHECK(!k.deadline());
	k.down(RDP_SCANCODE_BACKSPACE, 1000);
	CHECK(k.deadline() == 1000 + Repeat::delay);
	CHECK(!k.tick(1499));
	CHECK(k.tick(1500) == RDP_SCANCODE_BACKSPACE);
	CHECK(k.deadline() == 1500 + Repeat::interval);
	/* the app was late: one, not all that were missed */
	CHECK(k.tick(9000) == RDP_SCANCODE_BACKSPACE);
	CHECK(!k.tick(9001));
	/* the newest key repeats, an older one let go changes nothing */
	k.down(RDP_SCANCODE_KEY_A, 9010);
	k.up(RDP_SCANCODE_BACKSPACE);
	CHECK(k.tick(9600) == RDP_SCANCODE_KEY_A);
	k.up(RDP_SCANCODE_KEY_A);
	CHECK(!k.deadline() && !k.tick(99999));
	return 0;
}

static int checkTwice()
{
	Twice t;
	/* the on-screen keyboard alone */
	CHECK(!t.text(RDP_SCANCODE_KEY_A, true, 1000) && !t.text(RDP_SCANCODE_KEY_A, false, 1000));
	/* a hardware A, then the text field's */
	t.hardware(RDP_SCANCODE_KEY_A, 2000);
	t.hardware(RDP_SCANCODE_KEY_A, 2080);
	CHECK(t.text(RDP_SCANCODE_KEY_A, true, 2085) && t.text(RDP_SCANCODE_KEY_A, false, 2085));
	/* another key, or much later: typed */
	CHECK(!t.text(RDP_SCANCODE_KEY_B, true, 2090));
	CHECK(!t.text(RDP_SCANCODE_KEY_A, true, 2400) && !t.text(RDP_SCANCODE_KEY_A, false, 2400));
	/* SDL lets go of a hardware key itself (no id) when the app is left: sent */
	t.hardware(RDP_SCANCODE_KEY_B, 3000);
	CHECK(!t.text(RDP_SCANCODE_KEY_B, false, 3010));
	return 0;
}

int TestSDLKeyRow(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	for (const auto check : { checkOrder, checkPress, checkRepeat, checkTwice })
	{
		if (check() < 0)
			return -1;
	}
	return 0;
}
