/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * How much of a large channel item (a clipboard picture) goes out at a time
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

#include "../shadow_large.h"

/* A link, two bursts of half the window on the way, as
 * shadow_client_send_large() does it. Times in us. The result: how long total bytes take (the last
 * answer), at most 60 s; worst: the longest wait a byte of something else finds in front of it. */
typedef struct
{
	UINT64 rate; /* bytes per second */
	UINT64 baseMs;
	UINT64 total;
} TestLink;

static UINT64 test_link(const char* name, const TestLink* link, UINT64* worstMs, UINT64* sent)
{
	struct
	{
		UINT64 sentUs;
		UINT64 answerUs;
		UINT32 bytes;
		UINT32 onWay;
	} way[2] = WINPR_C_ARRAY_INIT;
	size_t count = 0;
	size_t answers = 0;
	UINT64 now = 0;
	UINT64 linkFree = 0;
	UINT32 window = shadow_large_next(0, 0, 0, 0);
	*worstMs = 0;
	*sent = 0;

	while (now < 60000000ull)
	{
		while ((count < 2) && (*sent < link->total))
		{
			const UINT64 left = link->total - *sent;
			const UINT32 bytes = (UINT32)(((window / 2) < left) ? (window / 2) : left);
			linkFree = ((linkFree > now) ? linkFree : now) + 1000000ull * bytes / link->rate;
			/* the first ones find the link's rate */
			if ((answers > 6) && ((linkFree - now) / 1000 > *worstMs))
				*worstMs = (linkFree - now) / 1000;
			way[count].sentUs = now;
			way[count].answerUs = linkFree + 1000 * link->baseMs;
			way[count].bytes = bytes;
			way[count].onWay = bytes + ((count > 0) ? way[0].bytes : 0);
			count++;
			*sent += bytes;
		}
		if (count == 0)
			break;
		now = way[0].answerUs;
		window = shadow_large_next(way[0].onWay, (now - way[0].sentUs) / 1000, link->baseMs, 0);
		answers++;
		way[0] = way[1];
		count--;
	}
	printf("%s: %llu KB in %llu ms, something else waits %llu ms at most\n", name,
	       (unsigned long long)(*sent / 1000), (unsigned long long)(now / 1000),
	       (unsigned long long)*worstMs);
	return now / 1000;
}

