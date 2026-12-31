/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Round trips: the regular measurements and the marks behind bursts of data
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

#include <stdio.h>
#include <stdlib.h>

#include <winpr/sysinfo.h>
#include <freerdp/freerdp.h>

/* the real file, under other names (the library has it too), with this test's clock */
static UINT64 test_now = 0;
static UINT64 test_ms(void)
{
	return test_now;
}
static UINT64 test_ns(void)
{
	return 1000000ull * test_now;
}
#define GetTickCount64 test_ms
#define winpr_GetTickCount64NS test_ns
#define freerdp_get_state(context) CONNECTION_STATE_ACTIVE
#define shadow_client_came_back test_came_back
#define shadow_client_autodetect_init test_autodetect_init
#define shadow_client_autodetect_uninit test_autodetect_uninit
#define shadow_client_autodetect_rtt_ms test_autodetect_rtt_ms
#define shadow_client_autodetect_mark_state test_autodetect_mark_state
#define shadow_client_autodetect_mark test_autodetect_mark
#define shadow_client_autodetect_bandwidth test_autodetect_bandwidth
#define shadow_client_autodetect_timeout test_autodetect_timeout
#define shadow_client_autodetect_poll test_autodetect_poll
#define shadow_client_autodetect_can_ask test_autodetect_can_ask
#define shadow_client_autodetect_ask test_autodetect_ask
#define shadow_client_autodetect_base_rtt_ms test_autodetect_base_rtt_ms
#define shadow_input_answer test_input_answer
#define shadow_input_no_answer test_input_no_answer
#include "../shadow_autodetect.c"

BOOL test_came_back(const rdpShadowClient* client)
{
	const ARC_CS_PRIVATE_PACKET* cookie =
	    freerdp_settings_get_pointer(client->context.settings, FreeRDP_ClientAutoReconnectCookie);
	return cookie && (cookie->cbLen > 0);
}

#define CHECK(x)                                                  \
	do                                                            \
	{                                                             \
		if (!(x))                                                 \
		{                                                         \
			(void)fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
			goto fail;                                            \
		}                                                         \
	} while (0)

static UINT32 g_answered; /* the question whose answer came last */

void test_input_answer(WINPR_ATTR_UNUSED rdpShadowClient* client, UINT32 number)
{
	g_answered = number;
}

static UINT32 g_unanswered; /* the question whose answer was given up last */

void test_input_no_answer(WINPR_ATTR_UNUSED rdpShadowClient* client, UINT32 number)
{
	g_unanswered = number;
}

static UINT16 g_sequence;
static size_t g_requests;
static size_t g_results;
static UINT32 g_base;
static UINT32 g_average;

static BOOL test_request(WINPR_ATTR_UNUSED rdpAutoDetect* autodetect,
                         WINPR_ATTR_UNUSED RDP_TRANSPORT_TYPE transport, UINT16 sequenceNumber)
{
	g_sequence = sequenceNumber;
	g_requests++;
	return TRUE;
}

static BOOL test_start(WINPR_ATTR_UNUSED rdpAutoDetect* autodetect,
                       WINPR_ATTR_UNUSED RDP_TRANSPORT_TYPE transport,
                       WINPR_ATTR_UNUSED UINT16 sequenceNumber)
{
	return TRUE;
}

static BOOL test_payload(WINPR_ATTR_UNUSED rdpAutoDetect* autodetect,
                         WINPR_ATTR_UNUSED RDP_TRANSPORT_TYPE transport,
                         WINPR_ATTR_UNUSED UINT16 sequenceNumber,
                         WINPR_ATTR_UNUSED UINT16 payloadLength)
{
	return TRUE;
}

static BOOL test_result(WINPR_ATTR_UNUSED rdpAutoDetect* autodetect,
                        WINPR_ATTR_UNUSED RDP_TRANSPORT_TYPE transport,
                        WINPR_ATTR_UNUSED UINT16 sequenceNumber,
                        const rdpNetworkCharacteristicsResult* result)
{
	g_results++;
	g_base = result->baseRTT;
	g_average = result->averageRTT;
	return TRUE;
}

