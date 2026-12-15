/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * /gfx-codec-strict's decisions (gfx_strict.c), every row of the rule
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

#include <freerdp/settings.h>
#include <freerdp/channels/rdpgfx.h>

#include "gfx_strict.h"

static int failures = 0;

#define CHECK(cond)                                                                 \
	do                                                                              \
	{                                                                               \
		if (!(cond))                                                                \
		{                                                                           \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			failures++;                                                             \
		}                                                                           \
	} while (0)

#define SURFACE (1920ull * 1080ull)
#define HALF (SURFACE / 2)

#if defined(WITH_GFX_AZURE)
/* the codecs whose chroma the next setup() names: HEVC:i444 and AV1:i420, not a bare HEVC */
static UINT32 setupNamed = (1u << RDPGFX_CODEC_ORDER_HEVC) | (1u << RDPGFX_CODEC_ORDER_AV1);

/* /gfx:HEVC:i444:10,AV1:i420, the strict check on */
static BOOL setup(GFX_STRICT* strict, BOOL on, UINT32 order, BOOL hevc444, UINT32 depth)
{
	rdpSettings* settings = freerdp_settings_new(0);
	if (!settings)
		return FALSE;
	BOOL rc = freerdp_settings_set_bool(settings, FreeRDP_GfxCodecStrict, on) &&
	          freerdp_settings_set_bool(settings, FreeRDP_GfxCodecHEVC444, hevc444) &&
	          freerdp_settings_set_uint32(settings, FreeRDP_GfxHEVCBitDepth, depth) &&
	          freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecAV1Profile, 0) &&
	          freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecChromaNamed, setupNamed) &&
	          freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecOrder, order);
	if (rc)
		rc = gfx_strict_init(strict, settings);
	freerdp_settings_free(settings);
	return rc;
}

static void test_init(void)
{
	GFX_STRICT strict = { 0 };
	CHECK(!setup(&strict, FALSE, RDPGFX_CODEC_ORDER_HEVC, TRUE, 10)); /* off */
	CHECK(!setup(&strict, TRUE, 0, TRUE, 10));                        /* nothing named */
	CHECK(setup(&strict, TRUE, RDPGFX_CODEC_ORDER_HEVC | (RDPGFX_CODEC_ORDER_AV1 << 4), TRUE, 10));
	CHECK(strcmp(strict.asked, "HEVC 4:4:4 10-bit or AV1 4:2:0") == 0);
	(void)fprintf(stderr, "asked: %s\n", strict.asked);
}

static void test_caps(void)
{
	GFX_STRICT strict = { 0 };
	char offers[160] = { 0 };
	CHECK(setup(&strict, TRUE, RDPGFX_CODEC_ORDER_HEVC, TRUE, 0));

	/* 11.5 with 4:4:4: what was asked */
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_115,
	                      RDPGFX_CAPS_FLAG_HEVC_ENABLE | RDPGFX_CAPS_FLAG_HEVC_I444, 0, offers,
	                      sizeof(offers)) == GFX_STRICT_OK);
	/* HEVC 4:2:0 only, 4:4:4 asked */
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_115, RDPGFX_CAPS_FLAG_HEVC_ENABLE, 0, offers,
	                      sizeof(offers)) == GFX_STRICT_MISMATCH);
	CHECK(strstr(offers, "HEVC 4:2:0") != nullptr);
	CHECK(strstr(offers, "HEVC 4:4:4") == nullptr);
	/* an older server: AVC only */
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_107, 0, 0, offers, sizeof(offers)) ==
	      GFX_STRICT_MISMATCH);
	CHECK(strcmp(offers, "AVC420, AVC444, RemoteFX, progressive") == 0);
	(void)fprintf(stderr, "10.7 offers: %s\n", offers);
#if defined(WITH_GFX_AV1)
	/* AV1, not asked */
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPS_FLAG_AV1_I444_DISABLED, 0,
	                      offers, sizeof(offers)) == GFX_STRICT_MISMATCH);
	CHECK(strcmp(offers, "AV1 4:2:0 8-bit") == 0);

	/* HEVC or AV1 asked: AV1 confirmed is one of them */
	CHECK(setup(&strict, TRUE, RDPGFX_CODEC_ORDER_HEVC | (RDPGFX_CODEC_ORDER_AV1 << 4), TRUE, 0));
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPS_FLAG_AV1_I444_DISABLED, 0,
	                      offers, sizeof(offers)) == GFX_STRICT_OK);
#endif
}

