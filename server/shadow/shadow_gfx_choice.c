/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: which of a client's GFX capability sets is confirmed, and with it the codec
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

#include <stdlib.h>

#include <string.h>

#include <winpr/assert.h>
#include <winpr/wtsapi.h>

#include <freerdp/log.h>
#include <freerdp/codecs.h>

#include "shadow_caps_order.h"
#include "shadow_gfx_choice.h"
#if defined(WITH_GFX_AZURE)
#include "shadow_gfx_caps.h"
#endif
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
#include "shadow_gfx_av1_caps.h"
#endif

#define TAG SERVER_TAG("shadow")

BOOL shadow_gfx_switches_get(const rdpSettings* settings, SHADOW_GFX_SWITCHES* switches)
{
	if (!settings || !switches)
		return FALSE;
	const SHADOW_GFX_SWITCHES s = {
		.h264 = freerdp_settings_get_bool(settings, FreeRDP_GfxH264),
		.avc444 = freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444),
		.avc444v2 = freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444v2),
		.progressive = freerdp_settings_get_bool(settings, FreeRDP_GfxProgressive),
		.progressiveV2 = freerdp_settings_get_bool(settings, FreeRDP_GfxProgressiveV2),
		.rfx = freerdp_settings_get_bool(settings, FreeRDP_RemoteFxCodec),
		.planar = freerdp_settings_get_bool(settings, FreeRDP_GfxPlanar),
		.smallCache = freerdp_settings_get_bool(settings, FreeRDP_GfxSmallCache),
		.thinClient = freerdp_settings_get_bool(settings, FreeRDP_GfxThinClient),
		.av1 = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV1),
		.av1Profile = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV1Profile),
		.av2 = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2),
		.av2Profile = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV2Profile),
		.hevc = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC),
		.hevc444 = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444)
	};
	*switches = s;
	return TRUE;
}

BOOL shadow_gfx_switches_set(rdpSettings* settings, const SHADOW_GFX_SWITCHES* switches)
{
	if (!settings || !switches)
		return FALSE;
	const SHADOW_GFX_SWITCHES* s = switches;
	return freerdp_settings_set_bool(settings, FreeRDP_GfxH264, s->h264) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxAVC444, s->avc444) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxAVC444v2, s->avc444v2) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxProgressive, s->progressive) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxProgressiveV2, s->progressiveV2) &&
	       freerdp_settings_set_bool(settings, FreeRDP_RemoteFxCodec, s->rfx) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxPlanar, s->planar) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxSmallCache, s->smallCache) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxThinClient, s->thinClient) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxCodecAV1, s->av1) &&
	       freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecAV1Profile, s->av1Profile) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxCodecAV2, s->av2) &&
	       freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecAV2Profile, s->av2Profile) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxCodecHEVC, s->hevc) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxCodecHEVC444, s->hevc444);
}

WINPR_ATTR_NODISCARD
static BOOL encodes(const SHADOW_GFX_SERVER* server, UINT32 codec)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(server->encodes);
	return server->encodes(server->arg, codec);
}

WINPR_ATTR_NODISCARD
static BOOL caps_filtered(UINT32 filter, UINT32 caps)
{
	const UINT32 capList[] = {
#if defined(WITH_GFX_AV1)
		RDPGFX_CAPVERSION_FRDP_1,
#endif
#if defined(WITH_GFX_AV2)
		RDPGFX_CAPVERSION_FRDP_2,
#endif
		RDPGFX_CAPVERSION_8,
		RDPGFX_CAPVERSION_81,
		RDPGFX_CAPVERSION_10,
		RDPGFX_CAPVERSION_101,
		RDPGFX_CAPVERSION_102,
		RDPGFX_CAPVERSION_103,
		RDPGFX_CAPVERSION_104,
		RDPGFX_CAPVERSION_105,
		RDPGFX_CAPVERSION_106,
		RDPGFX_CAPVERSION_106_ERR,
		RDPGFX_CAPVERSION_107
#if defined(WITH_GFX_AZURE)
		,
		RDPGFX_CAPVERSION_111,
		RDPGFX_CAPVERSION_112,
		RDPGFX_CAPVERSION_113,
		RDPGFX_CAPVERSION_115
#endif
	};

	for (UINT32 x = 0; x < ARRAYSIZE(capList); x++)
	{
		if (caps == capList[x])
			return (filter & (1u << x)) != 0;
	}

	return TRUE;
}

