/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM client: the bit rate of a camera on a slow link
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

#include <winpr/assert.h>
#include <winpr/wtypes.h>

#include "camera_rate.h"

/* a picture that small still shows who speaks */
#define RATE_LEAST 100000u
/* late by more than this: less; by less than that: more again, after a while */
#define LATE_MS 80u
#define EARLY_MS 30u
/* what was sent before a change has to arrive before the next one */
#define LESS_EVERY_MS 500u
#define MORE_EVERY_MS 3000u
/* the shortest way is forgotten after one to two periods: the phone changes networks */
#define PERIOD_MS 15000u
/* a camera that still runs shows a picture at least this often; after each one that had to go out
 * so, twice as long, up to 2 s: on a link that bad, they are what everything else waits for */
#define LONGEST_GAP_MS 500u
/* so many of those in a row: what they wait for may never be answered, measure again */
#define GAPS 5u
/* what an easy picture saved, a hard one may use */
#define SAVED_MS 100u

void cam_rate_start(CAM_RATE* rate, UINT32 begin, UINT64 now)
{
	WINPR_ASSERT(rate);

	const CAM_RATE start = { .begin = begin,
		                     .cap = 2 * begin,
		                     .bitrate = begin,
		                     .window = 1,
		                     .least = { UINT64_MAX, UINT64_MAX },
		                     .period = now,
		                     .changed = now,
		                     .last = now,
		                     .paid = now };
	*rate = start;
}

static UINT64 shortest_way(const CAM_RATE* rate)
{
	return (rate->least[0] < rate->least[1]) ? rate->least[0] : rate->least[1];
}

static UINT64 longest_gap(const CAM_RATE* rate)
{
	return 1ull * LONGEST_GAP_MS << ((rate->gaps < 2) ? rate->gaps : 2);
}

BOOL cam_rate_ready(const CAM_RATE* rate, UINT64 now)
{
	WINPR_ASSERT(rate);

	if (now - rate->last >= longest_gap(rate))
		return TRUE;

	/* an earlier picture is overdue: it waits somewhere, and the next one would too */
	if ((rate->count > 0) && ((rate->count >= rate->window) ||
	                          (now - rate->sent[rate->first] > shortest_way(rate) + LATE_MS)))
		return FALSE;

	return (rate->bitrate >= rate->begin) || (now >= rate->paid);
}

void cam_rate_sent(CAM_RATE* rate, size_t bytes, UINT64 now)
{
	WINPR_ASSERT(rate);

	rate->pause = (rate->count > 0) && (now - rate->last >= longest_gap(rate));
	rate->gaps = rate->pause ? rate->gaps + 1 : 0;
	if (rate->gaps >= GAPS)
	{
		rate->gaps = 0;
		rate->count = 0;
		rate->window = 1;
		rate->late = 0;
		rate->least[0] = UINT64_MAX;
		rate->least[1] = UINT64_MAX;
		rate->period = now;
	}

	const UINT64 from = (rate->paid + SAVED_MS > now) ? rate->paid : now - SAVED_MS;
	rate->takes = 8000ull * bytes / ((rate->bitrate > 0) ? rate->bitrate : 1);
	rate->paid = from + rate->takes;
	rate->last = now;

	if (rate->count == CAM_RATE_PENDING)
	{
		rate->first = (rate->first + 1) % CAM_RATE_PENDING;
		rate->count--;
	}
	rate->sent[(rate->first + rate->count) % CAM_RATE_PENDING] = now;
	rate->count++;
}

void cam_rate_requested(CAM_RATE* rate, UINT64 now)
{
	WINPR_ASSERT(rate);

	if (rate->count == 0)
		return; /* asked ahead: no picture is on its way */

	/* A server that asks ahead for less than before leaves out some requests: the count of the
	 * pictures on their way stays too high. After a pause, a request that comes when the last
	 * picture can have arrived is for that one, and none is on its way any more. */
	const UINT64 way = now - rate->last;
	if (rate->pause && (way >= shortest_way(rate)) &&
	    (way <= shortest_way(rate) + LATE_MS + rate->takes))
	{
		rate->first = (rate->first + rate->count - 1) % CAM_RATE_PENDING;
		rate->count = 1;
	}
	rate->pause = FALSE;

	const UINT64 sent = rate->sent[rate->first];
	rate->first = (rate->first + 1) % CAM_RATE_PENDING;
	rate->count--;
	const UINT64 took = (now > sent) ? now - sent : 0;

	if (now - rate->period >= PERIOD_MS)
	{
		rate->least[1] = rate->least[0];
		rate->least[0] = UINT64_MAX;
		rate->period = now;
	}
	if (took < rate->least[0])
		rate->least[0] = took;
	const UINT64 least = shortest_way(rate);
	if (took - least < EARLY_MS)
	{
		if (rate->window < CAM_RATE_PENDING)
			rate->window++;
	}
	else if ((took - least > LATE_MS) && (rate->window > 1))
		rate->window /= 2;
	rate->late = (3 * rate->late + (took - least)) / 4;

	if ((rate->late > LATE_MS) && (now - rate->changed >= LESS_EVERY_MS))
	{
		const UINT32 least_rate = (rate->begin < RATE_LEAST) ? rate->begin : RATE_LEAST;
		const UINT32 less = rate->bitrate / 10 * ((rate->late > 4 * LATE_MS) ? 5 : 7);
		rate->bitrate = (less > least_rate) ? less : least_rate;
		rate->changed = now;
	}
	else if ((rate->late < EARLY_MS) && (now - rate->changed >= MORE_EVERY_MS))
	{
		const UINT32 more = rate->bitrate + rate->bitrate / 8;
		rate->bitrate = (more < rate->cap) ? more : rate->cap;
		rate->changed = now;
	}
}
