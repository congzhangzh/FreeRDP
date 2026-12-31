/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The session manager's TCP congestion control for the clients' connections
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_TCP_H
#define FREERDP_SERVER_SHADOW_SESMAN_TCP_H

/* --tcp-congestion <bbr|cubic|system>: the congestion control of each client's TCP connection.
 *
 * The session manager (root) accepts the client's connection and relays it, so its socket is the
 * one that sends the picture; setting TCP_CONGESTION on it, as root and before the privilege drop,
 * needs no entry in net.ipv4.tcp_allowed_congestion_control. BBR follows the measured bandwidth
 * where CUBIC backs off on every loss (the kit's QUIC/TCP table v4: at 1 % loss and 40 ms, 27-30
 * frames/s on BBR against 13 on CUBIC). "system" (the default) leaves the kernel's own choice
 * (net.ipv4.tcp_congestion_control). A controller the kernel has not (no tcp_bbr module) is not an
 * error: the connection keeps the kernel's, and the log line says which it got. */

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** @brief "bbr", "cubic" or "system" */
	bool sesman_tcp_cc_valid(const char* name);

	/** @brief sets the congestion control "want" on the TCP socket fd ("system": leaves it) and
	 *  writes the one the socket uses afterwards to got; false only when that cannot be read */
	bool sesman_tcp_cc_set(int fd, const char* want, char* got, size_t size);

	/** @brief small messages go out at once. The kernel else holds one back until the message
	 *  before it is acknowledged, which the other side may delay by 40 ms: the server's bandwidth
	 *  measurement at connect then counts that wait, 5 Mbit/s on any line. FreeRDP sets this on
	 *  its own socket, but behind the session manager that is the local one.
	 *  @return false for a socket that is not TCP (--socket): it has no such delay */
	bool sesman_tcp_nodelay(int fd);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_TCP_H */