/* The capability versions a client's caps are tried with, in the order of
 * SHADOW_GFX_SERVER::codecOrder: each codec's versions at its first place (AV2 FRDP_2, AV1
 * FRDP_1, HEVC 11x, the others 10x). The default order gives FRDP_2, FRDP_1, 11x, 10x. */
WINPR_ATTR_NODISCARD
static size_t server_versions(const SHADOW_GFX_SERVER* server, UINT32* versions, size_t size)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(versions);

#if defined(WITH_GFX_AV2)
	static const UINT32 av2[] = { RDPGFX_CAPVERSION_FRDP_2 };
#endif
#if defined(WITH_GFX_AV1)
	static const UINT32 av1[] = { RDPGFX_CAPVERSION_FRDP_1 };
#endif
#if defined(WITH_GFX_AZURE)
	static const UINT32 hevc[] = { RDPGFX_CAPVERSION_115, RDPGFX_CAPVERSION_113,
		                           RDPGFX_CAPVERSION_112, RDPGFX_CAPVERSION_111 };
#endif
	static const UINT32 v10[] = { RDPGFX_CAPVERSION_107,     RDPGFX_CAPVERSION_106,
		                          RDPGFX_CAPVERSION_106_ERR, RDPGFX_CAPVERSION_105,
		                          RDPGFX_CAPVERSION_104,     RDPGFX_CAPVERSION_103,
		                          RDPGFX_CAPVERSION_102,     RDPGFX_CAPVERSION_101,
		                          RDPGFX_CAPVERSION_10 };

	enum
	{
		GROUP_AV2,
		GROUP_AV1,
		GROUP_HEVC,
		GROUP_V10,
		GROUP_COUNT
	};
	BOOL added[GROUP_COUNT] = WINPR_C_ARRAY_INIT;
	size_t count = 0;

	for (size_t x = 0; x < ARRAYSIZE(server->codecOrder); x++)
	{
		const UINT32* group = nullptr;
		size_t groupSize = 0;
		size_t id = GROUP_COUNT;
		switch (server->codecOrder[x])
		{
#if defined(WITH_GFX_AV2)
			case SHADOW_GFX_CODEC_AV2:
				group = av2;
				groupSize = ARRAYSIZE(av2);
				id = GROUP_AV2;
				break;
#endif
#if defined(WITH_GFX_AV1)
			case SHADOW_GFX_CODEC_AV1:
				group = av1;
				groupSize = ARRAYSIZE(av1);
				id = GROUP_AV1;
				break;
#endif
#if defined(WITH_GFX_AZURE)
			case SHADOW_GFX_CODEC_HEVC:
				group = hevc;
				groupSize = ARRAYSIZE(hevc);
				id = GROUP_HEVC;
				break;
#endif
			case SHADOW_GFX_CODEC_AVC444:
			case SHADOW_GFX_CODEC_AVC420:
			case SHADOW_GFX_CODEC_RFX:
			case SHADOW_GFX_CODEC_PROGRESSIVE:
			case SHADOW_GFX_CODEC_PLANAR:
				group = v10;
				groupSize = ARRAYSIZE(v10);
				id = GROUP_V10;
				break;
			default:
				break;
		}
		if (!group || added[id])
			continue;
		added[id] = TRUE;
		for (size_t y = 0; (y < groupSize) && (count < size); y++)
			versions[count++] = group[y];
	}
	return count;
}

/* Whether the client's set of this version is confirmed. The switches in choice->use go on from
 * one version tried to the next. */
