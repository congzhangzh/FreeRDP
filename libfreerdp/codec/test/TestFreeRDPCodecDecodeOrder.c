/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The decoder order: one table for every codec and platform, and the choice made from it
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

#include <stdio.h>
#include <string.h>

#include <winpr/environment.h>
#include <winpr/wlog.h>

#include <freerdp/codec/decode_order.h>
#include <freerdp/codec/codec_system.h>

#define MAX_ENTRIES 32

static int g_failures = 0;

#define CHECK(cond)                                                                        \
	do                                                                                     \
	{                                                                                      \
		if (!(cond))                                                                       \
		{                                                                                  \
			(void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			g_failures++;                                                                  \
		}                                                                                  \
	} while (0)

/* ---- the log: the choice at INFO, the declines at DEBUG, a failure at WARN ---- */

static size_t g_info = 0;
static size_t g_debug = 0;
static size_t g_warn = 0;
static char g_lastInfo[512] = WINPR_C_ARRAY_INIT;

static BOOL log_message(const wLogMessage* msg)
{
	/* the choice's lines: "<profile> decoder: ..." */
	if (!msg || !msg->TextString || (strstr(msg->TextString, " decoder: ") == nullptr))
		return TRUE;
	switch (msg->Level)
	{
		case WLOG_DEBUG:
			g_debug++;
			break;
		case WLOG_INFO:
			g_info++;
			(void)snprintf(g_lastInfo, sizeof(g_lastInfo), "%s", msg->TextString);
			break;
		case WLOG_WARN:
			g_warn++;
			break;
		default:
			break;
	}
	return TRUE;
}

static BOOL log_capture(void)
{
	wLog* root = WLog_GetRoot();
	if (!WLog_SetLogLevel(root, WLOG_DEBUG) ||
	    !WLog_SetLogAppenderType(root, WLOG_APPENDER_CALLBACK))
		return FALSE;
	wLogAppender* appender = WLog_GetLogAppender(root);
	wLogCallbacks callbacks = WINPR_C_ARRAY_INIT;
	callbacks.message = log_message;
	return appender && WLog_ConfigureAppender(appender, "callbacks", &callbacks);
}

static void log_reset(void)
{
	g_info = 0;
	g_debug = 0;
	g_warn = 0;
	g_lastInfo[0] = '\0';
}

/* ---- the table ---- */

static FREERDP_VIDEO_PROFILE profile(FREERDP_VIDEO_CODEC codec, UINT32 chroma, UINT32 bitDepth)
{
	const FREERDP_VIDEO_PROFILE p = { codec, chroma, bitDepth, 1920, 1080 };
	return p;
}

static BOOL order_is(FREERDP_DECODE_PLATFORM platform, const FREERDP_VIDEO_PROFILE* p,
                     const FREERDP_DECODER_ID* expected, size_t count)
{
	FREERDP_DECODER_ENTRY entries[MAX_ENTRIES] = WINPR_C_ARRAY_INIT;
	const size_t n = freerdp_decode_order(platform, p, entries, ARRAYSIZE(entries));
	BOOL same = (n == count);
	for (size_t x = 0; same && (x < n); x++)
		same = (entries[x].id == expected[x]);
	if (!same)
	{
		char text[64] = WINPR_C_ARRAY_INIT;
		(void)fprintf(stderr, "platform %d %s: got", (int)platform,
		              freerdp_video_profile_text(p, text, sizeof(text)));
		for (size_t x = 0; x < n; x++)
			(void)fprintf(stderr, " %s", entries[x].name);
		(void)fprintf(stderr, "\n");
	}
	return same;
}

#define ORDER_IS(platform, p, ...)                                     \
	do                                                                 \
	{                                                                  \
		const FREERDP_DECODER_ID expected_[] = { __VA_ARGS__ };        \
		CHECK(order_is(platform, p, expected_, ARRAYSIZE(expected_))); \
	} while (0)

static void test_orders(void)
{
	const FREERDP_VIDEO_PROFILE h264 = profile(FREERDP_VIDEO_CODEC_H264, 420, 8);
	const FREERDP_VIDEO_PROFILE hevc = profile(FREERDP_VIDEO_CODEC_HEVC, 444, 10);
	const FREERDP_VIDEO_PROFILE av1 = profile(FREERDP_VIDEO_CODEC_AV1, 444, 8);
	const FREERDP_VIDEO_PROFILE av2 = profile(FREERDP_VIDEO_CODEC_AV2, 420, 8);

	/* Windows: D3D11VA → D3D12VA → vendor MF → Microsoft MF (proof) → software → MF software */
	ORDER_IS(FREERDP_DECODE_PLATFORM_WINDOWS, &h264, FREERDP_DECODER_D3D11VA,
	         FREERDP_DECODER_D3D12VA, FREERDP_DECODER_MF_VENDOR, FREERDP_DECODER_MF_MICROSOFT,
	         FREERDP_DECODER_FFMPEG, FREERDP_DECODER_OPENH264, FREERDP_DECODER_MF_SOFTWARE);
	ORDER_IS(FREERDP_DECODE_PLATFORM_WINDOWS, &hevc, FREERDP_DECODER_D3D11VA,
	         FREERDP_DECODER_D3D12VA, FREERDP_DECODER_MF_VENDOR, FREERDP_DECODER_MF_MICROSOFT,
	         FREERDP_DECODER_FFMPEG, FREERDP_DECODER_MF_SOFTWARE);
	ORDER_IS(FREERDP_DECODE_PLATFORM_WINDOWS, &av1, FREERDP_DECODER_D3D11VA,
	         FREERDP_DECODER_D3D12VA, FREERDP_DECODER_MF_VENDOR, FREERDP_DECODER_MF_MICROSOFT,
	         FREERDP_DECODER_DAV1D, FREERDP_DECODER_LIBAOM, FREERDP_DECODER_MF_SOFTWARE);
	ORDER_IS(FREERDP_DECODE_PLATFORM_WINDOWS, &av2, FREERDP_DECODER_LIBAVM, FREERDP_DECODER_DAV2D);

	/* macOS: VideoToolbox (hardware required) → software → VideoToolbox software */
	ORDER_IS(FREERDP_DECODE_PLATFORM_MACOS, &h264, FREERDP_DECODER_VIDEOTOOLBOX,
	         FREERDP_DECODER_FFMPEG, FREERDP_DECODER_OPENH264,
	         FREERDP_DECODER_VIDEOTOOLBOX_SOFTWARE);
	ORDER_IS(FREERDP_DECODE_PLATFORM_MACOS, &hevc, FREERDP_DECODER_VIDEOTOOLBOX,
	         FREERDP_DECODER_FFMPEG, FREERDP_DECODER_VIDEOTOOLBOX_SOFTWARE);
	ORDER_IS(FREERDP_DECODE_PLATFORM_MACOS, &av1, FREERDP_DECODER_VIDEOTOOLBOX,
	         FREERDP_DECODER_DAV1D, FREERDP_DECODER_LIBAOM);

	/* Linux: VA-API (Intel, AMD) → NVIDIA's own kit last → software (codec system, list 2) */
	ORDER_IS(FREERDP_DECODE_PLATFORM_LINUX, &h264, FREERDP_DECODER_VAAPI, FREERDP_DECODER_NVDEC,
	         FREERDP_DECODER_FFMPEG, FREERDP_DECODER_OPENH264);
	ORDER_IS(FREERDP_DECODE_PLATFORM_LINUX, &hevc, FREERDP_DECODER_VAAPI, FREERDP_DECODER_NVDEC,
	         FREERDP_DECODER_FFMPEG);
	ORDER_IS(FREERDP_DECODE_PLATFORM_LINUX, &av1, FREERDP_DECODER_VAAPI, FREERDP_DECODER_NVDEC,
	         FREERDP_DECODER_DAV1D, FREERDP_DECODER_LIBAOM);
	ORDER_IS(FREERDP_DECODE_PLATFORM_LINUX, &av2, FREERDP_DECODER_LIBAVM, FREERDP_DECODER_DAV2D);

	ORDER_IS(FREERDP_DECODE_PLATFORM_ANDROID, &hevc, FREERDP_DECODER_MEDIACODEC,
	         FREERDP_DECODER_FFMPEG);
	ORDER_IS(FREERDP_DECODE_PLATFORM_BROWSER, &av1, FREERDP_DECODER_WEBCODECS,
	         FREERDP_DECODER_DAV1D, FREERDP_DECODER_LIBAOM);
}

/* The two rules for every platform and profile: hardware first, the OS software decoder last,
 * no decoder twice, names as freerdp_decoder_name() says. */
static void test_rules(void)
{
	const FREERDP_DECODE_PLATFORM platforms[] = { FREERDP_DECODE_PLATFORM_WINDOWS,
		                                          FREERDP_DECODE_PLATFORM_MACOS,
		                                          FREERDP_DECODE_PLATFORM_LINUX,
		                                          FREERDP_DECODE_PLATFORM_ANDROID,
		                                          FREERDP_DECODE_PLATFORM_BROWSER };
	const FREERDP_VIDEO_CODEC codecs[] = { FREERDP_VIDEO_CODEC_H264, FREERDP_VIDEO_CODEC_HEVC,
		                                   FREERDP_VIDEO_CODEC_AV1, FREERDP_VIDEO_CODEC_AV2 };
	for (size_t p = 0; p < ARRAYSIZE(platforms); p++)
	{
		for (size_t c = 0; c < ARRAYSIZE(codecs); c++)
		{
			for (UINT32 chroma = 420; chroma <= 444; chroma += 24)
			{
				for (UINT32 depth = 8; depth <= 10; depth += 2)
				{
					const FREERDP_VIDEO_PROFILE pr = profile(codecs[c], chroma, depth);
					FREERDP_DECODER_ENTRY e[MAX_ENTRIES] = WINPR_C_ARRAY_INIT;
					const size_t n = freerdp_decode_order(platforms[p], &pr, e, ARRAYSIZE(e));
					if (codecs[c] == FREERDP_VIDEO_CODEC_H264 && ((chroma != 420) || (depth != 8)))
					{
						CHECK(n == 0); /* RDP has no such H.264 */
						continue;
					}
					CHECK(n > 0);
					CHECK(n <= ARRAYSIZE(e));
					/* the count alone and a short array agree */
					CHECK(freerdp_decode_order(platforms[p], &pr, nullptr, 0) == n);
					FREERDP_DECODER_ENTRY one = WINPR_C_ARRAY_INIT;
					CHECK(freerdp_decode_order(platforms[p], &pr, &one, 1) == n);
					CHECK(one.id == e[0].id);

					BOOL seenSoftware = FALSE;
					for (size_t x = 0; x < n; x++)
					{
						CHECK(!(seenSoftware && e[x].hardware)); /* rule 1, then rule 2 */
						if (!e[x].hardware)
							seenSoftware = TRUE;
						CHECK(e[x].needsProof ==
						      e[x].hardware); /* every hardware decoder proves it */
						CHECK(e[x].name && (strcmp(e[x].name, freerdp_decoder_name(e[x].id)) == 0));
						for (size_t y = x + 1; y < n; y++)
							CHECK(e[x].id != e[y].id);
						const BOOL osSoftware = (e[x].id == FREERDP_DECODER_MF_SOFTWARE) ||
						                        (e[x].id == FREERDP_DECODER_VIDEOTOOLBOX_SOFTWARE);
						CHECK(!osSoftware || (x == n - 1));
					}
				}
			}
		}
	}
}

static void test_invalid(void)
{
	const FREERDP_VIDEO_PROFILE hevc = profile(FREERDP_VIDEO_CODEC_HEVC, 420, 8);
	const FREERDP_VIDEO_PROFILE hevc12 = profile(FREERDP_VIDEO_CODEC_HEVC, 420, 12);
	const FREERDP_VIDEO_PROFILE hevc422 = profile(FREERDP_VIDEO_CODEC_HEVC, 422, 8);
	const FREERDP_VIDEO_PROFILE none = profile(FREERDP_VIDEO_CODEC_NONE, 420, 8);
	CHECK(freerdp_decode_order(FREERDP_DECODE_PLATFORM_NONE, &hevc, nullptr, 0) == 0);
	CHECK(freerdp_decode_order(FREERDP_DECODE_PLATFORM_WINDOWS, nullptr, nullptr, 0) == 0);
	CHECK(freerdp_decode_order(FREERDP_DECODE_PLATFORM_WINDOWS, &hevc12, nullptr, 0) == 0);
	CHECK(freerdp_decode_order(FREERDP_DECODE_PLATFORM_WINDOWS, &hevc422, nullptr, 0) == 0);
	CHECK(freerdp_decode_order(FREERDP_DECODE_PLATFORM_WINDOWS, &none, nullptr, 0) == 0);
	CHECK(freerdp_decode_choice_new(nullptr, &hevc12, FALSE) == nullptr);
	CHECK(strcmp(freerdp_decoder_name(FREERDP_DECODER_NONE), "unknown") == 0);
	CHECK(strcmp(freerdp_video_codec_name(FREERDP_VIDEO_CODEC_AV1), "AV1") == 0);
	char text[64] = WINPR_C_ARRAY_INIT;
	const FREERDP_VIDEO_PROFILE hevc444 = profile(FREERDP_VIDEO_CODEC_HEVC, 444, 10);
	CHECK(strcmp(freerdp_video_profile_text(&hevc444, text, sizeof(text)), "HEVC 4:4:4 10-bit") ==
	      0);
}

/* What this build has is a subset of this platform's order, in the same order. */
static void test_native(void)
{
	const FREERDP_VIDEO_CODEC codecs[] = { FREERDP_VIDEO_CODEC_H264, FREERDP_VIDEO_CODEC_HEVC,
		                                   FREERDP_VIDEO_CODEC_AV1, FREERDP_VIDEO_CODEC_AV2 };
	for (size_t c = 0; c < ARRAYSIZE(codecs); c++)
	{
		const FREERDP_VIDEO_PROFILE pr = profile(codecs[c], 420, 8);
		FREERDP_DECODER_ENTRY all[MAX_ENTRIES] = WINPR_C_ARRAY_INIT;
		FREERDP_DECODER_ENTRY built[MAX_ENTRIES] = WINPR_C_ARRAY_INIT;
		const size_t n =
		    freerdp_decode_order(freerdp_decode_platform_native(), &pr, all, ARRAYSIZE(all));
		const size_t b = freerdp_decode_order_native(&pr, built, ARRAYSIZE(built));
		CHECK(b <= n);
		size_t y = 0;
		for (size_t x = 0; x < b; x++)
		{
			CHECK(freerdp_decode_order_built(built[x].id, codecs[c]));
			while ((y < n) && (all[y].id != built[x].id))
			{
				CHECK(!freerdp_decode_order_built(all[y].id, codecs[c]));
				y++;
			}
			CHECK(y < n);
			y++;
		}
		(void)printf("%s built:", freerdp_video_codec_name(codecs[c]));
		for (size_t x = 0; x < b; x++)
			(void)printf(" %s", built[x].name);
		(void)printf("\n");
	}
}

static void test_software_first(void)
{
	const FREERDP_VIDEO_PROFILE av1 = profile(FREERDP_VIDEO_CODEC_AV1, 420, 8);
	FREERDP_DECODER_ENTRY e[MAX_ENTRIES] = WINPR_C_ARRAY_INIT;
	const size_t n = freerdp_decode_order(FREERDP_DECODE_PLATFORM_WINDOWS, &av1, e, ARRAYSIZE(e));
	freerdp_decode_order_software_first(e, n);
	const FREERDP_DECODER_ID expected[] = { FREERDP_DECODER_DAV1D,       FREERDP_DECODER_LIBAOM,
		                                    FREERDP_DECODER_MF_SOFTWARE, FREERDP_DECODER_D3D11VA,
		                                    FREERDP_DECODER_D3D12VA,     FREERDP_DECODER_MF_VENDOR,
		                                    FREERDP_DECODER_MF_MICROSOFT };
	CHECK(n == ARRAYSIZE(expected));
	for (size_t x = 0; (x < n) && (x < ARRAYSIZE(expected)); x++)
		CHECK(e[x].id == expected[x]);
}

/* ---- the choice, with a fake machine: the step 0 laptop's answers ---- */

typedef struct
{
	size_t asked;
	FREERDP_DECODER_ID takes[4]; /* the decoders that take the stream */
} FAKE_MACHINE;

static BOOL fake_probe(void* context, const FREERDP_DECODER_ENTRY* entry,
                       const FREERDP_VIDEO_PROFILE* p, char* text, size_t size)
{
	FAKE_MACHINE* m = context;
	m->asked++;
	for (size_t x = 0; x < ARRAYSIZE(m->takes); x++)
	{
		if (m->takes[x] == entry->id)
		{
			(void)snprintf(text, size, "on the fake GPU");
			if (!entry->hardware)
				text[0] = '\0';
			return TRUE;
		}
	}
	(void)snprintf(text, size, "no %s Profile 1",
	               (p->codec == FREERDP_VIDEO_CODEC_AV1) ? "AV1" : "such");
	return FALSE;
}

static void test_choice(void)
{
	char text[512] = WINPR_C_ARRAY_INIT;

	/* AV1 4:4:4 on the step 0 laptop: no GPU takes it, dav1d does, and the log says why */
	{
		const FREERDP_VIDEO_PROFILE av1 = profile(FREERDP_VIDEO_CODEC_AV1, 444, 8);
		FAKE_MACHINE m = { 0, { FREERDP_DECODER_DAV1D } };
		FREERDP_DECODE_CHOICE* c = freerdp_decode_choice_new_ex(
		    nullptr, FREERDP_DECODE_PLATFORM_WINDOWS, &av1, FALSE, FALSE);
		CHECK(c != nullptr);
		log_reset();
		const FREERDP_DECODER_ENTRY* e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_DAV1D));
		CHECK(m.asked == 5);
		CHECK(g_debug == 5); /* D3D11VA, D3D12VA, vendor MF, Microsoft MF declined; dav1d chosen */
		CHECK(g_info == 0);  /* told at the first picture */
		CHECK(g_warn == 0);
		freerdp_decode_choice_proven(c, FALSE);
		CHECK(g_info == 1);
		CHECK(freerdp_decode_choice_hardware(c) == FREERDP_DECODE_HARDWARE_NO);
		(void)freerdp_decode_choice_text(c, text, sizeof(text));
		(void)printf("AV1 4:4:4 laptop: %s\n", text);
		CHECK(strstr(text, "dav1d (software), D3D11VA: no AV1 Profile 1;") == text);
		CHECK(strstr(g_lastInfo, "AV1 4:4:4 decoder: dav1d (software), D3D11VA:") != nullptr);
		/* the overlay's few words */
		CHECK(strcmp(freerdp_decode_choice_note(c), "no GPU decoder takes this profile") == 0);
		freerdp_decode_choice_free(c);
	}

	/* HEVC: D3D11VA takes it; it fails mid-stream: D3D12VA next, never D3D11VA again */
	{
		const FREERDP_VIDEO_PROFILE hevc = profile(FREERDP_VIDEO_CODEC_HEVC, 420, 10);
		FAKE_MACHINE m = {
			0, { FREERDP_DECODER_D3D11VA, FREERDP_DECODER_D3D12VA, FREERDP_DECODER_FFMPEG }
		};
		FREERDP_DECODE_CHOICE* c = freerdp_decode_choice_new_ex(
		    nullptr, FREERDP_DECODE_PLATFORM_WINDOWS, &hevc, FALSE, FALSE);
		log_reset();
		const FREERDP_DECODER_ENTRY* e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_D3D11VA));
		CHECK(g_info == 0); /* told at INFO once proven */
		/* FFmpeg's D3D11VA may drop to software in get_format: hardware only once proven */
		CHECK(freerdp_decode_choice_hardware(c) == FREERDP_DECODE_HARDWARE_UNKNOWN);
		CHECK(freerdp_decode_choice_note(c) == nullptr); /* not proven either way yet */
		(void)freerdp_decode_choice_text(c, text, sizeof(text));
		CHECK(strcmp(text, "D3D11VA on the fake GPU (hardware unproven)") == 0);
		const size_t infoBefore = g_info;
		freerdp_decode_choice_proven(c, TRUE);
		CHECK(g_info == infoBefore + 1);
		CHECK(strcmp(g_lastInfo, "HEVC 10-bit decoder: D3D11VA on the fake GPU (hardware)") == 0);
		CHECK(freerdp_decode_choice_hardware(c) == FREERDP_DECODE_HARDWARE_YES);
		(void)freerdp_decode_choice_text(c, text, sizeof(text));
		CHECK(strcmp(text, "D3D11VA on the fake GPU (hardware)") == 0);
		CHECK(freerdp_decode_choice_note(c) == nullptr);

		freerdp_decode_choice_failed(c, "device removed");
		CHECK(g_warn == 1);
		CHECK(freerdp_decode_choice_current(c) == nullptr);
		e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_D3D12VA));
		freerdp_decode_choice_proven(c, TRUE); /* each new decoder proves itself again */
		CHECK(g_info == 2);
		(void)freerdp_decode_choice_text(c, text, sizeof(text));
		(void)printf("HEVC after a failure: %s\n", text);
		CHECK(strcmp(text, "D3D12VA on the fake GPU (hardware), D3D11VA failed: device removed") ==
		      0);

		/* a reset of the same stream: the failed decoder stays out, the same line is not told
		 * again at INFO */
		freerdp_decode_choice_restart(c);
		CHECK(freerdp_decode_choice_current(c) == nullptr);
		e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_D3D12VA));
		freerdp_decode_choice_proven(c, TRUE);
		CHECK(g_info == 2);
		CHECK(freerdp_decode_choice_profile(c)->bitDepth == 10);

		freerdp_decode_choice_failed(c, "decode error");
		e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_FFMPEG));
		freerdp_decode_choice_proven(c, FALSE);
		CHECK(strcmp(freerdp_decode_choice_note(c), "the GPU decoder failed") == 0);
		freerdp_decode_choice_failed(c, "decode error");
		e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e == nullptr);
		CHECK(freerdp_decode_choice_note(c) ==
		      nullptr);     /* only the OS software decoder is left, and it declines */
		CHECK(g_warn == 3); /* three failures; none left is told at DEBUG */
		freerdp_decode_choice_free(c);
	}

	/* The client opens HEVC for up to 10 bits wherever it can decode them (gfx.c), and the
	 * server may still send 8-bit: the INFO line names what the first picture had (the macOS
	 * session said "HEVC 10-bit decoder: VideoToolbox" on an 8-bit stream) */
	{
		const FREERDP_VIDEO_PROFILE hevc = profile(FREERDP_VIDEO_CODEC_HEVC, 420, 10);
		FAKE_MACHINE m = { 0, { FREERDP_DECODER_VIDEOTOOLBOX } };
		FREERDP_DECODE_CHOICE* c = freerdp_decode_choice_new_ex(
		    nullptr, FREERDP_DECODE_PLATFORM_MACOS, &hevc, FALSE, FALSE);
		const FREERDP_DECODER_ENTRY* e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_VIDEOTOOLBOX));
		log_reset();
		freerdp_decode_choice_proven_depth(c, TRUE, 8);
		CHECK(g_info == 1);
		(void)printf("HEVC opened for 10 bits, 8-bit stream: %s\n", g_lastInfo);
		CHECK(strcmp(g_lastInfo, "HEVC decoder: VideoToolbox on the fake GPU (hardware)") == 0);
		/* the decoder is still the one opened for 10 bits: a reset keeps the choice */
		CHECK(freerdp_decode_choice_profile(c)->bitDepth == 10);

		/* the same decoder on a 10-bit stream says so */
		freerdp_decode_choice_restart(c);
		e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_VIDEOTOOLBOX));
		freerdp_decode_choice_proven_depth(c, TRUE, 10);
		CHECK(g_info == 2);
		CHECK(strcmp(g_lastInfo, "HEVC 10-bit decoder: VideoToolbox on the fake GPU (hardware)") ==
		      0);
		freerdp_decode_choice_free(c);

		/* 4:4:4: "HEVC 4:4:4 decoder", not "HEVC 4:4:4 10-bit decoder", on an 8-bit stream */
		const FREERDP_VIDEO_PROFILE hevc444 = profile(FREERDP_VIDEO_CODEC_HEVC, 444, 10);
		c = freerdp_decode_choice_new_ex(nullptr, FREERDP_DECODE_PLATFORM_MACOS, &hevc444, FALSE,
		                                 FALSE);
		e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_VIDEOTOOLBOX));
		log_reset();
		freerdp_decode_choice_proven_depth(c, TRUE, 8);
		CHECK(strcmp(g_lastInfo, "HEVC 4:4:4 decoder: VideoToolbox on the fake GPU (hardware)") ==
		      0);
		/* 0: the profile's depth, as freerdp_decode_choice_proven() */
		freerdp_decode_choice_restart(c);
		e = freerdp_decode_choice_select(c, fake_probe, &m);
		freerdp_decode_choice_proven_depth(c, TRUE, 0);
		CHECK(strstr(g_lastInfo, "HEVC 4:4:4 10-bit decoder: VideoToolbox") == g_lastInfo);
		freerdp_decode_choice_free(c);
	}

	/* Microsoft MF counts as hardware only with proof */
	{
		const FREERDP_VIDEO_PROFILE h264 = profile(FREERDP_VIDEO_CODEC_H264, 420, 8);
		FAKE_MACHINE m = { 0, { FREERDP_DECODER_MF_MICROSOFT } };
		FREERDP_DECODE_CHOICE* c = freerdp_decode_choice_new_ex(
		    nullptr, FREERDP_DECODE_PLATFORM_WINDOWS, &h264, FALSE, FALSE);
		const FREERDP_DECODER_ENTRY* e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_MF_MICROSOFT));
		CHECK(freerdp_decode_choice_hardware(c) == FREERDP_DECODE_HARDWARE_UNKNOWN);
		(void)freerdp_decode_choice_text(c, text, sizeof(text));
		CHECK(strstr(text, "(hardware unproven), ") != nullptr);
		log_reset();
		freerdp_decode_choice_proven(c, FALSE);
		CHECK(g_info == 1);
		CHECK(strstr(g_lastInfo, "(software), ") && strstr(g_lastInfo, "first picture is not on"));
		freerdp_decode_choice_proven(c, TRUE); /* told once: the first picture decides */
		CHECK(freerdp_decode_choice_hardware(c) == FREERDP_DECODE_HARDWARE_NO);
		(void)freerdp_decode_choice_text(c, text, sizeof(text));
		(void)printf("H.264 Microsoft MF without proof: %s\n", text);
		CHECK(strstr(text, "(software), ") != nullptr);
		CHECK(strcmp(freerdp_decode_choice_note(c), "its pictures are not on the GPU") == 0);
		freerdp_decode_choice_free(c);
	}

	/* /codec-first:software: honoured */
	{
		const FREERDP_VIDEO_PROFILE hevc = profile(FREERDP_VIDEO_CODEC_HEVC, 420, 8);
		FAKE_MACHINE m = { 0, { FREERDP_DECODER_D3D11VA, FREERDP_DECODER_FFMPEG } };
		FREERDP_DECODE_CHOICE* c = freerdp_decode_choice_new_ex(
		    nullptr, FREERDP_DECODE_PLATFORM_WINDOWS, &hevc, TRUE, FALSE);
		const FREERDP_DECODER_ENTRY* e = freerdp_decode_choice_select(c, fake_probe, &m);
		CHECK(e && (e->id == FREERDP_DECODER_FFMPEG));
		CHECK(m.asked == 1);
		freerdp_decode_choice_proven(c, FALSE);
		CHECK(strcmp(freerdp_decode_choice_note(c), "/codec-first:software") == 0);
		freerdp_decode_choice_free(c);

		/* a build with no GPU decoder at all (macOS order without VideoToolbox: software only) */
		const FREERDP_VIDEO_PROFILE av1 = profile(FREERDP_VIDEO_CODEC_AV1, 420, 8);
		FAKE_MACHINE sw = { 0, { FREERDP_DECODER_DAV1D } };
		c = freerdp_decode_choice_new_ex(nullptr, FREERDP_DECODE_PLATFORM_LINUX, &av1, FALSE, TRUE);
		e = freerdp_decode_choice_select(c, fake_probe, &sw);
		CHECK(e && (e->id == FREERDP_DECODER_DAV1D));
		freerdp_decode_choice_proven(c, FALSE);
		const char* note = freerdp_decode_choice_note(c);
		(void)printf("Linux AV1, built only: %s\n", note ? note : "(none)");
		CHECK(note != nullptr);
		freerdp_decode_choice_free(c);
	}

	/* /codec-list: every built decoder asked, in order */
	{
		const FREERDP_VIDEO_PROFILE hevc = profile(FREERDP_VIDEO_CODEC_HEVC, 420, 8);
		FAKE_MACHINE m = { 0, { FREERDP_DECODER_FFMPEG } };
		FREERDP_DECODE_PROBE_RESULT r[MAX_ENTRIES] = WINPR_C_ARRAY_INIT;
		const size_t n = freerdp_decode_order_probe_all(&hevc, fake_probe, &m, r, ARRAYSIZE(r));
		CHECK(n == freerdp_decode_order_native(&hevc, nullptr, 0));
		CHECK(m.asked == n);
		for (size_t x = 0; x < n; x++)
			CHECK(r[x].takes == (r[x].entry.id == FREERDP_DECODER_FFMPEG));
	}
}

