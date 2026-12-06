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

#include "shadow_gfx_caps.h"

/* built with WITH_GFX_AZURE only (CMakeLists.txt): the HEVC constants exist only then */
#if defined(WITH_GFX_AZURE)

UINT32 shadow_gfx_hevc_confirm_flags(UINT32 offered, UINT32 confirm, BOOL hevc, BOOL hevc444)
{
	/* a flag the client did not offer is never confirmed: it would get HEVC it cannot decode */
	confirm &= ~(UINT32)(RDPGFX_CAPS_FLAG_HEVC_ENABLE | RDPGFX_CAPS_FLAG_HEVC_I444);
	if (!hevc || ((offered & RDPGFX_CAPS_FLAG_HEVC_ENABLE) == 0))
		return confirm;
	confirm |= RDPGFX_CAPS_FLAG_HEVC_ENABLE;
	if (hevc444 && ((offered & RDPGFX_CAPS_FLAG_HEVC_I444) != 0))
		confirm |= RDPGFX_CAPS_FLAG_HEVC_I444;
	return confirm;
}

BOOL shadow_gfx_hevc_used(UINT32 version, UINT32 confirm, BOOL hevc, BOOL hevc444)
{
	if (version < RDPGFX_CAPVERSION_112)
		return FALSE;

	/* HEVC must be confirmed, AVC need not be off: a FreeRDP client asks for HEVC with AVC on,
	 * its fallback (rdpgfx_send_supported_caps()), and RDPGFX_CAPS_FLAG_AVC_DISABLED says it
	 * cannot decode AVC at all. Which of the two a frame takes is the codec order. */
	if ((confirm & RDPGFX_CAPS_FLAG_HEVC_ENABLE) == 0)
		return FALSE;

	if (version >= RDPGFX_CAPVERSION_115)
		return hevc || hevc444;
	return hevc;
}

BOOL shadow_gfx_hevc_open_444(BOOL any444)
{
	/* 4:4:4 whenever an encoder makes it (Boss Cong, 2026-12-02, through the product owner):
	 * hardware first picks the encoder for it (VideoToolbox when it makes 4:4:4, else Kvazaar:
	 * the HEVC subsystems' order), never a lower chroma; the admin caps it with /gfx-hevc:i420 */
	return any444;
}

BOOL shadow_gfx_hevc_client_named_444(const RDPGFX_CAPSET* sets, size_t count, BOOL* fromFrdp3)
{
	BOOL frdp3 = FALSE;
	UINT32 frdp3Flags = 0;
	BOOL offers444 = FALSE; /* an 11.5 set with HEVC 4:4:4 */
	BOOL offers420 = FALSE; /* a set that takes HEVC 4:2:0 only */
	for (size_t x = 0; sets && (x < count); x++)
	{
		const RDPGFX_CAPSET* set = &sets[x];
		if (set->version == RDPGFX_CAPVERSION_FRDP_3)
		{
			frdp3 = TRUE;
			frdp3Flags = set->flags;
			continue;
		}
		if ((set->version < RDPGFX_CAPVERSION_112) || (set->version > RDPGFX_CAPVERSION_115) ||
		    ((set->flags & RDPGFX_CAPS_FLAG_HEVC_ENABLE) == 0))
			continue;
		if ((set->version == RDPGFX_CAPVERSION_115) &&
		    ((set->flags & RDPGFX_CAPS_FLAG_HEVC_I444) != 0))
			offers444 = TRUE;
		else
			offers420 = TRUE;
	}
	/* the naming bits mean something only with RDPGFX_CAPS_FLAG_HEVC_NAMING: an FRDP_3 without
	 * it (a client before 3.35.0) is no FRDP_3 for this question */
	const BOOL naming = frdp3 && ((frdp3Flags & RDPGFX_CAPS_FLAG_HEVC_NAMING) != 0);
	if (fromFrdp3)
		*fromFrdp3 = naming;
	if (naming)
		return ((frdp3Flags & RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED) != 0) && offers444;
	return offers444 && !offers420;
}

