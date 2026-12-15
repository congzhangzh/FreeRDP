/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM client: the camera's bit rate over simulated links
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

#include "../camera_rate.h"

#define CHECK(x)                                                         \
	do                                                                   \
	{                                                                    \
		if (!(x))                                                        \
		{                                                                \
			(void)fprintf(stderr, "line %d failed: %s\n", __LINE__, #x); \
			return -1;                                                   \
		}                                                                \
	} while (0)

#define CAP 2700000u
#define FPS 30u

typedef struct
{
	UINT64 bps;     /* of the link */
	UINT64 way;     /* ms, both directions together */
	UINT64 other;   /* bit/s of the desktop, which shares the link */
	size_t credits; /* pictures the server asks for ahead */
} LINK;

/* Runs the camera for some seconds over a link that sends what it gets in order; returns the mean
 * bit rate of the last third, and the longest time a picture waited then. */
static UINT32 run(CAM_RATE* rate, UINT64* clock, const LINK* link, UINT32 seconds, UINT64* waited)
{
	UINT64 arrivals[64] = WINPR_C_ARRAY_INIT; /* of the requests, in order */
	size_t head = 0;
	size_t tail = 0;
	size_t asked = link->credits;
	UINT64 busy = *clock * 1000; /* us: until when the link sends */
	UINT64 next = *clock;
	UINT64 sum = 0;
	UINT64 count = 0;
	const UINT64 start = *clock;
	const UINT64 end = start + 1000ull * seconds;
	*waited = 0;

	for (UINT64 now = start; now < end; now++)
	{
		/* the desktop's share of this ms */
		const UINT64 desktop = link->other * 1000 / link->bps;
		busy = ((busy > now * 1000) ? busy : now * 1000) + desktop;

		while ((head != tail) && (arrivals[head] <= now))
		{
			head = (head + 1) % 64;
			cam_rate_requested(rate, now);
			asked++;
		}
		if (now < next)
			continue;
		next += 1000 / FPS;
		if (asked == 0)
			continue;
		asked--;
		const UINT64 bits = rate->bitrate / FPS;
		const UINT64 queue = busy - now * 1000;
		busy += bits * 1000000 / link->bps;
		cam_rate_sent(rate, now);
		arrivals[tail] = busy / 1000 + link->way;
		tail = (tail + 1) % 64;
		if (now >= end - (end - start) / 3)
		{
			sum += rate->bitrate;
			count++;
			if (queue / 1000 > *waited)
				*waited = queue / 1000;
		}
	}
	*clock = end;
	return count ? (UINT32)(sum / count) : 0;
}

int TestRdpecamRate(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	const LINK links[] = {
		{ 50000000, 20, 0, 1 },      /* a good one */
		{ 50000000, 250, 0, 1 },     /* far away: one picture per way, but nothing waits */
		{ 50000000, 250, 0, 8 },     /* the same, pictures asked ahead */
		{ 1500000, 60, 0, 8 },       /* slower than the camera's most */
		{ 3000000, 60, 2000000, 8 }, /* the desktop needs two thirds */
	};
	UINT32 rates[ARRAYSIZE(links)] = WINPR_C_ARRAY_INIT;
	UINT64 waited[ARRAYSIZE(links)] = WINPR_C_ARRAY_INIT;
	CAM_RATE rate = WINPR_C_ARRAY_INIT;
	UINT64 now = 1000;

	for (size_t x = 0; x < ARRAYSIZE(links); x++)
	{
		cam_rate_start(&rate, CAP, now);
		rates[x] = run(&rate, &now, &links[x], 60, &waited[x]);
		(void)printf("link %" PRIuz ": %" PRIu32 " bit/s, waited at most %" PRIu64 " ms\n", x,
		             rates[x], waited[x]);
	}
	CHECK(rates[0] == CAP);
	CHECK(rates[1] == CAP);
	CHECK(rates[2] == CAP);
	CHECK((rates[3] < 1500000) && (rates[3] > 500000));
	CHECK((rates[4] < 1000000) && (rates[4] > 200000));
	/* what the desktop and the sound wait for at most */
	CHECK((waited[3] < 400) && (waited[4] < 400));

	/* the link is good again: so is the picture */
	CHECK(run(&rate, &now, &links[0], 120, &waited[0]) > CAP / 10 * 9);

	/* from a near network to a far one: not taken for a slow one for ever */
	cam_rate_start(&rate, CAP, now);
	CHECK(run(&rate, &now, &links[0], 30, &waited[0]) == CAP);
	CHECK(run(&rate, &now, &links[1], 180, &waited[1]) > CAP / 10 * 9);

	/* never nothing, and no more pictures on their way than it can keep */
	const LINK hopeless = { 50000, 60, 0, 8 };
	cam_rate_start(&rate, CAP, now);
	CHECK(run(&rate, &now, &hopeless, 120, &waited[0]) >= 100000);
	for (UINT64 x = 0; x < 100; x++)
		cam_rate_sent(&rate, now + x);
	CHECK(rate.count == CAM_RATE_PENDING);
	return 0;
}