static void test_free(rdpShadowClient* client)
{
	if (!client)
		return;
	if (client->context.autodetect)
		test_autodetect_uninit(client);
	free(client->context.autodetect);
	freerdp_settings_free(client->context.settings);
	free(client);
}

static rdpShadowClient* test_connecting(void)
{
	rdpShadowClient* client = calloc(1, sizeof(rdpShadowClient));
	if (!client)
		return nullptr;
	rdpAutoDetect* autodetect = calloc(1, sizeof(rdpAutoDetect));
	client->context.autodetect = autodetect;
	client->context.settings = freerdp_settings_new(0);
	CHECK(autodetect && client->context.settings);
	CHECK(freerdp_settings_set_bool(client->context.settings, FreeRDP_NetworkAutoDetect, TRUE));
	autodetect->RTTMeasureRequest = test_request;
	autodetect->BandwidthMeasureStart = test_start;
	autodetect->BandwidthMeasurePayload = test_payload;
	autodetect->BandwidthMeasureStop = test_payload;
	autodetect->NetworkCharacteristicsResult = test_result;
	CHECK(test_autodetect_init(client));

	return client;
fail:
	test_free(client);
	return nullptr;
}

/* a connected client, 50 ms away */
static rdpShadowClient* test_new(void)
{
	rdpShadowClient* client = test_connecting();
	CHECK(client);
	rdpAutoDetect* autodetect = client->context.autodetect;

	test_now = 1000;
	CHECK(autodetect->OnConnectTimeAutoDetectBegin(autodetect) == FREERDP_AUTODETECT_STATE_REQUEST);
	test_now += 50;
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, g_sequence));
	CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
	      FREERDP_AUTODETECT_STATE_REQUEST);
	CHECK(autodetect->BandwidthMeasureResults(
	    autodetect, RDP_TRANSPORT_TCP, 0, RDP_BW_RESULTS_RESPONSE_TYPE_CONNECTTIME, 100, 32768));
	CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
	      FREERDP_AUTODETECT_STATE_COMPLETE);
	CHECK(test_autodetect_bandwidth(client) == 2621); /* 32768 bytes in 100 ms */
	g_requests = g_results = 0;
	return client;
fail:
	test_free(client);
	return nullptr;
}

/* 60 s of a session: the regular requests are answered after 50 ms, the marks after 250 ms */
static BOOL test_session(BOOL marks, size_t* results)
{
	BOOL rc = FALSE;
	SHADOW_MARK_ANSWER answer = WINPR_C_ARRAY_INIT;
	size_t sent = 0;
	size_t answers = 0;
	struct
	{
		UINT64 at;
		UINT16 sequence;
	} way[4] = WINPR_C_ARRAY_INIT;
	size_t count = 0;
	rdpShadowClient* client = test_new();
	CHECK(client);
	rdpAutoDetect* autodetect = client->context.autodetect;
	const UINT64 end = test_now + 60000;

	for (; test_now < end; test_now += 10)
	{
		while ((count > 0) && (test_now >= way[0].at))
		{
			CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, way[0].sequence));
			memmove(way, &way[1], --count * sizeof(way[0]));
		}
		const size_t before = g_requests;
		CHECK(test_autodetect_poll(client));
		if (g_requests > before)
		{
			/* never behind a burst: it would measure that */
			CHECK(count == 0);
			way[count].at = test_now + 50;
			way[count++].sequence = g_sequence;
		}
		while (marks && (test_autodetect_mark_state(client, &answer) == SHADOW_MARK_READY))
		{
			CHECK(count < SHADOW_AUTODETECT_MARKS);
			CHECK((answer.baseMs == 50) && (answer.latestMs == 50));
			if (answer.bytes > 0)
			{
				/* the second one left behind the first */
				CHECK((answer.tookMs == 250) && ((answer.bytes == 1000) || (answer.bytes == 2000)));
				answers++;
			}
			CHECK(test_autodetect_mark(client, 1000));
			way[count].at = test_now + 250;
			way[count++].sequence = g_sequence;
			sent++;
		}
	}
	printf("%s: %" PRIuz " results, base %" PRIu32 " ms, average %" PRIu32 " ms, %" PRIuz
	       " marks, %" PRIuz " answers\n",
	       marks ? "with marks" : "without", g_results, g_base, g_average, sent, answers);
	CHECK((g_base == 50) && (g_average == 50));
	CHECK(!marks || ((sent > 300) && (answers > 150)));
	*results = g_results;
	rc = TRUE;
