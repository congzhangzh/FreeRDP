/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

#include <freerdp/config.h>

#include <winpr/assert.h>
#include <winpr/sysinfo.h>

#include <freerdp/freerdp.h>
#include <freerdp/autodetect.h>
#include <freerdp/log.h>

#include "shadow.h"
#include "shadow_autodetect.h"
#include "shadow_client.h"
#include "shadow_encoder.h"
#include "shadow_input.h"

#define TAG SERVER_TAG("shadow.autodetect")

/* an RTT Measure Request (6 bytes) and a Network Characteristics Result (18 bytes) this often */
#define SHADOW_AUTODETECT_RTT_INTERVAL_MS 2000
/* an unanswered RTT Measure Request is given up after this long */
#define SHADOW_AUTODETECT_RTT_GIVEUP_MS 10000
/* the connect-time burst: this many Bandwidth Measure Payload messages and the Stop with one
 * more payload of this size, 32 KiB in all, before the licensing */
#define SHADOW_AUTODETECT_BW_PAYLOADS 3
#define SHADOW_AUTODETECT_BW_PAYLOAD_SIZE 8192

/* The connect-time measurement takes this long at most: a link of 64 kbit/s has the burst through
 * in time. */
#define SHADOW_AUTODETECT_CONNECT_MS 5000

typedef enum
{
	SHADOW_AUTODETECT_PHASE_NONE,
	SHADOW_AUTODETECT_PHASE_CONNECT_RTT,
	SHADOW_AUTODETECT_PHASE_CONNECT_BW,
	SHADOW_AUTODETECT_PHASE_CONTINUOUS
} SHADOW_AUTODETECT_PHASE;

/* this many on the way: with one, the link has nothing to do until the answer is back */
#define SHADOW_AUTODETECT_MARKS 2

typedef struct
{
	UINT16 sequenceNumber;
	UINT64 sentMs;
	UINT32 bytes; /* the burst before it */
	UINT32 onWay; /* with what was not answered before that */
} ShadowMark;

typedef struct
{
	UINT16 sequenceNumber;
	UINT32 number; /* the asker's, 0: nobody waits for the answer */
	UINT64 sentMs;
} ShadowQuestion;

typedef struct
{
	rdpShadowClient* client;
	SHADOW_AUTODETECT_PHASE phase;
	UINT16 sequenceNumber;

	BOOL rttPending;
	UINT16 rttSequenceNumber;
	UINT64 rttSentNs;
	UINT64 rttSentMs;
	UINT64 nextRttMs;

	/* the marks behind bursts of data (shadow_large.h): never a sample for the values above, and
	 * never on the way together with one of the requests above */
	ShadowMark marks[SHADOW_AUTODETECT_MARKS]; /* in the order sent, the answers come in it too */
	size_t markCount;
	SHADOW_MARK_ANSWER answer; /* the last one's */
	BOOL noAnswers; /* one got none in SHADOW_AUTODETECT_RTT_GIVEUP_MS, and none came since */

	/* shadow_client_autodetect_ask(): beside all the others, in the order sent */
	ShadowQuestion questions[SHADOW_AUTODETECT_QUESTIONS];
	size_t questionCount;

	UINT64 rttSamples;
	UINT64 baseRttUs;
	UINT64 averageRttUs;
	UINT64 latestRttUs[2]; /* the last one first */

	BOOL bandwidthDone;
	UINT32 bandwidthKbps;
	BOOL bandwidthGuess; /* the time was over: any answer is better */
	UINT64 connectMs;    /* the connect-time measurement began */
	UINT64 burstMs;      /* its burst was sent */

	/* an automatic reconnect: the request behind the connect-time burst */
	BOOL behindPending;
	UINT16 behindSequenceNumber;
	UINT64 behindSentNs;
} ShadowAutoDetect;

static ShadowAutoDetect* shadow_autodetect_get(rdpAutoDetect* autodetect)
{
	WINPR_ASSERT(autodetect);
	return (ShadowAutoDetect*)autodetect->custom;
}

static BOOL shadow_autodetect_enabled(const ShadowAutoDetect* ad)
{
	WINPR_ASSERT(ad);
	WINPR_ASSERT(ad->client);
	return freerdp_settings_get_bool(ad->client->context.settings, FreeRDP_NetworkAutoDetect);
}

/* the Result carries milliseconds: anything measured is at least 1 ms, so that a fast link
 * does not read as not measured */