/* FREERDP_DECODER_SKIP: the named decoders (any case) leave this build's choice, each said at
 * WARN; an unknown name changes nothing */
static void test_skip(void)
{
	const FREERDP_VIDEO_PROFILE av1 = profile(FREERDP_VIDEO_CODEC_AV1, 420, 8);
	FAKE_MACHINE m = { 0,
		               { FREERDP_DECODER_DAV1D, FREERDP_DECODER_LIBAOM, FREERDP_DECODER_D3D11VA,
		                 FREERDP_DECODER_VAAPI } };
	FREERDP_DECODE_CHOICE* c = freerdp_decode_choice_new(nullptr, &av1, FALSE);
	const FREERDP_DECODER_ENTRY* e = freerdp_decode_choice_select(c, fake_probe, &m);
	if (!e)
	{
		(void)printf("skip: this build decodes no AV1, not tested\n");
		freerdp_decode_choice_free(c);
		return;
	}
	const FREERDP_DECODER_ID first = e->id;
	char name[64] = WINPR_C_ARRAY_INIT;
	(void)snprintf(name, sizeof(name), "nonesuch,%s", e->name);
	for (char* p = name; *p; p++)
		*p = (char)(((*p >= 'A') && (*p <= 'Z')) ? (*p - 'A' + 'a') : *p);
	freerdp_decode_choice_free(c);

	CHECK(SetEnvironmentVariableA("FREERDP_DECODER_SKIP", name));
	log_reset();
	c = freerdp_decode_choice_new(nullptr, &av1, FALSE);
	CHECK(c != nullptr);
	CHECK(g_warn == 1);
	e = freerdp_decode_choice_select(c, fake_probe, &m);
	CHECK(!e || (e->id != first));
	freerdp_decode_choice_free(c);

	CHECK(SetEnvironmentVariableA("FREERDP_DECODER_SKIP", "nonesuch"));
	log_reset();
	c = freerdp_decode_choice_new(nullptr, &av1, FALSE);
	e = freerdp_decode_choice_select(c, fake_probe, &m);
	CHECK(e && (e->id == first));
	CHECK(g_warn == 0);
	freerdp_decode_choice_free(c);
	CHECK(SetEnvironmentVariableA("FREERDP_DECODER_SKIP", nullptr));
}

