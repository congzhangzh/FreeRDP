/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Quality within the form on a slow link: coarser pictures, sharpened when the link has room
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

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/assert.h>

#include "shadow_quality.h"

/* 1024 x 2^(-k/16), k = 0..15 */
static const UINT32 quality_scale_table[16] = { 1024, 981, 939, 899, 861, 825, 790, 756,
	                                            724,  693, 664, 636, 609, 583, 558, 535 };

UINT64 shadow_quality_scale(UINT64 bytes, INT32 offset)
{
	/* the table is for SHADOW_QUALITY_QP_PER_HALF 16 */
	if (offset >= 0)
	{
		const UINT32 halves = (UINT32)offset / 16u;
		if (halves >= 48)
			return 0;
		return (bytes * quality_scale_table[(UINT32)offset % 16u] / 1024u) >> halves;
	}
	/* finer: bytes x 2^(|offset| / 16) */
	const UINT32 up = (UINT32)(-offset);
	const UINT32 halves = up / 16u;
	const UINT32 k = up % 16u;
	UINT64 v =
	    (k == 0) ? bytes : (bytes * 1024u + quality_scale_table[k] - 1) / quality_scale_table[k];
	for (UINT32 i = 0; i < halves; i++)
	{
		if (v > UINT64_MAX / 2)
			return UINT64_MAX;
		v *= 2;
	}
	return v;
}

void shadow_quality_init(SHADOW_QUALITY* q, UINT32 frameMs)
{
	WINPR_ASSERT(q);
	memset(q, 0, sizeof(*q));
	q->frameMs = frameMs;
}

UINT32 shadow_quality_frame_ms_env(const char* value)
{
	if (!value || !*value)
		return SHADOW_QUALITY_FRAME_MS_DEFAULT;
	char* end = nullptr;
	errno = 0;
	const unsigned long v = strtoul(value, &end, 10);
	if ((errno != 0) || !end || (*end != '\0') || (v > 60000))
		return SHADOW_QUALITY_FRAME_MS_DEFAULT;
	return (UINT32)v;
}

void shadow_quality_start_rate(SHADOW_QUALITY* q, UINT64 bytesPerSecond)
{
	WINPR_ASSERT(q);
	q->startRate = bytesPerSecond;
	q->leastRate = bytesPerSecond / 2;
}

void shadow_quality_measured_rate(SHADOW_QUALITY* q, UINT64 bytesPerSecond)
{
	WINPR_ASSERT(q);
	q->leastRate = bytesPerSecond / 2;
}

static void quality_sample(SHADOW_QUALITY* q, UINT64 rate, UINT64 tickNs)
{
	q->sample[q->sampleNext] = rate;
	q->sampleNs[q->sampleNext] = tickNs;
	q->sampleNext = (q->sampleNext + 1) % SHADOW_QUALITY_CAP_SAMPLES;
}

void shadow_quality_base_rtt(SHADOW_QUALITY* q, UINT64 rttNs)
{
	WINPR_ASSERT(q);
	q->baseRttNs = rttNs;
}

void shadow_quality_acked(SHADOW_QUALITY* q, UINT32 bytes, UINT64 delayNs, UINT64 tickNs)
{
	WINPR_ASSERT(q);
	if ((bytes < SHADOW_QUALITY_CAP_MIN_BYTES) || (delayNs == 0))
		return;
	/* its time on the link: beyond the network's round trip, 1 ms at least */
	const UINT64 base = q->baseRttNs;
	const UINT64 wireNs = MAX((delayNs > base) ? (delayNs - base) : 0, 1000000ull);
	quality_sample(q, 1000000000ull * bytes / wireNs, tickNs);
}

void shadow_quality_paced_rate(SHADOW_QUALITY* q, UINT64 bytesPerSecond, UINT64 tickNs)
{
	WINPR_ASSERT(q);
	if (bytesPerSecond == 0)
		return;
	/* a line that fell: what it carried before is over */
	for (size_t i = 0; i < SHADOW_QUALITY_CAP_SAMPLES; i++)
	{
		if (q->sample[i] / 2 > bytesPerSecond)
			q->sampleNs[i] = 0;
	}
	quality_sample(q, bytesPerSecond, tickNs);
}

