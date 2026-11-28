/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The GFX codecs a client prefers when it names none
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

#ifndef FREERDP_CLIENT_COMMON_GFX_DEFAULT_ORDER_H
#define FREERDP_CLIENT_COMMON_GFX_DEFAULT_ORDER_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/settings.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** The order of a client that names no codec (WITH_GFX_CLIENT_ORDER_DEFAULT): HEVC, AV1,
	 *  AV2, AVC444, AVC420, RFX, progressive, of the codecs of the build, in
	 *  FreeRDP_GfxCodecOrder's 4-bit slots; 0 without the option */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32 freerdp_client_gfx_default_order(void);

	/** Sets that order, and with WITH_GFX_AZURE asks for HEVC 4:2:0 (FreeRDP_GfxCodecHEVC on,
	 *  FreeRDP_GfxCodecHEVC444 off). It never asks whether a decoder exists: that answer is
	 *  taken once per process and, in a browser, is FALSE on the main thread where the command
	 *  line is parsed. The GFX channel leaves HEVC out when it cannot be decoded.
	 *  Without WITH_GFX_CLIENT_ORDER_DEFAULT it changes nothing. */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL
	freerdp_client_gfx_set_default_order(rdpSettings* settings);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CLIENT_COMMON_GFX_DEFAULT_ORDER_H */
