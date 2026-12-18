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

#ifndef FREERDP_SERVER_SHADOW_LARGE_H
#define FREERDP_SERVER_SHADOW_LARGE_H

#include <winpr/wtypes.h>

/* a static channel write of more than this goes out in bursts */
#define SHADOW_LARGE_ITEM (64u * 1024u)
/* The first window, and its limits. The least is a share of a slow link that the pictures fill:
 * their queue counts in the round trip as well, and with 4 KB a picture of 17 MB got 4 KB/s of
 * 60, more than an hour, with every other copy waiting behind it. */
#define SHADOW_LARGE_FIRST (16u * 1024u)
#define SHADOW_LARGE_MIN (8u * 1024u)
#define SHADOW_LARGE_MAX (4u * 1024u * 1024u)
/* while the pictures fill the link, the most on the way is what it carries of them in this time
 * (their own budget, shadow_gfx_bytes.h), and SHADOW_LARGE_BUSY_MAX: the rate may be seconds old */
#define SHADOW_LARGE_BUSY_MS 1000u
#define SHADOW_LARGE_BUSY_MAX (1024u * 1024u)
/* and the least is never more than this: a link that became slower since the rate was measured */
#define SHADOW_LARGE_LEAST_MAX (512u * 1024u)
/* to a client that answers no RTT Measure Request: SHADOW_LARGE_FIRST bytes this often, 2 Mbit/s */
#define SHADOW_LARGE_BLIND_MS 64u
/* what the bursts may add to the link's own round trip: a key or a picture waits behind it no
 * longer
 */
#define SHADOW_LARGE_QUEUE_MS 200u
/* while one waits, the client's loop turns at least this often */
#define SHADOW_LARGE_TURN_MS 20u

/** The link's own rate, as measured when the client connected, for shadow_large_next()'s busyRate:
 * the pictures' rate says little about the link when the client is what is slow. The link may have
 * become slower since: a burst that adds more than SHADOW_LARGE_BUSY_MS halves it.
 *
 * @return the rate to go on with
 */
WINPR_ATTR_NODISCARD
UINT64 shadow_large_link_rate(UINT64 linkRate, UINT64 tookMs, UINT64 latestMs);

/** How much may be on the way. After each burst goes an RTT Measure Request on the same connection:
 * its answer says that the burst arrived, and how long that took. Two bursts of half the window
 * are on the way, the next one leaves with each answer: the link has always something to do, and
 * never more than the window waits, in whatever buffers there are (a relay's too). The pictures
 * and the sound go in between.
 *
 * @param onWay the bytes on the way when the answered request left, 0: the start
 * @param tookMs from the request to its answer
 * @param baseMs the round trip without these bytes: the link's lowest, or with busyRate the
 *        latest ones'
 * @param busyRate while the pictures fill the link: the bytes per second it carries of them, or
 *        shadow_large_link_rate() when that is more; else 0. Then the round trip is mostly their
 * queue, or a client that is slow with them, and it goes up and down: the window is never less than
 * the link carries in SHADOW_LARGE_QUEUE_MS, at most what it carries in SHADOW_LARGE_BUSY_MS, and
 * it grows to the double at a time
 * @return the window in bytes
 */
WINPR_ATTR_NODISCARD
UINT32 shadow_large_next(UINT32 onWay, UINT64 tookMs, UINT64 baseMs, UINT64 busyRate);

#endif /* FREERDP_SERVER_SHADOW_LARGE_H */