BOOL shadow_gfx_hevc_client_offers_444(const RDPGFX_CAPSET* sets, size_t count)
{
	for (size_t x = 0; sets && (x < count); x++)
	{
		const UINT32 both = RDPGFX_CAPS_FLAG_HEVC_ENABLE | RDPGFX_CAPS_FLAG_HEVC_I444;
		if ((sets[x].version == RDPGFX_CAPVERSION_115) && ((sets[x].flags & both) == both))
			return TRUE;
	}
	return FALSE;
}

BOOL shadow_gfx_hevc_chroma(BOOL clientOffers444, BOOL ceiling444, BOOL serverNamed444, BOOL any444,
                            BOOL clientNamed444, BOOL open444, SHADOW_HEVC_CHROMA_WHY* why)
{
	SHADOW_HEVC_CHROMA_WHY w = SHADOW_HEVC_CHROMA_RUNTIME;
	BOOL i444 = open444;
	if (!clientOffers444)
	{
		w = SHADOW_HEVC_CHROMA_CLIENT_420;
		i444 = FALSE;
	}
	else if (!ceiling444)
	{
		w = SHADOW_HEVC_CHROMA_SERVER_CEILING;
		i444 = FALSE;
	}
	else if (!any444)
	{
		w = SHADOW_HEVC_CHROMA_NO_ENCODER;
		i444 = FALSE;
	}
	else if (serverNamed444)
	{
		w = SHADOW_HEVC_CHROMA_SERVER_NAMED;
		i444 = TRUE;
	}
	else if (clientNamed444)
	{
		w = SHADOW_HEVC_CHROMA_CLIENT_NAMED;
		i444 = TRUE;
	}
	if (why)
		*why = w;
	return i444;
}

const char* shadow_gfx_hevc_chroma_why_str(SHADOW_HEVC_CHROMA_WHY why)
{
	switch (why)
	{
		case SHADOW_HEVC_CHROMA_CLIENT_420:
			return "the client offers 4:2:0 only";
		case SHADOW_HEVC_CHROMA_SERVER_CEILING:
			return "the server's ceiling (/gfx-hevc:i420)";
		case SHADOW_HEVC_CHROMA_NO_ENCODER:
			return "no 4:4:4 encoder in this build";
		case SHADOW_HEVC_CHROMA_SERVER_NAMED:
			return "the server named it (/gfx-hevc:i444)";
		case SHADOW_HEVC_CHROMA_CLIENT_NAMED:
			return "the client named it";
		case SHADOW_HEVC_CHROMA_RUNTIME:
		default:
			return "runtime choice, the client left it open";
	}
}

const char* shadow_gfx_hevc_named_refusal(UINT32 hevcFlags, BOOL clientNamed444, BOOL hevc444,
                                          BOOL encodesHevc, UINT32 serverDepth, BOOL encodes10)
{
	const BOOL naming = (hevcFlags & RDPGFX_CAPS_FLAG_HEVC_NAMING) != 0;
	const BOOL depthNamed = naming && ((hevcFlags & RDPGFX_CAPS_FLAG_HEVC_DEPTH_NAMED) != 0);
	const BOOL chromaNamed = naming && ((hevcFlags & RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED) != 0);
	const BOOL named10 = depthNamed && ((hevcFlags & RDPGFX_CAPS_FLAG_HEVC_10BIT) != 0);
	if (!clientNamed444 && !depthNamed && !chromaNamed)
		return nullptr; /* nothing named: the server's choice, never a refusal */
	if (!encodesHevc)
		return "the client named HEVC, this server has no HEVC encoder";
	if (clientNamed444 && !hevc444)
		return "the client named HEVC 4:4:4, this server can't send 4:4:4";
	if (named10 && (serverDepth < 10))
		return "the client named 10-bit HEVC, this server is set to 8-bit HEVC";
	if (named10 && !encodes10)
		return hevc444
		           ? "the client named 10-bit HEVC, this server has no HEVC 4:4:4 10-bit encoder"
		           : "the client named 10-bit HEVC, this server has no HEVC 10-bit encoder";
	return nullptr;
}

#endif /* WITH_GFX_AZURE */