UINT64 shadow_quality_capacity(const SHADOW_QUALITY* q, UINT64 tickNs)
{
	WINPR_ASSERT(q);
	UINT64 best = 0;
	UINT64 newest = 0;
	UINT64 newestRate = 0;
	for (size_t i = 0; i < SHADOW_QUALITY_CAP_SAMPLES; i++)
	{
		if (q->sampleNs[i] == 0)
			continue;
		if (q->sampleNs[i] >= newest)
		{
			newest = q->sampleNs[i];
			newestRate = q->sample[i];
		}
		if (tickNs - q->sampleNs[i] <= SHADOW_QUALITY_CAP_KEEP_MS * 1000000ull)
			best = MAX(best, q->sample[i]);
	}
	/* Until the pacer has held a frame (lately), the link carried all it was given: the bandwidth
	 * measured at the connection counts. The samples are lower bounds, and on a fast link the
	 * client's decode makes them low (a large picture decoded in 200 ms "is" 10 Mbit/s). */
	const BOOL held =
	    (q->lastHeldNs != 0) && (tickNs - q->lastHeldNs <= SHADOW_QUALITY_CAP_KEEP_MS * 1000000ull);
	/* nothing recent: the newest there is, a slow link idle for a while is still slow, and a fast
	 * one after a while of typing still fast */
	UINT64 rate = (best > 0) ? best : newestRate;
	if (!held || (rate == 0))
		rate = MAX(rate, q->startRate);
	/* Never below half the measured rate: the connection's burst crossed the whole path (190
	 * kbit/s measured 180), while an acknowledgement's delay holds the client's time too. A
	 * browser on a fast link decodes slowly and the pacer held frames: the samples read 161
	 * kbit/s on 131 Mbit/s. A link that truly falls below half keeps the pacer: its frames wait. */
	return MAX(rate, q->leastRate);
}

void shadow_quality_held(SHADOW_QUALITY* q, UINT64 tickNs)
{
	WINPR_ASSERT(q);
	q->lastHeldNs = tickNs;
}

UINT64 shadow_quality_target(const SHADOW_QUALITY* q, UINT64 tickNs, UINT64 unacked)
{
	WINPR_ASSERT(q);
	if (q->frameMs == 0)
		return 0;
	const UINT64 capacity = shadow_quality_capacity(q, tickNs);
	if (capacity == 0)
		return 0;
	const UINT64 full = MAX(capacity * q->frameMs / 1000u, 1);
	const UINT64 room = (full > unacked) ? (full - unacked) : 0;
	return MAX(room, full / 4);
}

static size_t quality_class(UINT32 blocks, UINT32 totalBlocks)
{
	return (8ull * blocks >= totalBlocks) ? 1 : 0;
}

static UINT64 quality_block_bytes(const SHADOW_QUALITY* q, size_t c)
{
	if (q->learned[c])
		return q->blockBytes[c];
	/* nothing seen yet of this size: the larger of what was seen and the prior */
	UINT64 v = SHADOW_QUALITY_PRIOR_BLOCK_BYTES;
	if (q->learned[1 - c])
		v = MAX(v, q->blockBytes[1 - c]);
	return v;
}

INT8 shadow_quality_offset(const SHADOW_QUALITY* q, UINT64 tickNs, UINT64 unacked, UINT32 blocks,
                           UINT32 totalBlocks)
{
	WINPR_ASSERT(q);
	if ((blocks == 0) || (totalBlocks == 0))
		return 0;
	const UINT64 target = shadow_quality_target(q, tickNs, unacked);
	if (target == 0)
		return 0;
	const size_t c = quality_class(blocks, totalBlocks);
	UINT64 blockBytes = quality_block_bytes(q, c);
	/* a big change never under the prior: a flat screen (black at the connection, a login's) takes
	 * 2 bytes a block and says nothing of the text that comes next. 1.7 MB of it went out at offset
	 * 0 after such a screen, 73 s at 190 kbit/s. One too coarse is refined; a refine itself keeps
	 * to what was learned, this would make it three times as long. */
	if (c == 1)
		blockBytes = MAX(blockBytes, SHADOW_QUALITY_PRIOR_BLOCK_BYTES);
	const UINT64 bytes = blockBytes * blocks;
	INT32 offset = 0;
	while ((offset < SHADOW_QUALITY_MAX_OFFSET) && (shadow_quality_scale(bytes, offset) > target))
		offset++;
	return (INT8)offset;
}

