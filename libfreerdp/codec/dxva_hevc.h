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

#ifndef FREERDP_LIB_CODEC_DXVA_HEVC_H
#define FREERDP_LIB_CODEC_DXVA_HEVC_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>

/** A GUID's fields, as Windows' GUID lays them out (so a GUID* converts), on every platform: the
 * table and its test need no Windows header. */
typedef struct
{
	UINT32 data1;
	UINT16 data2;
	UINT16 data3;
	BYTE data4[8];
} DXVA_HEVC_GUID;

/** The name of a DXVA HEVC decoder profile ("Main", "Main 10", "Main 4:4:4", ...), from the
 * DXVA_ModeHEVC_VLD_* GUIDs of dxva.h; nullptr for one that is no HEVC profile. */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL const char* dxva_hevc_profile_name(const DXVA_HEVC_GUID* guid);

/** The HEVC profiles among @p guids, by name, comma separated, in the order given ("Main,
 * Main 10, Main 4:4:4"); "none" when there is none. @return @p text */
FREERDP_LOCAL const char* dxva_hevc_profiles_text(const DXVA_HEVC_GUID* guids, size_t count,
                                                  char* text, size_t size);

/** The DXVA HEVC profile FFmpeg's D3D11VA asks for a stream of @p bitDepth (8, 10) and chroma
 * (@p i444: 4:4:4, else 4:2:0): "Main", "Main 10", "Main 4:4:4" or "Main 10 4:4:4". The 4:4:4
 * ones need an FFmpeg with D3D11VA HEVC RExt (WITH_FFMPEG_D3D11VA_HEVC444). */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL const char* dxva_hevc_wanted(UINT32 bitDepth, BOOL i444);

/** Whether @p guids has the profile dxva_hevc_wanted() names for @p bitDepth and @p i444. */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL dxva_hevc_decodes(const DXVA_HEVC_GUID* guids, size_t count, UINT32 bitDepth,
                                     BOOL i444);

/** The codec-aware forms (@p hevc: HEVC, else H.264). H.264's one profile is "H.264"
 * (DXVA_ModeH264_VLD_NoFGT, what FFmpeg's D3D11VA asks for); @p bitDepth and @p i444 count for
 * HEVC only (an RDP H.264 stream, AVC420 or each half of AVC444, is 4:2:0 8-bit). */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL const char* dxva_profile_name(BOOL hevc, const DXVA_HEVC_GUID* guid);

FREERDP_LOCAL const char* dxva_profiles_text(BOOL hevc, const DXVA_HEVC_GUID* guids, size_t count,
                                             char* text, size_t size);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL const char* dxva_wanted(BOOL hevc, UINT32 bitDepth, BOOL i444);

/** The GUID of the profile dxva_wanted() names (D3D12 Video Decode takes the same GUIDs). */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL const DXVA_HEVC_GUID* dxva_wanted_guid(BOOL hevc, UINT32 bitDepth, BOOL i444);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL dxva_decodes(BOOL hevc, const DXVA_HEVC_GUID* guids, size_t count,
                                UINT32 bitDepth, BOOL i444);

#endif /* FREERDP_LIB_CODEC_DXVA_HEVC_H */