static UINT32 shadow_autodetect_us_to_ms(UINT64 us)
{
	const UINT64 ms = (us + 999) / 1000;
	return (UINT32)MIN(MAX(ms, 1), UINT32_MAX);
}

static BOOL shadow_autodetect_send_rtt(ShadowAutoDetect* ad, rdpAutoDetect* autodetect)
{
	WINPR_ASSERT(ad);
	WINPR_ASSERT(autodetect);

	if (!autodetect->RTTMeasureRequest)
		return FALSE;

	ad->rttSequenceNumber = ad->sequenceNumber++;
	ad->rttPending = TRUE;
	ad->rttSentMs = GetTickCount64();
	ad->rttSentNs = winpr_GetTickCount64NS();
	return autodetect->RTTMeasureRequest(autodetect, RDP_TRANSPORT_TCP, ad->rttSequenceNumber);
}

static BOOL shadow_autodetect_send_bandwidth_burst(ShadowAutoDetect* ad, rdpAutoDetect* autodetect)
{
	WINPR_ASSERT(ad);
	WINPR_ASSERT(autodetect);

	if (!autodetect->BandwidthMeasureStart || !autodetect->BandwidthMeasurePayload ||
	    !autodetect->BandwidthMeasureStop)
		return FALSE;

	ad->burstMs = GetTickCount64();
	const UINT64 sentNs = winpr_GetTickCount64NS();
	const UINT16 sequenceNumber = ad->sequenceNumber++;
	if (!autodetect->BandwidthMeasureStart(autodetect, RDP_TRANSPORT_TCP, sequenceNumber))
		return FALSE;
	for (size_t x = 0; x < SHADOW_AUTODETECT_BW_PAYLOADS; x++)
	{
		if (!autodetect->BandwidthMeasurePayload(autodetect, RDP_TRANSPORT_TCP, sequenceNumber,
		                                         SHADOW_AUTODETECT_BW_PAYLOAD_SIZE))
			return FALSE;
	}
	if (!autodetect->BandwidthMeasureStop(autodetect, RDP_TRANSPORT_TCP, sequenceNumber,
	                                      SHADOW_AUTODETECT_BW_PAYLOAD_SIZE))
		return FALSE;

	/* An automatic reconnect may answer the Start with the values of the connection before
	 * (shadow_autodetect_netchar_sync), and need not measure ([MS-RDPBCGR] 2.2.14.2.3). It often
	 * is a new network: a request right behind the burst is answered once the burst is there,
	 * by any client. */
	if (!shadow_client_came_back(ad->client))
		return TRUE;
	if (!autodetect->RTTMeasureRequest)
		return FALSE;
	ad->behindSequenceNumber = ad->sequenceNumber++;
	ad->behindPending = TRUE;
	ad->behindSentNs = sentNs;
	return autodetect->RTTMeasureRequest(autodetect, RDP_TRANSPORT_TCP, ad->behindSequenceNumber);
}

/* The burst's time on the line: a new connection may send 10 packets or so, and the rest of the
 * burst waits up to two round trips for the window to open. 32800 bytes took 655 ms where one takes
 * 222 ms and the line carries 9 Mbit/s. A third of the time at least is the line's. */
static UINT64 shadow_autodetect_wire_ms(const ShadowAutoDetect* ad, UINT64 tookMs)
{
	const UINT64 waitMs = 2 * ad->baseRttUs / 1000;
	return MAX((tookMs > waitMs) ? tookMs - waitMs : 0, tookMs / 3);
}

/* wireMs: the part of tookMs the line itself took, for the start rates of the picture; the measure
 * the client is told stays bytes over tookMs */
