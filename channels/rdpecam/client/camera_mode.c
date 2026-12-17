/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM Implementation, a camera's mode closest to the one a stream has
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

#include "camera_mode.h"

typedef struct
{
	BOOL size;   /* the same size */
	BOOL shape;  /* the same width to height */
	BOOL covers; /* nothing has to be enlarged */
	UINT64 area; /* how many pixels more or less */
	double rate; /* how many pictures a second more or less */
} MODE_DISTANCE;

static double mode_rate(const CAM_MEDIA_TYPE_DESCRIPTION* mode)
{
	return mode->FrameRateDenominator
	           ? ((double)mode->FrameRateNumerator / mode->FrameRateDenominator)
	           : 0.0;
}

static MODE_DISTANCE mode_distance(const CAM_MEDIA_TYPE_DESCRIPTION* mode,
                                   const CAM_MEDIA_TYPE_DESCRIPTION* wanted)
{
	const UINT64 have = 1ull * mode->Width * mode->Height;
	const UINT64 want = 1ull * wanted->Width * wanted->Height;
	const double rate = mode_rate(mode) - mode_rate(wanted);
	const MODE_DISTANCE distance = {
		.size = (mode->Width == wanted->Width) && (mode->Height == wanted->Height),
		.shape = (1ull * mode->Width * wanted->Height) == (1ull * wanted->Width * mode->Height),
		.covers = (mode->Width >= wanted->Width) && (mode->Height >= wanted->Height),
		.area = (have > want) ? (have - want) : (want - have),
		.rate = (rate < 0.0) ? -rate : rate
	};
	return distance;
}

static BOOL mode_closer(const MODE_DISTANCE* a, const MODE_DISTANCE* b)
{
	if (a->size != b->size)
		return a->size;
	if (a->shape != b->shape)
		return a->shape;
	if (a->covers != b->covers)
		return a->covers;
	if (a->area != b->area)
		return a->area < b->area;
	return a->rate < b->rate;
}

size_t cam_mode_nearest(const CAM_MEDIA_TYPE_DESCRIPTION* modes, size_t count,
                        const CAM_MEDIA_TYPE_DESCRIPTION* wanted)
{
	WINPR_ASSERT(modes || (count == 0));
	WINPR_ASSERT(wanted);

	size_t best = count;
	MODE_DISTANCE least = WINPR_C_ARRAY_INIT;
	for (size_t x = 0; x < count; x++)
	{
		const MODE_DISTANCE distance = mode_distance(&modes[x], wanted);
		if ((best == count) || mode_closer(&distance, &least))
		{
			best = x;
			least = distance;
		}
	}
	return best;
}
