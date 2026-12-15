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

#define BEGIN 2700000u
#define FPS 30u

typedef struct
{
	UINT64 bps;     /* of the link */
	UINT64 way;     /* ms, both directions together */
	UINT64 other;   /* bit/s of the desktop and the sound, which share the link */
	size_t credits; /* pictures the server asks for ahead; 0: as our server does, see ahead() */
	UINT64 hard;    /* bits an encoder needs for a picture at least, whatever it is asked for */
} LINK;

typedef struct
{
	UINT64 bitrate;  /* that the camera took, mean */
	UINT64 pictures; /* in 10 seconds */
	UINT64 skipped;  /* that the server had asked for, all */
	UINT64 gap;      /* the longest time without a new picture, ms */
	UINT64 waited;   /* the longest time anything else waited behind what was sent, ms */
	UINT64 usual;    /* the same, not exceeded 95 % of the time */
} RESULT;

/* Our server asks ahead for what 3 round trips and 300 ms take, as the round trip gets longer for
 * more at once, and as it gets shorter for none for a while (shadow_camera_pacing_outstanding) */
static size_t ahead(const LINK* link, UINT64 rtt)
{
	if (link->credits > 0)
		return link->credits;
	const size_t pictures = (size_t)((FPS * (3 * rtt + 300) + 999) / 1000) + 1;
	return (pictures < 32) ? pictures : 32;
}

/* Runs the camera for some seconds over a link that sends what it gets in order. The result leaves
 * out the first seconds, if told so. */
static RESULT run(CAM_RATE* rate, UINT64* clock, const LINK* link, UINT32 seconds, UINT32 skip)
{
	static UINT64 waits[4096];
	UINT64 arrivals[64] = WINPR_C_ARRAY_INIT; /* of the requests, in order */
	size_t head = 0;
	size_t tail = 0;
	UINT64 rtt = link->way;
	size_t target = ahead(link, rtt);
	size_t asked = target;
	size_t outstanding = target; /* as the server counts */
	UINT64 busy = *clock * 1000; /* us: until when the link sends */
	UINT64 next = *clock;
	UINT64 bits = 0;
	UINT64 encoded = 0;
	UINT64 measured = 0;
	RESULT result = WINPR_C_ARRAY_INIT;
	const UINT64 start = *clock;
	const UINT64 from = start + 1000ull * skip;
	const UINT64 end = start + 1000ull * seconds;
	UINT64 last = from;

	for (size_t x = 0; x < ARRAYSIZE(waits); x++)
		waits[x] = 0;

	for (UINT64 now = start; now < end; now++)
	{
		const UINT64 wait = (busy > now * 1000) ? busy / 1000 - now : 0;
		if (now >= from)
		{
			waits[(wait < ARRAYSIZE(waits)) ? wait : ARRAYSIZE(waits) - 1]++;
			measured++;
			if (wait > result.waited)
				result.waited = wait;
			if (now - last > result.gap)
				result.gap = now - last;
		}
		/* the others' share of this ms */
		busy = ((busy > now * 1000) ? busy : now * 1000) + link->other * 1000 / link->bps;

		while ((head != tail) && (arrivals[head] <= now))
		{
			head = (head + 1) % 64;
			for (outstanding--; outstanding < target; outstanding++)
			{
				cam_rate_requested(rate, now);
				asked++;
			}
		}
		if ((now - start) % 2000 == 1999)
		{
			rtt = (7 * rtt + link->way + wait) / 8;
			target = ahead(link, rtt);
		}
		if (now < next)
			continue;
		next += 1000 / FPS;
		if (asked == 0)
			continue;
		if (!cam_rate_ready(rate, now))
		{
			if (now >= from)
				result.skipped++;
			continue;
		}
		asked--;
		UINT64 size = rate->bitrate / FPS;
		if (size < link->hard)
			size = link->hard;
		if (encoded++ % 30 == 0)
			size *= 4; /* a keyframe */
		busy += size * 1000000 / link->bps;
		cam_rate_sent(rate, size / 8, now);
		arrivals[tail] = busy / 1000 + link->way;
		tail = (tail + 1) % 64;
		if (now >= from)
		{
			bits += size;
			result.pictures++;
			last = now;
		}
	}
	/* what is on its way still arrives */
	for (; head != tail; head = (head + 1) % 64)
		cam_rate_requested(rate, arrivals[head]);
	*clock = end + 20000;
	result.bitrate = bits / (seconds - skip);
	result.pictures = result.pictures * 10 / (seconds - skip);
	for (UINT64 seen = 0; seen * 100 < measured * 95; result.usual++)
		seen += waits[result.usual];
	return result;
}

static RESULT show(const char* name, const LINK* link, UINT32 seconds, UINT32 skip)
{
	static UINT64 clock = 1000;
	CAM_RATE rate = WINPR_C_ARRAY_INIT;
	cam_rate_start(&rate, BEGIN, clock);
	const RESULT r = run(&rate, &clock, link, seconds, skip);
	(void)printf("%-25s %7" PRIu64 " bit/s, %3" PRIu64 " pictures in 10 s, %4" PRIu64
	             " skipped, gap %4" PRIu64 " ms; others wait %4" PRIu64
	             " ms at most, 95 %%: %3" PRIu64 " ms\n",
	             name, r.bitrate, r.pictures, r.skipped, r.gap, r.waited, r.usual);
	return r;
}

