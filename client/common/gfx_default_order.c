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

#include <freerdp/config.h>

#include <winpr/assert.h>
#include <freerdp/channels/rdpgfx.h>

#include "gfx_default_order.h"

UINT32 freerdp_client_gfx_default_order(void)
{
#if defined(WITH_GFX_CLIENT_ORDER_DEFAULT)
	/* hardware first where there is a decoder for it (HEVC), then AV1; AV2 only when a client
	 * puts it first itself */
	static const RDPGFX_CODEC_ORDER order[] = {
#if defined(WITH_GFX_AZURE)
		RDPGFX_CODEC_ORDER_HEVC,
#endif
#if defined(WITH_GFX_AV1)
		RDPGFX_CODEC_ORDER_AV1,
#endif
#if defined(WITH_GFX_AV2)
		RDPGFX_CODEC_ORDER_AV2,
#endif
		RDPGFX_CODEC_ORDER_AVC444, RDPGFX_CODEC_ORDER_AVC420,
		RDPGFX_CODEC_ORDER_RFX,    RDPGFX_CODEC_ORDER_PROGRESSIVE
	};
	WINPR_STATIC_ASSERT(ARRAYSIZE(order) <= RDPGFX_CODEC_ORDER_MAX_SLOTS);

	UINT32 value = 0;
	for (size_t x = 0; x < ARRAYSIZE(order); x++)
		value |= ((UINT32)order[x]) << (4 * x);
	return value;
#else
	return 0;
#endif
}

BOOL freerdp_client_gfx_set_default_order(rdpSettings* settings)
{
	WINPR_ASSERT(settings);

#if defined(WITH_GFX_CLIENT_ORDER_DEFAULT)
	if (!freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecOrder,
	                                 freerdp_client_gfx_default_order()))
		return FALSE;
#if defined(WITH_GFX_AZURE)
	if (!freerdp_settings_set_bool(settings, FreeRDP_GfxCodecHEVC, TRUE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_GfxCodecHEVC444, FALSE))
		return FALSE;
#endif
#endif
	return TRUE;
}
