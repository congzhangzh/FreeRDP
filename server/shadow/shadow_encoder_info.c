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

#include <freerdp/config.h>

#include <string.h>

#include <winpr/assert.h>


#include "shadow_encoder_info.h"

static const char* const kindNames[SHADOW_ENCODER_KINDS] = { "AV2", "AV1", "HEVC", "H.264" };

static BOOL shadow_encoder_info_pick(SHADOW_ENCODER_NAMED* state,
                                     const FREERDP_ENCODE_INFO infos[SHADOW_ENCODER_KINDS],
                                     const BOOL valid[SHADOW_ENCODER_KINDS],
                                     ASTATS_ENCODER* named)
{
	WINPR_ASSERT(state);
	WINPR_ASSERT(infos);
	WINPR_ASSERT(valid);
	WINPR_ASSERT(named);

	/* the first kind whose pictures went up: the server sends one codec at a time */
	size_t active = SHADOW_ENCODER_KINDS;
	for (size_t x = 0; x < SHADOW_ENCODER_KINDS; x++)
	{
		if (!valid[x])
			continue;
		if ((active == SHADOW_ENCODER_KINDS) && (infos[x].frames > state->frames[x]) &&
		    infos[x].backend)
			active = x;
		state->frames[x] = infos[x].frames;
	}
	if (active == SHADOW_ENCODER_KINDS)
		return FALSE;

	const FREERDP_ENCODE_INFO* info = &infos[active];
	ASTATS_ENCODER e = WINPR_C_ARRAY_INIT;
	e.chroma = (UINT16)info->chroma;
	e.bitDepth = (BYTE)info->bitDepth;
	e.hardware = (BYTE)info->hardware;
	(void)_snprintf(e.codec, sizeof(e.codec), "%s", kindNames[active]);
	(void)_snprintf(e.backend, sizeof(e.backend), "%s", info->backend);
	*named = e;
	return TRUE;
}

static void shadow_encoder_info_line(const ASTATS_ENCODER* named, char* line, size_t size)
{
	WINPR_ASSERT(named);
	WINPR_ASSERT(line);
	const char* hardware = "unknown";
	if (named->hardware == FREERDP_DECODE_HARDWARE_YES)
		hardware = "hardware";
	else if (named->hardware == FREERDP_DECODE_HARDWARE_NO)
		hardware = "software";
	/* HEVC always names its depth, as Kvazaar's and x265's own lines did ("HEVC 8-bit encoder:
	 * Kvazaar (software)", which the kit's checks look for); the others only above 8 bits */
	char depth[16] = WINPR_C_ARRAY_INIT;
	if ((named->bitDepth > 8) || ((strcmp(named->codec, "HEVC") == 0) && (named->bitDepth > 0)))
		(void)_snprintf(depth, sizeof(depth), " %" PRIu8 "-bit", named->bitDepth);
	/* the same words as the codecs' own lines: "HEVC 4:4:4 10-bit encoder: Kvazaar (software)" */
	(void)_snprintf(line, size, "%s%s%s encoder: %s (%s)", named->codec,
	                (named->chroma == 444) ? " 4:4:4" : "", depth, named->backend, hardware);
}

static BOOL same(const ASTATS_ENCODER* a, const ASTATS_ENCODER* b)
{
	return (a->chroma == b->chroma) && (a->bitDepth == b->bitDepth) &&
	       (a->hardware == b->hardware) && (strcmp(a->codec, b->codec) == 0) &&
	       (strcmp(a->backend, b->backend) == 0);
}

BOOL shadow_encoder_info_update(SHADOW_ENCODER_NAMED* state,
                                const FREERDP_ENCODE_INFO infos[SHADOW_ENCODER_KINDS],
                                const BOOL valid[SHADOW_ENCODER_KINDS], char* line, size_t size)
{
	WINPR_ASSERT(state);
	WINPR_ASSERT(line);
	ASTATS_ENCODER named = WINPR_C_ARRAY_INIT;
	if (!shadow_encoder_info_pick(state, infos, valid, &named))
		return FALSE;
	if (state->known && same(&state->named, &named))
		return FALSE;
	shadow_encoder_info_line(&named, line, size);
	state->named = named;
	state->known = TRUE;
	state->told = FALSE;
	return TRUE;
}