fail:
	test_free(client);
	return rc;
}

/* no answer: not for ever, the fixed pace instead, and marks again once the client answers */
static BOOL test_no_answer(void)
{
	BOOL rc = FALSE;
	SHADOW_MARK_ANSWER answer = WINPR_C_ARRAY_INIT;
	rdpShadowClient* client = test_new();
	CHECK(client);
	rdpAutoDetect* autodetect = client->context.autodetect;

	CHECK(test_autodetect_mark_state(client, &answer) == SHADOW_MARK_READY);
	CHECK(test_autodetect_mark(client, 1000));
	const UINT16 lost = g_sequence;
	CHECK(test_autodetect_mark_state(client, &answer) == SHADOW_MARK_READY);
	CHECK(test_autodetect_mark(client, 1000));
	test_now += SHADOW_AUTODETECT_RTT_GIVEUP_MS - 1;
	CHECK(test_autodetect_poll(client));
	CHECK(test_autodetect_mark_state(client, &answer) == SHADOW_MARK_WAIT);
	CHECK(test_autodetect_timeout(client) == 1); /* the thread wakes up for it */
	test_now += 1;
	CHECK(test_autodetect_mark_state(client, &answer) == SHADOW_MARK_NONE);

	/* the regular requests go on, unanswered: still the fixed pace, never a wait */
	for (size_t x = 0; x < 3000; x++, test_now += 10)
	{
		CHECK(test_autodetect_poll(client));
		CHECK(test_autodetect_mark_state(client, &answer) == SHADOW_MARK_NONE);
	}
	CHECK(g_requests >= 3);
	/* the lost one's answer, very late, is nobody's */
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, lost));
	CHECK(test_autodetect_mark_state(client, &answer) == SHADOW_MARK_NONE);
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, g_sequence));
	CHECK(test_autodetect_poll(client));
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, g_sequence));
	CHECK(test_autodetect_mark_state(client, &answer) == SHADOW_MARK_READY);

	/* the round trip without the marked data follows the link, both ways; the lowest stays */
	static const UINT32 took[] = { 600, 700, 900, 60, 55 };
	static const UINT64 latest[] = { 50, 600, 700, 60, 55 };
	for (size_t x = 0; x < ARRAYSIZE(took); x++)
	{
		const size_t before = g_requests;
		test_now += SHADOW_AUTODETECT_RTT_INTERVAL_MS;
		CHECK(test_autodetect_poll(client) && (g_requests == before + 1));
		test_now += took[x];
		CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, g_sequence));
		CHECK(test_autodetect_mark_state(client, &answer) == SHADOW_MARK_READY);
		if (x > 0)
			CHECK(answer.latestMs == latest[x]);
		CHECK(answer.baseMs <= 50);
	}

	/* a client that does not measure at all */
	CHECK(freerdp_settings_set_bool(client->context.settings, FreeRDP_NetworkAutoDetect, FALSE));
	CHECK(test_autodetect_mark_state(client, &answer) == SHADOW_MARK_NONE);
	rc = TRUE;
fail:
	test_free(client);
	return rc;
}

/* the questions behind a held key: a few on the way, one place for the one with a number, and none
 * of them is a sample */
