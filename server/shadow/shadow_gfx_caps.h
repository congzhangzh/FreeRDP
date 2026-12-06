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

#ifndef FREERDP_SERVER_SHADOW_GFX_CAPS_H
#define FREERDP_SERVER_SHADOW_GFX_CAPS_H

#include <freerdp/config.h>

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/channels/rdpgfx.h>

/* HEVC (RDPGFX_CAPVERSION_112 and later, the HEVC caps flags) exists only with WITH_GFX_AZURE */
#if defined(WITH_GFX_AZURE)

/** @brief The HEVC flags of a GFX caps confirm
 *
 *  RDPGFX_CAPS_FLAG_HEVC_ENABLE only when the client offered it in this capability set and the
 *  server takes HEVC (on, with an encoder); RDPGFX_CAPS_FLAG_HEVC_I444 the same way, with HEVC.
 *
 *  @param offered The flags of the client's capability set
 *  @param confirm The flags the confirm has so far
 *  @param hevc The server takes HEVC 4:2:0
 *  @param hevc444 The server takes HEVC 4:4:4
 *  @return confirm with its HEVC flags set or cleared
 */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL UINT32 shadow_gfx_hevc_confirm_flags(UINT32 offered, UINT32 confirm, BOOL hevc,
                                                   BOOL hevc444);

/** @brief Whether the server sends HEVC to a client
 *
 *  HEVC needs capability version 11.2 or later and a confirm with RDPGFX_CAPS_FLAG_HEVC_ENABLE;
 *  AVC may be on as well (the client's fallback), the server's codec order picks between them.
 *  4:4:4 alone needs version 11.5.
 *
 *  @param version The confirmed capability version
 *  @param confirm The confirmed flags
 *  @param hevc The client's HEVC 4:2:0 is on
 *  @param hevc444 The client's HEVC 4:4:4 is on
 *  @return TRUE when the frames go out as HEVC
 */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL shadow_gfx_hevc_used(UINT32 version, UINT32 confirm, BOOL hevc, BOOL hevc444);

/** The chroma of /gfx-hevc (on) for a client that leaves it open (the owner, 2026-12-02): 4:4:4
 *  whenever some encoder makes it, under the server's ceiling (/gfx-hevc:i420, checked in
 *  shadow_gfx_hevc_chroma()). Hardware first picks only the encoder (VideoToolbox when it makes
 *  4:4:4, else Kvazaar), never a lower chroma: a hardware encoder of 4:2:0 alone changes nothing.
 *  @param any444 some encoder makes HEVC 4:4:4
 *  @return TRUE for 4:4:4 */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL shadow_gfx_hevc_open_444(BOOL any444);

/** Whether a client named HEVC 4:4:4.
 *  With an RDPGFX_CAPVERSION_FRDP_3 set carrying RDPGFX_CAPS_FLAG_HEVC_NAMING the client says
 *  it: RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED and an 11.5 set with HEVC 4:4:4 offered; without the
 *  flag the chroma is open.
 *  Without one (a client that does not know FRDP_3, or one before 3.35.0 whose FRDP_3 only said
 *  10-bit) it is inferred from the offer: HEVC only in
 *  11.5 sets that carry RDPGFX_CAPS_FLAG_HEVC_I444 (a FreeRDP client's strict /gfx:HEVC:i444
 *  keeps only those); a client that leaves the chroma open also offers HEVC in an 11.2 or 11.3
 *  set or an 11.5 set without 4:4:4.
 *  @param fromFrdp3 set to TRUE when the client said it (FRDP_3 with
 *  RDPGFX_CAPS_FLAG_HEVC_NAMING), FALSE when inferred; may be
 *  nullptr */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL shadow_gfx_hevc_client_named_444(const RDPGFX_CAPSET* sets, size_t count,
                                                    BOOL* fromFrdp3);

