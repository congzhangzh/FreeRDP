/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The encoder of a connection: named once, again only when it changes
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

#include <stdio.h>
#include <string.h>

#include "../shadow_encoder_info.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

static void set(FREERDP_ENCODE_INFO* info, const char* backend, FREERDP_DECODE_HARDWARE hardware,
                UINT32 chroma, UINT32 bitDepth, UINT64 frames)
{
	info->backend = backend;
	info->hardware = hardware;
	info->chroma = chroma;
	info->bitDepth = bitDepth;
	info->frames = frames;
}

int TestShadowEncoderInfo(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	SHADOW_ENCODER_NAMED state = WINPR_C_ARRAY_INIT;
	FREERDP_ENCODE_INFO infos[SHADOW_ENCODER_KINDS] = WINPR_C_ARRAY_INIT;
	BOOL valid[SHADOW_ENCODER_KINDS] = WINPR_C_ARRAY_INIT;
	char line[192] = WINPR_C_ARRAY_INIT;

	/* nothing encoded yet: nothing to say */
	valid[SHADOW_ENCODER_HEVC] = TRUE;
	valid[SHADOW_ENCODER_H264] = TRUE;
	set(&infos[SHADOW_ENCODER_HEVC], "Kvazaar", FREERDP_DECODE_HARDWARE_NO, 444, 10, 0);
	set(&infos[SHADOW_ENCODER_H264], "OpenH264", FREERDP_DECODE_HARDWARE_NO, 420, 8, 0);
	CHECK(!shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));
	CHECK(!state.known);

	/* the first pictures: one line, his host's session as it should have read */
	infos[SHADOW_ENCODER_HEVC].frames = 3;
	CHECK(shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));
	CHECK(strcmp(line, "HEVC 4:4:4 10-bit encoder: Kvazaar (software)") == 0);
	CHECK(state.known && !state.told);
	CHECK((state.named.chroma == 444) && (state.named.bitDepth == 10) &&
	      (state.named.hardware == FREERDP_DECODE_HARDWARE_NO));
	CHECK((strcmp(state.named.codec, "HEVC") == 0) && (strcmp(state.named.backend, "Kvazaar") == 0));
	state.told = TRUE;

	/* more pictures, the same encoder (and a second monitor's context like it): no new line */
	for (UINT64 x = 4; x < 10; x++)
	{
		infos[SHADOW_ENCODER_HEVC].frames = x;
		CHECK(!shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));
	}
	CHECK(state.told);

	/* a period without pictures: nothing */
	CHECK(!shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));

	/* 8-bit HEVC names its depth too: the kit's checks look for Kvazaar's own words
	 * (test/linux-host/inside.sh, kit.yml: "HEVC 8-bit encoder: Kvazaar (software)") */
	infos[SHADOW_ENCODER_HEVC].chroma = 420;
	infos[SHADOW_ENCODER_HEVC].bitDepth = 8;
	infos[SHADOW_ENCODER_HEVC].frames = 20;
	CHECK(shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));
	CHECK(strcmp(line, "HEVC 8-bit encoder: Kvazaar (software)") == 0);
	infos[SHADOW_ENCODER_HEVC].chroma = 444;
	infos[SHADOW_ENCODER_HEVC].frames = 21;
	CHECK(shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));
	CHECK(strcmp(line, "HEVC 4:4:4 8-bit encoder: Kvazaar (software)") == 0);
	infos[SHADOW_ENCODER_HEVC].chroma = 420;
	infos[SHADOW_ENCODER_HEVC].bitDepth = 10;
	infos[SHADOW_ENCODER_HEVC].frames = 22;
	CHECK(shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));
	CHECK(strcmp(line, "HEVC 10-bit encoder: Kvazaar (software)") == 0);

	/* the server goes over to H.264 (AVC444): a new line, and the client is told again */
	infos[SHADOW_ENCODER_H264].chroma = 444;
	infos[SHADOW_ENCODER_H264].frames = 2;
	CHECK(shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));
	CHECK(strcmp(line, "H.264 4:4:4 encoder: OpenH264 (software)") == 0);
	CHECK(!state.told);

	/* AV1 in hardware, a context that has no backend yet is passed over */
	valid[SHADOW_ENCODER_AV1] = TRUE;
	valid[SHADOW_ENCODER_AV2] = TRUE;
	set(&infos[SHADOW_ENCODER_AV2], nullptr, FREERDP_DECODE_HARDWARE_UNKNOWN, 420, 8, 5);
	set(&infos[SHADOW_ENCODER_AV1], "Media Foundation", FREERDP_DECODE_HARDWARE_YES, 420, 8, 1);
	CHECK(shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));
	CHECK(strcmp(line, "AV1 encoder: Media Foundation (hardware)") == 0);

	/* its fallback to libaom: a new line */
	set(&infos[SHADOW_ENCODER_AV1], "libaom", FREERDP_DECODE_HARDWARE_NO, 420, 8, 2);
	CHECK(shadow_encoder_info_update(&state, infos, valid, line, sizeof(line)));
	CHECK(strcmp(line, "AV1 encoder: libaom (software)") == 0);
	return 0;
}
