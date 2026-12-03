/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Who holds a UDP port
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

#ifndef FREERDP_SERVER_SHADOW_UDP_HOLDER_H
#define FREERDP_SERVER_SHADOW_UDP_HOLDER_H

#include <stddef.h>

#include <winpr/wtypes.h>

/** Who holds UDP <port>, for a log line when the QUIC socket cannot be bound: on Linux from
 *  /proc/net/udp and udp6, each socket's process found among those this user may read, e.g.
 *  "pid 1234 (freerdp-shadow-c, user bob) on 192.0.2.2:3387", several joined by "; "; a socket
 *  whose process stays hidden (another user's) names its user only. Fills out (NUL ended).
 *  @return FALSE when no socket holds the port, or elsewhere than on Linux */
WINPR_ATTR_NODISCARD
BOOL shadow_udp_port_holder(UINT16 port, char* out, size_t size);

#endif /* FREERDP_SERVER_SHADOW_UDP_HOLDER_H */
