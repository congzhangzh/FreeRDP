/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC decoding with D3D11VA: what the GPU offers, before FFmpeg is asked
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

#ifndef FREERDP_LIB_CODEC_H264_D3D11VA_H
#define FREERDP_LIB_CODEC_H264_D3D11VA_H

#include <winpr/wtypes.h>
#include <winpr/wlog.h>

#include <freerdp/api.h>

/** What the GPU behind FFmpeg's D3D11VA device decodes of HEVC or H.264 (ID3D11VideoDevice's
 *  decoder profiles), and its name. @p device and @p videoDevice: AVD3D11VADeviceContext's
 *  ID3D11Device and ID3D11VideoDevice (void* here, so this header needs no Windows one).
 *  @param hevc HEVC, else H.264 (@p bitDepth and @p i444 count for HEVC only)
 *  @param adapter the adapter's name, UTF-8 ("" when it does not say)
 *  @param profiles the codec's profiles by name ("Main, Main 10, Main 4:4:4"; "H.264"; "none")
 *  @return TRUE when it has the profile FFmpeg's D3D11VA decodes the stream with
 *          (dxva_wanted(): H.264; HEVC Main, Main 10, Main 4:4:4, Main 10 4:4:4) */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL h264_d3d11va_probe(void* device, void* videoDevice, BOOL hevc, UINT32 bitDepth,
                                      BOOL i444, char* adapter, size_t adapterSize, char* profiles,
                                      size_t profilesSize);

#endif /* FREERDP_LIB_CODEC_H264_D3D11VA_H */
