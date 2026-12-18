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

#include <freerdp/config.h>

#include "shadow_large.h"

UINT64 shadow_large_link_rate(UINT64 linkRate, UINT64 tookMs, UINT64 latestMs)
{
	return (tookMs > latestMs + SHADOW_LARGE_BUSY_MS) ? linkRate / 2 : linkRate;
}

UINT32 shadow_large_next(UINT32 onWay, UINT64 tookMs, UINT64 baseMs, UINT64 busyRate)
{
	if (onWay == 0)
		return SHADOW_LARGE_FIRST;

	const UINT64 queuedMs = (tookMs > baseMs) ? tookMs - baseMs : 0;
	/* what the link carries in the time allowed, as these bytes showed; a short time says little
	 * about many more, so not more than 8 times */
	const UINT64 shortest = SHADOW_LARGE_QUEUE_MS / 8;
	UINT64 next =
	    1ull * onWay * SHADOW_LARGE_QUEUE_MS / ((queuedMs > shortest) ? queuedMs : shortest);

	if (busyRate > 0)
	{
		const UINT64 rate = (busyRate < SHADOW_LARGE_MAX) ? busyRate : SHADOW_LARGE_MAX;
		UINT64 least = rate * SHADOW_LARGE_QUEUE_MS / 1000u;
		if (least > SHADOW_LARGE_LEAST_MAX)
			least = SHADOW_LARGE_LEAST_MAX;
		const UINT64 most = rate * SHADOW_LARGE_BUSY_MS / 1000u;
		if (next > 2ull * onWay)
			next = 2ull * onWay;
		if (next > most)
			next = most;
		if (next > SHADOW_LARGE_BUSY_MAX)
			next = SHADOW_LARGE_BUSY_MAX;
		if (next < least)
			next = least;
	}
	if (next < SHADOW_LARGE_MIN)
		return SHADOW_LARGE_MIN;
	if (next > SHADOW_LARGE_MAX)
		return SHADOW_LARGE_MAX;
	return (UINT32)next;
}