static BOOL test_questions(void)
{
	BOOL rc = FALSE;
	BOOL sent = FALSE;
	UINT16 way[SHADOW_AUTODETECT_QUESTIONS + 1] = WINPR_C_ARRAY_INIT;
	rdpShadowClient* client = test_new();
	CHECK(client);
	rdpAutoDetect* autodetect = client->context.autodetect;
	g_answered = 0;
	CHECK(test_autodetect_can_ask(client));
	CHECK(test_autodetect_base_rtt_ms(client) == 50);

	for (size_t x = 0; x < SHADOW_AUTODETECT_QUESTIONS - 1; x++)
	{
		CHECK(test_autodetect_ask(client, 0, &sent) && sent);
		way[x] = g_sequence;
	}
	CHECK(test_autodetect_ask(client, 0, &sent) && !sent);
	CHECK(test_autodetect_ask(client, 7, &sent) && sent);
	way[SHADOW_AUTODETECT_QUESTIONS - 1] = g_sequence;
	CHECK(test_autodetect_ask(client, 8, &sent) && !sent);
	CHECK(g_requests == SHADOW_AUTODETECT_QUESTIONS);

	/* 900 ms: a sample would be seen in the average */
	test_now += 900;
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, way[0]));
	CHECK(g_answered == 0);
	CHECK(test_autodetect_ask(client, 0, &sent) && !sent); /* the last place stays free */
	CHECK(test_autodetect_ask(client, 9, &sent) && sent);
	way[SHADOW_AUTODETECT_QUESTIONS] = g_sequence;
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP,
	                                     way[SHADOW_AUTODETECT_QUESTIONS - 1]));
	CHECK(g_answered == 7);
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP,
	                                     way[SHADOW_AUTODETECT_QUESTIONS]));
	CHECK(g_answered == 9);
	CHECK(g_results == 0);
	CHECK(test_autodetect_base_rtt_ms(client) == 50);

	/* the regular request still measures, with a question behind it */
	test_now += SHADOW_AUTODETECT_RTT_INTERVAL_MS;
	CHECK(test_autodetect_poll(client));
	const UINT16 regular = g_sequence;
	CHECK(test_autodetect_ask(client, 0, &sent) && sent && (g_sequence != regular));
	test_now += 50;
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, regular));
	CHECK((g_results == 1) && (g_base == 50) && (g_average == 50));

	/* lost ones don't keep their places for ever, and the asker hears of the one with a number */
	CHECK(test_autodetect_ask(client, 0, &sent) && sent);
	CHECK(test_autodetect_ask(client, 0, &sent) && sent);
	CHECK(test_autodetect_ask(client, 0, &sent) && !sent);
	CHECK(test_autodetect_ask(client, 10, &sent) && sent);
	CHECK(g_unanswered == 0);
	test_now += SHADOW_AUTODETECT_RTT_GIVEUP_MS;
	CHECK(test_autodetect_ask(client, 0, &sent) && sent);
	CHECK(g_unanswered == 10);

	/* a client that does not measure is not asked */
	CHECK(freerdp_settings_set_bool(client->context.settings, FreeRDP_NetworkAutoDetect, FALSE));
	CHECK(!test_autodetect_can_ask(client));
	CHECK(test_autodetect_ask(client, 0, &sent) && !sent);
	rc = TRUE;
fail:
	test_free(client);
	return rc;
}