static void shadow_autodetect_set_bandwidth(ShadowAutoDetect* ad, UINT32 bytes, UINT64 tookMs,
                                            UINT64 wireMs)
{
	WINPR_ASSERT(ad);

	/* bits per millisecond are kbit/s; a burst that came in less than a millisecond is counted
	 * as 1 ms, so the bandwidth is then at least the value shown (262 Mbit/s for 32 KiB) */
	const UINT64 kbps = (8ull * bytes) / MAX(tookMs, 1);
	ad->bandwidthKbps = (UINT32)MIN(MAX(kbps, 1), UINT32_MAX);
	const UINT32 startKbps = (UINT32)MIN(MAX((8ull * bytes) / MAX(wireMs, 1), 1), UINT32_MAX);
	ad->bandwidthDone = TRUE;
	ad->bandwidthGuess = FALSE;
	if (ad->client->encoder)
	{
		shadow_gfx_bytes_start_rate(&ad->client->encoder->bytes, startKbps);
		shadow_quality_start_rate(&ad->client->encoder->quality, 1000ull * startKbps / 8u);
		shadow_quality_measured_rate(&ad->client->encoder->quality,
		                             1000ull * ad->bandwidthKbps / 8u);
	}
	WLog_INFO(TAG,
	          "bandwidth %" PRIu32 " kbit/s (%" PRIu32 " bytes in %" PRIu64
	          " ms), the picture starts with %" PRIu32 " kbit/s",
	          ad->bandwidthKbps, bytes, tookMs, startKbps);
}

static BOOL shadow_autodetect_send_result(ShadowAutoDetect* ad, rdpAutoDetect* autodetect)
{
	WINPR_ASSERT(ad);
	WINPR_ASSERT(autodetect);

	if (!autodetect->NetworkCharacteristicsResult || (ad->rttSamples == 0))
		return TRUE;

	rdpNetworkCharacteristicsResult result = { .type = RDP_NETCHAR_RESULT_TYPE_BASE_RTT_AVG_RTT,
		                                       .baseRTT = shadow_autodetect_us_to_ms(ad->baseRttUs),
		                                       .averageRTT =
		                                           shadow_autodetect_us_to_ms(ad->averageRttUs),
		                                       .bandwidth = 0 };
	if (ad->bandwidthKbps > 0)
	{
		result.type = RDP_NETCHAR_RESULT_TYPE_BASE_RTT_BW_AVG_RTT;
		result.bandwidth = ad->bandwidthKbps;
	}

	WLog_DBG(TAG,
	         "Network Characteristics Result: base RTT %" PRIu32 " ms, average RTT %" PRIu32
	         " ms, bandwidth %" PRIu32 " kbit/s",
	         result.baseRTT, result.averageRTT, result.bandwidth);
	return autodetect->NetworkCharacteristicsResult(autodetect, RDP_TRANSPORT_TCP,
	                                                ad->sequenceNumber++, &result);
}

static BOOL shadow_autodetect_rtt_response(rdpAutoDetect* autodetect,
                                           WINPR_ATTR_UNUSED RDP_TRANSPORT_TYPE transport,
                                           UINT16 sequenceNumber)
{
	ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	if (!ad)
		return TRUE;
	for (size_t x = 0; x < ad->markCount; x++)
	{
		if (sequenceNumber != ad->marks[x].sequenceNumber)
			continue;
		ad->noAnswers = FALSE;
		ad->answer.bytes = ad->marks[x].onWay;
		ad->answer.tookMs = GetTickCount64() - ad->marks[x].sentMs;
		/* what was sent before it arrived too */
		ad->markCount -= x + 1;
		memmove(ad->marks, &ad->marks[x + 1], ad->markCount * sizeof(ad->marks[0]));
		return TRUE;
	}
	for (size_t x = 0; x < ad->questionCount; x++)
	{
		if (sequenceNumber != ad->questions[x].sequenceNumber)
			continue;
		const UINT32 number = ad->questions[x].number;
		ad->noAnswers = FALSE;
		ad->questionCount -= x + 1;
		memmove(ad->questions, &ad->questions[x + 1], ad->questionCount * sizeof(ad->questions[0]));
		if (number != 0)
			shadow_input_answer(ad->client, number);
		return TRUE;
	}
	if (ad->behindPending && (sequenceNumber == ad->behindSequenceNumber))
	{
		ad->behindPending = FALSE;
		if (ad->bandwidthDone && !ad->bandwidthGuess)
			return TRUE; /* the client measured the burst itself */
		/* the burst's time on the link: beyond the network's round trip */
		const UINT64 took = (winpr_GetTickCount64NS() - ad->behindSentNs) / 1000;
		const UINT64 burstMs = (took - MIN(took, ad->baseRttUs)) / 1000;
		shadow_autodetect_set_bandwidth(
		    ad, (SHADOW_AUTODETECT_BW_PAYLOADS + 1) * SHADOW_AUTODETECT_BW_PAYLOAD_SIZE, burstMs,
		    shadow_autodetect_wire_ms(ad, burstMs));
		return TRUE;
	}
	if (!ad->rttPending || (sequenceNumber != ad->rttSequenceNumber))
		return TRUE;

	ad->rttPending = FALSE;
	ad->noAnswers = FALSE;
	const UINT64 now = winpr_GetTickCount64NS();
	const UINT64 sample = (now > ad->rttSentNs) ? (now - ad->rttSentNs) / 1000 : 0;

	/* the lowest one seen, and a running average as TCP's smoothed RTT (RFC 6298, 1/8) */
	if ((ad->rttSamples == 0) || (sample < ad->baseRttUs))
	{
		ad->baseRttUs = sample;
		/* the lowest: a probe behind a queue of picture reads long, the first ones do not */
		if (ad->client->encoder)
			shadow_quality_base_rtt(&ad->client->encoder->quality, 1000ull * sample);
	}
	if (ad->rttSamples == 0)
		ad->averageRttUs = sample;
	else
		ad->averageRttUs = (ad->averageRttUs * 7 + sample) / 8;
	ad->latestRttUs[1] = (ad->rttSamples == 0) ? sample : ad->latestRttUs[0];
	ad->latestRttUs[0] = sample;
	ad->rttSamples++;

	WLog_DBG(TAG, "RTT %" PRIu64 " us (base %" PRIu64 " us, average %" PRIu64 " us)", sample,
	         ad->baseRttUs, ad->averageRttUs);

	/* at connect time the progress callback sends the next step */
	if (ad->phase == SHADOW_AUTODETECT_PHASE_CONTINUOUS)
		return shadow_autodetect_send_result(ad, autodetect);
	return TRUE;
}

