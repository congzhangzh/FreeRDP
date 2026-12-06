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

#ifndef FREERDP_SERVER_SHADOW_GFX_AV1_CAPS_H
#define FREERDP_SERVER_SHADOW_GFX_AV1_CAPS_H

#include <freerdp/config.h>

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/channels/rdpgfx.h>

#if defined(WITH_GFX_AV1)

/** @brief The 10-bit flags of an AV1 (RDPGFX_CAPVERSION_FRDP_1) caps confirm
 *
 *  The confirm starts as a copy of the client's set, so the two client bits
 *  (RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED, _NAMED) are cleared, and
 *  RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED is set only when the stream will be 10-bit: the client
 *  offered it, this server encodes it, and either the client named it or the server is set up
 *  for it (av1:bit-depth:10). The server's default (0) and av1:bit-depth:8 keep 8-bit for a
 *  client that did not name 10 (the PO, 2026-12-05: 8 by default until its cost is measured).
 *
 *  @param offered The flags of the client's FRDP_1 set
 *  @param confirm The flags the confirm has so far
 *  @param serverDepth rdpShadowServer::AV1BitDepth: 0, 8 or 10
 *  @param encodes10 This server has a 10-bit AV1 encoder for the chroma confirmed
 *  @param why Optional, a few words on the depth chosen (static text)
 *  @return confirm with the 10-bit flags set or cleared
 */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL UINT32 shadow_gfx_av1_confirm_flags(UINT32 offered, UINT32 confirm,
                                                  UINT32 serverDepth, BOOL encodes10,
                                                  const char** why);

#endif

#if defined(WITH_GFX_AV2)

/** @brief As shadow_gfx_av1_confirm_flags(), for an AV2 (RDPGFX_CAPVERSION_FRDP_2) confirm: the
 *  same three bits in AV2's own set, and av2:bit-depth for @p serverDepth
 *  (rdpShadowServer::AV2BitDepth); @p encodes10 a 10-bit AV2 encoder (libavm) */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL UINT32 shadow_gfx_av2_confirm_flags(UINT32 offered, UINT32 confirm,
                                                  UINT32 serverDepth, BOOL encodes10,
                                                  const char** why);

#endif

#endif /* FREERDP_SERVER_SHADOW_GFX_AV1_CAPS_H */
