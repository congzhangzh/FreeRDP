/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the line on what the server did with its screens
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

#include <freerdp/channels/astats.h>
#include <freerdp/settings.h>

#include "../../SDL3/sdl_screens_answer.hpp"

using sdl::screens::Teller;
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

int TestSDLScreensAnswer(int argc, char* argv[])
{
	(void)argc;
	(void)argv;

	if (checkWords() < 0)
		return -1;
	rdpSettings* settings = freerdp_settings_new(0);
	if (!settings)
		return -1;
	const int rc = checkTeller(settings);
	freerdp_settings_free(settings);
	return rc;
}
