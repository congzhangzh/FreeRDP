/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the lines on what the server did with its screens and with the ones asked for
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
#include <cstring>
#include <optional>
#include <vector>

#include <freerdp/channels/astats.h>
#include <freerdp/settings.h>

#include "../../SDL3/sdl_screens_answer.hpp"

using sdl::overlay::ServerScreen;
using sdl::screens::Teller;
using sdl::screens::Ticks;
using sdl::screens::word;

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

static bool is(const char* got, const char* want)
{
	if (!got || !want)
		return got == want;
	return strcmp(got, want) == 0;
}

/* RDP Kit Client reads these words (its tests/test_server_screens.py has the same list): change
 * both or neither */
static int checkWords()
{
	CHECK(is(word(CLIENT_SCREENS_NOTHING), nullptr));
	CHECK(is(word(CLIENT_SCREENS_WAITING), nullptr));
	CHECK(is(word(CLIENT_SCREENS_MADE), "made"));
	CHECK(is(word(CLIENT_SCREENS_KEPT), "kept"));
	CHECK(is(word(CLIENT_SCREENS_OTHER_DEVICE), "other-device"));
	CHECK(is(word(CLIENT_SCREENS_REAL), "real-screens"));
	CHECK(is(word(CLIENT_SCREENS_VIEW_ONLY), "view-only"));
	CHECK(is(word(CLIENT_SCREENS_TOO_OLD), "too-old"));
	CHECK(is(word(CLIENT_SCREENS_UNKNOWN_SERVER), "unknown-server"));
	CHECK(is(word(CLIENT_SCREENS_UNKNOWN_ANSWER), "unknown-answer"));
	return 0;
}

static void answer(rdpMetrics& metrics, UINT32 result)
{
	metrics.ServerScreensDidResult = result;
	metrics.ServerScreensDidAnswers++;
}

static int checkTeller(rdpSettings* settings)
{
	rdpMetrics metrics = {};
	rdpContext context = {};
	context.settings = settings;
	context.metrics = &metrics;
	Teller teller;

	/* no wish: nothing, however long and whatever lists come */
	teller.start(&metrics);
	CHECK(is(teller.tell(&context, 1000), nullptr));
	metrics.ServerScreensUpdates = 1;
	CHECK(is(teller.tell(&context, 60000), nullptr));
	/* but another device's screens are said, once, and again when the server says it again */
	answer(metrics, ASTATS_DID_OTHER_DEVICE);
	CHECK(is(teller.tell(&context, 61000), "other-device"));
	CHECK(is(teller.tell(&context, 62000), nullptr));
	answer(metrics, ASTATS_DID_OTHER_DEVICE);
	CHECK(is(teller.tell(&context, 63000), "other-device"));

	CHECK(freerdp_settings_set_uint32(settings, FreeRDP_ScreensOnServer, ASTATS_SCREENS_MAKE));

	/* a server with the answer: before its list, said once */
	metrics = {};
	teller.start(&metrics);
	CHECK(is(teller.tell(&context, 0), nullptr));
	answer(metrics, ASTATS_DID_MADE);
	metrics.ServerScreensUpdates = 1;
	CHECK(is(teller.tell(&context, 1000), "made"));
	CHECK(is(teller.tell(&context, 2000), nullptr));
	CHECK(is(teller.tell(&context, 20000), nullptr));

	/* a reconnect: neither the last answer nor "too old" from the last list, then the new one */
	teller.start(&metrics);
	CHECK(metrics.ServerScreensUpdates == 1);
	CHECK(is(teller.tell(&context, 1000), nullptr));
	answer(metrics, ASTATS_DID_OTHER_DEVICE);
	metrics.ServerScreensUpdates++;
	CHECK(is(teller.tell(&context, 2000), "other-device"));
	CHECK(is(teller.tell(&context, 3000), nullptr));

	/* a reconnect to a server that went back to an older version: its list, no answer */
	teller.start(&metrics);
	metrics.ServerScreensUpdates++;
	CHECK(is(teller.tell(&context, 1000), "too-old"));
	CHECK(is(teller.tell(&context, 20000), nullptr));

	/* a reconnect that hears nothing: said after the time, not before */
	teller.start(&metrics);
	CHECK(is(teller.tell(&context, 9000), nullptr));
	CHECK(is(teller.tell(&context, 10000), "too-old"));

	/* an older server of ours */
	metrics = {};
	teller.start(&metrics);
	CHECK(is(teller.tell(&context, 1000), nullptr));
	metrics.ServerScreensUpdates = 1;
	CHECK(is(teller.tell(&context, 2000), "too-old"));
	CHECK(is(teller.tell(&context, 3000), nullptr));

	/* a slow login: the session is active, no picture yet. Never a guess, then the answer */
	metrics = {};
	teller.start(&metrics);
	for (int second = 0; second < 60; second++)
		CHECK(is(teller.tell(&context, std::nullopt), nullptr));
	CHECK(is(teller.tell(&context, 0), nullptr));
	answer(metrics, ASTATS_DID_MADE);
	CHECK(is(teller.tell(&context, 1000), "made"));
	/* an answer before the first picture is said at once */
	teller.start(&metrics);
	answer(metrics, ASTATS_DID_VIEW_ONLY);
	CHECK(is(teller.tell(&context, std::nullopt), "view-only"));
	/* a reconnect without a picture: nothing from the last connection's list */
	metrics.ServerScreensUpdates = 1;
	teller.start(&metrics);
	CHECK(is(teller.tell(&context, std::nullopt), nullptr));

	/* Windows, xrdp: 10 s after the first picture; a late answer still counts */
	metrics = {};
	teller.start(&metrics);
	CHECK(is(teller.tell(&context, 9999), nullptr));
	CHECK(is(teller.tell(&context, 10000), "unknown-server"));
	CHECK(is(teller.tell(&context, 11000), nullptr));
	answer(metrics, ASTATS_DID_KEPT);
	CHECK(is(teller.tell(&context, 12000), "kept"));
	CHECK(is(teller.tell(&context, 13000), nullptr));

	/* a newer server */
	teller.start(&metrics);
	answer(metrics, 200);
	CHECK(is(teller.tell(&context, 1000), "unknown-answer"));
	return 0;
}