/* the codec system's lists: 14 forms, list 2 as strings, overrides checked whole, one label */
/* the overlay's two answers per form (freerdp_codec_round_answer): the first of a round that
 * takes the form and its GPU, or why none does; a host without a GPU says why */
static void test_round_answer(void)
{
	const FREERDP_CODEC_FORM* forms = nullptr;
	CHECK(freerdp_codec_forms(&forms) == 14);
	if (!forms)
		return;
	const FREERDP_CODEC_FORM* hevc = &forms[2]; /* HEVC 4:2:0 8-bit */
	const FREERDP_CODEC_FORM* av2 = &forms[10]; /* AV2 4:2:0 8-bit */
	FREERDP_CODEC_ROUND_ANSWER a = { 0 };

	/* a GPU-less host: every hardware backend declined, each with its reason; Kvazaar takes it */
	const FREERDP_CODEC_PROBE_RESULT noGpu[] = {
		{ "VA-API", TRUE, FALSE, "no render node" },
		{ "NVENC", TRUE, FALSE, "not in this build" },
		{ "Kvazaar", FALSE, TRUE, "" },
		{ "libavcodec", FALSE, TRUE, "" },
	};
	CHECK(freerdp_codec_round_answer(hevc, FREERDP_CODEC_ENCODE, FREERDP_CODEC_ROUND_HARDWARE,
	                                 noGpu, ARRAYSIZE(noGpu), &a));
	CHECK(!a.takes && (a.backend[0] == '\0'));
	CHECK(strcmp(a.text, "VA-API: no render node, NVENC: not in this build") == 0);
	CHECK(freerdp_codec_round_answer(hevc, FREERDP_CODEC_ENCODE, FREERDP_CODEC_ROUND_SOFTWARE,
	                                 noGpu, ARRAYSIZE(noGpu), &a));
	CHECK(a.takes && (strcmp(a.backend, "Kvazaar") == 0) && (a.text[0] == '\0'));

	/* a GPU: the first hardware backend that takes it, with what it runs on; a decline before
	 * it is not the answer */
	const FREERDP_CODEC_PROBE_RESULT gpu[] = {
		{ "D3D11VA", TRUE, FALSE, "the GPU has no such profile" },
		{ "D3D12VA", TRUE, TRUE, "NVIDIA GeForce RTX 5070 Laptop GPU" },
		{ "MediaFoundation", TRUE, TRUE, "AMD Radeon(TM) 610M" },
		{ "libavcodec", FALSE, TRUE, "ignored" },
	};
	CHECK(freerdp_codec_round_answer(hevc, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_HARDWARE, gpu,
	                                 ARRAYSIZE(gpu), &a));
	CHECK(a.takes && (strcmp(a.backend, "D3D12VA") == 0));
	CHECK(strcmp(a.text, "NVIDIA GeForce RTX 5070 Laptop GPU") == 0);
	CHECK(freerdp_codec_round_answer(hevc, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_SOFTWARE, gpu,
	                                 ARRAYSIZE(gpu), &a));
	CHECK(a.takes && (strcmp(a.backend, "libavcodec") == 0) && (a.text[0] == '\0'));

	/* no backend of the round for the codec at all */
	const FREERDP_CODEC_PROBE_RESULT avm[] = { { "libavm", FALSE, FALSE, "not in this build" } };
	CHECK(freerdp_codec_round_answer(av2, FREERDP_CODEC_ENCODE, FREERDP_CODEC_ROUND_HARDWARE, avm,
	                                 ARRAYSIZE(avm), &a));
	CHECK(!a.takes && (strcmp(a.text, "no hardware encoder for AV2 on this system") == 0));
	CHECK(freerdp_codec_round_answer(av2, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_HARDWARE,
	                                 nullptr, 0, &a));
	CHECK(strcmp(a.text, "no hardware decoder for AV2 on this system") == 0);
	CHECK(freerdp_codec_round_answer(av2, FREERDP_CODEC_ENCODE, FREERDP_CODEC_ROUND_SOFTWARE, avm,
	                                 ARRAYSIZE(avm), &a));
	CHECK(!a.takes && (strcmp(a.text, "libavm: not in this build") == 0));

	/* a decline without a reason still names its backend; bad arguments refused */
	const FREERDP_CODEC_PROBE_RESULT mute[] = { { "VA-API", TRUE, FALSE, "" } };
	CHECK(freerdp_codec_round_answer(hevc, FREERDP_CODEC_ENCODE, FREERDP_CODEC_ROUND_HARDWARE, mute,
	                                 1, &a));
	CHECK(strcmp(a.text, "VA-API: did not take it") == 0);
	CHECK(!freerdp_codec_round_answer(nullptr, FREERDP_CODEC_ENCODE, FREERDP_CODEC_ROUND_HARDWARE,
	                                  mute, 1, &a));
	CHECK(!freerdp_codec_round_answer(hevc, FREERDP_CODEC_ENCODE, FREERDP_CODEC_ROUND_HARDWARE,
	                                  nullptr, 1, &a));

	/* this machine's own answer for every form, both directions: a backend or a reason */
	for (size_t f = 0; f < 14; f++)
	{
		for (int d = FREERDP_CODEC_DECODE; d <= FREERDP_CODEC_ENCODE; d++)
		{
			FREERDP_CODEC_ROUND_ANSWER both[2] = { 0 };
			CHECK(freerdp_codec_form_rounds(&forms[f], (FREERDP_CODEC_DIRECTION)d, both));
			for (size_t r = 0; r < 2; r++)
			{
				CHECK(both[r].takes ? (both[r].backend[0] != '\0') : (both[r].text[0] != '\0'));
				(void)printf("form %" PRIuz " %s %s: %s%s%s\n", f + 1, d ? "encode" : "decode",
				             r ? "software" : "hardware", both[r].takes ? both[r].backend : "no",
				             both[r].text[0] ? ", " : "", both[r].text);
			}
		}
	}
}

