/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * What the server can encode: probed in the background, told to each client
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

#ifndef FREERDP_SERVER_SHADOW_ABILITIES_H
#define FREERDP_SERVER_SHADOW_ABILITIES_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/channels/astats.h>
#include <freerdp/codec/codec_system.h>
#include <freerdp/server/shadow.h>

/* the server's settings that decide which abilities are offered (ASTATS_ABILITY_ON) */
typedef struct
{
	BOOL av2;
	BOOL av2High; /* profile 1: 4:4:4 too */
	BOOL av1;
	BOOL av1High;
	BOOL hevc;
	BOOL hevc444;
	BOOL hevc10; /* hevc:bit-depth 10 */
	BOOL av110;  /* av1:bit-depth not 8: a client may get 10-bit AV1 (named, or bit-depth:10) */
	BOOL av210;  /* av2:bit-depth not 8: the same for AV2 */
	BOOL h264;
	BOOL avc444; /* AVC444 or AVC444v2 */
} SHADOW_ABILITY_SWITCHES;

typedef struct
{
	ASTATS_ABILITY list[ASTATS_MAX_ABILITIES];
	size_t count;
} SHADOW_ABILITY_LIST;

#ifdef __cplusplus
extern "C"
{
#endif

	/** the ASTATS_ABILITY_* flags of codec ("AV2", "AV1", "HEVC", "H.264") at chroma and
	 *  bitDepth under switches. Pure: tested alone. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BYTE shadow_abilities_flags(const SHADOW_ABILITY_SWITCHES* switches,
	                                          const char* codec, UINT16 chroma, BYTE bitDepth);

	/** TRUE when a and b list the same abilities in the same order. Pure: tested alone. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_abilities_same(const SHADOW_ABILITY_LIST* a,
	                                         const SHADOW_ABILITY_LIST* b);

	/** Two entries per form (docs/codec-system.md: 14 forms), the hardware round then the
	 *  software round (ASTATS_ABILITY encoder.hardware 2, then 1): the backend a session would
	 *  use in that round with what it runs on, or no backend and why none takes the form, as
	 *  answers says. Pure: tested alone. */
	FREERDP_LOCAL void shadow_abilities_add_form(SHADOW_ABILITY_LIST* list,
	                                             const SHADOW_ABILITY_SWITCHES* switches,
	                                             const FREERDP_CODEC_FORM* form,
	                                             const FREERDP_CODEC_ROUND_ANSWER answers[2]);

	/** Every form's two rounds, with the probe of the server's /codec-list
	 *  (freerdp_codec_form_rounds: it opens the real encoders, the same try as a session's).
	 *  Slow (up to seconds with hardware encoders): never on a client's path. */
	FREERDP_LOCAL void shadow_abilities_probe(const rdpShadowServer* server,
	                                          SHADOW_ABILITY_LIST* list);

	/** Starts the probe thread: one probe at once, then again at most every 60 s while clients
	 *  are connected; a list that changed is told again. FALSE only without memory. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_abilities_start(rdpShadowServer* server);

	FREERDP_LOCAL void shadow_abilities_stop(rdpShadowServer* server);

	/** At each pass of the client's loop, cheap: tells the client the list over
	 *  FreeRDP::Advanced::Stats once its channel is open and the probe has ended, and again
	 *  when the list changed. */
	FREERDP_LOCAL void shadow_abilities_check(rdpShadowClient* client);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_ABILITIES_H */