static BOOL shadow_autodetect_bandwidth_results(rdpAutoDetect* autodetect,
                                                WINPR_ATTR_UNUSED RDP_TRANSPORT_TYPE transport,
                                                WINPR_ATTR_UNUSED UINT16 sequenceNumber,
                                                UINT16 responseType, UINT32 timeDelta,
                                                UINT32 byteCount)
{
	ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	if (!ad || (responseType != RDP_BW_RESULTS_RESPONSE_TYPE_CONNECTTIME))
		return TRUE;

	shadow_autodetect_set_bandwidth(ad, byteCount, timeDelta,
	                                shadow_autodetect_wire_ms(ad, timeDelta));
	return TRUE;
}

/* An automatic reconnect may answer the burst with the values of the connection before. They are
 * not used: the network may be another one now, and the request behind the burst measures it. */
static BOOL shadow_autodetect_netchar_sync(rdpAutoDetect* autodetect,
                                           WINPR_ATTR_UNUSED RDP_TRANSPORT_TYPE transport,
                                           WINPR_ATTR_UNUSED UINT16 sequenceNumber,
                                           UINT32 bandwidth, UINT32 rtt)
{
	ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	if (!ad)
		return TRUE;

	WLog_INFO(TAG,
	          "bandwidth %" PRIu32 " kbit/s, RTT %" PRIu32
	          " ms before the reconnect (from the client): measured again",
	          bandwidth, rtt);
	/* without a request behind the burst: not known, as with a client that does not measure */
	if (!ad->behindPending)
		ad->bandwidthDone = TRUE;
	return TRUE;
}

static FREERDP_AUTODETECT_STATE shadow_autodetect_connect_time_begin(rdpAutoDetect* autodetect)
{
	ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	WINPR_ASSERT(ad);

	ad->phase = SHADOW_AUTODETECT_PHASE_CONNECT_RTT;
	ad->connectMs = GetTickCount64();
	if (!shadow_autodetect_send_rtt(ad, autodetect))
		return FREERDP_AUTODETECT_STATE_FAIL;
	return FREERDP_AUTODETECT_STATE_REQUEST;
}

/* the measurement's time is over: an answer still counts when it comes later */
static FREERDP_AUTODETECT_STATE shadow_autodetect_connect_time_give_up(ShadowAutoDetect* ad,
                                                                       UINT64 now)
{
	WINPR_ASSERT(ad);
	WLog_INFO(TAG, "the connect-time measurement took %d ms: going on without it",
	          SHADOW_AUTODETECT_CONNECT_MS);
	/* the burst is not through, so the link has this at most: a careful start */
	if ((ad->phase == SHADOW_AUTODETECT_PHASE_CONNECT_BW) && !ad->bandwidthDone)
	{
		shadow_autodetect_set_bandwidth(
		    ad, (SHADOW_AUTODETECT_BW_PAYLOADS + 1) * SHADOW_AUTODETECT_BW_PAYLOAD_SIZE,
		    now - ad->burstMs, now - ad->burstMs);
		ad->bandwidthGuess = TRUE;
	}
	ad->phase = SHADOW_AUTODETECT_PHASE_CONTINUOUS;
	ad->nextRttMs = now + SHADOW_AUTODETECT_RTT_INTERVAL_MS;
	return FREERDP_AUTODETECT_STATE_COMPLETE;
}

