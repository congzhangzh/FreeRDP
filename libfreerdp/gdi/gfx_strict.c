/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * /gfx-codec-strict: the video codec the user asked for, or the session ends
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

/* Three checks, the first mismatch ends the session:
 * - the caps confirm carries none of the codecs (and chroma) asked for;
 * - a frame in another video codec (AVC420/444, HEVC, AV1, AV2, RemoteFX, progressive), or HEVC in
 *   the other chroma;
 * - lossless frames (Planar, ClearCodec, uncompressed, alpha) covering at least half their surface
 *   GFX_STRICT_LOSSLESS_RUN times in a row, outside the grace after a confirm or a reset: a server
 *   falling back (FreeRDP's shadow server sends those when it has no codec left). Smaller lossless
 *   frames are the helpers servers mix in (Windows: ClearCodec and Planar beside H.264) and never
 *   count, nor the commands that are no codec (SolidFill, cache copies).
 * The bit depth, the third of the PO's cases, is gdi/gfx.c's: only a decoder knows it. */

#include <freerdp/config.h>

#include <stdio.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/string.h>

#include "gfx_strict.h"

static BOOL classic_version(UINT32 version)
{
#if defined(WITH_GFX_AZURE)
	return (version >= RDPGFX_CAPVERSION_8) && (version <= RDPGFX_CAPVERSION_115);
#else
	return (version >= RDPGFX_CAPVERSION_8) && (version <= RDPGFX_CAPVERSION_107);
#endif
}

static void join(char* buffer, size_t size, const char* separator, const char* what)
{
	const size_t used = strnlen(buffer, size);
	if (used + 1 >= size)
		return;
	(void)_snprintf(&buffer[used], size - used, "%s%s", (used > 0) ? separator : "", what);
}

/* " 4:4:4" or " 4:2:0" when the chroma was named, nothing when it was not (either one) */
static const char* chroma_name(const GFX_STRICT* strict, UINT32 codec, BOOL i444)
{
	if ((strict->chromaNamed & (1u << codec)) == 0)
		return "";
	return i444 ? " 4:4:4" : " 4:2:0";
}

static void codec_name(const GFX_STRICT* strict, UINT32 codec, char* name, size_t size)
{
	switch (codec)
	{
		case RDPGFX_CODEC_ORDER_AV2:
			(void)_snprintf(name, size, "AV2%s%s", chroma_name(strict, codec, strict->av2444),
			                (strict->av2Depth == 10) ? " 10-bit"
			                                         : ((strict->av2Depth == 8) ? " 8-bit" : ""));
			break;
		case RDPGFX_CODEC_ORDER_AV1:
			(void)_snprintf(name, size, "AV1%s%s", chroma_name(strict, codec, strict->av1444),
			                (strict->av1Depth == 10) ? " 10-bit"
			                                         : ((strict->av1Depth == 8) ? " 8-bit" : ""));
			break;
		case RDPGFX_CODEC_ORDER_HEVC:
			(void)_snprintf(name, size, "HEVC%s%s", chroma_name(strict, codec, strict->hevc444),
			                (strict->hevcDepth == 10) ? " 10-bit"
			                                          : ((strict->hevcDepth == 8) ? " 8-bit" : ""));
			break;
		case RDPGFX_CODEC_ORDER_AVC444:
			(void)_snprintf(name, size, "AVC444");
			break;
		case RDPGFX_CODEC_ORDER_AVC420:
			(void)_snprintf(name, size, "AVC420");
			break;
		case RDPGFX_CODEC_ORDER_RFX:
			(void)_snprintf(name, size, "RemoteFX");
			break;
		case RDPGFX_CODEC_ORDER_PROGRESSIVE:
			(void)_snprintf(name, size, "progressive");
			break;
		default:
			(void)_snprintf(name, size, "codec %" PRIu32, codec);
			break;
	}
}

