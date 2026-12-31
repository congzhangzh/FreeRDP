/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: the codec chosen for a client, at its login and again later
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

/* shadow_gfx_choose(): what a login is answered, for a client that offers every codec and for one
 * that offers H.264 only, and the same answers again after any other offer of the connection. */

#include <freerdp/config.h>

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/wtsapi.h>

#include <freerdp/codecs.h>

#include "../shadow_gfx_choice.h"

#define CHECK(cond)                                                               \
	do                                                                            \
	{                                                                             \
		if (!(cond))                                                              \
		{                                                                         \
			(void)fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #cond); \
			return FALSE;                                                         \
		}                                                                         \
	} while (0)

typedef struct
{
	RDPGFX_CAPSET sets[24];
	UINT32 count;
} offer_t;

static void add(offer_t* offer, UINT32 version, UINT32 flags)
{
	const RDPGFX_CAPSET set = { .version = version, .length = 4, .flags = flags };
	offer->sets[offer->count++] = set;
}

/* 8 to 10.7, as FreeRDP's client lists them */
static void add_classic(offer_t* offer, BOOL avc420, BOOL avc444)
{
	static const UINT32 v10[] = { RDPGFX_CAPVERSION_10,  RDPGFX_CAPVERSION_101,
		                          RDPGFX_CAPVERSION_102, RDPGFX_CAPVERSION_103,
		                          RDPGFX_CAPVERSION_104, RDPGFX_CAPVERSION_105,
		                          RDPGFX_CAPVERSION_106, RDPGFX_CAPVERSION_106_ERR,
		                          RDPGFX_CAPVERSION_107 };
	add(offer, RDPGFX_CAPVERSION_8, 0);
	add(offer, RDPGFX_CAPVERSION_81, avc420 ? RDPGFX_CAPS_FLAG_AVC420_ENABLED : 0);
	for (size_t x = 0; x < ARRAYSIZE(v10); x++)
		add(offer, v10[x], avc444 ? 0 : RDPGFX_CAPS_FLAG_AVC_DISABLED);
}

static BOOL encodes_all(void* arg, UINT32 codec)
{
	const UINT32* lacking = arg;
	return !lacking || ((*lacking & codec) == 0);
}

/* a server with every codec on, its codec order the default one */
static SHADOW_GFX_SERVER server_all(UINT32* lacking)
{
	SHADOW_GFX_SERVER server = {
		.ceiling = { .h264 = TRUE,
		             .avc444 = TRUE,
		             .avc444v2 = TRUE,
		             .progressive = TRUE,
		             .progressiveV2 = TRUE,
		             .rfx = TRUE,
		             .planar = TRUE,
		             .av1 = TRUE,
		             .av1Profile = 1,
		             .av2 = TRUE,
		             .av2Profile = 1,
		             .hevc = TRUE,
		             .hevc444 = TRUE },
		.codecOrder = { SHADOW_GFX_CODEC_HEVC, SHADOW_GFX_CODEC_AV1, SHADOW_GFX_CODEC_AV2,
		                SHADOW_GFX_CODEC_AVC444, SHADOW_GFX_CODEC_AVC420, SHADOW_GFX_CODEC_RFX,
		                SHADOW_GFX_CODEC_PROGRESSIVE, SHADOW_GFX_CODEC_PLANAR },
		.followClientOrder = TRUE,
		.hevcOpen444 = TRUE,
		.hevcDepth = 10,
		.encodes = encodes_all,
		.arg = lacking
	};
	return server;
}

static BOOL chosen(const char* what, const SHADOW_GFX_SERVER* server, const offer_t* offer,
                   UINT32 version, UINT32 flags, SHADOW_GFX_CHOICE* choice)
{
	const UINT rc = shadow_gfx_choose(server, offer->sets, offer->count, choice);
	const BOOL ok = (rc == CHANNEL_RC_OK) && !choice->refusal &&
	                (choice->caps.version == version) && (choice->caps.flags == flags);
	(void)fprintf(stderr,
	              "%s: %s: rc %" PRIu32 ", 0x%08" PRIx32 " flags 0x%08" PRIx32 " (want 0x%08" PRIx32
	              " flags 0x%08" PRIx32 ")%s%s\n",
	              ok ? "ok" : "FAIL", what, rc, choice->caps.version, choice->caps.flags, version,
	              flags, choice->refusal ? ", refused: " : "",
	              choice->refusal ? choice->refusal : "");
	return ok;
}