/* also called without a PDU from the client: after shadow_client_autodetect_timeout() */
static FREERDP_AUTODETECT_STATE shadow_autodetect_connect_time_progress(rdpAutoDetect* autodetect)
{
	ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	WINPR_ASSERT(ad);

	if (autodetect->state == FREERDP_AUTODETECT_STATE_FAIL)
		return FREERDP_AUTODETECT_STATE_FAIL;

	const UINT64 now = GetTickCount64();
	const BOOL late = now - ad->connectMs >= SHADOW_AUTODETECT_CONNECT_MS;

	switch (ad->phase)
	{
		case SHADOW_AUTODETECT_PHASE_CONNECT_RTT:
			if (late)
				return shadow_autodetect_connect_time_give_up(ad, now);
			if (ad->rttPending)
				return FREERDP_AUTODETECT_STATE_REQUEST;
			ad->phase = SHADOW_AUTODETECT_PHASE_CONNECT_BW;
			if (!shadow_autodetect_send_bandwidth_burst(ad, autodetect))
				return FREERDP_AUTODETECT_STATE_FAIL;
			return FREERDP_AUTODETECT_STATE_REQUEST;

		case SHADOW_AUTODETECT_PHASE_CONNECT_BW:
			if (!ad->bandwidthDone || ad->behindPending)
				return late ? shadow_autodetect_connect_time_give_up(ad, now)
				            : FREERDP_AUTODETECT_STATE_REQUEST;
			if (!shadow_autodetect_send_result(ad, autodetect))
				return FREERDP_AUTODETECT_STATE_FAIL;
			ad->phase = SHADOW_AUTODETECT_PHASE_CONTINUOUS;
			ad->nextRttMs = GetTickCount64() + SHADOW_AUTODETECT_RTT_INTERVAL_MS;
			return FREERDP_AUTODETECT_STATE_COMPLETE;

		default:
			return FREERDP_AUTODETECT_STATE_COMPLETE;
	}
}

BOOL shadow_client_autodetect_init(rdpShadowClient* client)
{
	WINPR_ASSERT(client);

	rdpAutoDetect* autodetect = client->context.autodetect;
	WINPR_ASSERT(autodetect);
	WINPR_ASSERT(!autodetect->custom);

	ShadowAutoDetect* ad = calloc(1, sizeof(ShadowAutoDetect));
	if (!ad)
		return FALSE;
	ad->client = client;
	autodetect->custom = ad;

	autodetect->RTTMeasureResponse = shadow_autodetect_rtt_response;
	autodetect->BandwidthMeasureResults = shadow_autodetect_bandwidth_results;
	autodetect->NetworkCharacteristicsSync = shadow_autodetect_netchar_sync;
	autodetect->OnConnectTimeAutoDetectBegin = shadow_autodetect_connect_time_begin;
	autodetect->OnConnectTimeAutoDetectProgress = shadow_autodetect_connect_time_progress;
	return TRUE;
}

void shadow_client_autodetect_uninit(rdpShadowClient* client)
{
	if (!client)
		return;

	rdpAutoDetect* autodetect = client->context.autodetect;
	if (!autodetect)
		return;

	ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	if (!ad)
		return;
	if (ad->rttSamples > 0)
		WLog_DBG(TAG, "%" PRIu64 " RTT measurements", ad->rttSamples);
	autodetect->custom = nullptr;
	free(ad);
}

#if defined(WITH_SHADOW_CAMERA)
UINT32 shadow_client_autodetect_rtt_ms(rdpShadowClient* client)
{
	WINPR_ASSERT(client);

	rdpAutoDetect* autodetect = client->context.autodetect;
	if (!autodetect)
		return 0;
	const ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	if (!ad || (ad->rttSamples == 0))
		return 0;
	/* written on the client's thread: another one reads an aligned 64-bit value, at worst one
	 * measurement old */
	return shadow_autodetect_us_to_ms(ad->averageRttUs);
}