BOOL gfx_strict_init(GFX_STRICT* strict, const rdpSettings* settings)
{
	WINPR_ASSERT(strict);
	WINPR_ASSERT(settings);

	memset(strict, 0, sizeof(*strict));
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecStrict))
		return FALSE;
	/* a bare HEVC or AV1 (FreeRDP_GfxCodecHEVC444 on, profile 1: the best this client decodes)
	 * names no chroma: either one keeps the session */
	strict->chromaNamed = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecChromaNamed);
	const BOOL hevcNamed = (strict->chromaNamed & (1u << RDPGFX_CODEC_ORDER_HEVC)) != 0;
	const BOOL av1Named = (strict->chromaNamed & (1u << RDPGFX_CODEC_ORDER_AV1)) != 0;
	const BOOL av2Named = (strict->chromaNamed & (1u << RDPGFX_CODEC_ORDER_AV2)) != 0;
	strict->hevc444 = hevcNamed && freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
	strict->hevcDepth = freerdp_settings_get_uint32(settings, FreeRDP_GfxHEVCBitDepth);
	strict->av1444 =
	    av1Named && (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV1Profile) == 1);
	strict->av1Depth = freerdp_settings_get_uint32(settings, FreeRDP_GfxAV1BitDepth);
	strict->av2444 =
	    av2Named && (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV2Profile) == 1);
	strict->av2Depth = freerdp_settings_get_uint32(settings, FreeRDP_GfxAV2BitDepth);

	UINT32 order = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder);
	for (size_t x = 0; x < RDPGFX_CODEC_ORDER_MAX_SLOTS; x++, order >>= 4)
	{
		const UINT32 codec = order & 0x0F;
		if (codec == RDPGFX_CODEC_ORDER_END)
			break;
		if ((strict->codecs & (1u << codec)) != 0)
			continue;
		char name[48] = WINPR_C_ARRAY_INIT;
		codec_name(strict, codec, name, sizeof(name));
		strict->codecs |= 1u << codec;
		join(strict->asked, sizeof(strict->asked), " or ", name);
	}
	return strict->codecs != 0;
}

