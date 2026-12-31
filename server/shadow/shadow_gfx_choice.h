/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: which of a client's GFX capability sets is confirmed, and with it the codec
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

#ifndef FREERDP_SERVER_SHADOW_GFX_CHOICE_H
#define FREERDP_SERVER_SHADOW_GFX_CHOICE_H

#include <freerdp/config.h>

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/settings.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/server/shadow.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** The codec switches of one connection (the FreeRDP_Gfx* settings and RemoteFxCodec) */
	typedef struct
	{
		BOOL h264;
		BOOL avc444;
		BOOL avc444v2;
		BOOL progressive;
		BOOL progressiveV2;
		BOOL rfx;
		BOOL planar;
		BOOL smallCache;
		BOOL thinClient;
		BOOL av1;
		UINT32 av1Profile;
		BOOL av2;
		UINT32 av2Profile;
		BOOL hevc;
		BOOL hevc444;
	} SHADOW_GFX_SWITCHES;

	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL shadow_gfx_switches_get(const rdpSettings* settings,
	                                                                SHADOW_GFX_SWITCHES* switches);
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL
	shadow_gfx_switches_set(rdpSettings* settings, const SHADOW_GFX_SWITCHES* switches);

	/** What the server may send one client */
	typedef struct
	{
		/** the connection's switches as they were before its first advertise. Never what an
		 *  advertise left of them: a codec one offer lacks is not off for the next */
		SHADOW_GFX_SWITCHES ceiling;
		UINT32 capsFilter;                                   /**< FreeRDP_GfxCapsFilter */
		SHADOW_GFX_CODEC codecOrder[SHADOW_GFX_CODEC_COUNT]; /**< /gfx-codec-order */
		BOOL followClientOrder; /**< rdpShadowServer::GfxFollowClientCapsOrder */
		BOOL hevcNamed444;      /**< rdpShadowServer::GfxHevc444Named */
		BOOL hevcOpen444;       /**< rdpShadowServer::GfxHevcOpen444 */
		UINT32 hevcDepth;       /**< the bit depths of the server's options */
		UINT32 av1Depth;
		UINT32 av2Depth;
		/** whether this server encodes a form (FREERDP_CODEC_*) */
		BOOL (*encodes)(void* arg, UINT32 codec);
		void* arg;
	} SHADOW_GFX_SERVER;

	typedef struct
	{
		RDPGFX_CAPSET caps;      /**< to confirm, with CHANNEL_RC_OK and no refusal */
		UINT32 hevcFlags;        /**< the client's FRDP_3 flags */
		SHADOW_GFX_SWITCHES use; /**< the connection's switches with that confirm */
		const char* refusal;     /**< why a form the client named can't be sent, else nullptr */
	} SHADOW_GFX_CHOICE;

	/** Chooses for a client's advertise. Nothing of the connection is changed, so the answer to
	 *  the login and to a later change is the same and may also be thrown away.
	 *  @return CHANNEL_RC_OK with choice filled (look at refusal first),
	 *  CHANNEL_RC_UNSUPPORTED_VERSION when no set can be confirmed, ERROR_BAD_PROFILE for an AV1 or
	 *  AV2 profile of the server that is none */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT shadow_gfx_choose(const SHADOW_GFX_SERVER* server,
	                                                          const RDPGFX_CAPSET* sets,
	                                                          UINT32 count,
	                                                          SHADOW_GFX_CHOICE* choice);

	/** Every form (FREERDP_CODEC_*) of the video codecs in forms: an encoder that broke in one form
	 *  is not trusted with another one */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32 shadow_gfx_codec_forms(UINT32 forms);

	/** Chooses again from a client's advertise when its encoder broke in the session: as
	 *  shadow_gfx_choose, without the codecs of broken (FREERDP_CODEC_*).
	 *  @return FALSE when no video codec is left that both ends can do */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL shadow_gfx_choose_next(const SHADOW_GFX_SERVER* server,
	                                                               const RDPGFX_CAPSET* sets,
	                                                               UINT32 count, UINT32 broken,
	                                                               SHADOW_GFX_CHOICE* choice);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_GFX_CHOICE_H */
