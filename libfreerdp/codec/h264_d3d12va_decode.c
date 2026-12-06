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

/* before any header that pulls in the COM interfaces */
#ifndef COBJMACROS
#define COBJMACROS
#endif

#include <freerdp/config.h>

#include <string.h>

#include <winpr/assert.h>

#include <windows.h>
#include <dxgi.h>
#include <d3d12.h>
#include <d3d12video.h>

#include "dxva_hevc.h"
#include "h264_d3d12va_decode.h"

/* DXVA_HEVC_GUID is GUID's layout: D3D12_VIDEO_DECODE_PROFILE_H264, _HEVC_MAIN and _HEVC_MAIN10
 * are the DXVA GUIDs of the same names */
WINPR_STATIC_ASSERT(sizeof(DXVA_HEVC_GUID) == sizeof(GUID));

/* the name of the GPU at EnumAdapters1 place @p index (FFmpeg's device string; 0 when it was
 * given none) */
static void adapter_name(UINT index, char* adapter, size_t size)
{
	adapter[0] = '\0';
	IDXGIFactory1* factory = nullptr;
	if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void**)&factory)) || !factory)
		return;
	IDXGIAdapter1* a = nullptr;
	DXGI_ADAPTER_DESC1 desc = WINPR_C_ARRAY_INIT;
	if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, index, &a)) && a &&
	    SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &desc)))
	{
		if (WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, adapter, (int)size, nullptr,
		                        nullptr) <= 0)
			adapter[0] = '\0';
	}
	if (a)
		IDXGIAdapter1_Release(a);
	IDXGIFactory1_Release(factory);
}

BOOL h264_d3d12va_decode_probe(void* videoDevice, BOOL hevc, UINT32 bitDepth, UINT32 width,
                               UINT32 height, UINT adapterIndex, char* adapter, size_t adapterSize)
{
	WINPR_ASSERT(adapter && (adapterSize > 0));
	adapter_name(adapterIndex, adapter, adapterSize);
	if (!videoDevice)
		return FALSE;

	const BOOL ten = hevc && (bitDepth > 8);
	const DXVA_HEVC_GUID* profile = dxva_wanted_guid(hevc, ten ? 10 : 8, FALSE);
	if (!profile)
		return FALSE;

	D3D12_FEATURE_DATA_VIDEO_DECODE_SUPPORT support = WINPR_C_ARRAY_INIT;
	support.NodeIndex = 0;
	memcpy(&support.Configuration.DecodeProfile, profile, sizeof(GUID));
	support.Configuration.BitstreamEncryption = D3D12_BITSTREAM_ENCRYPTION_TYPE_NONE;
	support.Configuration.InterlaceType = D3D12_VIDEO_FRAME_CODED_INTERLACE_TYPE_NONE;
	/* a size not known yet (a probe for /codec-list): the common one */
	support.Width = (width > 0) ? width : 1920;
	support.Height = (height > 0) ? height : 1080;
	support.DecodeFormat = ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
	support.FrameRate.Numerator = 30;
	support.FrameRate.Denominator = 1;
	support.BitRate = 0;

	ID3D12VideoDevice* vdev = (ID3D12VideoDevice*)videoDevice;
	if (FAILED(ID3D12VideoDevice_CheckFeatureSupport(vdev, D3D12_FEATURE_VIDEO_DECODE_SUPPORT,
	                                                 &support, sizeof(support))))
		return FALSE;
	return (support.SupportFlags & D3D12_VIDEO_DECODE_SUPPORT_FLAG_SUPPORTED) != 0;
}