#endif

/* a mark without an answer for SHADOW_AUTODETECT_RTT_GIVEUP_MS: no more of them until the client
 * answers one of shadow_client_autodetect_poll()'s requests */
static void shadow_autodetect_check_mark(ShadowAutoDetect* ad, UINT64 now)
{
	WINPR_ASSERT(ad);
	if ((ad->markCount == 0) || (now - ad->marks[0].sentMs < SHADOW_AUTODETECT_RTT_GIVEUP_MS))
		return;
	WLog_INFO(TAG, "no answer to an RTT Measure Request: large data goes at a fixed pace");
	ad->markCount = 0;
	ad->noAnswers = TRUE;
}

SHADOW_MARK_STATE shadow_client_autodetect_mark_state(rdpShadowClient* client,
                                                      SHADOW_MARK_ANSWER* answer)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(answer);

	ShadowAutoDetect* ad =
	    client->context.autodetect ? shadow_autodetect_get(client->context.autodetect) : nullptr;
	if (!ad || (ad->phase != SHADOW_AUTODETECT_PHASE_CONTINUOUS) || !shadow_autodetect_enabled(ad))
		return SHADOW_MARK_NONE;

	const UINT64 now = GetTickCount64();
	shadow_autodetect_check_mark(ad, now);
	if (ad->noAnswers)
		return SHADOW_MARK_NONE;
	/* shadow_client_autodetect_poll()'s request goes first when it is due, so that it measures the
	 * link and not a burst */
	if ((ad->markCount >= ARRAYSIZE(ad->marks)) || ad->rttPending || (now >= ad->nextRttMs))
		return SHADOW_MARK_WAIT;
	*answer = ad->answer;
	answer->baseMs = ad->baseRttUs / 1000;
	answer->latestMs = MAX(MIN(ad->latestRttUs[0], ad->latestRttUs[1]), ad->baseRttUs) / 1000;
	ad->answer.bytes = 0;
	return SHADOW_MARK_READY;
}

UINT32 shadow_client_autodetect_bandwidth(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	const ShadowAutoDetect* ad =
	    client->context.autodetect ? shadow_autodetect_get(client->context.autodetect) : nullptr;
	return ad ? ad->bandwidthKbps : 0;
}

BOOL shadow_client_autodetect_mark(rdpShadowClient* client, UINT32 bytes)
{
	WINPR_ASSERT(client);
	rdpAutoDetect* autodetect = client->context.autodetect;
	WINPR_ASSERT(autodetect);
	ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	WINPR_ASSERT(ad);

	if (!autodetect->RTTMeasureRequest || (ad->markCount >= ARRAYSIZE(ad->marks)))
		return FALSE;
	ShadowMark* mark = &ad->marks[ad->markCount++];
	mark->sequenceNumber = ad->sequenceNumber++;
	mark->sentMs = GetTickCount64();
	mark->bytes = mark->onWay = bytes;
	for (size_t x = 0; x + 1 < ad->markCount; x++)
		mark->onWay += ad->marks[x].bytes;
	return autodetect->RTTMeasureRequest(autodetect, RDP_TRANSPORT_TCP, mark->sequenceNumber);
}

WINPR_ATTR_NODISCARD
static ShadowAutoDetect* shadow_autodetect_that_answers(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpAutoDetect* autodetect = client->context.autodetect;
	ShadowAutoDetect* ad = autodetect ? shadow_autodetect_get(autodetect) : nullptr;
	if (!ad || (ad->phase != SHADOW_AUTODETECT_PHASE_CONTINUOUS) ||
	    !shadow_autodetect_enabled(ad) || !autodetect->RTTMeasureRequest)
		return nullptr;
	/* the ones of the connect time, or later: it did answer once */
	return ((ad->rttSamples > 0) && !ad->noAnswers) ? ad : nullptr;
}

BOOL shadow_client_autodetect_can_ask(rdpShadowClient* client)
{
	return shadow_autodetect_that_answers(client) != nullptr;
}