static BOOL h264_only(const SHADOW_GFX_SERVER* server)
{
	offer_t offer = WINPR_C_ARRAY_INIT;
	add_classic(&offer, TRUE, TRUE);
	SHADOW_GFX_CHOICE choice = WINPR_C_ARRAY_INIT;
	CHECK(chosen("H.264 only", server, &offer, RDPGFX_CAPVERSION_107, 0, &choice));
	CHECK(choice.use.avc444v2 && choice.use.avc444 && choice.use.h264);
	return TRUE;
}

static BOOL test_h264(void)
{
	UINT32 lacking = 0;
	SHADOW_GFX_SERVER server = server_all(&lacking);
	CHECK(h264_only(&server));
	server.followClientOrder = FALSE;
	CHECK(h264_only(&server));

	/* AVC420 alone: 10.x would leave it nothing, 8.1 carries it */
	offer_t offer = WINPR_C_ARRAY_INIT;
	add_classic(&offer, TRUE, FALSE);
	SHADOW_GFX_CHOICE choice = WINPR_C_ARRAY_INIT;
	server.followClientOrder = TRUE;
	CHECK(chosen("AVC420 only", &server, &offer, RDPGFX_CAPVERSION_81,
	             RDPGFX_CAPS_FLAG_AVC420_ENABLED, &choice));
	CHECK(choice.use.h264 && !choice.use.avc444 && !choice.use.avc444v2);

	/* a server without an H.264 encoder */
	lacking = FREERDP_CODEC_AVC420 | FREERDP_CODEC_AVC444;
	offer.count = 0;
	add_classic(&offer, TRUE, TRUE);
	CHECK(chosen("H.264 only, no encoder", &server, &offer, RDPGFX_CAPVERSION_107,
	             RDPGFX_CAPS_FLAG_AVC_DISABLED, &choice));
	CHECK(!choice.use.h264 && !choice.use.avc444 && !choice.use.avc444v2);

	/* nothing this server can confirm */
	CHECK(shadow_gfx_choose(&server, nullptr, 0, &choice) == CHANNEL_RC_UNSUPPORTED_VERSION);
	return TRUE;
}

#if defined(WITH_GFX_AZURE)
static void add_hevc(offer_t* offer, BOOL avc)
{
	const UINT32 flags = avc ? 0 : RDPGFX_CAPS_FLAG_AVC_DISABLED;
	add(offer, RDPGFX_CAPVERSION_111, flags);
	add(offer, RDPGFX_CAPVERSION_112, flags | RDPGFX_CAPS_FLAG_HEVC_ENABLE);
	add(offer, RDPGFX_CAPVERSION_113, flags | RDPGFX_CAPS_FLAG_HEVC_ENABLE);
	add(offer, RDPGFX_CAPVERSION_115,
	    flags | RDPGFX_CAPS_FLAG_HEVC_ENABLE | RDPGFX_CAPS_FLAG_HEVC_I444);
}

