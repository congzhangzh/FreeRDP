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

#ifndef FREERDP_SERVER_SHADOW_QUALITY_H
#define FREERDP_SERVER_SHADOW_QUALITY_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/types.h>

/* The byte pacer (shadow_gfx_bytes.h) keeps the queue short by holding frames back; on a slow
 * link one frame of a changed screen is still seconds of data by itself (5120x1600 HEVC 4:4:4 at
 * 190 kbit/s: ~150 KB, ~7 s). Here the picture keeps its form (codec, chroma, depth, size: what
 * the user chose) and its quality gives: a change is coded with a QP offset sized so that the
 * frame takes about SHADOW_QUALITY_FRAME_MS on the link, and the parts coded coarser are
 * sharpened again, step by step, while the screen is still. The offsets go to the encoder per
 * 64x64 block (freerdp_hevc_context_set_qp_offsets). The client thread alone uses it.
 *
 * The link's capacity is the best of what it showed: a large frame's bytes over its time beyond
 * the lowest acknowledgement delay, the pacer's delivery rate while the line is full, and the
 * connection's measure (autodetect) before either. A fast link shows a high capacity with its first
 * large frame, and then nothing is coarser than before. */

#define SHADOW_QUALITY_BLOCK 64u
/* Kvazaar (ultrafast) halves a desktop picture's bytes every 16 QP (TestFreeRDPCodecHevcQpOffsets:
 * +12 gave 0.59x on text, about 12 on noise): the larger figure, so a coarse frame is not too big
 */
#define SHADOW_QUALITY_QP_PER_HALF 16
#define SHADOW_QUALITY_MAX_OFFSET 29 /* QP 22 + 29 = 51, HEVC's last */
/* a refine step sharpens a block by this much (half its bytes' worth) */
#define SHADOW_QUALITY_REFINE_STEP 16
#define SHADOW_QUALITY_FRAME_MS_DEFAULT 500u
/* the screen still this long (no frame out) before a refine */
#define SHADOW_QUALITY_REFINE_QUIET_MS 300u
/* a screen that never stops changing (a clock, a cursor's blink) still gets a refine this often */
#define SHADOW_QUALITY_REFINE_EVERY_MS 1000u
#define SHADOW_QUALITY_CAP_SAMPLES 16u
#define SHADOW_QUALITY_CAP_MIN_BYTES 16000u /* a smaller frame's time is mostly the round trip's \
	                                         */
#define SHADOW_QUALITY_CAP_KEEP_MS 30000u   /* samples this old no longer count... */
/* ...but the last capacity stays: a slow link idle for a while is still slow */
/* bytes of a 64x64 block of a change at offset 0 before any was seen: his 5120x1600 4:4:4
 * session's key frame was 146 KB for 2000 blocks (73), twice that */
#define SHADOW_QUALITY_PRIOR_BLOCK_BYTES 150u

typedef struct
{
	UINT32 cols;
	UINT32 rows;
	INT8* level;   /* per block: the offset it was last coded at */
	INT8* next;    /* the map of the picture being made */
	UINT32 coarse; /* blocks with level > 0 */
} SHADOW_QUALITY_GRID;

typedef struct
{
	UINT32 frameMs;   /* 0: off */
	UINT64 startRate; /* bytes per second measured at the connection, 0: none */
	UINT64 leastRate; /* the capacity is never read below this, 0: none */
	UINT64 baseRttNs; /* the network's round trip, 0: unknown */
	UINT64 sampleNs[SHADOW_QUALITY_CAP_SAMPLES];
	UINT64 sample[SHADOW_QUALITY_CAP_SAMPLES]; /* bytes per second */
	UINT32 sampleNext;
	UINT64 capacity; /* the last one known, 0: none */
	/* bytes per changed block at offset 0: [0] small changes (typing), [1] large ones (more than
	 * an eighth of the screen) */
	UINT64 blockBytes[2];
	BOOL learned[2];
	UINT64 lastFrameNs;  /* the last frame out, 0: none */
	UINT64 lastRefineNs; /* the last refine frame out, 0: none */
	UINT64 lastHeldNs;   /* the last time the pacer held a frame, 0: never */
} SHADOW_QUALITY;

