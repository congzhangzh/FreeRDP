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

#include <string.h>

#include <winpr/assert.h>
#include <winpr/wtypes.h>

#include "shadow_gfx_bytes.h"

#define SHADOW_GFX_BYTES_SPAN_NS 60000000000ull
#define SHADOW_GFX_BYTES_SAMPLE_NS 1000000000ull     /* a sample spans at least 1 s */
#define SHADOW_GFX_BYTES_IDLE_SAMPLE_NS 100000000ull /* or 100 ms when it ends idle */
#define SHADOW_GFX_BYTES_KEEP_NS 10000000000ull

void shadow_gfx_bytes_init(SHADOW_GFX_BYTES* b, UINT32 queueMs)
{
	WINPR_ASSERT(b);
	memset(b, 0, sizeof(*b));
	b->queueMs = queueMs;
}

void shadow_gfx_bytes_start_rate(SHADOW_GFX_BYTES* b, UINT32 kbps)
{
	WINPR_ASSERT(b);
	b->startRate = 1000ull * kbps / 8u;
}

void shadow_gfx_bytes_sent(SHADOW_GFX_BYTES* b, UINT32 frameId, UINT32 bytes, UINT64 tickNs)
{
	WINPR_ASSERT(b);
	if ((b->unacked == 0) || (b->ckptNs == 0))
	{
		b->ckptNs = tickNs;
		b->ckptBytes = 0;
	}
	SHADOW_GFX_BYTES_SLOT* slot = &b->ring[frameId % SHADOW_GFX_BYTES_RING];
	/* a frame still out in its slot was never acknowledged in 64 frames: its bytes are not
	 * in flight any more in a sense the next acknowledgement could tell */
	if (slot->out && (b->unacked >= slot->bytes))
		b->unacked -= slot->bytes;
	slot->frameId = frameId;
	slot->bytes = bytes;
	slot->out = TRUE;
	b->unacked += bytes;
	b->lastBytes = bytes;
}

static void bytes_sample(SHADOW_GFX_BYTES* b, UINT64 tickNs)
{
	if ((b->ckptNs == 0) || (tickNs <= b->ckptNs))
		return;
	const UINT64 span = tickNs - b->ckptNs;
	const BOOL idle = (b->unacked == 0);
	if ((span < SHADOW_GFX_BYTES_SAMPLE_NS) && !(idle && (span >= SHADOW_GFX_BYTES_IDLE_SAMPLE_NS)))
		return;
	b->sampleNs[b->sampleNext] = tickNs;
	b->sampleRate[b->sampleNext] = b->ckptBytes * 1000000000ull / span;
	b->sampleNext = (b->sampleNext + 1) % SHADOW_GFX_BYTES_SAMPLES;
	b->ckptNs = idle ? 0 : tickNs;
	b->ckptBytes = 0;
}

UINT32 shadow_gfx_bytes_frame(const SHADOW_GFX_BYTES* b, UINT32 frameId)
{
	WINPR_ASSERT(b);
	const SHADOW_GFX_BYTES_SLOT* slot = &b->ring[frameId % SHADOW_GFX_BYTES_RING];
	return (slot->out && (slot->frameId == frameId)) ? slot->bytes : 0;
}

void shadow_gfx_bytes_acked(SHADOW_GFX_BYTES* b, UINT32 frameId, UINT64 tickNs, UINT64 delayNs)
{
	WINPR_ASSERT(b);
	UINT64 delivered = 0;
	for (size_t x = 0; x < SHADOW_GFX_BYTES_RING; x++)
	{
		SHADOW_GFX_BYTES_SLOT* slot = &b->ring[x];
		/* frame ids wrap: "at or before" in serial number arithmetic */
		if (slot->out && ((INT32)(slot->frameId - frameId) <= 0))
		{
			slot->out = FALSE;
			delivered += slot->bytes;
		}
	}
	b->unacked = (b->unacked >= delivered) ? b->unacked - delivered : 0;
	b->everAcked = TRUE;

	b->ckptBytes += delivered;
	bytes_sample(b, tickNs);
	if ((b->unacked == 0) && (b->ckptNs != 0) && (b->ckptBytes == 0))
		b->ckptNs = 0; /* nothing out, nothing counted: idle until the next send */

	if (delayNs == 0)
		return;
	if ((b->spanStartNs == 0) || (tickNs - b->spanStartNs >= SHADOW_GFX_BYTES_SPAN_NS))
	{
		b->prevBaseNs = b->baseNs;
		b->baseNs = 0;
		b->spanStartNs = tickNs;
	}
	if ((b->baseNs == 0) || (delayNs < b->baseNs))
		b->baseNs = delayNs;

	UINT64 base = b->baseNs;
	if ((b->prevBaseNs != 0) && (b->prevBaseNs < base))
		base = b->prevBaseNs;
	const UINT64 extra = SHADOW_GFX_BYTES_QUEUE_EXTRA_MS * 1000000ull;
	const UINT64 queued = (base * 2 > base + extra) ? base * 2 : base + extra;
	/* or slower than the budget itself: with frames of seconds each even the lowest delay holds
	 * a queue, and a delay past the budget is what the budget is there to prevent; a LAN's or a
	 * WAN's acknowledgements (milliseconds to a few hundred) never reach it */
	if ((delayNs > queued) || (delayNs > 1000000ull * b->queueMs))
		b->pacedUntilNs = tickNs + SHADOW_GFX_BYTES_HOLD_MS * 1000000ull;
}