static void test_codec_system(void)
{
	const FREERDP_CODEC_FORM* forms = nullptr;
	CHECK(freerdp_codec_forms(&forms) == 14);
	for (size_t x = 0; forms && (x < 14); x++)
		CHECK(forms[x].number == x + 1);
	CHECK(forms && forms[1].avc444 && (forms[1].profile.codec == FREERDP_VIDEO_CODEC_H264));
	CHECK(forms && (forms[13].profile.codec == FREERDP_VIDEO_CODEC_AV2) &&
	      (forms[13].profile.chroma == 444) && (forms[13].profile.bitDepth == 10));

	CHECK(strcmp(freerdp_codec_server_order(), "HEVC,AV1,AV2") == 0);
	CHECK(strcmp(freerdp_codec_backend_order(FREERDP_DECODE_PLATFORM_LINUX, FREERDP_CODEC_DECODE,
	                                         FREERDP_CODEC_ROUND_HARDWARE),
	             "VA-API,NVDEC") == 0);

	char why[256] = WINPR_C_ARRAY_INIT;
	/* a wrong list changes nothing and says why */
	CHECK(!freerdp_codec_order_override("decode-hardware=dav1d", why, sizeof(why)));
	CHECK(strstr(why, "software backend") != nullptr);
	/* the encoders' lists: their own names, their own rounds */
	CHECK(!freerdp_codec_order_override("encode-hardware=Kvazaar", why, sizeof(why)));
	CHECK(strstr(why, "software backend") != nullptr);
	CHECK(!freerdp_codec_order_override("encode-software=dav1d", why, sizeof(why)));
	CHECK(strstr(why, "not an encoder") != nullptr);
	CHECK(freerdp_codec_order_override("encode-software=Kvazaar,x265", why, sizeof(why)));
	CHECK(strcmp(freerdp_codec_backend_order(freerdp_decode_platform_native(), FREERDP_CODEC_ENCODE,
	                                         FREERDP_CODEC_ROUND_SOFTWARE),
	             "Kvazaar,x265") == 0);
	CHECK(freerdp_codec_order_override("", why, sizeof(why)));
	CHECK(strcmp(freerdp_codec_backend_order(FREERDP_DECODE_PLATFORM_LINUX, FREERDP_CODEC_ENCODE,
	                                         FREERDP_CODEC_ROUND_HARDWARE),
	             "VA-API,NVENC") == 0);
	BOOL hw = FALSE;
	CHECK(freerdp_codec_encoder_known("nvenc", &hw) && hw);
	CHECK(freerdp_codec_encoder_known("libaom", &hw) && !hw);
	CHECK(!freerdp_codec_encoder_known("dav1d", nullptr));
	/* every form has an encode list on every platform's native order */
	const FREERDP_CODEC_FORM* all = nullptr;
	const size_t nall = freerdp_codec_forms(&all);
	for (size_t x = 0; all && (x < nall); x++)
	{
		FREERDP_CODEC_PROBE_RESULT r[32] = WINPR_C_ARRAY_INIT;
		const size_t n = freerdp_codec_encode_probe_form(&all[x], r, ARRAYSIZE(r));
		CHECK(n > 0);
		for (size_t y = 0; (y < n) && (y < ARRAYSIZE(r)); y++)
		{
			CHECK(r[y].backend[0] != '\0');
			CHECK(r[y].takes || (r[y].text[0] != '\0'));
		}
	}
	CHECK(!freerdp_codec_order_override("decode-software=VA-API", why, sizeof(why)));
	CHECK(!freerdp_codec_order_override("decode-hardware=Nope", why, sizeof(why)));
	CHECK(strstr(why, "\"Nope\"") != nullptr);
	CHECK(!freerdp_codec_order_override("server=HEVC,VP9", why, sizeof(why)));
	CHECK(!freerdp_codec_order_override("encode=x", why, sizeof(why)));
	CHECK(!freerdp_codec_order_override("decode-hardware", why, sizeof(why)));
	CHECK(!freerdp_codec_order_override("server=HEVC,,AV1", why, sizeof(why)));
	/* the second key is wrong: the first is not applied either */
	CHECK(!freerdp_codec_order_override("server=AV1;decode-hardware=dav1d", why, sizeof(why)));
	CHECK(strcmp(freerdp_codec_server_order(), "HEVC,AV1,AV2") == 0);

	/* a right one: the native platform's order follows it, other platforms keep theirs */
	const FREERDP_DECODE_PLATFORM native = freerdp_decode_platform_native();
	const FREERDP_VIDEO_PROFILE av1 = profile(FREERDP_VIDEO_CODEC_AV1, 420, 8);
	CHECK(freerdp_codec_order_override(
	    "decode-hardware=;decode-software=libaom,dav1d;server=AV1,HEVC", why, sizeof(why)));
	CHECK(strcmp(freerdp_codec_server_order(), "AV1,HEVC") == 0);
	if (native == FREERDP_DECODE_PLATFORM_LINUX)
	{
		ORDER_IS(native, &av1, FREERDP_DECODER_LIBAOM, FREERDP_DECODER_DAV1D);
		ORDER_IS(FREERDP_DECODE_PLATFORM_MACOS, &av1, FREERDP_DECODER_VIDEOTOOLBOX,
		         FREERDP_DECODER_DAV1D, FREERDP_DECODER_LIBAOM);
	}
	/* "" restores every built-in list */
	CHECK(freerdp_codec_order_override("", why, sizeof(why)));
	CHECK(strcmp(freerdp_codec_server_order(), "HEVC,AV1,AV2") == 0);
	if (native == FREERDP_DECODE_PLATFORM_LINUX)
		ORDER_IS(native, &av1, FREERDP_DECODER_VAAPI, FREERDP_DECODER_NVDEC, FREERDP_DECODER_DAV1D,
		         FREERDP_DECODER_LIBAOM);

	BOOL hardware = TRUE;
	CHECK(freerdp_decoder_from_name("dav1d", &hardware) == FREERDP_DECODER_DAV1D);
	CHECK(!hardware);
	CHECK(freerdp_decoder_from_name("va-api", &hardware) == FREERDP_DECODER_VAAPI);
	CHECK(hardware);
	CHECK(freerdp_decoder_from_name("Nope", nullptr) == FREERDP_DECODER_NONE);

	/* the one label */
	char label[128] = WINPR_C_ARRAY_INIT;
	CHECK(strcmp(freerdp_codec_label("D3D11VA", TRUE, "NVIDIA GeForce RTX 5070 Laptop GPU", label,
	                                 sizeof(label)),
	             "D3D11VA (hardware, NVIDIA GeForce RTX 5070 Laptop GPU)") == 0);
	CHECK(strcmp(freerdp_codec_label("D3D11VA", TRUE, nullptr, label, sizeof(label)),
	             "D3D11VA (hardware)") == 0);
	CHECK(strcmp(freerdp_codec_label("dav1d", FALSE, "ignored", label, sizeof(label)),
	             "dav1d (software)") == 0);

	/* every form answers for every decoder of the order, AV2 10-bit too */
	for (size_t x = 0; forms && (x < 14); x++)
	{
		FREERDP_DECODE_PROBE_RESULT r[32] = WINPR_C_ARRAY_INIT;
		const size_t n = freerdp_codec_decode_probe_form(&forms[x], r, ARRAYSIZE(r));
		FREERDP_DECODER_ENTRY e[32] = WINPR_C_ARRAY_INIT;
		CHECK(n == freerdp_decode_order(native, &forms[x].profile, e, ARRAYSIZE(e)));
		for (size_t y = 0; (y < n) && (y < ARRAYSIZE(r)); y++)
		{
			CHECK(r[y].entry.id == e[y].id);
			CHECK(r[y].takes || (r[y].text[0] != '\0'));
			CHECK(!strstr(r[y].text, "not implemented yet"));
		}
	}
}

int TestFreeRDPCodecDecodeOrder(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	if (!log_capture())
	{
		(void)fprintf(stderr, "the log could not be captured\n");
		return -1;
	}
	test_orders();
	test_rules();
	test_invalid();
	test_native();
	test_software_first();
	test_choice();
	test_skip();
	test_codec_system();
	test_round_answer();
	if (g_failures != 0)
	{
		(void)fprintf(stderr, "%d checks failed\n", g_failures);
		return -1;
	}
	return 0;
}
