/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * H.264 and HEVC decoding with D3D12 Video Decode: what the GPU offers, before FFmpeg is asked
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

#ifndef FREERDP_LIB_CODEC_H264_D3D12VA_DECODE_H
#define FREERDP_LIB_CODEC_H264_D3D12VA_DECODE_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>

/** Whether the GPU behind FFmpeg's D3D12VA device decodes a 4:2:0 stream of this codec, depth
 *  and size (ID3D12VideoDevice::CheckFeatureSupport, D3D12_FEATURE_VIDEO_DECODE_SUPPORT, the
 *  profile FFmpeg asks for: H.264, HEVC Main or Main 10), and its name. 4:4:4 is never asked:
 *  FFmpeg 8.1's D3D12VA decodes no HEVC RExt.
 *  @param videoDevice AVD3D12VADeviceContext's ID3D12VideoDevice (void* here, so this header
 *         needs no Windows one)
 *  @param hevc HEVC, else H.264 (@p bitDepth counts for HEVC only)
 *  @param adapterIndex the GPU of @p videoDevice: its IDXGIFactory1::EnumAdapters1 place, the
 *         device string FFmpeg was given (0 when it was given none)
 *  @param adapter that GPU's name (UTF-8, "" when it does not say)
 *  @return TRUE when the GPU says it decodes it */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL h264_d3d12va_decode_probe(void* videoDevice, BOOL hevc, UINT32 bitDepth,
                                             UINT32 width, UINT32 height, UINT adapterIndex,
                                             char* adapter, size_t adapterSize);

#endif /* FREERDP_LIB_CODEC_H264_D3D12VA_DECODE_H */
