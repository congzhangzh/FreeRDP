/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The encoders' bit rate following a link's rate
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

#ifndef FREERDP_SERVER_SHADOW_LINK_RATE_H
#define FREERDP_SERVER_SHADOW_LINK_RATE_H

#include <winpr/wtypes.h>

/** The next bit rate (kbit/s) for a link that carries linkBytesPerSecond, from the configured
 *  one and the one now (0: the configured); 0 when it stays. Down at once to 80 % of the link
 *  when that is 15 % lower or more, up by a quarter at most and only when quiet (no wait for
 *  the link's queue for a while), never below SHADOW_LINK_KBPS_MIN unless the configured one
 *  is, never above the configured one. */
WINPR_ATTR_NODISCARD
UINT32 shadow_encoder_link_kbps_next(UINT32 configured, UINT32 current, UINT64 linkBytesPerSecond,
                                     BOOL quiet);

/* the lowest a link brings an encoder down to: a still picture's text stays readable */
#define SHADOW_LINK_KBPS_MIN 200u

#endif /* FREERDP_SERVER_SHADOW_LINK_RATE_H */
