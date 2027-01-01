/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: fuzzer of the frames of a WebSocket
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

#include <stdlib.h>
#include <string.h>

#include "../gw_frame.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

/* in pieces of "step" bytes, each in memory of its own size */
static size_t feed(gwFrames* f, const uint8_t* data, size_t size, size_t step, uint8_t* out)
{
	size_t got = 0;
	memset(f, 0, sizeof(*f));
	for (size_t at = 0; at < size; at += step)
	{
		const size_t len = step < size - at ? step : size - at;
		uint8_t* piece = malloc(len);
		if (!piece)
			abort();
		memcpy(piece, &data[at], len);
		const size_t kept = gw_frames_read(f, piece, len);
		if (kept > len)
			abort();
		memcpy(&out[got], piece, kept);
		got += kept;
		free(piece);
	}
	return got;
}

/* The first byte is the size of the pieces; the outcome must be the same as byte by byte. */
int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
	static gwFrames some;
	static gwFrames one;
	if (size < 2)
		return 0;
	uint8_t* out = malloc(2 * size);
	if (!out)
		return 0;
	const size_t a = feed(&some, &data[1], size - 1, 1 + (size_t)data[0], out);
	const size_t b = feed(&one, &data[1], size - 1, 1, &out[size]);
	if ((a != b) || (memcmp(out, &out[size], a) != 0) || (some.end != one.end) ||
	    (some.pinged != one.pinged) || (some.pingLen != one.pingLen) ||
	    (memcmp(some.ping, one.ping, some.pingLen) != 0) || (some.left != one.left) ||
	    (some.headLen != one.headLen) || ((some.end == 0) != (some.why == NULL)))
		abort();
	free(out);
	return 0;
}
