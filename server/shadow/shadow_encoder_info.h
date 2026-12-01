/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The encoder of a connection's frames: named once in the log, and told to the client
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

#ifndef FREERDP_SERVER_SHADOW_ENCODER_INFO_H
#define FREERDP_SERVER_SHADOW_ENCODER_INFO_H

#include <winpr/wtypes.h>

#include <freerdp/codec/decode_result.h>
#include <freerdp/api.h>
#include <freerdp/channels/astats.h>
#include <freerdp/server/shadow.h>

/* the video encoder kinds a connection can have, looked at in this order */
typedef enum
{
	SHADOW_ENCODER_AV2,
	SHADOW_ENCODER_AV1,
	SHADOW_ENCODER_HEVC,
	SHADOW_ENCODER_H264,
	SHADOW_ENCODER_KINDS
} SHADOW_ENCODER_KIND;

/* what was named, per connection (rdpShadowEncoder::encoderNamed) */
typedef struct
{
	BOOL known;    /* an encoder was named */
	BOOL told;     /* ... and the client was told (ASTATS_PDU_ENCODER) */
	ASTATS_ENCODER named;
	UINT64 frames[SHADOW_ENCODER_KINDS]; /* each context's pictures at the last look */
} SHADOW_ENCODER_NAMED;

#ifdef __cplusplus
extern "C"
{
#endif

	/** One look at the encoders: the one whose pictures went up since the last look is the
	 *  connection's. infos holds each kind's FREERDP_ENCODE_INFO, valid[] whether it has one.
	 *  @return TRUE when it is new or changed (state->named holds it, state->told is FALSE),
	 *  and line says it: "HEVC 4:4:4 10-bit encoder: Kvazaar (software)". Pure: tested alone. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_encoder_info_update(SHADOW_ENCODER_NAMED* state,
	                                              const FREERDP_ENCODE_INFO infos[SHADOW_ENCODER_KINDS],
	                                              const BOOL valid[SHADOW_ENCODER_KINDS],
	                                              char* line, size_t size);

	/** At each pass of the client's loop (shadow_client_gfx_stats), cheap: names the encoder in
	 *  the log when it is new or changed (at its first picture), and tells the client over
	 *  FreeRDP::Advanced::Stats once its channel is open. */
	FREERDP_LOCAL void shadow_encoder_info_check(rdpShadowClient* client);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_ENCODER_INFO_H */
