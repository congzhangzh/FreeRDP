/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The DXVA HEVC profiles by name: what the D3D11VA probe says a GPU decodes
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

#include "../dxva_hevc.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

/* dxva.h's DXVA_ModeHEVC_VLD_Main, _Main10, _Main_444, _Main10_444, and H.264's
 * DXVA_ModeH264_VLD_NoFGT */
static const DXVA_HEVC_GUID main8 = { 0x5b11d51b,
	                                  0x2f4c,
	                                  0x4452,
	                                  { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } };
static const DXVA_HEVC_GUID main10 = { 0x107af0e0,
	                                   0xef1a,
	                                   0x4d19,
	                                   { 0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13 } };
static const DXVA_HEVC_GUID main444 = { 0x4008018f,
	                                    0xf537,
	                                    0x4b36,
	                                    { 0x98, 0xcf, 0x61, 0xaf, 0x8a, 0x2c, 0x1a, 0x33 } };
static const DXVA_HEVC_GUID main10_444 = {
	0x0dabeffa, 0x4458, 0x4602, { 0xbc, 0x03, 0x07, 0x95, 0x65, 0x9d, 0x61, 0x7c }
};
static const DXVA_HEVC_GUID h264 = { 0x1b81be68,
	                                 0xa0c7,
	                                 0x11d3,
	                                 { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };

int TestFreeRDPCodecDxvaHevc(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	char text[128] = WINPR_C_ARRAY_INIT;

	CHECK(strcmp(dxva_hevc_profile_name(&main8), "Main") == 0);
	CHECK(strcmp(dxva_hevc_profile_name(&main10), "Main 10") == 0);
	CHECK(strcmp(dxva_hevc_profile_name(&main444), "Main 4:4:4") == 0);
	CHECK(dxva_hevc_profile_name(&h264) == nullptr);
	CHECK(dxva_hevc_profile_name(nullptr) == nullptr);

	/* a GPU with H.264, HEVC Main and Main 4:4:4: 8 bits decode, 10 do not */
	const DXVA_HEVC_GUID gpu[] = { h264, main8, main444 };
	CHECK(strcmp(dxva_hevc_profiles_text(gpu, ARRAYSIZE(gpu), text, sizeof(text)),
	             "Main, Main 4:4:4") == 0);
	CHECK(dxva_hevc_decodes(gpu, ARRAYSIZE(gpu), 8, FALSE));
	CHECK(!dxva_hevc_decodes(gpu, ARRAYSIZE(gpu), 10, FALSE));
	/* ... and 4:4:4 8 bits (Main 4:4:4), not 10 (Main 10 4:4:4) */
	CHECK(dxva_hevc_decodes(gpu, ARRAYSIZE(gpu), 8, TRUE));
	CHECK(!dxva_hevc_decodes(gpu, ARRAYSIZE(gpu), 10, TRUE));

	/* Main 10 alone: 10 bits only (FFmpeg asks Main for an 8-bit stream), no 4:4:4 */
	const DXVA_HEVC_GUID ten[] = { main10 };
	CHECK(dxva_hevc_decodes(ten, ARRAYSIZE(ten), 10, FALSE));
	CHECK(!dxva_hevc_decodes(ten, ARRAYSIZE(ten), 8, FALSE));
	CHECK(!dxva_hevc_decodes(ten, ARRAYSIZE(ten), 10, TRUE));

	/* Main 10 4:4:4 alone (an RTX 5070 has it, with Main 4:4:4): 4:4:4 10 bits only */
	const DXVA_HEVC_GUID ten444[] = { main10_444 };
	CHECK(strcmp(dxva_hevc_profiles_text(ten444, ARRAYSIZE(ten444), text, sizeof(text)),
	             "Main 10 4:4:4") == 0);
	CHECK(dxva_hevc_decodes(ten444, ARRAYSIZE(ten444), 10, TRUE));
	CHECK(!dxva_hevc_decodes(ten444, ARRAYSIZE(ten444), 8, TRUE));
	CHECK(!dxva_hevc_decodes(ten444, ARRAYSIZE(ten444), 10, FALSE));

	/* the profile each stream asks for, by name */
	CHECK(strcmp(dxva_hevc_wanted(8, FALSE), "Main") == 0);
	CHECK(strcmp(dxva_hevc_wanted(10, FALSE), "Main 10") == 0);
	CHECK(strcmp(dxva_hevc_wanted(8, TRUE), "Main 4:4:4") == 0);
	CHECK(strcmp(dxva_hevc_wanted(10, TRUE), "Main 10 4:4:4") == 0);

	/* no HEVC at all, or nothing */
	const DXVA_HEVC_GUID none[] = { h264 };
	CHECK(strcmp(dxva_hevc_profiles_text(none, ARRAYSIZE(none), text, sizeof(text)), "none") == 0);
	CHECK(strcmp(dxva_hevc_profiles_text(nullptr, 0, text, sizeof(text)), "none") == 0);
	CHECK(!dxva_hevc_decodes(nullptr, 0, 8, FALSE));

	/* a list longer than the text: cut at a whole name */
	char small[12] = WINPR_C_ARRAY_INIT;
	const DXVA_HEVC_GUID many[] = { main8, main10, main444 };
	CHECK(strcmp(dxva_hevc_profiles_text(many, ARRAYSIZE(many), small, sizeof(small)), "Main") == 0);

	/* H.264 (the codec-aware forms): one profile, whatever the depth and chroma asked; HEVC's
	 * profiles are no H.264 one and the other way round */
	CHECK(strcmp(dxva_profile_name(FALSE, &h264), "H.264") == 0);
	CHECK(dxva_profile_name(FALSE, &main8) == nullptr);
	CHECK(strcmp(dxva_profile_name(TRUE, &main8), "Main") == 0);
	CHECK(strcmp(dxva_wanted(FALSE, 8, FALSE), "H.264") == 0);
	CHECK(strcmp(dxva_wanted(TRUE, 10, TRUE), "Main 10 4:4:4") == 0);
	CHECK(strcmp(dxva_profiles_text(FALSE, gpu, ARRAYSIZE(gpu), text, sizeof(text)), "H.264") == 0);
	CHECK(strcmp(dxva_profiles_text(TRUE, gpu, ARRAYSIZE(gpu), text, sizeof(text)),
	             "Main, Main 4:4:4") == 0);
	CHECK(dxva_decodes(FALSE, gpu, ARRAYSIZE(gpu), 8, FALSE));
	CHECK(dxva_decodes(FALSE, none, ARRAYSIZE(none), 8, FALSE));
	CHECK(dxva_decodes(TRUE, gpu, ARRAYSIZE(gpu), 8, FALSE));
	/* a GPU with HEVC only (no H.264): H.264 declines, its text says "none" */
	CHECK(!dxva_decodes(FALSE, many, ARRAYSIZE(many), 8, FALSE));
	CHECK(strcmp(dxva_profiles_text(FALSE, many, ARRAYSIZE(many), text, sizeof(text)), "none") ==
	      0);
	CHECK(!dxva_decodes(FALSE, nullptr, 0, 8, FALSE));
	return 0;
}