/** which level decided a client's HEVC chroma (the owner, 2026-12-02: the client's named form >
 *  the server's switches and ceilings > what the build has > the runtime probe, hardware first,
 *  only for what is still open) */
typedef enum
{
	SHADOW_HEVC_CHROMA_CLIENT_420,     /**< the client offers no 11.5 set with 4:4:4: 4:2:0 */
	SHADOW_HEVC_CHROMA_SERVER_CEILING, /**< /gfx-hevc:i420, or 4:4:4 off: 4:2:0 */
	SHADOW_HEVC_CHROMA_NO_ENCODER,     /**< no encoder in this build makes 4:4:4: 4:2:0 */
	SHADOW_HEVC_CHROMA_SERVER_NAMED,   /**< /gfx-hevc:i444: 4:4:4 */
	SHADOW_HEVC_CHROMA_CLIENT_NAMED,   /**< the client named 4:4:4: 4:4:4 */
	SHADOW_HEVC_CHROMA_RUNTIME         /**< open: 4:4:4 (shadow_gfx_hevc_open_444()), its encoder
	                                    *   the start's probe, hardware first */
} SHADOW_HEVC_CHROMA_WHY;

/** whether a client offers HEVC 4:4:4 at all: an 11.5 set with RDPGFX_CAPS_FLAG_HEVC_ENABLE and
 *  RDPGFX_CAPS_FLAG_HEVC_I444 */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL shadow_gfx_hevc_client_offers_444(const RDPGFX_CAPSET* sets, size_t count);

/** The HEVC chroma the server confirms to one client, and why.
 *  @param clientOffers444 shadow_gfx_hevc_client_offers_444(): without it, 4:2:0
 *  @param ceiling444 the server takes 4:4:4 (FreeRDP_GfxCodecHEVC444, not /gfx-hevc:i420)
 *  @param serverNamed444 /gfx-hevc:i444
 *  @param any444 some encoder makes 4:4:4
 *  @param clientNamed444 shadow_gfx_hevc_client_named_444()
 *  @param open444 the start's choice for an open chroma (shadow_gfx_hevc_open_444())
 *  @return TRUE for 4:4:4 */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL shadow_gfx_hevc_chroma(BOOL clientOffers444, BOOL ceiling444,
                                          BOOL serverNamed444, BOOL any444, BOOL clientNamed444,
                                          BOOL open444, SHADOW_HEVC_CHROMA_WHY* why);

/** the log's words for a SHADOW_HEVC_CHROMA_WHY */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL const char* shadow_gfx_hevc_chroma_why_str(SHADOW_HEVC_CHROMA_WHY why);

/** Why the HEVC form a client named can't be sent, or nullptr (the owner, 2026-12-02 and
 *  2026-12-06: a named form is sent or the session refused with the reason, never lowered; a
 *  form left open is the server's choice). Named: HEVC 4:4:4 (shadow_gfx_hevc_client_named_444()),
 *  or a chroma or depth in an FRDP_3 set with RDPGFX_CAPS_FLAG_HEVC_NAMING.
 *  @param hevcFlags the client's FRDP_3 flags (shadow_caps_hevc_flags())
 *  @param clientNamed444 shadow_gfx_hevc_client_named_444()
 *  @param hevc444 the chroma shadow_gfx_hevc_chroma() chose
 *  @param encodesHevc this server encodes HEVC at all
 *  @param serverDepth the server's HEVC bit depth (8 or 10)
 *  @param encodes10 an encoder makes 10-bit HEVC in that chroma
 *  @return a sentence for the log and the refusal, static */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL const char* shadow_gfx_hevc_named_refusal(UINT32 hevcFlags, BOOL clientNamed444,
                                                        BOOL hevc444, BOOL encodesHevc,
                                                        UINT32 serverDepth, BOOL encodes10);

#endif /* WITH_GFX_AZURE */

#endif /* FREERDP_SERVER_SHADOW_GFX_CAPS_H */
