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

#ifndef FREERDP_LIB_CODEC_DXGI_ADAPTERS_H
#define FREERDP_LIB_CODEC_DXGI_ADAPTERS_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>

/* docs/codec-system.md, rule 2: a hardware backend tries every GPU, not DXGI's first one. One
 * enumerator for all of them, so they walk the same GPUs in the same order. */

#define FREERDP_DXGI_ADAPTERS_MAX 8

typedef struct
{
	UINT index;     /**< its place in IDXGIFactory1::EnumAdapters1, FFmpeg's D3D11VA and
	                 *   D3D12VA device string ("1") */
	UINT32 luidLow; /**< its LUID, for APIs that take one (MFTEnum2) */
	INT32 luidHigh;
	UINT32 vendorId;
	char name[128]; /**< "NVIDIA GeForce RTX 5070 Laptop GPU", UTF-8 */
} FREERDP_DXGI_ADAPTER;

/** The hardware adapters of this machine, the high-performance GPU first
 *  (IDXGIFactory6::EnumAdapterByGpuPreference; DXGI's own order where that is missing). Software
 *  adapters (WARP, Microsoft Basic Render Driver) are left out.
 *  @return the number of adapters in adapters (0 off Windows or without DXGI) */
FREERDP_LOCAL size_t freerdp_dxgi_adapters(FREERDP_DXGI_ADAPTER* adapters, size_t max);

#endif /* FREERDP_LIB_CODEC_DXGI_ADAPTERS_H */
