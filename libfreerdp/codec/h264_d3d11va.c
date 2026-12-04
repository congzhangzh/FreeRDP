/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * H.264 and HEVC decoding with D3D11VA: what the GPU offers, before FFmpeg is asked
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
#include <d3d11.h>
#include <dxgi.h>

#include "dxva_hevc.h"
#include "h264_d3d11va.h"

/* DXVA_HEVC_GUID is GUID's layout: a GPU's profiles are copied into it as they are */
WINPR_STATIC_ASSERT(sizeof(DXVA_HEVC_GUID) == sizeof(GUID));

static void adapter_name(ID3D11Device* device, char* adapter, size_t size)
{
	adapter[0] = '\0';
	IDXGIDevice* dxgi = nullptr;
	if (FAILED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void**)&dxgi)) || !dxgi)
		return;
	IDXGIAdapter* a = nullptr;
	DXGI_ADAPTER_DESC desc = WINPR_C_ARRAY_INIT;
	if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &a)) && a && SUCCEEDED(IDXGIAdapter_GetDesc(a, &desc)))
	{
		if (WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, adapter, (int)size, nullptr,
		                        nullptr) <= 0)
			adapter[0] = '\0';
	}
	if (a)
		IDXGIAdapter_Release(a);
	IDXGIDevice_Release(dxgi);
}

BOOL h264_d3d11va_probe(void* device, void* videoDevice, BOOL hevc, UINT32 bitDepth, BOOL i444,
                        char* adapter, size_t adapterSize, char* profiles, size_t profilesSize)
{
	WINPR_ASSERT(adapter && (adapterSize > 0));
	WINPR_ASSERT(profiles && (profilesSize > 0));
	adapter[0] = '\0';
	(void)dxva_profiles_text(hevc, nullptr, 0, profiles, profilesSize);
	if (!device || !videoDevice)
		return FALSE;

	adapter_name((ID3D11Device*)device, adapter, adapterSize);

	ID3D11VideoDevice* vdev = (ID3D11VideoDevice*)videoDevice;
	DXVA_HEVC_GUID guids[64] = WINPR_C_ARRAY_INIT;
	size_t count = 0;
	const UINT n = ID3D11VideoDevice_GetVideoDecoderProfileCount(vdev);
	for (UINT i = 0; (i < n) && (count < ARRAYSIZE(guids)); i++)
	{
		GUID g = WINPR_C_ARRAY_INIT;
		if (SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderProfile(vdev, i, &g)))
			memcpy(&guids[count++], &g, sizeof(g));
	}
	(void)dxva_profiles_text(hevc, guids, count, profiles, profilesSize);
	return dxva_decodes(hevc, guids, count, bitDepth, i444);
}
