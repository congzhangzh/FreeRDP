/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC through the UDP listener of another process (the session manager's)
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

#ifndef FREERDP_LIB_CORE_LISTENER_QUIC_H
#define FREERDP_LIB_CORE_LISTENER_QUIC_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/listener.h>
#include <freerdp/settings.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** @brief Like OpenQuic, but the datagrams come through fd, the relay end of a UDP listener
	 * that owns the port (udpother.h, freerdp_udp_listener_set_other()); accepted connections
	 * reach PeerAccepted like the others. Call it on the thread that runs the listener. The
	 * listener owns fd on success. resetKey: quic_listener_new_relay().
	 * @return FALSE without WITH_QUIC or when the engine cannot start; the caller keeps fd */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL freerdp_listener_open_quic_relay(freerdp_listener* instance, int fd,
	                                                    const rdpSettings* settings,
	                                                    const BYTE* resetKey);

	/** @brief Frees the QUIC listeners of freerdp_listener_open_quic_relay() whose relay closed
	 * (the process that owns the port ended), with the connections they still hold: nothing reaches
	 * those any more. Call it on the thread that runs the listener.
	 * @return how many were freed */
	FREERDP_LOCAL size_t freerdp_listener_drop_closed_quic_relays(freerdp_listener* instance);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_CORE_LISTENER_QUIC_H */