/** the server's screens 1 to n, shared: those of the list, all without one */
static std::vector<ServerScreen> screens(uint32_t n, const std::vector<uint32_t>& shared = {})
{
	std::vector<ServerScreen> list;
	for (uint32_t i = 1; i <= n; i++)
	{
		ServerScreen s;
		s.number = i;
		s.width = 1024;
		s.height = 768;
		s.shared = shared.empty();
		for (const auto number : shared)
			s.shared = s.shared || (number == i);
		list.push_back(s);
	}
	return list;
}

/* RDP Kit Client reads these words too: refused, missing, shown */
static int checkTicks()
{
	rdpMetrics metrics = {};

	/* no ticks, or only "windows": nothing, whatever the server says */
	{
		Ticks ticks;
		ticks.start(&metrics);
		CHECK(is(ticks.tell(1, screens(2), 1, ASTATS_PICK_NOT_LIVE), nullptr));
		ticks.ask({});
		ticks.start(nullptr);
		CHECK(is(ticks.tell(1, screens(2), 1, ASTATS_PICK_NOT_LIVE), nullptr));
	}

	/* honoured: nothing */
	{
		Ticks ticks;
		ticks.ask({ 2 });
		ticks.start(&metrics);
		CHECK(is(ticks.tell(0, {}, 0, 0), nullptr));
		CHECK(is(ticks.tell(1, screens(2), 0, 0), nullptr));
		CHECK(is(ticks.tell(1, screens(2), 1, ASTATS_PICK_DONE), nullptr));
		CHECK(is(ticks.tell(2, screens(2, { 2 }), 1, ASTATS_PICK_DONE), nullptr));
		/* a screen that is not there any more, beside one that is: no word */
		Ticks some;
		some.ask({ 1, 5 });
		some.start(&metrics);
		CHECK(is(some.tell(1, screens(2), 0, 0), nullptr));
		CHECK(is(some.tell(2, screens(2, { 1 }), 1, ASTATS_PICK_DONE), nullptr));
	}

	/* refused: once, not again at every new list or answer */
	for (const uint64_t result : { ASTATS_PICK_UNKNOWN_ID, ASTATS_PICK_OVER_LIMIT,
	                               ASTATS_PICK_NOT_LIVE, ASTATS_PICK_OTHER_CLIENT })
	{
		Ticks ticks;
		ticks.ask({ 1 });
		ticks.start(&metrics);
		CHECK(is(ticks.tell(1, screens(2), 0, 0), nullptr));
		CHECK(is(ticks.tell(1, screens(2), 1, result), "refused"));
		CHECK(is(ticks.tell(1, screens(2), 1, result), nullptr));
		CHECK(is(ticks.tell(2, screens(3), 2, result), nullptr));
		CHECK(is(ticks.tell(3, screens(0), 2, result), nullptr));
	}

	/* the list changed under the pick: asked again, so not yet a refusal */
	{
		Ticks ticks;
		ticks.ask({ 1 });
		ticks.start(&metrics);
		CHECK(is(ticks.tell(1, screens(2), 1, ASTATS_PICK_STALE), nullptr));
		CHECK(is(ticks.tell(2, screens(2), 2, ASTATS_PICK_OTHER_CLIENT), "refused"));
		/* the other device left, the next ask was honoured: said, once */
		CHECK(is(ticks.tell(3, screens(2), 3, ASTATS_PICK_DONE), nullptr));
		CHECK(is(ticks.tell(4, screens(2, { 1 }), 3, ASTATS_PICK_DONE), "shown"));
		CHECK(is(ticks.tell(4, screens(2, { 1 }), 3, ASTATS_PICK_DONE), nullptr));
		/* once per connection, also after that */
		CHECK(is(ticks.tell(5, screens(2), 4, ASTATS_PICK_OTHER_CLIENT), nullptr));
	}

	/* none of them there: once, and no second word when a later list has one and it is refused */
	{
		Ticks ticks;
		ticks.ask({ 2, 3 });
		ticks.start(&metrics);
		CHECK(is(ticks.tell(0, {}, 0, 0), nullptr)); /* no list yet, or a server without one */
		CHECK(is(ticks.tell(1, screens(1), 0, 0), "missing"));
		CHECK(is(ticks.tell(1, screens(1), 0, 0), nullptr));
		CHECK(is(ticks.tell(2, screens(1), 0, 0), nullptr));
		CHECK(is(ticks.tell(3, screens(2), 1, ASTATS_PICK_NOT_LIVE), nullptr));
	}

	/* a pick in the session: its refusal is not about the ticks, its success ends the word */
	{
		Ticks ticks;
		ticks.ask({ 1 });
		ticks.start(&metrics);
		ticks.picked({ 2 });
		CHECK(is(ticks.tell(1, screens(2), 1, ASTATS_PICK_NOT_LIVE), nullptr));
		ticks.start(&metrics);
		CHECK(is(ticks.tell(1, screens(1), 1, ASTATS_PICK_NOT_LIVE), nullptr));

		Ticks after;
		after.ask({ 1 });
		after.start(&metrics);
		CHECK(is(after.tell(1, screens(2), 1, ASTATS_PICK_OTHER_CLIENT), "refused"));
		after.picked({ 2 });
		CHECK(is(after.tell(1, screens(2), 2, ASTATS_PICK_DONE), nullptr));
		CHECK(is(after.tell(2, screens(2, { 2 }), 2, ASTATS_PICK_DONE), "shown"));
	}

	/* a reconnect: nothing from the last connection's answer and list, which stay in the metrics */
	{
		Ticks ticks;
		ticks.ask({ 2 });
		ticks.start(&metrics);
		CHECK(is(ticks.tell(1, screens(2), 1, ASTATS_PICK_OTHER_CLIENT), "refused"));
		metrics.ServerScreensUpdates = 1;
		metrics.ServerPickAnswers = 1;
		ticks.start(&metrics);
		CHECK(is(ticks.tell(1, screens(2), 1, ASTATS_PICK_OTHER_CLIENT), nullptr));
		/* refused again: said again for the new connection, once */
		CHECK(is(ticks.tell(2, screens(2), 2, ASTATS_PICK_OTHER_CLIENT), "refused"));
		CHECK(is(ticks.tell(3, screens(2), 2, ASTATS_PICK_OTHER_CLIENT), nullptr));
		/* and a third that is honoured ends it, with nothing refused on it */
		metrics.ServerScreensUpdates = 3;
		metrics.ServerPickAnswers = 2;
		ticks.start(&metrics);
		CHECK(is(ticks.tell(3, screens(2, { 2 }), 2, ASTATS_PICK_OTHER_CLIENT), nullptr));
		CHECK(is(ticks.tell(4, screens(2, { 2 }), 3, ASTATS_PICK_DONE), "shown"));
		CHECK(is(ticks.tell(5, screens(2, { 2 }), 3, ASTATS_PICK_DONE), nullptr));
	}
	return 0;
}

int TestSDLScreensAnswer(int argc, char* argv[])
{
	(void)argc;
	(void)argv;

	if ((checkWords() < 0) || (checkTicks() < 0))
		return -1;
	rdpSettings* settings = freerdp_settings_new(0);
	if (!settings)
		return -1;
	const int rc = checkTeller(settings);
	freerdp_settings_free(settings);
	return rc;
}