static BOOL test_hevc(void)
{
	const UINT32 i444 = RDPGFX_CAPS_FLAG_HEVC_ENABLE | RDPGFX_CAPS_FLAG_HEVC_I444;
	const UINT32 open = RDPGFX_CAPS_FLAG_HEVC_NAMING | RDPGFX_CAPS_FLAG_HEVC_10BIT;
	UINT32 lacking = 0;
	SHADOW_GFX_SERVER server = server_all(&lacking);
	SHADOW_GFX_CHOICE choice = WINPR_C_ARRAY_INIT;

	/* every codec, HEVC preferred */
	offer_t all = WINPR_C_ARRAY_INIT;
	add(&all, RDPGFX_CAPVERSION_FRDP_3, open);
	add_classic(&all, TRUE, TRUE);
#if defined(WITH_GFX_AV2)
	add(&all, RDPGFX_CAPVERSION_FRDP_2, RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED);
#endif
#if defined(WITH_GFX_AV1)
	add(&all, RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED);
#endif
	add_hevc(&all, TRUE);
	CHECK(chosen("everything, HEVC first", &server, &all, RDPGFX_CAPVERSION_115, i444, &choice));
	CHECK(choice.use.hevc && choice.use.hevc444 && (choice.hevcFlags == open));
	server.followClientOrder = FALSE;
	CHECK(chosen("everything, the server's order", &server, &all, RDPGFX_CAPVERSION_115, i444,
	             &choice));
	server.followClientOrder = TRUE;

	/* the server set to 4:2:0 */
	server.ceiling.hevc444 = FALSE;
	CHECK(chosen("everything, /gfx-hevc:i420", &server, &all, RDPGFX_CAPVERSION_115,
	             RDPGFX_CAPS_FLAG_HEVC_ENABLE, &choice));
	server.ceiling.hevc444 = TRUE;

	/* HEVC off: the next in the client's order */
	server.ceiling.hevc = FALSE;
#if defined(WITH_GFX_AV1)
	CHECK(chosen("everything, HEVC off", &server, &all, RDPGFX_CAPVERSION_FRDP_1, 0, &choice));
#endif
	server.ceiling.hevc = TRUE;

	/* only HEVC 4:2:0, then every other offer on the same connection: each is answered as if it
	 * were the first */
	offer_t i420 = WINPR_C_ARRAY_INIT;
	add(&i420, RDPGFX_CAPVERSION_FRDP_3, open | RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED);
	add(&i420, RDPGFX_CAPVERSION_112, RDPGFX_CAPS_FLAG_AVC_DISABLED | RDPGFX_CAPS_FLAG_HEVC_ENABLE);
	add(&i420, RDPGFX_CAPVERSION_115, RDPGFX_CAPS_FLAG_AVC_DISABLED | RDPGFX_CAPS_FLAG_HEVC_ENABLE);
	CHECK(chosen("HEVC 4:2:0 only", &server, &i420, RDPGFX_CAPVERSION_115,
	             RDPGFX_CAPS_FLAG_AVC_DISABLED | RDPGFX_CAPS_FLAG_HEVC_ENABLE, &choice));
	CHECK(choice.use.hevc && !choice.use.hevc444 && !choice.use.avc444);
	const SHADOW_GFX_SWITCHES left = choice.use;
	CHECK(h264_only(&server));
	CHECK(chosen("everything again", &server, &all, RDPGFX_CAPVERSION_115, i444, &choice));

	/* what it was: the first answer taken for the server's limit */
	SHADOW_GFX_SERVER stuck = server;
	stuck.ceiling = left;
	offer_t avc = WINPR_C_ARRAY_INIT;
	add_classic(&avc, TRUE, TRUE);
	CHECK(shadow_gfx_choose(&stuck, avc.sets, avc.count, &choice) == CHANNEL_RC_OK);
	CHECK(!choice.use.avc444 && !choice.use.avc444v2);

	/* 4:4:4 named and not to be had: refused with a reason, nothing chosen */
	offer_t named = WINPR_C_ARRAY_INIT;
	add(&named, RDPGFX_CAPVERSION_FRDP_3, open | RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED);
	add(&named, RDPGFX_CAPVERSION_115, RDPGFX_CAPS_FLAG_AVC_DISABLED | i444);
	lacking = FREERDP_CODEC_HEVC_I444;
	CHECK(shadow_gfx_choose(&server, named.sets, named.count, &choice) == CHANNEL_RC_OK);
	CHECK(choice.refusal && (choice.caps.version == 0));
	return TRUE;
}
#endif

#if defined(WITH_GFX_AV1)
static BOOL test_av1(void)
{
	UINT32 lacking = 0;
	SHADOW_GFX_SERVER server = server_all(&lacking);
	SHADOW_GFX_CHOICE choice = WINPR_C_ARRAY_INIT;
	const UINT32 ten = RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED | RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED;

	offer_t offer = WINPR_C_ARRAY_INIT;
	add_classic(&offer, TRUE, TRUE);
	add(&offer, RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPS_FLAG_AV1_I444_DISABLED | ten);
	CHECK(chosen("AV1 4:2:0 10-bit named", &server, &offer, RDPGFX_CAPVERSION_FRDP_1,
	             RDPGFX_CAPS_FLAG_AV1_I444_DISABLED | RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED,
	             &choice));

	server.av1Depth = 8;
	CHECK(shadow_gfx_choose(&server, offer.sets, offer.count, &choice) == CHANNEL_RC_OK);
	CHECK(choice.refusal != nullptr);
	server.av1Depth = 0;

	/* no AV1 encoder, or AV1 off: H.264 */
	lacking = FREERDP_CODEC_AV1_I420;
	CHECK(chosen("AV1, no encoder", &server, &offer, RDPGFX_CAPVERSION_107, 0, &choice));
	CHECK(!choice.use.av1 && choice.use.avc444);
	lacking = 0;
	server.ceiling.av1 = FALSE;
	CHECK(chosen("AV1 off", &server, &offer, RDPGFX_CAPVERSION_107, 0, &choice));

	/* a server set to 4:2:0 passes a 4:4:4 offer by */
	server.ceiling.av1 = TRUE;
	server.ceiling.av1Profile = 0;
	offer.sets[offer.count - 1].flags = RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED;
	CHECK(chosen("AV1 4:4:4, server 4:2:0", &server, &offer, RDPGFX_CAPVERSION_107, 0, &choice));
	server.ceiling.av1Profile = 7;
	CHECK(shadow_gfx_choose(&server, offer.sets, offer.count, &choice) == ERROR_BAD_PROFILE);
	return TRUE;
}
#endif

