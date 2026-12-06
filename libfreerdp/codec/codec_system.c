/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The codec system: the forms, the backend orders and the server's codec order, as data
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
#include <stdlib.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/string.h>
#include <winpr/synch.h>
#include <winpr/wlog.h>

#include <freerdp/log.h>
#include <freerdp/codec/codec_system.h>
#include <freerdp/codec/h264.h>
#if defined(WITH_GFX_AV1)
#include <freerdp/codec/av1.h>
#endif
#if defined(WITH_GFX_AV2)
#include <freerdp/codec/av2.h>
#endif

#define TAG FREERDP_TAG("codec.system")

/* List 1, FORMS (docs/codec-system.md §3.1). Adding a codec is adding rows. */
#define FORM(n, c, ch, d, avc, text) \
	{ n, { .codec = FREERDP_VIDEO_CODEC_##c, .chroma = ch, .bitDepth = d }, avc, text }
static const FREERDP_CODEC_FORM forms[] = {
	FORM(1, H264, 420, 8, FALSE, "H.264 4:2:0"),
	FORM(2, H264, 420, 8, TRUE, "H.264 AVC444 (two 4:2:0 streams)"),
	FORM(3, HEVC, 420, 8, FALSE, "HEVC 4:2:0 8-bit"),
	FORM(4, HEVC, 420, 10, FALSE, "HEVC 4:2:0 10-bit"),
	FORM(5, HEVC, 444, 8, FALSE, "HEVC 4:4:4 8-bit"),
	FORM(6, HEVC, 444, 10, FALSE, "HEVC 4:4:4 10-bit"),
	FORM(7, AV1, 420, 8, FALSE, "AV1 4:2:0 8-bit"),
	FORM(8, AV1, 420, 10, FALSE, "AV1 4:2:0 10-bit"),
	FORM(9, AV1, 444, 8, FALSE, "AV1 4:4:4 8-bit"),
	FORM(10, AV1, 444, 10, FALSE, "AV1 4:4:4 10-bit"),
	FORM(11, AV2, 420, 8, FALSE, "AV2 4:2:0 8-bit"),
	FORM(12, AV2, 420, 10, FALSE, "AV2 4:2:0 10-bit"),
	FORM(13, AV2, 444, 8, FALSE, "AV2 4:4:4 8-bit"),
	FORM(14, AV2, 444, 10, FALSE, "AV2 4:4:4 10-bit"),
};
#undef FORM

/* List 2, BACKEND_ORDER (docs/codec-system.md §3.2): per platform, direction and round, the
 * backends' names in order. Reordering or dropping a backend is editing a string here. The
 * software round is the same everywhere: our chosen libraries first, the system's own last.
 * Encode joins in the next step (the server's encoders wrapped as backends). */
#define SOFTWARE_DECODE "libavcodec,OpenH264,dav1d,libaom,libavm,dav2d"
static const struct
{
	FREERDP_DECODE_PLATFORM platform;
	FREERDP_CODEC_DIRECTION direction;
	FREERDP_CODEC_ROUND round;
	const char* list;
} orders[] = {
	/* Windows: D3D11VA, D3D12VA, then Media Foundation on the GPU (Boss Cong, 2026-12-04) */
	{ FREERDP_DECODE_PLATFORM_WINDOWS, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_HARDWARE,
	  "D3D11VA,D3D12VA,MediaFoundation-vendor,MediaFoundation-D3D11" },
	{ FREERDP_DECODE_PLATFORM_WINDOWS, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_SOFTWARE,
	  SOFTWARE_DECODE ",MediaFoundation" },
	/* Linux: VA-API (Intel, AMD) first, NVIDIA's own kit last (design v4, 2026-12-06) */
	{ FREERDP_DECODE_PLATFORM_LINUX, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_HARDWARE,
	  "VA-API,NVDEC" },
	{ FREERDP_DECODE_PLATFORM_LINUX, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_SOFTWARE,
	  SOFTWARE_DECODE },
	/* macOS: VideoToolbox with hardware required; its own software decoder last */
	{ FREERDP_DECODE_PLATFORM_MACOS, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_HARDWARE,
	  "VideoToolbox" },
	{ FREERDP_DECODE_PLATFORM_MACOS, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_SOFTWARE,
	  SOFTWARE_DECODE ",VideoToolbox-software" },
	{ FREERDP_DECODE_PLATFORM_ANDROID, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_HARDWARE,
	  "MediaCodec" },
	{ FREERDP_DECODE_PLATFORM_ANDROID, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_SOFTWARE,
	  SOFTWARE_DECODE },
	{ FREERDP_DECODE_PLATFORM_BROWSER, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_HARDWARE,
	  "WebCodecs" },
	{ FREERDP_DECODE_PLATFORM_BROWSER, FREERDP_CODEC_DECODE, FREERDP_CODEC_ROUND_SOFTWARE,
	  SOFTWARE_DECODE },
};
#undef SOFTWARE_DECODE

/* List 3, SERVER_CODEC_ORDER (docs/codec-system.md §3.3): the AV2 family last */
#define SERVER_CODEC_ORDER "HEVC,AV1,AV2"

#define LIST_SIZE 256

/* the run-time lists of this platform: [direction][round], and the server's */
static char overrideList[2][2][LIST_SIZE];
static BOOL overridden[2][2];
static char overrideServer[LIST_SIZE];
static BOOL serverOverridden;
static INIT_ONCE envOnce = INIT_ONCE_STATIC_INIT;

size_t freerdp_codec_forms(const FREERDP_CODEC_FORM** table)
{
	if (table)
		*table = forms;
	return ARRAYSIZE(forms);
}

static BOOL CALLBACK codec_order_env(WINPR_ATTR_UNUSED PINIT_ONCE once,
                                     WINPR_ATTR_UNUSED PVOID param,
                                     WINPR_ATTR_UNUSED PVOID* context)
{
	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	const char* env = getenv("FREERDP_CODEC_ORDER");
	if (env && env[0])
	{
		char why[256] = WINPR_C_ARRAY_INIT;
		if (freerdp_codec_order_override(env, why, sizeof(why)))
			WLog_INFO(TAG, "FREERDP_CODEC_ORDER=%s: the codec lists of this run", env);
		else
			WLog_WARN(TAG, "FREERDP_CODEC_ORDER=%s ignored: %s", env, why);
	}
	return TRUE;
}

static void codec_order_init(void)
{
	(void)InitOnceExecuteOnce(&envOnce, codec_order_env, nullptr, nullptr);
}

const char* freerdp_codec_backend_order(FREERDP_DECODE_PLATFORM platform,
                                        FREERDP_CODEC_DIRECTION direction,
                                        FREERDP_CODEC_ROUND round)
{
	if ((direction > FREERDP_CODEC_ENCODE) || (round > FREERDP_CODEC_ROUND_SOFTWARE))
		return "";
	codec_order_init();
	if ((platform == freerdp_decode_platform_native()) && overridden[direction][round])
		return overrideList[direction][round];
	for (size_t x = 0; x < ARRAYSIZE(orders); x++)
	{
		if ((orders[x].platform == platform) && (orders[x].direction == direction) &&
		    (orders[x].round == round))
			return orders[x].list;
	}
	return "";
}

const char* freerdp_codec_server_order(void)
{
	codec_order_init();
	return serverOverridden ? overrideServer : SERVER_CODEC_ORDER;
}

static BOOL say(char* why, size_t size, const char* fmt, const char* a, size_t alen)
{
	if (why && (size > 0))
		(void)_snprintf(why, size, fmt, (int)alen, a);
	return FALSE;
}

/* each name of a list: a backend of its round, or a codec for the server's list */
static BOOL list_valid(const char* list, size_t len, int key, char* why, size_t size)
{
	const char* p = list;
	const char* end = list + len;
	while (p < end)
	{
		const char* comma = memchr(p, ',', (size_t)(end - p));
		const size_t n = comma ? (size_t)(comma - p) : (size_t)(end - p);
		if (n == 0)
			return say(why, size, "an empty name in \"%.*s\"", list, len);
		char name[64] = WINPR_C_ARRAY_INIT;
		if (n >= sizeof(name))
			return say(why, size, "a name too long in \"%.*s\"", list, len);
		memcpy(name, p, n);
		if (key == 2)
		{
			if ((_stricmp(name, "HEVC") != 0) && (_stricmp(name, "AV1") != 0) &&
			    (_stricmp(name, "AV2") != 0) && (_stricmp(name, "H.264") != 0))
				return say(why, size, "\"%.*s\" is not a codec (HEVC, AV1, AV2, H.264)", p, n);
		}
		else
		{
			BOOL hardware = FALSE;
			if (freerdp_decoder_from_name(name, &hardware) == FREERDP_DECODER_NONE)
				return say(why, size, "\"%.*s\" is not a decoder FreeRDP knows", p, n);
			if (hardware != (key == 0))
				return say(why, size,
				           (key == 0)
				               ? "\"%.*s\" is a software decoder, not one of the hardware round"
				               : "\"%.*s\" is a hardware decoder, not one of the software round",
				           p, n);
		}
		p += n + (comma ? 1 : 0);
	}
	return TRUE;
}

BOOL freerdp_codec_order_override(const char* spec, char* why, size_t size)
{
	if (why && (size > 0))
		why[0] = '\0';
	char lists[3][LIST_SIZE] = WINPR_C_ARRAY_INIT;
	BOOL set[3] = WINPR_C_ARRAY_INIT;
	static const char* keys[] = { "decode-hardware", "decode-software", "server" };
	for (const char* p = spec ? spec : ""; *p;)
	{
		const char* semi = strchr(p, ';');
		const size_t n = semi ? (size_t)(semi - p) : strlen(p);
		const char* eq = memchr(p, '=', n);
		if (!eq)
			return say(why, size, "\"%.*s\" has no '='", p, n);
		const size_t klen = (size_t)(eq - p);
		int key = -1;
		for (int k = 0; k < 3; k++)
		{
			if ((strlen(keys[k]) == klen) && (_strnicmp(p, keys[k], klen) == 0))
				key = k;
		}
		if (key < 0)
			return say(why, size,
			           "\"%.*s\" is not a list (decode-hardware, decode-software, server)", p,
			           klen);
		const char* value = eq + 1;
		const size_t vlen = n - klen - 1;
		if (vlen >= LIST_SIZE)
			return say(why, size, "the %.*s list is too long", p, klen);
		if (!list_valid(value, vlen, key, why, size))
			return FALSE;
		memcpy(lists[key], value, vlen);
		lists[key][vlen] = '\0';
		set[key] = TRUE;
		p += n + (semi ? 1 : 0);
	}
	/* all valid: applied together (an empty spec restores every built-in list) */
	const BOOL restore = !spec || !spec[0];
	for (int k = 0; k < 2; k++)
	{
		if (restore)
			overridden[FREERDP_CODEC_DECODE][k] = FALSE;
		else if (set[k])
		{
			(void)_snprintf(overrideList[FREERDP_CODEC_DECODE][k], LIST_SIZE, "%s", lists[k]);
			overridden[FREERDP_CODEC_DECODE][k] = TRUE;
		}
	}
	if (restore)
		serverOverridden = FALSE;
	else if (set[2])
	{
		(void)_snprintf(overrideServer, sizeof(overrideServer), "%s", lists[2]);
		serverOverridden = TRUE;
	}
	return TRUE;
}

const char* freerdp_codec_label(const char* backend, BOOL hardware, const char* device,
                                char* buffer, size_t size)
{
	if (!buffer || (size == 0))
		return "";
	if (!hardware)
		(void)_snprintf(buffer, size, "%s (software)", backend ? backend : "unknown");
	else if (device && device[0])
		(void)_snprintf(buffer, size, "%s (hardware, %s)", backend ? backend : "unknown", device);
	else
		(void)_snprintf(buffer, size, "%s (hardware)", backend ? backend : "unknown");
	return buffer;
}

/* the built decoders' answers from the codec's own probe, the one a session uses */
static size_t probe_built(const FREERDP_CODEC_FORM* form, FREERDP_DECODE_PROBE_RESULT* results,
                          size_t max, const char** none)
{
	const FREERDP_VIDEO_PROFILE* p = &form->profile;
	switch (p->codec)
	{
		case FREERDP_VIDEO_CODEC_H264:
#if defined(WITH_GFX_H264)
			return h264_decoder_probe_all(FALSE, FALSE, 8, results, max);
#else
			*none = "H.264 is not in this build";
			return 0;
#endif
		case FREERDP_VIDEO_CODEC_HEVC:
#if defined(WITH_GFX_AZURE)
			return h264_decoder_probe_all(TRUE, p->chroma == 444, p->bitDepth, results, max);
#else
			*none = "HEVC is not in this build";
			return 0;
#endif
		case FREERDP_VIDEO_CODEC_AV1:
#if defined(WITH_GFX_AV1)
			return freerdp_av1_decoder_probe_depth(p->chroma, p->bitDepth, results, max);
#else
			*none = "AV1 is not in this build";
			return 0;
#endif
		case FREERDP_VIDEO_CODEC_AV2:
			if (p->bitDepth > 8)
			{
				*none = "AV2 10-bit is not implemented yet";
				return 0;
			}
#if defined(WITH_GFX_AV2)
			return freerdp_av2_decoder_probe_all(p->chroma, results, max);
#else
			*none = "AV2 is not in this build";
			return 0;
#endif
		default:
			*none = "unknown codec";
			return 0;
	}
}

size_t freerdp_codec_decode_probe_form(const FREERDP_CODEC_FORM* form,
                                       FREERDP_DECODE_PROBE_RESULT* results, size_t max)
{
	if (!form)
		return 0;
	FREERDP_DECODER_ENTRY all[32] = WINPR_C_ARRAY_INIT;
	const size_t n =
	    freerdp_decode_order(freerdp_decode_platform_native(), &form->profile, all, ARRAYSIZE(all));
	FREERDP_DECODE_PROBE_RESULT built[32] = WINPR_C_ARRAY_INIT;
	const char* none = nullptr;
	const size_t nb = probe_built(form, built, ARRAYSIZE(built), &none);
	for (size_t x = 0; (x < n) && (x < ARRAYSIZE(all)) && results && (x < max); x++)
	{
		FREERDP_DECODE_PROBE_RESULT* r = &results[x];
		memset(r, 0, sizeof(*r));
		r->entry = all[x];
		BOOL found = FALSE;
		for (size_t y = 0; (y < nb) && (y < ARRAYSIZE(built)); y++)
		{
			if (built[y].entry.id == all[x].id)
			{
				*r = built[y];
				found = TRUE;
				break;
			}
		}
		if (!found)
			(void)_snprintf(r->text, sizeof(r->text), "%s",
			                none ? none
			                     : (freerdp_decode_order_built(all[x].id, form->profile.codec)
			                            ? "not asked"
			                            : "not in this build"));
	}
	return n;
}