#ifdef __cplusplus
extern "C"
{
#endif

	FREERDP_LOCAL void shadow_quality_init(SHADOW_QUALITY* q, UINT32 frameMs);

	/** the frame size target of FREERDP_SHADOW_GFX_FRAME_MS (0 turns this off), else the default */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32 shadow_quality_frame_ms_env(const char* value);

	/** the link's rate measured at the connection, bytes per second (0: unknown) */
	FREERDP_LOCAL void shadow_quality_start_rate(SHADOW_QUALITY* q, UINT64 bytesPerSecond);

	/** after shadow_quality_start_rate(), when that one is a guess above what was measured: the
	 *  measure, half of which is the least the capacity is read as */
	FREERDP_LOCAL void shadow_quality_measured_rate(SHADOW_QUALITY* q, UINT64 bytesPerSecond);

	/** the network's round trip (the autodetect's lowest RTT), ns: what a frame's acknowledgement
	 *  delay has beyond its time on the link. Not the lowest acknowledgement delay: when the first
	 *  frames acknowledged are large that one is seconds, and a large frame would look instant */
	FREERDP_LOCAL void shadow_quality_base_rtt(SHADOW_QUALITY* q, UINT64 rttNs);

	/** an acknowledged frame: its bytes and its send to acknowledgement delay, ns. Its time on the
	 *  link is the delay less the round trip, so the rate is a lower bound of the capacity (the
	 *  delay also holds the client's decode and any wait behind earlier frames) */
	FREERDP_LOCAL void shadow_quality_acked(SHADOW_QUALITY* q, UINT32 bytes, UINT64 delayNs,
	                                        UINT64 tickNs);

	/** the byte pacer's delivery rate while the line was full (shadow_gfx_bytes_acked), bytes per
	 *  second: samples of more than twice that are of a line that has fallen since */
	FREERDP_LOCAL void shadow_quality_paced_rate(SHADOW_QUALITY* q, UINT64 bytesPerSecond,
	                                             UINT64 tickNs);

	/** the pacer held a frame: the link is the limit, its measured start rate no longer counts */
	FREERDP_LOCAL void shadow_quality_held(SHADOW_QUALITY* q, UINT64 tickNs);

	/** bytes per second the link carries, 0: unknown */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT64 shadow_quality_capacity(const SHADOW_QUALITY* q,
	                                                                  UINT64 tickNs);

	/** the bytes the next frame should take: capacity x frameMs less what is not acknowledged
	 *  yet, at least a quarter of capacity x frameMs; 0: no limit (off, or capacity unknown) */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT64 shadow_quality_target(const SHADOW_QUALITY* q,
	                                                                UINT64 tickNs, UINT64 unacked);

	/** the offset for a change of `blocks` of the screen's `totalBlocks` */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL INT8 shadow_quality_offset(const SHADOW_QUALITY* q,
	                                                              UINT64 tickNs, UINT64 unacked,
	                                                              UINT32 blocks,
	                                                              UINT32 totalBlocks);

	/** what a frame of `blocks` changed blocks, coded at `offset`, took: `bytes` */
	FREERDP_LOCAL void shadow_quality_learn(SHADOW_QUALITY* q, UINT32 bytes, UINT32 blocks,
	                                        UINT32 totalBlocks, INT8 offset);

	/** bytes x 2^(-offset / SHADOW_QUALITY_QP_PER_HALF) (offset may be negative) */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT64 shadow_quality_scale(UINT64 bytes, INT32 offset);

	/** a grid of 64x64 blocks over a width x height picture, all at offset 0 */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL shadow_quality_grid_resize(SHADOW_QUALITY_GRID* g,
	                                                                   UINT32 width, UINT32 height);
	FREERDP_LOCAL void shadow_quality_grid_free(SHADOW_QUALITY_GRID* g);

	/** the blocks the rectangles touch */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32 shadow_quality_grid_count(
	    const SHADOW_QUALITY_GRID* g, const RECTANGLE_16* rects, UINT32 count);

	/** the next picture's map: the blocks the rectangles touch at `offset`, the others at their
	 *  level (they stay as they are); returns the blocks touched */
	FREERDP_LOCAL UINT32 shadow_quality_grid_mark(SHADOW_QUALITY_GRID* g, const RECTANGLE_16* rects,
	                                              UINT32 count, INT8 offset);

	/** the picture went out: its map is the blocks' levels now */
	FREERDP_LOCAL void shadow_quality_grid_commit(SHADOW_QUALITY_GRID* g);

	/** whether a refine is due: coarse blocks in `grids`, and no frame out for
	 *  SHADOW_QUALITY_REFINE_QUIET_MS */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL shadow_quality_refine_due(
	    const SHADOW_QUALITY* q, SHADOW_QUALITY_GRID* const* grids, UINT32 count, UINT64 tickNs);

	/** a refine picture: coarse blocks, from the top, each SHADOW_QUALITY_REFINE_STEP finer,
	 *  until their bytes reach the target (at least one block); their maps are in each grid's
	 *  next, the others at their levels. Returns the blocks picked */
	FREERDP_LOCAL UINT32 shadow_quality_refine_pick(const SHADOW_QUALITY* q,
	                                                SHADOW_QUALITY_GRID* const* grids, UINT32 count,
	                                                UINT64 tickNs, UINT64 unacked);

	/** block i's rectangle, clipped to a width x height picture */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL RECTANGLE_16
	shadow_quality_grid_rect(const SHADOW_QUALITY_GRID* g, UINT32 i, UINT32 width, UINT32 height);

	/** a frame went out (any frame: a refine waits for a quiet screen) */
	FREERDP_LOCAL void shadow_quality_frame_out(SHADOW_QUALITY* q, UINT64 tickNs);

	/** a refine frame went out (it counts as a frame out too) */
	FREERDP_LOCAL void shadow_quality_refine_out(SHADOW_QUALITY* q, UINT64 tickNs);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_QUALITY_H */