/* the codec in use broke: the next one, the broken ones left out */
static BOOL test_next(void)
{
	UINT32 lacking = 0;
	SHADOW_GFX_SERVER server = server_all(&lacking);
	SHADOW_GFX_CHOICE choice = WINPR_C_ARRAY_INIT;

	/* one form stands for its codec, and the others are not touched */
	const UINT32 avc = FREERDP_CODEC_AVC420 | FREERDP_CODEC_AVC444;
	CHECK(shadow_gfx_codec_forms(FREERDP_CODEC_AVC444) == avc);
	CHECK((shadow_gfx_codec_forms(0) == 0) &&
	      (shadow_gfx_codec_forms(FREERDP_CODEC_PROGRESSIVE) == 0));

	/* H.264 is the only one of the offer: none is left. RemoteFX is no video codec */
	offer_t h264 = WINPR_C_ARRAY_INIT;
	add_classic(&h264, TRUE, TRUE);
	CHECK(shadow_gfx_choose_next(&server, h264.sets, h264.count, 0, &choice));
	CHECK(!shadow_gfx_choose_next(&server, h264.sets, h264.count, avc, &choice));
	CHECK(!shadow_gfx_choose_next(&server, nullptr, 0, 0, &choice));

	/* none of the server's encoders can do another one */
	lacking = avc;
	CHECK(!shadow_gfx_choose_next(&server, h264.sets, h264.count, 0, &choice));
	lacking = 0;

#if defined(WITH_GFX_AZURE) && defined(WITH_GFX_AV1)
	/* HEVC, then AV1, then H.264, then none. HEVC 4:4:4 was named: no reason to refuse the rest */
	offer_t all = WINPR_C_ARRAY_INIT;
	add(&all, RDPGFX_CAPVERSION_FRDP_3,
	    RDPGFX_CAPS_FLAG_HEVC_NAMING | RDPGFX_CAPS_FLAG_HEVC_10BIT |
	        RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED);
	add_classic(&all, TRUE, TRUE);
	add(&all, RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED);
	add_hevc(&all, TRUE);
	CHECK(shadow_gfx_choose_next(&server, all.sets, all.count, 0, &choice));
	CHECK((choice.caps.version == RDPGFX_CAPVERSION_115) && choice.use.hevc);

	UINT32 broken = FREERDP_CODEC_HEVC_I444;
	CHECK(shadow_gfx_choose_next(&server, all.sets, all.count, broken, &choice));
	CHECK((choice.caps.version == RDPGFX_CAPVERSION_FRDP_1) && choice.use.av1 && !choice.use.hevc);

	broken |= FREERDP_CODEC_AV1_I444;
	CHECK(shadow_gfx_choose_next(&server, all.sets, all.count, broken, &choice));
	CHECK((choice.caps.version >= RDPGFX_CAPVERSION_10) && !choice.use.av1 && !choice.use.hevc);
	CHECK(((choice.caps.flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0) && choice.use.avc444);

	broken |= FREERDP_CODEC_AVC444;
	CHECK(!shadow_gfx_choose_next(&server, all.sets, all.count, broken, &choice));

	/* what the server's settings switched off does not come back this way */
	server.ceiling.av1 = FALSE;
	CHECK(shadow_gfx_choose_next(&server, all.sets, all.count, FREERDP_CODEC_HEVC_I420, &choice));
	CHECK(!choice.use.av1 && (choice.caps.version != RDPGFX_CAPVERSION_FRDP_1));
#endif
	return TRUE;
}

static BOOL test_switches(void)
{
	BOOL rc = FALSE;
	rdpSettings* settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
	if (!settings)
		return FALSE;
	const SHADOW_GFX_SWITCHES in = { .avc444 = TRUE, .rfx = TRUE, .av1Profile = 1, .hevc = TRUE };
	SHADOW_GFX_SWITCHES out = WINPR_C_ARRAY_INIT;
	rc = shadow_gfx_switches_set(settings, &in) && shadow_gfx_switches_get(settings, &out) &&
	     (memcmp(&in, &out, sizeof(in)) == 0);
	freerdp_settings_free(settings);
	if (!rc)
		(void)fprintf(stderr, "FAIL: the switches differ after set and get\n");
	return rc;
}

int TestShadowGfxChoice(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	if (!test_switches() || !test_h264() || !test_next())
		return -1;
#if defined(WITH_GFX_AZURE)
	if (!test_hevc())
		return -1;
#endif
#if defined(WITH_GFX_AV1)
	if (!test_av1())
		return -1;
#endif
	return 0;
}