void shadow_quality_learn(SHADOW_QUALITY* q, UINT32 bytes, UINT32 blocks, UINT32 totalBlocks,
                          INT8 offset)
{
	WINPR_ASSERT(q);
	if ((blocks == 0) || (totalBlocks == 0) || (bytes == 0) || (offset < 0))
		return;
	const size_t c = quality_class(blocks, totalBlocks);
	/* what the change would have taken at offset 0 */
	const UINT64 sample = shadow_quality_scale(bytes, -(INT32)offset) / blocks;
	if (!q->learned[c] || (sample > q->blockBytes[c]))
		q->blockBytes[c] = sample; /* up at once: a frame too big costs the user seconds */
	else
		q->blockBytes[c] = (3 * q->blockBytes[c] + sample) / 4; /* down slowly */
	q->learned[c] = TRUE;
}

void shadow_quality_grid_free(SHADOW_QUALITY_GRID* g)
{
	if (!g)
		return;
	free(g->level);
	free(g->next);
	memset(g, 0, sizeof(*g));
}

BOOL shadow_quality_grid_resize(SHADOW_QUALITY_GRID* g, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(g);
	shadow_quality_grid_free(g);
	if ((width == 0) || (height == 0))
		return TRUE;
	g->cols = (width + SHADOW_QUALITY_BLOCK - 1) / SHADOW_QUALITY_BLOCK;
	g->rows = (height + SHADOW_QUALITY_BLOCK - 1) / SHADOW_QUALITY_BLOCK;
	g->level = calloc(1ull * g->cols * g->rows, sizeof(INT8));
	g->next = calloc(1ull * g->cols * g->rows, sizeof(INT8));
	if (!g->level || !g->next)
	{
		shadow_quality_grid_free(g);
		return FALSE;
	}
	return TRUE;
}

/* the blocks a rectangle touches: [*c0, *c1) x [*r0, *r1) */
static BOOL quality_rect_blocks(const SHADOW_QUALITY_GRID* g, const RECTANGLE_16* r, UINT32* c0,
                                UINT32* c1, UINT32* r0, UINT32* r1)
{
	if ((r->right <= r->left) || (r->bottom <= r->top))
		return FALSE;
	*c0 = MIN(r->left / SHADOW_QUALITY_BLOCK, g->cols);
	*r0 = MIN(r->top / SHADOW_QUALITY_BLOCK, g->rows);
	*c1 = MIN((r->right + SHADOW_QUALITY_BLOCK - 1u) / SHADOW_QUALITY_BLOCK, g->cols);
	*r1 = MIN((r->bottom + SHADOW_QUALITY_BLOCK - 1u) / SHADOW_QUALITY_BLOCK, g->rows);
	return (*c0 < *c1) && (*r0 < *r1);
}

UINT32 shadow_quality_grid_mark(SHADOW_QUALITY_GRID* g, const RECTANGLE_16* rects, UINT32 count,
                                INT8 offset)
{
	WINPR_ASSERT(g);
	if (!g->level)
		return 0;
	const size_t n = 1ull * g->cols * g->rows;
	memcpy(g->next, g->level, n);
	/* first mark the touched blocks with a value no level has, to count each once */
	const INT8 mark = INT8_MIN;
	UINT32 touched = 0;
	for (UINT32 i = 0; rects && (i < count); i++)
	{
		UINT32 c0 = 0;
		UINT32 c1 = 0;
		UINT32 r0 = 0;
		UINT32 r1 = 0;
		if (!quality_rect_blocks(g, &rects[i], &c0, &c1, &r0, &r1))
			continue;
		for (UINT32 y = r0; y < r1; y++)
		{
			for (UINT32 x = c0; x < c1; x++)
			{
				INT8* v = &g->next[1ull * y * g->cols + x];
				if (*v != mark)
				{
					*v = mark;
					touched++;
				}
			}
		}
	}
	for (size_t i = 0; i < n; i++)
	{
		if (g->next[i] == mark)
			g->next[i] = offset;
	}
	return touched;
}

UINT32 shadow_quality_grid_count(const SHADOW_QUALITY_GRID* g, const RECTANGLE_16* rects,
                                 UINT32 count)
{
	WINPR_ASSERT(g);
	if (!g->level)
		return 0;
	/* on a copy: the grid's own next map may be in use */
	SHADOW_QUALITY_GRID copy = *g;
	copy.next = calloc(1ull * g->cols * g->rows, sizeof(INT8));
	if (!copy.next)
		return 0;
	const UINT32 touched = shadow_quality_grid_mark(&copy, rects, count, 0);
	free(copy.next);
	return touched;
}

