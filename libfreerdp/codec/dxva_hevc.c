/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC: the DXVA decoder profiles a GPU offers, by name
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

#include <stdio.h>
#include <string.h>

#include <winpr/assert.h>

#include "dxva_hevc.h"

/* dxva.h (llvm-mingw, Windows SDK): DXVA_ModeHEVC_VLD_* */
static const struct
{
	DXVA_HEVC_GUID guid;
	const char* name;
} profiles[] = {
	{ { 0x5b11d51b, 0x2f4c, 0x4452, { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } }, "Main" },
	{ { 0x107af0e0, 0xef1a, 0x4d19, { 0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13 } },
	  "Main 10" },
	{ { 0x0685b993, 0x3d8c, 0x43a0, { 0x8b, 0x28, 0xd7, 0x4c, 0x2d, 0x68, 0x99, 0xa4 } },
	  "Monochrome" },
	{ { 0x142a1d0f, 0x69dd, 0x4ec9, { 0x85, 0x91, 0xb1, 0x2f, 0xfc, 0xb9, 0x1a, 0x29 } },
	  "Monochrome 10" },
	{ { 0x1a72925f, 0x0c2c, 0x4f15, { 0x96, 0xfb, 0xb1, 0x7d, 0x14, 0x73, 0x60, 0x3f } },
	  "Main 12" },
	{ { 0x0bac4fe5, 0x1532, 0x4429, { 0xa8, 0x54, 0xf8, 0x4d, 0xe0, 0x49, 0x53, 0xdb } },
	  "Main 10 4:2:2" },
	{ { 0x55bcac81, 0xf311, 0x4093, { 0xa7, 0xd0, 0x1c, 0xbc, 0x0b, 0x84, 0x9b, 0xee } },
	  "Main 12 4:2:2" },
	{ { 0x4008018f, 0xf537, 0x4b36, { 0x98, 0xcf, 0x61, 0xaf, 0x8a, 0x2c, 0x1a, 0x33 } },
	  "Main 4:4:4" },
	{ { 0x9cc55490, 0xe37c, 0x4932, { 0x86, 0x84, 0x49, 0x20, 0xf9, 0xf6, 0x40, 0x9c } },
	  "Main 10 Ext" },
	{ { 0x0dabeffa, 0x4458, 0x4602, { 0xbc, 0x03, 0x07, 0x95, 0x65, 0x9d, 0x61, 0x7c } },
	  "Main 10 4:4:4" },
	{ { 0x9798634d, 0xfe9d, 0x48e5, { 0xb4, 0xda, 0xdb, 0xec, 0x45, 0xb3, 0xdf, 0x01 } },
	  "Main 12 4:4:4" },
	{ { 0xa4fbdbb0, 0xa113, 0x482b, { 0xa2, 0x32, 0x63, 0x5c, 0xc0, 0x69, 0x7f, 0x6d } },
	  "Main 16" },
};

/* dxva.h: DXVA_ModeH264_VLD_NoFGT (FFmpeg's DXVA2_ModeH264_E: Constrained Baseline, Main, High),
 * the profile FFmpeg's D3D11VA asks for an H.264 stream; an RDP AVC420 or AVC444 stream is
 * 4:2:0 8-bit H.264 (AVC444 sends two of them) */
static const struct
{
	DXVA_HEVC_GUID guid;
	const char* name;
} h264Profiles[] = {
	{ { 0x1b81be68, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } }, "H.264" },
};

static BOOL same(const DXVA_HEVC_GUID* a, const DXVA_HEVC_GUID* b)
{
	return (a->data1 == b->data1) && (a->data2 == b->data2) && (a->data3 == b->data3) &&
	       (memcmp(a->data4, b->data4, sizeof(a->data4)) == 0);
}

const char* dxva_profile_name(BOOL hevc, const DXVA_HEVC_GUID* guid)
{
	if (!guid)
		return nullptr;
	if (!hevc)
	{
		for (size_t x = 0; x < ARRAYSIZE(h264Profiles); x++)
		{
			if (same(guid, &h264Profiles[x].guid))
				return h264Profiles[x].name;
		}
		return nullptr;
	}
	for (size_t x = 0; x < ARRAYSIZE(profiles); x++)
	{
		if (same(guid, &profiles[x].guid))
			return profiles[x].name;
	}
	return nullptr;
}

const char* dxva_hevc_profile_name(const DXVA_HEVC_GUID* guid)
{
	return dxva_profile_name(TRUE, guid);
}

const char* dxva_profiles_text(BOOL hevc, const DXVA_HEVC_GUID* guids, size_t count, char* text,
                               size_t size)
{
	WINPR_ASSERT(text);
	WINPR_ASSERT(size > 0);
	text[0] = '\0';
	size_t used = 0;
	for (size_t x = 0; guids && (x < count); x++)
	{
		const char* name = dxva_profile_name(hevc, &guids[x]);
		if (!name)
			continue;
		const int rc = snprintf(&text[used], size - used, "%s%s", (used > 0) ? ", " : "", name);
		if ((rc < 0) || ((size_t)rc >= size - used))
		{
			text[used] = '\0'; /* the last whole name, not a part of the next */
			break;
		}
		used += (size_t)rc;
	}
	if (used == 0)
		(void)snprintf(text, size, "none");
	return text;
}

const char* dxva_hevc_profiles_text(const DXVA_HEVC_GUID* guids, size_t count, char* text,
                                    size_t size)
{
	return dxva_profiles_text(TRUE, guids, count, text, size);
}

/* profiles[]: Main, Main 10, Main 4:4:4, Main 10 4:4:4 (FFmpeg's dxva2.c asks for these);
 * H.264: one profile for every stream RDP sends */
static const DXVA_HEVC_GUID* wanted(BOOL hevc, UINT32 bitDepth, BOOL i444)
{
	if (!hevc)
		return &h264Profiles[0].guid;
	if (i444)
		return (bitDepth > 8) ? &profiles[9].guid : &profiles[7].guid;
	return (bitDepth > 8) ? &profiles[1].guid : &profiles[0].guid;
}

const DXVA_HEVC_GUID* dxva_wanted_guid(BOOL hevc, UINT32 bitDepth, BOOL i444)
{
	return wanted(hevc, bitDepth, i444);
}

const char* dxva_wanted(BOOL hevc, UINT32 bitDepth, BOOL i444)
{
	return dxva_profile_name(hevc, wanted(hevc, bitDepth, i444));
}

const char* dxva_hevc_wanted(UINT32 bitDepth, BOOL i444)
{
	return dxva_wanted(TRUE, bitDepth, i444);
}

BOOL dxva_decodes(BOOL hevc, const DXVA_HEVC_GUID* guids, size_t count, UINT32 bitDepth, BOOL i444)
{
	const DXVA_HEVC_GUID* want = wanted(hevc, bitDepth, i444);
	for (size_t x = 0; guids && (x < count); x++)
	{
		if (same(&guids[x], want))
			return TRUE;
	}
	return FALSE;
}

BOOL dxva_hevc_decodes(const DXVA_HEVC_GUID* guids, size_t count, UINT32 bitDepth, BOOL i444)
{
	return dxva_decodes(TRUE, guids, count, bitDepth, i444);
}
