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

#ifndef FREERDP_SERVER_SHADOW_GFX_BYTES_H
#define FREERDP_SERVER_SHADOW_GFX_BYTES_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/channels/rdpgfx.h>

/* GFX flow control in bytes: the frames in flight (shadow_gfx_window()) count frames, and on a
 * slow link one frame alone can be seconds of data (5120x1600 HEVC 4:4:4 at 190 kbit/s: one
 * frame ~13 s). Once the acknowledgements show a queue, a new frame goes out only while the
 * bytes not yet acknowledged, plus the frame, fit in what the link delivers in the queue budget
 * (FREERDP_SHADOW_GFX_QUEUE_MS, 1 s by default): the queue stays short, so sound and input that
 * share the connection do not wait behind it. The delivery rate is the client's own: the bytes
 * of the frames it acknowledged per second, so it holds for every transport, a relayed one too.
 * It is the line's rate only while the line was the limit (every acknowledgement of the sample came
 * behind a queue). A sample made while the server had little to send may raise it, never lower it.
 * The client thread alone reads and writes it. */

#define SHADOW_GFX_BYTES_RING 64u    /* > SHADOW_GFX_WINDOW_MAX: no frame in flight drops out */
#define SHADOW_GFX_BYTES_SAMPLES 10u /* delivery rate samples kept; the rate is the best of 10 s \
	                                  */
#define SHADOW_GFX_BYTES_QUEUE_MS_DEFAULT 1000u
/* paced for this long after the last sign of a queue: the acknowledgements come fast again
 * BECAUSE frames are paced, which is no reason to stop */
#define SHADOW_GFX_BYTES_HOLD_MS 10000u
/* the queue: an acknowledgement this much later than the lowest delay of the last minutes (and at
 * least twice it), or later than the budget */
#define SHADOW_GFX_BYTES_QUEUE_EXTRA_MS 100u
/* so much on the way is a queue whatever the rate known; less only when that rate explains the
 * wait: a few KB that come late (a lost packet, a busy client) say nothing about the line */
#define SHADOW_GFX_BYTES_QUEUE_MIN 16000u

typedef struct
{
	UINT32 frameId;
	UINT32 bytes;
	BOOL out; /* sent, not acknowledged */
} SHADOW_GFX_BYTES_SLOT;

typedef struct
{
	UINT32 queueMs; /* the budget; 0: off */
	SHADOW_GFX_BYTES_SLOT ring[SHADOW_GFX_BYTES_RING];
	UINT64 unacked;   /* bytes of the frames sent and not acknowledged */
	UINT32 lastBytes; /* the size of the last frame sent: the next one's guess */
	/* a delivery rate sample: the bytes acknowledged since ckptNs over the time since then; the
	 * clock starts at a send that finds nothing in flight, so an idle link counts no time */
	UINT64 ckptNs; /* 0: idle */
	UINT64 ckptBytes;
	BOOL ckptIdle; /* an acknowledgement since ckptNs came without a queue: the line had room */
	BOOL ckptAtAck; /* ckptNs is an acknowledgement's time, not a send's */
	UINT64 sampleNs[SHADOW_GFX_BYTES_SAMPLES];
	UINT64 sampleRate[SHADOW_GFX_BYTES_SAMPLES]; /* bytes per second */
	UINT32 sampleNext;
	UINT64 startRate; /* bytes per second measured at the connection (autodetect), 0: none */
	UINT64 baseNs;    /* the lowest acknowledgement delay of this span, 0: none */
	UINT64 prevBaseNs;
	UINT64 spanStartNs;
	BOOL everAcked;
	UINT64 pacedUntilNs; /* 0: no queue seen */
} SHADOW_GFX_BYTES;

#ifdef __cplusplus
extern "C"
{
#endif

	/** queueMs 0 turns the byte control off */
	FREERDP_LOCAL void shadow_gfx_bytes_init(SHADOW_GFX_BYTES* b, UINT32 queueMs);

	/** the link's rate measured at the connection, in kbit/s (0: unknown) */
	FREERDP_LOCAL void shadow_gfx_bytes_start_rate(SHADOW_GFX_BYTES* b, UINT32 kbps);

	FREERDP_LOCAL void shadow_gfx_bytes_sent(SHADOW_GFX_BYTES* b, UINT32 frameId, UINT32 bytes,
	                                         UINT64 tickNs);

	/** the bytes of a frame still out, 0: not sent or already acknowledged */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32 shadow_gfx_bytes_frame(const SHADOW_GFX_BYTES* b,
	                                                                 UINT32 frameId);

	/** an acknowledgement covers its frame and every frame before it (some clients skip
	 *  acknowledgements); delayNs: its frame's send to acknowledgement, 0 when unknown.
	 *  @return TRUE when the line was full for the last second or so: shadow_gfx_bytes_rate() is
	 *  what it carries now */
	FREERDP_LOCAL BOOL shadow_gfx_bytes_acked(SHADOW_GFX_BYTES* b, UINT32 frameId, UINT64 tickNs,
	                                          UINT64 delayNs);

	/** bytes per second the line carries: the best sample of the 10 s before the last one that
	 *  counted; else the connection's measure; 0: unknown */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT64 shadow_gfx_bytes_rate(const SHADOW_GFX_BYTES* b);

	/** whether a queue was seen in the last SHADOW_GFX_BYTES_HOLD_MS (or no frame was
	 *  acknowledged yet while some are out) */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL shadow_gfx_bytes_paced(const SHADOW_GFX_BYTES* b,
	                                                               UINT64 tickNs);

	/** the bytes that may be unacknowledged while paced: rate x budget; 0: no limit known */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT64 shadow_gfx_bytes_budget(const SHADOW_GFX_BYTES* b);

	/** whether a new frame may go out now; always when nothing is in flight */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL shadow_gfx_bytes_may_send(const SHADOW_GFX_BYTES* b,
	                                                                  UINT64 tickNs);

	/** a surface command's codec data in bytes: the video codecs (AVC420, AVC444, HEVC, AV1)
	 *  carry theirs in cmd->extra, the others in cmd->length */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32
	shadow_gfx_command_bytes(const RDPGFX_SURFACE_COMMAND* cmd);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_GFX_BYTES_H */
