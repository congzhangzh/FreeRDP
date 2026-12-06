/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The graphics adapters a Windows hardware backend walks, strongest first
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

#include "dxgi_adapters.h"

#if defined(_WIN32)
#define COBJMACROS
#include <windows.h>
#include <dxgi1_6.h>

#include <winpr/library.h>

/* DXGI_ADAPTER_FLAG_SOFTWARE and the Microsoft Basic Render Driver (vendor 0x1414, device 0x8c) */
static BOOL is_software(const DXGI_ADAPTER_DESC1* desc)
{
	return ((desc->Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) ||
	       ((desc->VendorId == 0x1414) && (desc->DeviceId == 0x8c));
}

/* its place in EnumAdapters1, the index FFmpeg's device string means */
static BOOL enum_index(IDXGIFactory1* factory, const LUID* luid, UINT* index)
{
	for (UINT i = 0;; i++)
	{
		IDXGIAdapter1* a = nullptr;
		if (IDXGIFactory1_EnumAdapters1(factory, i, &a) == DXGI_ERROR_NOT_FOUND)
			return FALSE;
		DXGI_ADAPTER_DESC1 desc = { 0 };
		const BOOL same = SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &desc)) &&
		                  (desc.AdapterLuid.LowPart == luid->LowPart) &&
		                  (desc.AdapterLuid.HighPart == luid->HighPart);
		IDXGIAdapter1_Release(a);
		if (same)
		{
			*index = i;
			return TRUE;
		}
	}
}

static BOOL add(IDXGIFactory1* factory, IDXGIAdapter1* adapter, FREERDP_DXGI_ADAPTER* adapters,
                size_t max, size_t* count)
{
	DXGI_ADAPTER_DESC1 desc = { 0 };
	if (FAILED(IDXGIAdapter1_GetDesc1(adapter, &desc)) || is_software(&desc))
		return TRUE;
	for (size_t x = 0; x < *count; x++)
	{
		if ((adapters[x].luidLow == desc.AdapterLuid.LowPart) &&
		    (adapters[x].luidHigh == desc.AdapterLuid.HighPart))
			return TRUE;
	}
	if (*count >= max)
		return FALSE;
	FREERDP_DXGI_ADAPTER* a = &adapters[*count];
	memset(a, 0, sizeof(*a));
	if (!enum_index(factory, &desc.AdapterLuid, &a->index))
		return TRUE;
	a->luidLow = desc.AdapterLuid.LowPart;
	a->luidHigh = desc.AdapterLuid.HighPart;
	a->vendorId = desc.VendorId;
	if (WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, a->name, (int)sizeof(a->name),
	                        nullptr, nullptr) <= 0)
		(void)_snprintf(a->name, sizeof(a->name), "graphics adapter %u", a->index);
	(*count)++;
	return TRUE;
}

typedef HRESULT(WINAPI* pfnCreateDXGIFactory1)(REFIID riid, void** ppFactory);

size_t freerdp_dxgi_adapters(FREERDP_DXGI_ADAPTER* adapters, size_t max)
{
	if (!adapters || (max == 0))
		return 0;
	HMODULE dxgi = LoadLibraryA("dxgi.dll");
	if (!dxgi)
		return 0;
	pfnCreateDXGIFactory1 create =
	    GetProcAddressAs(dxgi, "CreateDXGIFactory1", pfnCreateDXGIFactory1);
	IDXGIFactory1* factory = nullptr;
	size_t count = 0;
	if (create && SUCCEEDED(create(&IID_IDXGIFactory1, (void**)&factory)) && factory)
	{
		/* the high-performance GPU first (Windows' own ranking, the one its graphics settings
		 * use); DXGI's order where the factory is older */
		IDXGIFactory6* factory6 = nullptr;
		if (SUCCEEDED(
		        IDXGIFactory1_QueryInterface(factory, &IID_IDXGIFactory6, (void**)&factory6)) &&
		    factory6)
		{
			for (UINT i = 0;; i++)
			{
				IDXGIAdapter1* a = nullptr;
				if (FAILED(IDXGIFactory6_EnumAdapterByGpuPreference(
				        factory6, i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, &IID_IDXGIAdapter1,
				        (void**)&a)) ||
				    !a)
					break;
				const BOOL more = add(factory, a, adapters, max, &count);
				IDXGIAdapter1_Release(a);
				if (!more)
					break;
			}
			IDXGIFactory6_Release(factory6);
		}
		/* any the preference left out, in DXGI's order */
		for (UINT i = 0; count < max; i++)
		{
			IDXGIAdapter1* a = nullptr;
			if (IDXGIFactory1_EnumAdapters1(factory, i, &a) == DXGI_ERROR_NOT_FOUND)
				break;
			const BOOL more = add(factory, a, adapters, max, &count);
			IDXGIAdapter1_Release(a);
			if (!more)
				break;
		}
		IDXGIFactory1_Release(factory);
	}
	FreeLibrary(dxgi);
	return count;
}

#else

size_t freerdp_dxgi_adapters(WINPR_ATTR_UNUSED FREERDP_DXGI_ADAPTER* adapters,
                             WINPR_ATTR_UNUSED size_t max)
{
	return 0;
}

#endif