void shadow_quality_grid_commit(SHADOW_QUALITY_GRID* g)
{
	WINPR_ASSERT(g);
	if (!g->level)
		return;
	const size_t n = 1ull * g->cols * g->rows;
	memcpy(g->level, g->next, n);
	g->coarse = 0;
	for (size_t i = 0; i < n; i++)
	{
		if (g->level[i] > 0)
			g->coarse++;
	}
}

BOOL shadow_quality_refine_due(const SHADOW_QUALITY* q, SHADOW_QUALITY_GRID* const* grids,
                               UINT32 count, UINT64 tickNs)
{
	WINPR_ASSERT(q);
	if (q->frameMs == 0)
		return FALSE;
	/* a still screen, or a screen that keeps changing and had no refine for a while */
	const BOOL still = (q->lastFrameNs == 0) ||
	                   (tickNs - q->lastFrameNs >= SHADOW_QUALITY_REFINE_QUIET_MS * 1000000ull);
	const BOOL starved = (tickNs - q->lastRefineNs >= SHADOW_QUALITY_REFINE_EVERY_MS * 1000000ull);
	if (!still && !starved)
		return FALSE;
	for (UINT32 i = 0; i < count; i++)
	{
		if (grids[i] && (grids[i]->coarse > 0))
			return TRUE;
	}
	return FALSE;
}

UINT32 shadow_quality_refine_pick(const SHADOW_QUALITY* q, SHADOW_QUALITY_GRID* const* grids,
                                  UINT32 count, UINT64 tickNs, UINT64 unacked)
{
	WINPR_ASSERT(q);
	const UINT64 target = shadow_quality_target(q, tickNs, unacked);
	/* a refine block costs what a large change's block does at its new level */
	const UINT64 blockBytes = quality_block_bytes(q, 1);
	UINT64 spent = 0;
	UINT32 picked = 0;
	/* every grid's map first: the blocks not picked stay as they are */
	for (UINT32 gi = 0; gi < count; gi++)
	{
		const SHADOW_QUALITY_GRID* g = grids[gi];
		if (g && g->level)
			memcpy(g->next, g->level, 1ull * g->cols * g->rows);
	}
	for (UINT32 gi = 0; gi < count; gi++)
	{
		SHADOW_QUALITY_GRID* g = grids[gi];
		if (!g || !g->level)
			continue;
		const size_t n = 1ull * g->cols * g->rows;
		for (size_t i = 0; i < n; i++)
		{
			if (g->level[i] <= 0)
				continue;
			const INT32 to = MAX(0, g->level[i] - SHADOW_QUALITY_REFINE_STEP);
			const UINT64 cost = shadow_quality_scale(blockBytes, to);
			/* one block always (a target of 0: no limit known, the whole screen at once) */
			if ((picked > 0) && (target > 0) && (spent + cost > target))
				return picked;
			g->next[i] = (INT8)to;
			spent += cost;
			picked++;
		}
	}
	return picked;
}

RECTANGLE_16 shadow_quality_grid_rect(const SHADOW_QUALITY_GRID* g, UINT32 i, UINT32 width,
                                      UINT32 height)
{
	WINPR_ASSERT(g);
	RECTANGLE_16 r = WINPR_C_ARRAY_INIT;
	if ((g->cols == 0) || (i >= g->cols * g->rows))
		return r;
	const UINT32 x = (i % g->cols) * SHADOW_QUALITY_BLOCK;
	const UINT32 y = (i / g->cols) * SHADOW_QUALITY_BLOCK;
	r.left = (UINT16)MIN(x, width);
	r.top = (UINT16)MIN(y, height);
	r.right = (UINT16)MIN(x + SHADOW_QUALITY_BLOCK, width);
	r.bottom = (UINT16)MIN(y + SHADOW_QUALITY_BLOCK, height);
	return r;
}

void shadow_quality_frame_out(SHADOW_QUALITY* q, UINT64 tickNs)
{
	WINPR_ASSERT(q);
	q->lastFrameNs = tickNs;
	/* the refine clock starts at the first frame */
	if (q->lastRefineNs == 0)
		q->lastRefineNs = tickNs;
}

void shadow_quality_refine_out(SHADOW_QUALITY* q, UINT64 tickNs)
{
	WINPR_ASSERT(q);
	q->lastRefineNs = tickNs;
	q->lastFrameNs = tickNs;
}