WINPR_ATTR_NODISCARD
static BOOL try_version(const SHADOW_GFX_SERVER* server, BOOL h264, const RDPGFX_CAPSET* sets,
                        UINT32 count, UINT32 version, SHADOW_GFX_CHOICE* choice)
{
	if (caps_filtered(server->capsFilter, version))
		return FALSE;

	const RDPGFX_CAPSET* offered = nullptr;
	for (UINT32 index = 0; !offered && (index < count); index++)
	{
		if (sets[index].version == version)
			offered = &sets[index];
	}
	if (!offered)
		return FALSE;

	SHADOW_GFX_SWITCHES* use = &choice->use;
	RDPGFX_CAPSET confirm = *offered;
	const BOOL avc = h264 && ((offered->flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0);
	use->smallCache = (offered->flags & RDPGFX_CAPS_FLAG_SMALL_CACHE) != 0;
	use->avc444v2 = use->avc444v2 && avc;
	use->avc444 = use->avc444 && avc;
	use->h264 = use->h264 && h264;
	if (!use->avc444v2 && !use->avc444 && !use->h264)
		confirm.flags |= RDPGFX_CAPS_FLAG_AVC_DISABLED;

#if defined(WITH_GFX_AZURE)
	/* only what the client offered as well */
	confirm.flags =
	    shadow_gfx_hevc_confirm_flags(offered->flags, confirm.flags, use->hevc, use->hevc444);
#endif
#if defined(WITH_GFX_AV1)
	if (offered->version == RDPGFX_CAPVERSION_FRDP_1)
	{
		if (!use->av1)
			return FALSE;
		const BOOL high = (use->av1Profile != 0);
		if (!high && ((offered->flags & RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED) != 0))
			return FALSE;

		confirm.flags &=
		    ~(RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED | RDPGFX_CAPS_FLAG_AV1_I444_DISABLED);
		const BOOL i444 = high && ((offered->flags & RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED) != 0) &&
		                  ((offered->flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0);
		if (!i444)
			confirm.flags |= RDPGFX_CAPS_FLAG_AV1_I444_DISABLED;

		/* the depth: CONFIRMED only from here, the client's own bits cleared */
		const char* why = nullptr;
		confirm.flags = shadow_gfx_av1_confirm_flags(
		    offered->flags, confirm.flags, server->av1Depth,
		    encodes(server, i444 ? FREERDP_CODEC_AV1_I444_10BIT : FREERDP_CODEC_AV1_I420_10BIT),
		    &why);
		const BOOL ten = (confirm.flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
		if (!ten && ((offered->flags & RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED) != 0))
		{
			choice->refusal = why ? why : "the client named 10-bit AV1";
			return TRUE;
		}
		WLog_INFO(TAG, "AV1 to this client: %s %s (%s)", i444 ? "4:4:4" : "4:2:0",
		          ten ? "10-bit" : "8-bit", why ? why : "");
	}
#endif
#if defined(WITH_GFX_AV2)
	if (offered->version == RDPGFX_CAPVERSION_FRDP_2)
	{
		if (!use->av2)
			return FALSE;
		const BOOL high = (use->av2Profile != 0);
		if (!high && ((offered->flags & RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED) != 0))
			return FALSE;

		confirm.flags &=
		    ~(RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED | RDPGFX_CAPS_FLAG_AV1_I444_DISABLED);
		const BOOL i444 = high && ((offered->flags & RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED) != 0) &&
		                  ((offered->flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0);
		if (!i444)
			confirm.flags |= RDPGFX_CAPS_FLAG_AV1_I444_DISABLED;

		/* the depth, as AV1's in its own set: CONFIRMED only from here */
		const char* why = nullptr;
		confirm.flags = shadow_gfx_av2_confirm_flags(
		    offered->flags, confirm.flags, server->av2Depth,
		    encodes(server, i444 ? FREERDP_CODEC_AV2_I444_10BIT : FREERDP_CODEC_AV2_I420_10BIT),
		    &why);
		const BOOL ten = (confirm.flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
		if (!ten && ((offered->flags & RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED) != 0))
		{
			choice->refusal = why ? why : "the client named 10-bit AV2";
			return TRUE;
		}
		WLog_INFO(TAG, "AV2 to this client: %s %s (%s)", i444 ? "4:4:4" : "4:2:0",
		          ten ? "10-bit" : "8-bit", why ? why : "");
	}
#endif
	choice->caps = confirm;
	return TRUE;
}

/* 8.1 and 8, tried last */
WINPR_ATTR_NODISCARD
static BOOL try_old_version(const SHADOW_GFX_SERVER* server, const RDPGFX_CAPSET* sets,
                            UINT32 count, UINT32 version, SHADOW_GFX_CHOICE* choice)
{
	if (caps_filtered(server->capsFilter, version))
		return FALSE;
	for (UINT32 index = 0; index < count; index++)
	{
		if (sets[index].version != version)
			continue;

		SHADOW_GFX_SWITCHES* use = &choice->use;
		choice->caps = sets[index];
		use->avc444v2 = FALSE;
		use->avc444 = FALSE;
		use->thinClient = (sets[index].flags & RDPGFX_CAPS_FLAG_THINCLIENT) != 0;
		use->smallCache = (sets[index].flags & RDPGFX_CAPS_FLAG_SMALL_CACHE) != 0;
		if (version == RDPGFX_CAPVERSION_8)
			use->h264 = FALSE;
		else if (!encodes(server, FREERDP_CODEC_AVC420))
			choice->caps.flags &= ~RDPGFX_CAPS_FLAG_AVC420_ENABLED;
		return TRUE;
	}
	return FALSE;
}

#if defined(WITH_GFX_AZURE)
/* HEVC on or off and its chroma. The client's named form, the server's switches, the build, then
 * hardware first for an open chroma (shadow_server_hevc_open_chroma, said at the start). */
static void choose_hevc(const SHADOW_GFX_SERVER* server, const RDPGFX_CAPSET* sets, UINT32 count,
                        SHADOW_GFX_CHOICE* choice)
{
	SHADOW_GFX_SWITCHES* use = &choice->use;
	const BOOL encodesHevc = encodes(server, FREERDP_CODEC_HEVC_I420);
	SHADOW_HEVC_CHROMA_WHY why = SHADOW_HEVC_CHROMA_RUNTIME;
	BOOL fromFrdp3 = FALSE;
	const BOOL named444 = shadow_gfx_hevc_client_named_444(sets, count, &fromFrdp3);
	use->hevc = use->hevc && encodesHevc;
	use->hevc444 = shadow_gfx_hevc_chroma(
	    shadow_gfx_hevc_client_offers_444(sets, count), use->hevc444, server->hevcNamed444,
	    encodes(server, FREERDP_CODEC_HEVC_I444), named444, server->hevcOpen444, &why);
	choice->refusal = shadow_gfx_hevc_named_refusal(
	    choice->hevcFlags, named444, use->hevc444, encodesHevc, server->hevcDepth,
	    encodes(server,
	            use->hevc444 ? FREERDP_CODEC_HEVC_I444_10BIT : FREERDP_CODEC_HEVC_I420_10BIT));
	if (choice->refusal || !use->hevc)
		return;
	const BOOL byClient =
	    (why == SHADOW_HEVC_CHROMA_CLIENT_NAMED) || (why == SHADOW_HEVC_CHROMA_RUNTIME);
	WLog_INFO(TAG, "HEVC chroma %s, %s%s", use->hevc444 ? "4:4:4" : "4:2:0",
	          shadow_gfx_hevc_chroma_why_str(why),
	          !byClient ? "" : (fromFrdp3 ? " (FRDP_3)" : " (inferred from its offer)"));
}
#endif

UINT shadow_gfx_choose(const SHADOW_GFX_SERVER* server, const RDPGFX_CAPSET* sets, UINT32 count,
                       SHADOW_GFX_CHOICE* choice)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(sets || (count == 0));
	WINPR_ASSERT(choice);

	memset(choice, 0, sizeof(*choice));
	choice->use = server->ceiling;
	choice->hevcFlags = shadow_caps_hevc_flags(sets, count);
	SHADOW_GFX_SWITCHES* use = &choice->use;

	UINT32 versions[16] = WINPR_C_ARRAY_INIT;
	size_t versionCount = server_versions(server, versions, ARRAYSIZE(versions));

	const BOOL h264 =
	    encodes(server, FREERDP_CODEC_AVC420) || encodes(server, FREERDP_CODEC_AVC444);

#if defined(WITH_GFX_AV1)
	use->av1 = use->av1 && encodes(server, FREERDP_CODEC_AV1_I420);
	if (use->av1 && (use->av1Profile > 1))
		return ERROR_BAD_PROFILE;
#endif
#if defined(WITH_GFX_AV2)
	if (use->av2 && !encodes(server, FREERDP_CODEC_AV2_I420))
	{
		WLog_INFO(TAG, "AV2: the client offers it, this server has no AV2 encoder: the next "
		               "codec in the order");
		use->av2 = FALSE;
	}
	if (use->av2 && (use->av2Profile > 1))
		return ERROR_BAD_PROFILE;
#else
	/* built without AV2: the client's AV2 caps (RDPGFX_CAPVERSION_FRDP_2, 0x00020000, declared
	 * only in AV2 builds) are passed by as unknown; say so, as above */
	for (UINT32 x = 0; x < count; x++)
	{
		if (sets[x].version == 0x00020000u)
		{
			WLog_INFO(TAG, "AV2: the client offers it, this server is built without AV2: the "
			               "next codec in the order");
			break;
		}
	}
#endif
#if defined(WITH_GFX_AZURE)
	choose_hevc(server, sets, count, choice);
	if (choice->refusal)
		return CHANNEL_RC_OK;
#endif

	/* the client's own order of the versions the server supports (shadow_caps_order.h), once
	 * the server knows which codecs it sends this client */
	if (server->followClientOrder)
	{
		UINT32 ordered[ARRAYSIZE(versions)] = WINPR_C_ARRAY_INIT;
		versionCount = shadow_caps_client_order(sets, count, versions, versionCount, use->av2,
		                                        use->av1, use->hevc, ordered, ARRAYSIZE(ordered));
		memcpy(versions, ordered, sizeof(ordered));
	}

	/* a set with AVC off and nothing else this server sends goes after the client's 8.1 set
	 * with AVC420 (shadow_caps_81_first) */
	const BOOL avc81 =
	    h264 && use->h264 && !caps_filtered(server->capsFilter, RDPGFX_CAPVERSION_81);
	for (size_t x = 0; x < versionCount; x++)
	{
		if (avc81 && shadow_caps_81_first(sets, count, versions[x], use->hevc))
			continue;
		if (try_version(server, h264, sets, count, versions[x], choice))
			return CHANNEL_RC_OK;
	}

	if (try_old_version(server, sets, count, RDPGFX_CAPVERSION_81, choice) ||
	    try_old_version(server, sets, count, RDPGFX_CAPVERSION_8, choice))
		return CHANNEL_RC_OK;
	return CHANNEL_RC_UNSUPPORTED_VERSION;
}

UINT32 shadow_gfx_codec_forms(UINT32 forms)
{
	static const UINT32 codecs[] = {
		FREERDP_CODEC_AVC420 | FREERDP_CODEC_AVC444,
#if defined(WITH_GFX_AV1)
		FREERDP_CODEC_AV1_I420 | FREERDP_CODEC_AV1_I444 | FREERDP_CODEC_AV1_I420_10BIT |
		    FREERDP_CODEC_AV1_I444_10BIT,
#endif
#if defined(WITH_GFX_AV2)
		FREERDP_CODEC_AV2_I420 | FREERDP_CODEC_AV2_I444 | FREERDP_CODEC_AV2_I420_10BIT |
		    FREERDP_CODEC_AV2_I444_10BIT,
#endif
#if defined(WITH_GFX_AZURE)
		FREERDP_CODEC_HEVC_I420 | FREERDP_CODEC_HEVC_I444 | FREERDP_CODEC_HEVC_I420_10BIT |
		    FREERDP_CODEC_HEVC_I444_10BIT,
#endif
	};
	UINT32 all = 0;
	for (size_t x = 0; x < ARRAYSIZE(codecs); x++)
	{
		if ((codecs[x] & forms) != 0)
			all |= codecs[x];
	}
	return all;
}

typedef struct
{
	const SHADOW_GFX_SERVER* server;
	UINT32 broken;
} WITHOUT_BROKEN;

static BOOL encodes_without_broken(void* arg, UINT32 codec)
{
	const WITHOUT_BROKEN* without = arg;
	WINPR_ASSERT(without);
	return ((without->broken & codec) == 0) && encodes(without->server, codec);
}

/* whether a video codec goes with that confirm */
WINPR_ATTR_NODISCARD
static BOOL chose_video(const SHADOW_GFX_CHOICE* choice)
{
	const SHADOW_GFX_SWITCHES* use = &choice->use;
	const UINT32 version = choice->caps.version;
	const UINT32 flags = choice->caps.flags;
#if defined(WITH_GFX_AV1)
	if (version == RDPGFX_CAPVERSION_FRDP_1)
		return use->av1;
#endif
#if defined(WITH_GFX_AV2)
	if (version == RDPGFX_CAPVERSION_FRDP_2)
		return use->av2;
#endif
#if defined(WITH_GFX_AZURE)
	if (use->hevc && (version >= RDPGFX_CAPVERSION_112) &&
	    ((flags & RDPGFX_CAPS_FLAG_HEVC_ENABLE) != 0))
		return TRUE;
#endif
	if (version == RDPGFX_CAPVERSION_81)
		return use->h264 && ((flags & RDPGFX_CAPS_FLAG_AVC420_ENABLED) != 0);
	return (version >= RDPGFX_CAPVERSION_10) && ((flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0) &&
	       (use->h264 || use->avc444 || use->avc444v2);
}

BOOL shadow_gfx_choose_next(const SHADOW_GFX_SERVER* server, const RDPGFX_CAPSET* sets,
                            UINT32 count, UINT32 broken, SHADOW_GFX_CHOICE* choice)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(sets || (count == 0));
	WINPR_ASSERT(choice);

	WITHOUT_BROKEN without = { .server = server, .broken = shadow_gfx_codec_forms(broken) };
	SHADOW_GFX_SERVER rest = *server;
	rest.encodes = encodes_without_broken;
	rest.arg = &without;

	RDPGFX_CAPSET* left = nullptr;
	if (count > 0)
	{
		left = calloc(count, sizeof(RDPGFX_CAPSET));
		if (!left)
			return FALSE;
	}
	UINT32 kept = 0;
	for (UINT32 x = 0; x < count; x++)
	{
		RDPGFX_CAPSET set = sets[x];
#if defined(WITH_GFX_AZURE)
		/* a named HEVC form that broke is no reason to refuse the others */
		if ((without.broken & FREERDP_CODEC_HEVC_I420) != 0)
		{
			if (set.version == RDPGFX_CAPVERSION_FRDP_3)
				continue;
			if (set.version >= RDPGFX_CAPVERSION_112)
				set.flags &= ~(RDPGFX_CAPS_FLAG_HEVC_ENABLE | RDPGFX_CAPS_FLAG_HEVC_I444);
		}
#endif
		left[kept++] = set;
	}
	const BOOL rc = (shadow_gfx_choose(&rest, left, kept, choice) == CHANNEL_RC_OK) &&
	                !choice->refusal && chose_video(choice);
	free(left);
	return rc;
}