UINT64 shadow_gfx_bytes_rate(const SHADOW_GFX_BYTES* b)
{
	WINPR_ASSERT(b);
	UINT64 newest = 0;
	for (size_t x = 0; x < SHADOW_GFX_BYTES_SAMPLES; x++)
		newest = (b->sampleNs[x] > newest) ? b->sampleNs[x] : newest;
	UINT64 best = 0;
	for (size_t x = 0; x < SHADOW_GFX_BYTES_SAMPLES; x++)
	{
		if ((b->sampleNs[x] != 0) && (newest - b->sampleNs[x] <= SHADOW_GFX_BYTES_KEEP_NS) &&
		    (b->sampleRate[x] > best))
			best = b->sampleRate[x];
	}
	return (best != 0) ? best : b->startRate;
}

BOOL shadow_gfx_bytes_paced(const SHADOW_GFX_BYTES* b, UINT64 tickNs)
{
	WINPR_ASSERT(b);
	if (b->queueMs == 0)
		return FALSE;
	if (!b->everAcked)
		return b->unacked > 0;
	return (b->pacedUntilNs != 0) && (tickNs < b->pacedUntilNs);
}

UINT64 shadow_gfx_bytes_budget(const SHADOW_GFX_BYTES* b)
{
	WINPR_ASSERT(b);
	return shadow_gfx_bytes_rate(b) * b->queueMs / 1000u;
}

BOOL shadow_gfx_bytes_may_send(const SHADOW_GFX_BYTES* b, UINT64 tickNs)
{
	WINPR_ASSERT(b);
	if ((b->unacked == 0) || !shadow_gfx_bytes_paced(b, tickNs))
		return TRUE;
	const UINT64 budget = shadow_gfx_bytes_budget(b);
	if (budget == 0)
		return TRUE; /* nothing known about the link: the frames in flight hold it */
	return b->unacked + b->lastBytes <= budget;
}

UINT32 shadow_gfx_command_bytes(const RDPGFX_SURFACE_COMMAND* cmd)
{
	WINPR_ASSERT(cmd);
	if (!cmd->extra)
		return cmd->length;
	UINT64 bytes = 0;
	switch (cmd->codecId)
	{
		case RDPGFX_CODECID_AVC420:
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
		case RDPGFX_CODECID_AV1:
#endif
		{
			const RDPGFX_AVC420_BITMAP_STREAM* avc420 = cmd->extra;
			bytes = avc420->length;
		}
		break;
		case RDPGFX_CODECID_AVC444:
		case RDPGFX_CODECID_AVC444v2:
		{
			const RDPGFX_AVC444_BITMAP_STREAM* avc444 = cmd->extra;
			bytes = 1ull * avc444->bitstream[0].length + avc444->bitstream[1].length;
		}
		break;
#if defined(WITH_GFX_AZURE)
		case RDPGFX_CODECID_HEVC420:
		case RDPGFX_CODECID_HEVC444:
		{
			const RDPGFX_HEVC_BITMAP_STREAM* hevc = cmd->extra;
			bytes = hevc->length;
		}
		break;
#endif
		default:
			bytes = cmd->length;
			break;
	}
	return (UINT32)MIN(bytes, UINT32_MAX);
}