/* the connect-time measurement's time */
static BOOL test_connect_limit(BOOL rttAnswered)
{
	BOOL rc = FALSE;
	rdpShadowClient* client = test_connecting();
	CHECK(client);
	rdpAutoDetect* autodetect = client->context.autodetect;
	g_requests = 0;

	test_now = 1000;
	CHECK(test_autodetect_timeout(client) == INFINITE); /* it did not begin yet */
	CHECK(autodetect->OnConnectTimeAutoDetectBegin(autodetect) == FREERDP_AUTODETECT_STATE_REQUEST);
	CHECK(test_autodetect_timeout(client) == SHADOW_AUTODETECT_CONNECT_MS);
	if (rttAnswered)
	{
		test_now += 50;
		CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, g_sequence));
		CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
		      FREERDP_AUTODETECT_STATE_REQUEST);
	}
	test_now = 1000 + SHADOW_AUTODETECT_CONNECT_MS - 1;
	CHECK(test_autodetect_timeout(client) == 1); /* the thread wakes up for it */
	CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
	      FREERDP_AUTODETECT_STATE_REQUEST);
	test_now += 1;
	CHECK(test_autodetect_timeout(client) == 0);
	CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
	      FREERDP_AUTODETECT_STATE_COMPLETE);
	/* not known, or what the link has at most: 32768 bytes in 4950 ms */
	CHECK(test_autodetect_bandwidth(client) == (rttAnswered ? 52 : 0));
	CHECK(test_autodetect_timeout(client) > 0); /* no spinning */

	/* the answer comes after all */
	CHECK(autodetect->BandwidthMeasureResults(
	    autodetect, RDP_TRANSPORT_TCP, 0, RDP_BW_RESULTS_RESPONSE_TYPE_CONNECTTIME, 100, 32768));
	CHECK(test_autodetect_bandwidth(client) == 2621);
	rc = TRUE;
fail:
	test_free(client);
	return rc;
}

/* an automatic reconnect: the line now counts, not the one the client remembers.
 * how: 0 the client only answers with its old values, 1 it measures too, 2 it only measures, 3 as
 * 0, and the answer comes after the time is over */
static BOOL test_reconnect(UINT32 tookMs, int how, UINT32 expected)
{
	BOOL rc = FALSE;
	const ARC_CS_PRIVATE_PACKET cookie = { .cbLen = 28, .version = 1 };
	rdpShadowClient* client = test_connecting();
	CHECK(client);
	rdpAutoDetect* autodetect = client->context.autodetect;
	CHECK(freerdp_settings_set_pointer_len(client->context.settings,
	                                       FreeRDP_ClientAutoReconnectCookie, &cookie, 1));
	g_results = 0;
	g_base = g_average = 0;

	test_now = 1000;
	CHECK(autodetect->OnConnectTimeAutoDetectBegin(autodetect) == FREERDP_AUTODETECT_STATE_REQUEST);
	test_now += 50;
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, g_sequence));
	const size_t before = g_requests;
	CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
	      FREERDP_AUTODETECT_STATE_REQUEST);
	CHECK(g_requests == before + 1); /* behind the burst */
	const UINT64 start = test_now;
	if (how != 2)
	{
		test_now += 50;
		CHECK(autodetect->NetworkCharacteristicsSync(autodetect, RDP_TRANSPORT_TCP, 0, 100000, 5));
		CHECK(test_autodetect_bandwidth(client) == 0);
		CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
		      FREERDP_AUTODETECT_STATE_REQUEST);
	}
	test_now = MAX(test_now, start + 50 + tookMs);
	if ((how == 1) || (how == 2))
	{
		CHECK(autodetect->BandwidthMeasureResults(autodetect, RDP_TRANSPORT_TCP, 0,
		                                          RDP_BW_RESULTS_RESPONSE_TYPE_CONNECTTIME, tookMs,
		                                          32768));
		CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
		      FREERDP_AUTODETECT_STATE_REQUEST);
	}
	if (how == 3)
	{
		test_now = 1000 + SHADOW_AUTODETECT_CONNECT_MS;
		CHECK(test_autodetect_timeout(client) == 0);
		CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
		      FREERDP_AUTODETECT_STATE_COMPLETE);
		CHECK(test_autodetect_bandwidth(client) == 52); /* not the old line's */
		test_now = start + 50 + tookMs;
	}
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, g_sequence));
	CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
	      FREERDP_AUTODETECT_STATE_COMPLETE);
	printf("reconnect, %d: %" PRIu32 " kbit/s\n", how, test_autodetect_bandwidth(client));
	CHECK(test_autodetect_bandwidth(client) == expected);
	if (how == 3)
	{
		/* the time was over: the first result comes with the next regular request's answer */
		CHECK(g_results == 0);
		const size_t requests = g_requests;
		test_now += SHADOW_AUTODETECT_RTT_INTERVAL_MS;
		CHECK(test_autodetect_poll(client) && (g_requests == requests + 1));
		test_now += 50;
		CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, g_sequence));
	}
	CHECK(g_results == 1);
	/* the request behind the burst is no round trip */
	CHECK((g_base == 50) && (g_average == 50));
	rc = TRUE;