/* our server's persistent fallback: lossless frames over the whole surface */
static void test_lossless_fallback(void)
{
	GFX_STRICT strict = { 0 };
	char came[64] = { 0 };
	CHECK(setup(&strict, TRUE, RDPGFX_CODEC_ORDER_HEVC, TRUE, 0));
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_115,
	                      RDPGFX_CAPS_FLAG_HEVC_ENABLE | RDPGFX_CAPS_FLAG_HEVC_I444, 1000, came,
	                      sizeof(came)) == GFX_STRICT_OK);

	/* in the grace (1 s after the confirm): never, however many */
	for (int x = 0; x < 10; x++)
		CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_PLANAR, SURFACE, SURFACE, 1500, came,
		                       sizeof(came)) == GFX_STRICT_NEAR_MISS);
	/* after it: the third in a row */
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_PLANAR, SURFACE, SURFACE, 2100, came,
	                       sizeof(came)) == GFX_STRICT_NEAR_MISS);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_UNCOMPRESSED, HALF, SURFACE, 2200, came,
	                       sizeof(came)) == GFX_STRICT_NEAR_MISS);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_PLANAR, SURFACE, SURFACE, 2300, came,
	                       sizeof(came)) == GFX_STRICT_MISMATCH);
	CHECK(strcmp(came, "uncompressed or lossless pictures") == 0);

	/* a Reset Graphics starts the grace again */
	gfx_strict_reset(&strict, 5000);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_PLANAR, SURFACE, SURFACE, 5500, came,
	                       sizeof(came)) == GFX_STRICT_NEAR_MISS);
	CHECK(strict.losslessRun == 0);
}

/* a Windows-like mix: helpers beside the video, and a single large lossless area now and then */
static void test_windows_mix(void)
{
	GFX_STRICT strict = { 0 };
	char came[64] = { 0 };
	CHECK(setup(&strict, TRUE, RDPGFX_CODEC_ORDER_HEVC, TRUE, 0));
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_115,
	                      RDPGFX_CAPS_FLAG_HEVC_ENABLE | RDPGFX_CAPS_FLAG_HEVC_I444, 0, came,
	                      sizeof(came)) == GFX_STRICT_OK);
	const struct
	{
		UINT32 codecId;
		UINT64 area;
	} frames[] = {
		{ RDPGFX_CODECID_PLANAR, SURFACE }, /* the first frame after the confirm: in the grace */
		{ RDPGFX_CODECID_HEVC444, SURFACE },     { RDPGFX_CODECID_CLEARCODEC, 4096 },
		{ RDPGFX_CODECID_PLANAR, 64 * 64 },      { RDPGFX_CODECID_ALPHA, 32 * 32 },
		{ RDPGFX_CODECID_PLANAR, SURFACE },      { RDPGFX_CODECID_PLANAR, SURFACE },
		{ RDPGFX_CODECID_HEVC444, 800 * 600 },   { RDPGFX_CODECID_UNCOMPRESSED, SURFACE },
		{ RDPGFX_CODECID_CLEARCODEC, 200 * 30 }, { RDPGFX_CODECID_PLANAR, SURFACE },
		{ RDPGFX_CODECID_HEVC444, SURFACE },
	};
	for (size_t x = 0; x < sizeof(frames) / sizeof(frames[0]); x++)
	{
		const UINT64 now = (x == 0) ? 100 : 2000 + 100 * x;
		const GFX_STRICT_VERDICT v = gfx_strict_frame(&strict, frames[x].codecId, frames[x].area,
		                                              SURFACE, now, came, sizeof(came));
		CHECK((v == GFX_STRICT_OK) || (v == GFX_STRICT_NEAR_MISS));
	}
}

/* another video codec, or HEVC in the other chroma */
static void test_other_codec(void)
{
	GFX_STRICT strict = { 0 };
	char came[64] = { 0 };
	CHECK(setup(&strict, TRUE, RDPGFX_CODEC_ORDER_HEVC, TRUE, 0));
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_115,
	                      RDPGFX_CAPS_FLAG_HEVC_ENABLE | RDPGFX_CAPS_FLAG_HEVC_I444, 0, came,
	                      sizeof(came)) == GFX_STRICT_OK);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_HEVC444, SURFACE, SURFACE, 3000, came,
	                       sizeof(came)) == GFX_STRICT_OK);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_AVC420, SURFACE, SURFACE, 3100, came,
	                       sizeof(came)) == GFX_STRICT_MISMATCH);
	CHECK(strcmp(came, "AVC420") == 0);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_HEVC420, SURFACE, SURFACE, 3200, came,
	                       sizeof(came)) == GFX_STRICT_MISMATCH);
	CHECK(strcmp(came, "HEVC 4:2:0") == 0);

#if defined(WITH_GFX_AV1) && defined(WITH_GFX_AV2)
	/* AV1 asked, AV2 confirmed: the shared codec id is AV2's; no AV1 frame ever came */
	CHECK(setup(&strict, TRUE, RDPGFX_CODEC_ORDER_AV1, FALSE, 0));
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_FRDP_2, 0, 0, came, sizeof(came)) ==
	      GFX_STRICT_MISMATCH);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_AV1, SURFACE, SURFACE, 3300, came,
	                       sizeof(came)) == GFX_STRICT_NOT_SENT);
	CHECK(strcmp(came, "AV2") == 0);
	CHECK(strcmp(gfx_strict_ask_for(RDPGFX_CODECID_AV1, came), "AV2") == 0);
#endif
}

/* PO case 2b: AVC444 asked; RDPGFX 10.x caps have one AVC flag for 4:2:0 and 4:4:4, so a host
 * with AVC444 off confirms AVC and sends AVC420 from the first frame: "doesn't send", not
 * "switched". After an AVC444 frame in the same session, AVC420 is a switch (case 2). */
