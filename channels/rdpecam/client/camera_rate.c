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
#define LATE_MS 150u
#define EARLY_MS 50u
/* what was sent before a change has to arrive before the next one */
#define LESS_EVERY_MS 1000u
#define MORE_EVERY_MS 3000u
/* the shortest way is forgotten after one to two periods: the phone changes networks */
#define PERIOD_MS 15000u

void cam_rate_start(CAM_RATE* rate, UINT32 cap, UINT64 now)
{
	WINPR_ASSERT(rate);

	const CAM_RATE start = { .cap = cap,
		                     .bitrate = cap,
		                     .least = { UINT64_MAX, UINT64_MAX },
		                     .period = now,
		                     .changed = now };
	*rate = start;
}

void cam_rate_sent(CAM_RATE* rate, UINT64 now)
{
	WINPR_ASSERT(rate);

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
	const UINT64 least = (rate->least[0] < rate->least[1]) ? rate->least[0] : rate->least[1];
	rate->late = (3 * rate->late + (took - least)) / 4;

	if ((rate->late > LATE_MS) && (now - rate->changed >= LESS_EVERY_MS))
	{
		const UINT32 least_rate = (rate->cap < RATE_LEAST) ? rate->cap : RATE_LEAST;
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