static BOOL caps_carry(const GFX_STRICT* strict, UINT32 codec, UINT32 version, UINT32 flags)
{
	const BOOL classic = classic_version(version);
	switch (codec)
	{
		case RDPGFX_CODEC_ORDER_HEVC:
#if !defined(WITH_GFX_AZURE)
			return FALSE;
#else
			if (!classic || (version < RDPGFX_CAPVERSION_112) ||
			    ((flags & RDPGFX_CAPS_FLAG_HEVC_ENABLE) == 0))
				return FALSE;
			return !strict->hevc444 || ((version == RDPGFX_CAPVERSION_115) &&
			                            ((flags & RDPGFX_CAPS_FLAG_HEVC_I444) != 0));
#endif
		case RDPGFX_CODEC_ORDER_AV1:
#if defined(WITH_GFX_AV1)
		{
			/* the depth by the server's own bit (a server older than it echoes the client's
			 * SUPPORTED and NAMED, never CONFIRMED) */
			const BOOL ten = (flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
			if ((strict->av1Depth == 10) && !ten)
				return FALSE;
			if ((strict->av1Depth == 8) && ten)
				return FALSE;
			return (version == RDPGFX_CAPVERSION_FRDP_1) &&
			       (!strict->av1444 || ((flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0));
		}
#else
			return FALSE;
#endif
		case RDPGFX_CODEC_ORDER_AV2:
#if defined(WITH_GFX_AV2)
		{
			/* as AV1, the server's own bit in its own set */
			const BOOL ten = (flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
			if ((strict->av2Depth == 10) && !ten)
				return FALSE;
			if ((strict->av2Depth == 8) && ten)
				return FALSE;
			return (version == RDPGFX_CAPVERSION_FRDP_2) &&
			       (!strict->av2444 || ((flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0));
		}
#else
			return FALSE;
#endif
		case RDPGFX_CODEC_ORDER_AVC444:
			return classic && (version >= RDPGFX_CAPVERSION_10) &&
			       ((flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0);
		case RDPGFX_CODEC_ORDER_AVC420:
			if (!classic)
				return FALSE;
			if (version == RDPGFX_CAPVERSION_81)
				return (flags & RDPGFX_CAPS_FLAG_AVC420_ENABLED) != 0;
			return (version >= RDPGFX_CAPVERSION_10) &&
			       ((flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0);
		case RDPGFX_CODEC_ORDER_RFX:
		case RDPGFX_CODEC_ORDER_PROGRESSIVE:
			return classic;
		default:
			return FALSE;
	}
}

/* what a confirmed caps set carries, as people read codecs */
static void describe_caps(UINT32 version, UINT32 flags, char* offers, size_t size)
{
	offers[0] = '\0';
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
	const BOOL i444 = (flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0;
#endif
#if defined(WITH_GFX_AV1)
	if (version == RDPGFX_CAPVERSION_FRDP_1)
	{
		const BOOL ten = (flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
		join(offers, size, ", ",
		     i444 ? (ten ? "AV1 4:4:4 and 4:2:0 10-bit" : "AV1 4:4:4 and 4:2:0 8-bit")
		          : (ten ? "AV1 4:2:0 10-bit" : "AV1 4:2:0 8-bit"));
		return;
	}
#endif
#if defined(WITH_GFX_AV2)
	if (version == RDPGFX_CAPVERSION_FRDP_2)
	{
		const BOOL ten = (flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
		join(offers, size, ", ",
		     i444 ? (ten ? "AV2 4:4:4 and 4:2:0 10-bit" : "AV2 4:4:4 and 4:2:0 8-bit")
		          : (ten ? "AV2 4:2:0 10-bit" : "AV2 4:2:0 8-bit"));
		return;
	}
#endif
	if (classic_version(version))
	{
#if defined(WITH_GFX_AZURE)
		if ((version >= RDPGFX_CAPVERSION_112) && ((flags & RDPGFX_CAPS_FLAG_HEVC_ENABLE) != 0))
		{
			join(offers, size, ", ", "HEVC 4:2:0");
			if ((version == RDPGFX_CAPVERSION_115) && ((flags & RDPGFX_CAPS_FLAG_HEVC_I444) != 0))
				join(offers, size, ", ", "HEVC 4:4:4");
		}
#endif
		if ((version >= RDPGFX_CAPVERSION_10) && ((flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0))
		{
			join(offers, size, ", ", "AVC420");
			join(offers, size, ", ", "AVC444");
		}
		else if ((version == RDPGFX_CAPVERSION_81) &&
		         ((flags & RDPGFX_CAPS_FLAG_AVC420_ENABLED) != 0))
			join(offers, size, ", ", "AVC420");
		join(offers, size, ", ", "RemoteFX");
		join(offers, size, ", ", "progressive");
	}
	else
		join(offers, size, ", ", "no video codec");
}

void gfx_strict_reset(GFX_STRICT* strict, UINT64 now)
{
	WINPR_ASSERT(strict);
	strict->losslessRun = 0;
	strict->graceUntil = now + GFX_STRICT_GRACE_MS;
}

GFX_STRICT_VERDICT gfx_strict_caps(GFX_STRICT* strict, UINT32 version, UINT32 flags, UINT64 now,
                                   char* offers, size_t size)
{
	WINPR_ASSERT(strict);
	WINPR_ASSERT(offers || (size == 0));

	strict->version = version;
	strict->flags = flags;
	strict->namedSeen = FALSE;
	strict->inUse = nullptr;
	gfx_strict_reset(strict, now);
	for (UINT32 codec = 1; codec < 16; codec++)
	{
		if (((strict->codecs & (1u << codec)) != 0) && caps_carry(strict, codec, version, flags))
			return GFX_STRICT_OK;
	}
	if (size > 0)
		describe_caps(version, flags, offers, size);
	return GFX_STRICT_MISMATCH;
}

static BOOL lossless_codec(UINT32 codecId)
{
	switch (codecId)
	{
		case RDPGFX_CODECID_UNCOMPRESSED:
		case RDPGFX_CODECID_PLANAR:
		case RDPGFX_CODECID_CLEARCODEC:
		case RDPGFX_CODECID_ALPHA:
			return TRUE;
		default:
			return FALSE;
	}
}

/* the codec a video frame is in (RDPGFX_CODEC_ORDER_x), 0 for none this check knows */
static UINT32 frame_codec(UINT32 codecId, UINT32 version, const char** name)
{
	switch (codecId)
	{
#if defined(WITH_GFX_AZURE)
		case RDPGFX_CODECID_HEVC420:
			*name = "HEVC 4:2:0";
			return RDPGFX_CODEC_ORDER_HEVC;
		case RDPGFX_CODECID_HEVC444:
			*name = "HEVC 4:4:4";
			return RDPGFX_CODEC_ORDER_HEVC;
#endif
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
		case RDPGFX_CODECID_AV1:
		{
			/* one codec id, the confirmed caps tell AV1 from AV2 */
#if defined(WITH_GFX_AV2)
			const BOOL av2 = version == RDPGFX_CAPVERSION_FRDP_2;
#else
			const BOOL av2 = FALSE;
			WINPR_UNUSED(version);
#endif
			*name = av2 ? "AV2" : "AV1";
			return av2 ? RDPGFX_CODEC_ORDER_AV2 : RDPGFX_CODEC_ORDER_AV1;
		}
#endif
		case RDPGFX_CODECID_AVC420:
			*name = "AVC420";
			return RDPGFX_CODEC_ORDER_AVC420;
		case RDPGFX_CODECID_AVC444:
		case RDPGFX_CODECID_AVC444v2:
			*name = "AVC444";
			return RDPGFX_CODEC_ORDER_AVC444;
		case RDPGFX_CODECID_CAVIDEO:
			*name = "RemoteFX";
			return RDPGFX_CODEC_ORDER_RFX;
		case RDPGFX_CODECID_CAPROGRESSIVE:
		case RDPGFX_CODECID_CAPROGRESSIVE_V2:
			*name = "progressive";
			return RDPGFX_CODEC_ORDER_PROGRESSIVE;
		default:
			*name = "";
			return 0;
	}
}

GFX_STRICT_VERDICT gfx_strict_frame(GFX_STRICT* strict, UINT32 codecId, UINT64 area,
                                    UINT64 surfaceArea, UINT64 now, char* came, size_t size)
{
	WINPR_ASSERT(strict);
	WINPR_ASSERT(came || (size == 0));

	if (lossless_codec(codecId))
	{
		/* a helper: a small lossless area */
		if ((surfaceArea == 0) || (area * 2 < surfaceArea))
		{
			strict->losslessRun = 0;
			return GFX_STRICT_OK;
		}
		if (now < strict->graceUntil)
			return GFX_STRICT_NEAR_MISS;
		if (++strict->losslessRun < GFX_STRICT_LOSSLESS_RUN)
			return GFX_STRICT_NEAR_MISS;
		if (size > 0)
			(void)_snprintf(came, size, "uncompressed or lossless pictures");
		return GFX_STRICT_MISMATCH;
	}

	strict->losslessRun = 0;
	const char* name = nullptr;
	const UINT32 codec = frame_codec(codecId, strict->version, &name);
	if (codec == 0)
		return GFX_STRICT_OK;
	BOOL ok = (strict->codecs & (1u << codec)) != 0;
#if defined(WITH_GFX_AZURE)
	if (ok && (codec == RDPGFX_CODEC_ORDER_HEVC) &&
	    ((strict->chromaNamed & (1u << RDPGFX_CODEC_ORDER_HEVC)) != 0))
		ok = (codecId == RDPGFX_CODECID_HEVC444) == strict->hevc444;
#endif
	if (ok)
	{
		strict->namedSeen = TRUE;
		strict->inUse = name;
		return GFX_STRICT_OK;
	}
	if (size > 0)
		(void)_snprintf(came, size, "%s", name);
	/* "switched" only after a frame of the named codec in this session: before one, the server
	 * does not send it (AVC444 asked, a host with AVC444 off confirms AVC and sends AVC420) */
	return strict->namedSeen ? GFX_STRICT_MISMATCH : GFX_STRICT_NOT_SENT;
}

const char* gfx_strict_ask_for(UINT32 codecId, const char* came)
{
	switch (codecId)
	{
		case RDPGFX_CODECID_AVC420:
			return "AVC420";
		case RDPGFX_CODECID_AVC444:
		case RDPGFX_CODECID_AVC444v2:
			return "AVC444";
#if defined(WITH_GFX_AZURE)
		case RDPGFX_CODECID_HEVC420:
			return "HEVC:i420";
		case RDPGFX_CODECID_HEVC444:
			return "HEVC:i444";
#endif
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
		case RDPGFX_CODECID_AV1:
			/* one id for both, the confirmed caps tell which (frame_codec) */
			return (came && (strcmp(came, "AV2") == 0)) ? "AV2" : "AV1";
#endif
		default:
			return nullptr;
	}
}