int TestShadowLarge(int argc, char* argv[])
{
	UINT64 worst = 0;
	UINT64 sent = 0;
	(void)argc;
	(void)argv;

	if (shadow_large_next(0, 0, 0, 0) != SHADOW_LARGE_FIRST)
		return -1;
	/* an outage: the next window is the smallest, never none */
	if (shadow_large_next(SHADOW_LARGE_FIRST, 60000, 100, 0) != SHADOW_LARGE_MIN)
		return -2;
	if (shadow_large_next(SHADOW_LARGE_MAX, 1, 1, 0) != SHADOW_LARGE_MAX)
		return -3;

	/* a link the pictures fill (they alone take 500 ms more): a share of it, not nothing */
	if (1000ull * shadow_large_next(SHADOW_LARGE_MIN, 600, 100, 0) / 600 < 12500)
		return -8;

	/* A browser that decodes a moving picture in software: it takes 2.5 Mbit/s of it, and its
	 * answers 600 ms, give or take 150, whatever is sent here. A picture of 750 x 570 got 13 KB/s,
	 * more than 2 minutes. */
	for (size_t x = 0; x < 2; x++)
	{
		const UINT64 rate = (x == 0) ? 312500 : 60000; /* and a link of 500 kbit/s, really full */
		const UINT64 total = (x == 0) ? 1710040 : 900048;
		UINT32 window = shadow_large_next(0, 0, 0, rate);
		UINT64 got = 0;
		UINT64 ms = 0;
		UINT64 most = 0;
		for (size_t turn = 0; (got < total) && (ms < 600000); turn++)
		{
			const UINT64 others = 450 + 37ull * turn % 300;
			const UINT64 took = others + ((x == 0) ? 0 : 1000ull * window / rate);
			got += window;
			ms += took;
			if (window > most)
				most = window;
			window = shadow_large_next(window, took, 500, rate);
		}
		printf("a busy link, %llu KB/s: %llu KB in %llu ms, at most %llu KB on the way\n",
		       (unsigned long long)(rate / 1000), (unsigned long long)(got / 1000),
		       (unsigned long long)ms, (unsigned long long)(most / 1000));
		/* the full link: 200 ms of each 800 are these bytes', 15 KB/s */
		if (ms > ((x == 0) ? 8000u : 65000u))
			return -9;
		if (1000ull * most / rate > SHADOW_LARGE_BUSY_MS)
			return -10;
	}
	/* the same browser on a fast link: its slow answers are no reason, 2 MB in a few seconds */
	{
		const UINT64 link = shadow_large_link_rate(12500000, 1100, 500);
		UINT32 window = shadow_large_next(0, 0, 0, link);
		UINT64 got = 0;
		UINT64 ms = 0;
		for (size_t turn = 0; (got < 1710040) && (ms < 60000); turn++)
		{
			const UINT64 took = 700 + 137ull * turn % 400;
			got += window;
			ms += took;
			window = shadow_large_next(window, took, 600, link);
		}
		printf("a slow client on a fast link: %llu KB in %llu ms\n",
		       (unsigned long long)(got / 1000), (unsigned long long)ms);
		if (ms > 5000)
			return -14;
	}
	/* a link that was 8 Mbit/s and is 500 kbit/s now, the pictures get nothing more: the bytes on
	 * the way are down to a second's after a few answers */
	{
		UINT64 link = 1000000;
		UINT32 window = shadow_large_next(0, 0, 0, link);
		size_t turns = 0;
		for (; turns < 20; turns++)
		{
			const UINT64 took = 500 + 1000ull * window / 60000;
			if ((turns > 1) && (took <= 500 + SHADOW_LARGE_BUSY_MS))
				break;
			link = shadow_large_link_rate(link, took, 500);
			window = shadow_large_next(window, took, 500, (link > 60000) ? link : 60000);
		}
		printf("a link that became slow: %llu answers\n", (unsigned long long)turns);
		if (turns > 6)
			return -15;
	}
	/* limits: a rate that is far too high, a very low one, never more than the double */
	if (shadow_large_next(SHADOW_LARGE_MAX, 1, 1, UINT64_MAX) != SHADOW_LARGE_BUSY_MAX)
		return -11;
	if (shadow_large_next(SHADOW_LARGE_MIN, 5000, 2, 1000) != SHADOW_LARGE_MIN)
		return -12;
	if (shadow_large_next(8 * SHADOW_LARGE_FIRST, 1, 1, 312500) != 16 * SHADOW_LARGE_FIRST)
		return -13;

	/* a slow link: nearly all of it when nothing else is sent, and the rest waits 1/4 s */
	const TestLink slow = { 62500, 100, UINT64_MAX };
	(void)test_link("500 kbit/s, 100 ms", &slow, &worst, &sent);
	if ((worst > 300) || (sent < 62500ull * 60 * 8 / 10))
		return -4;
	const TestLink slower = { 12500, 300, UINT64_MAX };
	(void)test_link("100 kbit/s, 300 ms", &slower, &worst, &sent);
	if ((worst > 700) || (sent < 12500ull * 60 * 7 / 10))
		return -5;

	/* a fast link is found in a few round trips: 17 MB need 1.4 s at 100 Mbit/s */
	const TestLink fast = { 12500000, 50, 17210440 };
	if (test_link("100 Mbit/s, 50 ms", &fast, &worst, &sent) > 1700)
		return -6;
	const TestLink lan = { 125000000, 1, 17210440 };
	if (test_link("1 Gbit/s, 1 ms", &lan, &worst, &sent) > 170)
		return -7;
	return 0;
}