static void test_avc444_never_sent(void)
{
	GFX_STRICT strict = { 0 };
	char came[64] = { 0 };
	CHECK(setup(&strict, TRUE, RDPGFX_CODEC_ORDER_AVC444, FALSE, 0));
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_107, 0, 0, came, sizeof(came)) ==
	      GFX_STRICT_OK);
	/* a lossless helper and a planar tile first: no video codec yet, nothing decided */
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_PLANAR, 64 * 64, SURFACE, 2000, came,
	                       sizeof(came)) == GFX_STRICT_OK);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_AVC420, SURFACE, SURFACE, 2100, came,
	                       sizeof(came)) == GFX_STRICT_NOT_SENT);
	CHECK(strcmp(came, "AVC420") == 0);
	CHECK(strcmp(gfx_strict_ask_for(RDPGFX_CODECID_AVC420, came), "AVC420") == 0);

	/* the same session with an AVC444 frame first: then AVC420 is a switch */
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_107, 0, 0, came, sizeof(came)) ==
	      GFX_STRICT_OK);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_AVC444v2, SURFACE, SURFACE, 3000, came,
	                       sizeof(came)) == GFX_STRICT_OK);
	gfx_strict_reset(&strict, 3100); /* a resize: still the same session */
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_AVC420, SURFACE, SURFACE, 4200, came,
	                       sizeof(came)) == GFX_STRICT_MISMATCH);

	/* a new confirm (a reactivation) starts a new session: the AVC444 seen before is gone */
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_107, 0, 0, came, sizeof(came)) ==
	      GFX_STRICT_OK);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_AVC420, SURFACE, SURFACE, 5000, came,
	                       sizeof(came)) == GFX_STRICT_NOT_SENT);

	/* the /gfx values offered; none for a codec /gfx cannot ask for */
#if defined(WITH_GFX_AZURE)
	CHECK(strcmp(gfx_strict_ask_for(RDPGFX_CODECID_HEVC444, "HEVC 4:4:4"), "HEVC:i444") == 0);
#endif
#if defined(WITH_GFX_AV1)
	CHECK(strcmp(gfx_strict_ask_for(RDPGFX_CODECID_AV1, "AV1"), "AV1") == 0);
#endif
	CHECK(gfx_strict_ask_for(RDPGFX_CODECID_CAPROGRESSIVE, "progressive") == nullptr);
}

/* a bare /gfx:HEVC names the codec, not its chroma (FreeRDP_GfxCodecHEVC444 on: the best this
 * client decodes): HEVC 4:2:0 keeps the session, in the caps and in the frames; another codec
 * still ends it */
static void test_bare_hevc(void)
{
	GFX_STRICT strict = { 0 };
	char came[160] = { 0 };
	setupNamed = 0;
	CHECK(setup(&strict, TRUE, RDPGFX_CODEC_ORDER_HEVC, TRUE, 0));
	setupNamed = (1u << RDPGFX_CODEC_ORDER_HEVC) | (1u << RDPGFX_CODEC_ORDER_AV1);
	CHECK(strcmp(strict.asked, "HEVC") == 0);
	(void)fprintf(stderr, "bare HEVC asked: %s\n", strict.asked);
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_115, RDPGFX_CAPS_FLAG_HEVC_ENABLE, 0, came,
	                      sizeof(came)) == GFX_STRICT_OK);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_HEVC420, SURFACE, SURFACE, 3000, came,
	                       sizeof(came)) == GFX_STRICT_OK);
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_HEVC444, SURFACE, SURFACE, 3100, came,
	                       sizeof(came)) == GFX_STRICT_OK);
	/* the codec it stops sending is named as it was sent, the next session starts without one */
	CHECK(strict.inUse && (strcmp(strict.inUse, "HEVC 4:4:4") == 0));
	CHECK(gfx_strict_frame(&strict, RDPGFX_CODECID_AVC420, SURFACE, SURFACE, 3200, came,
	                       sizeof(came)) == GFX_STRICT_MISMATCH);
	CHECK(strict.inUse && (strcmp(strict.inUse, "HEVC 4:4:4") == 0));
	CHECK(gfx_strict_caps(&strict, RDPGFX_CAPVERSION_107, 0, 0, came, sizeof(came)) ==
	      GFX_STRICT_MISMATCH);
	CHECK(strict.inUse == nullptr);
}

#endif

int TestGdiGfxStrict(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
#if defined(WITH_GFX_AZURE)
	test_init();
	test_caps();
	test_lossless_fallback();
	test_windows_mix();
	test_other_codec();
	test_bare_hevc();
	test_avc444_never_sent();
#else
	(void)fprintf(stderr,
	              "TestGdiGfxStrict: built without HEVC (WITH_GFX_AZURE), its cases skipped\n");
#endif
	(void)fprintf(stderr, "TestGdiGfxStrict: %s (%d failed)\n", failures ? "FAILURE" : "SUCCESS",
	              failures);
	return failures ? -1 : 0;
}
