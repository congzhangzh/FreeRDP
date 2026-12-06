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

/* built with WITH_GFX_AV1 or WITH_GFX_AV2 (CMakeLists.txt): one decision, each codec's words */
typedef struct
{
	const char* noOffer;
	const char* named8;
	const char* server8;
	const char* namedNoEncoder;
	const char* noEncoder;
	const char* server10;
	const char* byDefault;
} SHADOW_GFX_DEPTH_WORDS;

static UINT32 confirm_flags(const SHADOW_GFX_DEPTH_WORDS* words, UINT32 offered, UINT32 confirm,
                            UINT32 serverDepth, BOOL encodes10, const char** why)
{
	const char* reason = nullptr;
	confirm &= ~(UINT32)(RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED | RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED |
	                     RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED);
	const BOOL supported = (offered & RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED) != 0;
	const BOOL named = supported && ((offered & RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED) != 0);
	if (!supported)
		reason = words->noOffer;
	else if (serverDepth == 8)
		reason = named ? words->named8 : words->server8;
	else if (!encodes10)
		reason = named ? words->namedNoEncoder : words->noEncoder;
	else if (named)
	{
		reason = "the client named 10-bit";
		confirm |= RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED;
	}
	else if (serverDepth == 10)
	{
		reason = words->server10;
		confirm |= RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED;
	}
	else
		reason = words->byDefault;
	if (why)
		*why = reason;
	return confirm;
}

#if defined(WITH_GFX_AV1)
UINT32 shadow_gfx_av1_confirm_flags(UINT32 offered, UINT32 confirm, UINT32 serverDepth,
                                    BOOL encodes10, const char** why)
{
	static const SHADOW_GFX_DEPTH_WORDS words = {
		"the client does not offer 10-bit",
		"the client named 10-bit, this server is set to av1:bit-depth:8",
		"av1:bit-depth:8",
		"the client named 10-bit, this server has no 10-bit AV1 encoder",
		"no 10-bit AV1 encoder here",
		"av1:bit-depth:10",
		"8-bit by default, av1:bit-depth:10 sends 10-bit"
	};
	return confirm_flags(&words, offered, confirm, serverDepth, encodes10, why);
}
#endif

#if defined(WITH_GFX_AV2)
UINT32 shadow_gfx_av2_confirm_flags(UINT32 offered, UINT32 confirm, UINT32 serverDepth,
                                    BOOL encodes10, const char** why)
{
	static const SHADOW_GFX_DEPTH_WORDS words = {
		"the client does not offer 10-bit",
		"the client named 10-bit, this server is set to av2:bit-depth:8",
		"av2:bit-depth:8",
		"the client named 10-bit, this server has no 10-bit AV2 encoder",
		"no 10-bit AV2 encoder here",
		"av2:bit-depth:10",
		"8-bit by default, av2:bit-depth:10 sends 10-bit"
	};
	return confirm_flags(&words, offered, confirm, serverDepth, encodes10, why);
}
#endif
