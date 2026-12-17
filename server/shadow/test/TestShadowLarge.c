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
	UINT32 window = shadow_large_next(0, 0, 0);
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
		window = shadow_large_next(way[0].onWay, (now - way[0].sentUs) / 1000, link->baseMs);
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

	if (shadow_large_next(0, 0, 0) != SHADOW_LARGE_FIRST)
		return -1;
	/* an outage: the next window is the smallest, never none */
	if (shadow_large_next(SHADOW_LARGE_FIRST, 60000, 100) != SHADOW_LARGE_MIN)
		return -2;
	if (shadow_large_next(SHADOW_LARGE_MAX, 1, 1) != SHADOW_LARGE_MAX)
		return -3;

	/* a link the pictures fill (they alone take 500 ms more): a share of it, not nothing */
	if (1000ull * shadow_large_next(SHADOW_LARGE_MIN, 600, 100) / 600 < 12500)
		return -8;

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
