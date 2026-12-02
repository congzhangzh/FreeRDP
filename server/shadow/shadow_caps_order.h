/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: the order a client's GFX capability sets are tried in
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

#ifndef FREERDP_SERVER_SHADOW_CAPS_ORDER_H
#define FREERDP_SERVER_SHADOW_CAPS_ORDER_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/channels/rdpgfx.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** The client's own order of its capability sets: a client lists them from the least to the
	 *  most preferred (a FreeRDP client's /gfx: list puts the codec it names first last; a client
	 * without an order lists them ascending, 8.0 ... 10.7, 11.x, FRDP_1, FRDP_2, which is the
	 * server's own order). The versions are the client's sets from its last to its first, those of
	 *  supported (the server's versions, which the build and the server's switches allow), each
	 *  once. A set whose own codec the server does not send this client (FRDP_2: AV2, FRDP_1:
	 *  AV1, 11.x: HEVC) goes after all the others: a client that asks HEVC first and AV1 next
	 *  gets AV1 from a server with HEVC off, not 11.x without HEVC.
	 *  @return the versions written, at most size */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL size_t shadow_caps_client_order(
	    const RDPGFX_CAPSET* sets, size_t setCount, const UINT32* supported, size_t supportedCount,
	    BOOL av2On, BOOL av1On, BOOL hevcOn, UINT32* versions, size_t size);

	/** Whether the server should take the client's 8.1 set before its set of this version: the
	 *  client offers 8.1 with RDPGFX_CAPS_FLAG_AVC420_ENABLED, and its set of this version is a
	 *  10.x or 11.x one with RDPGFX_CAPS_FLAG_AVC_DISABLED that carries no HEVC this server sends
	 *  (a FreeRDP client with /gfx:HEVC,AVC420 strict offers 11.x with AVC off and 8.1 with
	 *  AVC420: without HEVC, 11.x would leave neither, 8.1 gives AVC420). The caller checks that
	 *  it sends H.264 and that 8.1 is not filtered. */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL shadow_caps_81_first(const RDPGFX_CAPSET* sets,
	                                                             size_t setCount, UINT32 version,
	                                                             BOOL hevcOn);

	/** The flags of the client's RDPGFX_CAPVERSION_FRDP_3 set (RDPGFX_CAPS_FLAG_HEVC_10BIT), 0
	 *  without one or without HEVC in the build. The set is information only:
	 *  shadow_caps_client_order never returns it, and it is no confirmable version. */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32 shadow_caps_hevc_flags(const RDPGFX_CAPSET* sets,
	                                                                 size_t setCount);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_CAPS_ORDER_H */