int TestRdpecamRate(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	/* what Apple's encoder made of a hard 640x480 picture when asked for 400 kbit/s */
	const UINT64 hard = 940000 / FPS;
	const LINK good = { 50000000, 20, 0, 1, 0 };
	const LINK far = { 50000000, 250, 0, 8, 0 };
	const LINK slow = { 1500000, 60, 0, 8, 0 };
	const LINK shared = { 3000000, 60, 2000000, 8, 0 };
	const LINK phone = { 1100000, 60, 500000, 1, hard };
	const LINK ahead = { 1100000, 60, 500000, 8, hard };
	const LINK harder = { 1100000, 60, 500000, 8, 3 * hard };

	const LINK ours = { 1100000, 60, 500000, 0, hard };
	const LINK oursHard = { 1100000, 60, 500000, 0, 3 * hard };
	const LINK oursSlow = { 1500000, 60, 0, 0, 0 };
	const LINK oursGood = { 50000000, 20, 0, 0, 0 };
	const LINK hopeless = { 50000, 60, 0, 8, hard };

	/* nothing is late: every picture, and the rate climbs */
	RESULT r = show("good", &good, 60, 40);
	CHECK((r.bitrate > BEGIN * 3 / 2) && (r.pictures > 280) && (r.skipped == 0));
	r = show("far", &far, 60, 40);
	CHECK((r.bitrate > BEGIN * 3 / 2) && (r.pictures > 280) && (r.skipped == 0));

	r = show("good, start", &good, 10, 0);
	CHECK(r.skipped == 0);

	/* an encoder that keeps to the bit rate: less, but nearly every picture */
	r = show("slow", &slow, 60, 20);
	CHECK((r.bitrate < 1500000) && (r.bitrate > 500000) && (r.pictures > 250));
	CHECK(r.usual < 150);
	r = show("shared", &shared, 60, 20);
	CHECK((r.bitrate < 1000000) && (r.bitrate > 200000) && (r.pictures > 250));
	CHECK(r.usual < 150);

	/* one that does not: fewer pictures. All of them would take more than the link has left. */
	r = show("phone, start", &phone, 10, 0);
	CHECK((r.waited < 500) && (r.usual < 300));
	r = show("phone", &phone, 300, 10);
	CHECK((r.bitrate < 600000) && (r.pictures > 30) && (r.gap < 1100));
	CHECK((r.waited < 500) && (r.usual < 200));
	r = show("phone, asked ahead, start", &ahead, 10, 0);
	CHECK((r.waited < 500) && (r.usual < 300));
	r = show("phone, asked ahead", &ahead, 300, 10);
	CHECK((r.bitrate < 600000) && (r.pictures > 100) && (r.gap < 1100));
	CHECK((r.waited < 500) && (r.usual < 200));
	r = show("phone, harder", &harder, 300, 10);
	CHECK((r.bitrate < 600000) && (r.pictures > 20) && (r.gap < 1100));
	CHECK((r.waited < 500) && (r.usual < 200));

	/* a server that asks for more and for less ahead while the camera runs */
	r = show("our server, start", &ours, 10, 0);
	CHECK((r.waited < 500) && (r.usual < 350));
	r = show("our server", &ours, 300, 10);
	CHECK((r.bitrate < 600000) && (r.pictures > 50) && (r.gap < 1100));
	CHECK((r.waited < 500) && (r.usual < 200));
	r = show("our server, harder", &oursHard, 300, 10);
	CHECK((r.bitrate < 600000) && (r.pictures > 20) && (r.gap < 1100));
	CHECK((r.waited < 500) && (r.usual < 200));
	r = show("our server, slow", &oursSlow, 300, 10);
	CHECK((r.bitrate > 500000) && (r.pictures > 150) && (r.usual < 150));
	r = show("our server, good", &oursGood, 60, 20);
	CHECK((r.bitrate > BEGIN * 3 / 2) && (r.pictures > 280) && (r.skipped == 0));

	/* never nothing: a picture now and then */
	r = show("hopeless", &hopeless, 120, 20);
	CHECK(r.pictures > 0);

	/* the link gets good again, and a far one is not taken for a slow one for ever */
	CAM_RATE rate = WINPR_C_ARRAY_INIT;
	UINT64 now = 1000;
	cam_rate_start(&rate, BEGIN, now);
	(void)run(&rate, &now, &ahead, 60, 10);
	CHECK(rate.bitrate < BEGIN);
	(void)run(&rate, &now, &good, 120, 10);
	CHECK(rate.bitrate > BEGIN);
	(void)run(&rate, &now, &far, 180, 10);
	CHECK(rate.bitrate > BEGIN);

	/* a server that takes pictures without asking for the next: no slide show for ever */
	for (size_t x = 0; x < 3; x++)
		cam_rate_sent(&rate, 1000, now);
	const RESULT after = run(&rate, &now, &good, 60, 30);
	CHECK(after.pictures > 250);

	/* no more pictures on their way than it can keep */
	for (UINT64 x = 0; x < 100; x++)
		cam_rate_sent(&rate, 1000, now + x);
	CHECK(rate.count == CAM_RATE_PENDING);
	return 0;
}