fail:
	test_free(client);
	return rc;
}

/* the picture's start rate: a burst's time at the connection is round trips too */
static BOOL test_start_rate(UINT32 rttMs, UINT32 tookMs, UINT32 measured, UINT32 expected)
{
	BOOL rc = FALSE;
	rdpShadowClient* client = test_connecting();
	CHECK(client);
	client->encoder = calloc(1, sizeof(rdpShadowEncoder));
	CHECK(client->encoder);
	rdpAutoDetect* autodetect = client->context.autodetect;

	test_now = 1000;
	CHECK(autodetect->OnConnectTimeAutoDetectBegin(autodetect) == FREERDP_AUTODETECT_STATE_REQUEST);
	test_now += rttMs;
	CHECK(autodetect->RTTMeasureResponse(autodetect, RDP_TRANSPORT_TCP, g_sequence));
	CHECK(autodetect->OnConnectTimeAutoDetectProgress(autodetect) ==
	      FREERDP_AUTODETECT_STATE_REQUEST);
	CHECK(autodetect->BandwidthMeasureResults(
	    autodetect, RDP_TRANSPORT_TCP, 0, RDP_BW_RESULTS_RESPONSE_TYPE_CONNECTTIME, tookMs, 32800));
	const UINT64 start = shadow_gfx_bytes_rate(&client->encoder->bytes) * 8 / 1000;
	printf("%" PRIu32 " ms away, the burst took %" PRIu32 " ms: %" PRIu32
	       " kbit/s, the picture starts with %" PRIu64 "\n",
	       rttMs, tookMs, test_autodetect_bandwidth(client), start);
	CHECK(test_autodetect_bandwidth(client) == measured);
	CHECK(start == expected);
	CHECK(client->encoder->quality.startRate == 125ull * expected);
	/* a line that is slower after all is read as slow: down to half of what was measured */
	shadow_quality_held(&client->encoder->quality, 1000000000ull);
	shadow_quality_paced_rate(&client->encoder->quality, 1, 1000000000ull);
	CHECK(shadow_quality_capacity(&client->encoder->quality, 1000000000ull) ==
	      125ull * measured / 2);
	rc = TRUE;
fail:
	if (client)
		free(client->encoder);
	test_free(client);
	return rc;
}

int TestShadowAutodetect(int argc, char* argv[])
{
	(void)argc;
	(void)argv;

	size_t without = 0;
	size_t with = 0;
	if (!test_session(FALSE, &without) || !test_session(TRUE, &with))
		return -1;
	/* a regular request waits for a mark's answer, 250 ms of 2 s at most */
	if (with < without * 8 / 10)
		return -2;
	if (!test_no_answer())
		return -3;
	if (!test_questions())
		return -7;
	if (!test_connect_limit(FALSE) || !test_connect_limit(TRUE))
		return -5;
	/* a fast line 222 ms away; 190 kbit/s, a little high; a LAN */
	if (!test_start_rate(222, 655, 400, 1203) || !test_start_rate(180, 1381, 190, 257) ||
	    !test_start_rate(1, 3, 87466, 262400))
		return -8;
	/* 40 kbit/s: longer than the server waits */
	if (!test_reconnect(6550, 3, 40))
		return -6;
	for (int how = 0; how < 3; how++)
	{
		/* 500 kbit/s, and a fast line */
		if (!test_reconnect(524, how, 500) || !test_reconnect(1, how, 262144))
			return -4;
	}
	return 0;
}
