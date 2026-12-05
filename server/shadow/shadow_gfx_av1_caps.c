/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

#include <freerdp/channels/rdpgfx.h>

#include "shadow_gfx_av1_caps.h"

/* built with WITH_GFX_AV1 only (CMakeLists.txt) */
#if defined(WITH_GFX_AV1)

UINT32 shadow_gfx_av1_confirm_flags(UINT32 offered, UINT32 confirm, UINT32 serverDepth,
                                    BOOL encodes10, const char** why)
{
	const char* reason = nullptr;
	confirm &= ~(UINT32)(RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED | RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED |
	                     RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED);
	const BOOL supported = (offered & RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED) != 0;
	const BOOL named = supported && ((offered & RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED) != 0);
	if (!supported)
		reason = "the client does not offer 10-bit";
	else if (serverDepth == 8)
		reason = named ? "the client named 10-bit, this server is set to av1:bit-depth:8"
		               : "av1:bit-depth:8";
	else if (!encodes10)
		reason = named ? "the client named 10-bit, this server has no 10-bit AV1 encoder"
		               : "no 10-bit AV1 encoder here";
	else if (named)
	{
		reason = "the client named 10-bit";
		confirm |= RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED;
	}
	else if (serverDepth == 10)
	{
		reason = "av1:bit-depth:10";
		confirm |= RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED;
	}
	else
		reason = "8-bit by default, av1:bit-depth:10 sends 10-bit";
	if (why)
		*why = reason;
	return confirm;
}

#endif
