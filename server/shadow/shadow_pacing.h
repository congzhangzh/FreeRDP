/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Pacing with several clients: the capture rate, and when a client is gone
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

#ifndef FREERDP_SERVER_SHADOW_PACING_H
#define FREERDP_SERVER_SHADOW_PACING_H

#include <stddef.h>

#include <winpr/wtypes.h>

/* A client whose frames wait for acknowledgements and that sent nothing at all for this long is
 * gone: a stopped program, a sleeping laptop whose network still answers, a link that only ACKs.
 * TCP's own timer does not see it: the server stops sending when the frames in flight reach the
 * window, so no byte waits in the send queue. A live client answers the RTT Measure Requests (one
 * every 2 s) even when its screen does not change. */
#define SHADOW_PACING_GONE_MS 20000u

/* The capture rate for a subsystem that follows its clients' suggestions
 * (shadow_encoder_preferred_fps): the highest one, so that a slow or stalled client does not slow
 * the others; it keeps its own pace by skipping frames (held damage). current when there is none.
 */
WINPR_ATTR_NODISCARD
UINT32 shadow_pacing_capture_rate(const UINT32* suggestions, size_t count, UINT32 current);

/* TRUE when a client is gone: frames in flight, output not suppressed (a minimized client owes no
 * acknowledgement), and nothing heard from it for limitMs. A client with nothing in flight (an
 * unchanged screen) is never gone. */
WINPR_ATTR_NODISCARD
BOOL shadow_pacing_client_gone(UINT64 nowMs, UINT64 lastHeardMs, UINT32 inFlight, BOOL suppressed,
                               UINT64 limitMs);

#endif /* FREERDP_SERVER_SHADOW_PACING_H */