BOOL shadow_client_autodetect_ask(rdpShadowClient* client, UINT32 number, BOOL* sent)
{
	WINPR_ASSERT(sent);
	*sent = FALSE;

	ShadowAutoDetect* ad = shadow_autodetect_that_answers(client);
	/* not while a resize reactivates the session, as shadow_client_autodetect_poll() */
	if (!ad || (freerdp_get_state(&client->context) != CONNECTION_STATE_ACTIVE))
		return TRUE;

	const UINT64 now = GetTickCount64();
	while ((ad->questionCount > 0) &&
	       (now - ad->questions[0].sentMs >= SHADOW_AUTODETECT_RTT_GIVEUP_MS))
	{
		const UINT32 lost = ad->questions[0].number;
		ad->questionCount--;
		memmove(ad->questions, &ad->questions[1], ad->questionCount * sizeof(ad->questions[0]));
		if (lost != 0)
			shadow_input_no_answer(client, lost);
	}
	const size_t places = (number != 0) ? ARRAYSIZE(ad->questions) : ARRAYSIZE(ad->questions) - 1;
	if (ad->questionCount >= places)
		return TRUE;

	ShadowQuestion* question = &ad->questions[ad->questionCount++];
	question->sequenceNumber = ad->sequenceNumber++;
	question->number = number;
	question->sentMs = now;
	*sent = TRUE;
	rdpAutoDetect* autodetect = client->context.autodetect;
	return autodetect->RTTMeasureRequest(autodetect, RDP_TRANSPORT_TCP, question->sequenceNumber);
}

UINT32 shadow_client_autodetect_base_rtt_ms(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	const ShadowAutoDetect* ad =
	    client->context.autodetect ? shadow_autodetect_get(client->context.autodetect) : nullptr;
	return (ad && (ad->rttSamples > 0)) ? shadow_autodetect_us_to_ms(ad->baseRttUs) : 0;
}

DWORD shadow_client_autodetect_timeout(rdpShadowClient* client)
{
	WINPR_ASSERT(client);

	rdpAutoDetect* autodetect = client->context.autodetect;
	if (!autodetect)
		return INFINITE;

	ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	if (!ad || (ad->phase == SHADOW_AUTODETECT_PHASE_NONE) || !shadow_autodetect_enabled(ad))
		return INFINITE;

	const UINT64 now = GetTickCount64();
	if (ad->phase != SHADOW_AUTODETECT_PHASE_CONTINUOUS)
	{
		const UINT64 end = ad->connectMs + SHADOW_AUTODETECT_CONNECT_MS;
		return (now >= end) ? 0 : (DWORD)(end - now);
	}
	if (ad->markCount > 0)
	{
		/* its answer wakes the thread; shadow_client_autodetect_poll() waits for it too */
		const UINT64 end = ad->marks[0].sentMs + SHADOW_AUTODETECT_RTT_GIVEUP_MS;
		return (now >= end) ? 0 : (DWORD)(end - now);
	}
	if (now >= ad->nextRttMs)
		return 0;
	return (DWORD)MIN(ad->nextRttMs - now, SHADOW_AUTODETECT_RTT_GIVEUP_MS);
}

BOOL shadow_client_autodetect_poll(rdpShadowClient* client)
{
	WINPR_ASSERT(client);

	rdpAutoDetect* autodetect = client->context.autodetect;
	if (!autodetect)
		return TRUE;

	ShadowAutoDetect* ad = shadow_autodetect_get(autodetect);
	if (!ad || (ad->phase != SHADOW_AUTODETECT_PHASE_CONTINUOUS) || !shadow_autodetect_enabled(ad))
		return TRUE;

	const UINT64 now = GetTickCount64();
	shadow_autodetect_check_mark(ad, now);
	if ((ad->markCount > 0) || (now < ad->nextRttMs))
		return TRUE;

	/* not while a resize reactivates the session: try again an interval later, so that the
	 * timeout does not stay 0 and the client thread does not spin until it is active */
	if (freerdp_get_state(&client->context) != CONNECTION_STATE_ACTIVE)
	{
		ad->nextRttMs = now + SHADOW_AUTODETECT_RTT_INTERVAL_MS;
		return TRUE;
	}

	if (ad->rttPending && (now - ad->rttSentMs < SHADOW_AUTODETECT_RTT_GIVEUP_MS))
	{
		ad->nextRttMs = ad->rttSentMs + SHADOW_AUTODETECT_RTT_GIVEUP_MS;
		return TRUE;
	}
	if (ad->rttPending)
		ad->noAnswers = TRUE;

	ad->nextRttMs = now + SHADOW_AUTODETECT_RTT_INTERVAL_MS;
	return shadow_autodetect_send_rtt(ad, autodetect);
}
