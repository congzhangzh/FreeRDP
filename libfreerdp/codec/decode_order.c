/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The order video decoders are tried in, one table for every codec and platform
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
#include <winpr/wlog.h>

#include <freerdp/log.h>
#include <freerdp/codec/decode_order.h>

#include "h264.h"

#define TAG FREERDP_TAG("codec.order")

#define CODEC_BIT(c) (1u << (unsigned)(c))
#define H264 CODEC_BIT(FREERDP_VIDEO_CODEC_H264)
#define HEVC CODEC_BIT(FREERDP_VIDEO_CODEC_HEVC)
#define AV1 CODEC_BIT(FREERDP_VIDEO_CODEC_AV1)
#define AV2 CODEC_BIT(FREERDP_VIDEO_CODEC_AV2)

/* Every decoder FreeRDP knows: its name, the codecs it implements, hardware or software.
 * The names are the ones the decoder lines have always used (libavcodec, MediaFoundation,
 * VideoToolbox, ...): tools read those lines; a name has no space and no parenthesis.
 * Every hardware decoder needs proof: FFmpeg's hardware paths (D3D11VA, D3D12VA, NVDEC, VA-API)
 * can drop to software in get_format without a word, our own AV1 D3D11VA path falls back to
 * dav1d, Media Foundation and VideoToolbox may run on the CPU: the first picture tells. */
static const struct
{
	FREERDP_DECODER_ID id;
	const char* name;
	UINT32 codecs;
	BOOL hardware;
	BOOL needsProof;
} decoders[] = {
	{ FREERDP_DECODER_NVDEC, "NVDEC", H264 | HEVC | AV1, TRUE, TRUE },
	{ FREERDP_DECODER_D3D11VA, "D3D11VA", H264 | HEVC | AV1, TRUE, TRUE },
	{ FREERDP_DECODER_D3D12VA, "D3D12VA", H264 | HEVC | AV1, TRUE, TRUE },
	{ FREERDP_DECODER_MF_VENDOR, "MediaFoundation-vendor", H264 | HEVC | AV1, TRUE, TRUE },
	{ FREERDP_DECODER_MF_MICROSOFT, "MediaFoundation-D3D11", H264 | HEVC | AV1, TRUE, TRUE },
	{ FREERDP_DECODER_VAAPI, "VA-API", H264 | HEVC | AV1, TRUE, TRUE },
	{ FREERDP_DECODER_VIDEOTOOLBOX, "VideoToolbox", H264 | HEVC | AV1, TRUE, TRUE },
	{ FREERDP_DECODER_MEDIACODEC, "MediaCodec", H264 | HEVC, TRUE, TRUE },
	{ FREERDP_DECODER_WEBCODECS, "WebCodecs", H264 | HEVC | AV1, TRUE, TRUE },
	{ FREERDP_DECODER_FFMPEG, "libavcodec", H264 | HEVC, FALSE, FALSE },
	{ FREERDP_DECODER_OPENH264, "OpenH264", H264, FALSE, FALSE },
	{ FREERDP_DECODER_DAV1D, "dav1d", AV1, FALSE, FALSE },
	{ FREERDP_DECODER_LIBAOM, "libaom", AV1, FALSE, FALSE },
	{ FREERDP_DECODER_LIBAVM, "libavm", AV2, FALSE, FALSE },
	{ FREERDP_DECODER_DAV2D, "dav2d", AV2, FALSE, FALSE },
	{ FREERDP_DECODER_MF_SOFTWARE, "MediaFoundation", H264 | HEVC | AV1, FALSE, FALSE },
	{ FREERDP_DECODER_VIDEOTOOLBOX_SOFTWARE, "VideoToolbox-software", H264 | HEVC, FALSE, FALSE },
};

/* The software decoders every platform tries after its hardware ones, third-party first. */
#define SOFTWARE                                                             \
	FREERDP_DECODER_FFMPEG, FREERDP_DECODER_OPENH264, FREERDP_DECODER_DAV1D, \
	    FREERDP_DECODER_LIBAOM, FREERDP_DECODER_LIBAVM, FREERDP_DECODER_DAV2D

/* Windows (Boss Cong, 2026-12-04, from the step 0 runs on an RTX 5070 Laptop + AMD 610M):
 * D3D11VA first: as fast as NVDEC to system memory (within 0.2 ms) and it covers every profile
 * NVDEC does for RDP, so no vendor SDK; D3D12VA after it (no gain, FFmpeg 8.1.3 has no HEVC 4:4:4
 * for it, H.264 and AV1 broken on the AMD 610M: probing must catch that); a vendor's hardware
 * Media Foundation decoder, then Microsoft's given a D3D11 device (hardware only when its
 * pictures are GPU textures; slower to system memory than D3D11VA); the software decoders;
 * Microsoft's Media Foundation decoder on the CPU last. */
static const FREERDP_DECODER_ID orderWindows[] = { FREERDP_DECODER_D3D11VA,
	                                               FREERDP_DECODER_D3D12VA,
	                                               FREERDP_DECODER_MF_VENDOR,
	                                               FREERDP_DECODER_MF_MICROSOFT,
	                                               SOFTWARE,
	                                               FREERDP_DECODER_MF_SOFTWARE };

/* macOS: VideoToolbox with hardware required, the software decoders, VideoToolbox's own software
 * decoder last. */
static const FREERDP_DECODER_ID orderMacOS[] = { FREERDP_DECODER_VIDEOTOOLBOX, SOFTWARE,
	                                             FREERDP_DECODER_VIDEOTOOLBOX_SOFTWARE };

/* Linux: NVDEC on NVIDIA, VA-API on Intel and AMD, the software decoders. */
static const FREERDP_DECODER_ID orderLinux[] = { FREERDP_DECODER_NVDEC, FREERDP_DECODER_VAAPI,
	                                             SOFTWARE };

static const FREERDP_DECODER_ID orderAndroid[] = { FREERDP_DECODER_MEDIACODEC, SOFTWARE };

static const FREERDP_DECODER_ID orderBrowser[] = { FREERDP_DECODER_WEBCODECS, SOFTWARE };

static size_t decoder_index(FREERDP_DECODER_ID id)
{
	for (size_t x = 0; x < ARRAYSIZE(decoders); x++)
	{
		if (decoders[x].id == id)
			return x;
	}
	return SIZE_MAX;
}

static BOOL profile_valid(const FREERDP_VIDEO_PROFILE* profile)
{
	if (!profile)
		return FALSE;
	switch (profile->codec)
	{
		case FREERDP_VIDEO_CODEC_H264:
			/* RDP sends 8-bit 4:2:0 only: AVC444 is two 4:2:0 streams */
			return (profile->chroma == 420) && (profile->bitDepth == 8);
		case FREERDP_VIDEO_CODEC_HEVC:
		case FREERDP_VIDEO_CODEC_AV1:
		case FREERDP_VIDEO_CODEC_AV2:
			return ((profile->chroma == 420) || (profile->chroma == 444)) &&
			       ((profile->bitDepth == 8) || (profile->bitDepth == 10));
		default:
			return FALSE;
	}
}

size_t freerdp_decode_order(FREERDP_DECODE_PLATFORM platform, const FREERDP_VIDEO_PROFILE* profile,
                            FREERDP_DECODER_ENTRY* entries, size_t max)
{
	const FREERDP_DECODER_ID* order = nullptr;
	size_t length = 0;
	switch (platform)
	{
		case FREERDP_DECODE_PLATFORM_WINDOWS:
			order = orderWindows;
			length = ARRAYSIZE(orderWindows);
			break;
		case FREERDP_DECODE_PLATFORM_MACOS:
			order = orderMacOS;
			length = ARRAYSIZE(orderMacOS);
			break;
		case FREERDP_DECODE_PLATFORM_LINUX:
			order = orderLinux;
			length = ARRAYSIZE(orderLinux);
			break;
		case FREERDP_DECODE_PLATFORM_ANDROID:
			order = orderAndroid;
			length = ARRAYSIZE(orderAndroid);
			break;
		case FREERDP_DECODE_PLATFORM_BROWSER:
			order = orderBrowser;
			length = ARRAYSIZE(orderBrowser);
			break;
		default:
			return 0;
	}
	if (!profile_valid(profile))
		return 0;

	size_t count = 0;
	for (size_t x = 0; x < length; x++)
	{
		const size_t d = decoder_index(order[x]);
		WINPR_ASSERT(d < ARRAYSIZE(decoders));
		if ((decoders[d].codecs & CODEC_BIT(profile->codec)) == 0)
			continue;
		if (entries && (count < max))
		{
			FREERDP_DECODER_ENTRY* e = &entries[count];
			e->id = decoders[d].id;
			e->name = decoders[d].name;
			e->hardware = decoders[d].hardware;
			e->needsProof = decoders[d].needsProof;
		}
		count++;
	}
	return count;
}

/* What this build can try, per decoder and codec: the code paths that exist today. A decoder
 * gets its codec here when its code lands (e.g. AV1 on D3D12VA, not yet). */
BOOL freerdp_decode_order_built(FREERDP_DECODER_ID id, FREERDP_VIDEO_CODEC codec)
{
	const BOOL h264 = (codec == FREERDP_VIDEO_CODEC_H264);
	const BOOL hevc = (codec == FREERDP_VIDEO_CODEC_HEVC);
	const BOOL av1 = (codec == FREERDP_VIDEO_CODEC_AV1);
	const BOOL av2 = (codec == FREERDP_VIDEO_CODEC_AV2);
	WINPR_UNUSED(h264);
	WINPR_UNUSED(hevc);
	WINPR_UNUSED(av1);
	WINPR_UNUSED(av2);

	switch (id)
	{
		case FREERDP_DECODER_D3D11VA:
#if defined(H264_WITH_D3D11VA)
			if (h264 || hevc) /* h264_ffmpeg.c d3d11va_init */
				return TRUE;
#endif
#if defined(WITH_AV1_D3D11VA)
			if (av1)
				return TRUE;
#endif
			return FALSE;
		case FREERDP_DECODER_MF_SOFTWARE:
#if defined(_WIN32) && defined(WITH_MEDIA_FOUNDATION)
			/* h264_mf.c: Microsoft's H.264 decoder and the first synchronous HEVC one, no D3D
			 * device: on the CPU (step 0: 0 of 150 pictures were GPU textures) */
			return h264 || hevc;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_VAAPI:
#if defined(__linux__) && defined(WITH_VIDEO_FFMPEG) && defined(WITH_FFMPEG_HWACCEL)
			if (h264 || hevc)
				return TRUE;
#endif
#if defined(WITH_AV1_VAAPI_DECODE)
			if (av1)
				return TRUE;
#endif
			return FALSE;
		case FREERDP_DECODER_VIDEOTOOLBOX:
#if defined(WITH_APPLE_VIDEOTOOLBOX)
			if (h264 || hevc)
				return TRUE;
#endif
#if defined(WITH_AV1_VIDEOTOOLBOX)
			if (av1)
				return TRUE;
#endif
			return FALSE;
		case FREERDP_DECODER_MEDIACODEC:
#if defined(WITH_MEDIACODEC)
			return h264 || hevc;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_WEBCODECS:
#if defined(WITH_H264_WEBCODECS)
			if (h264 || hevc)
				return TRUE;
#endif
#if defined(WITH_AV1_WEBCODECS)
			if (av1)
				return TRUE;
#endif
			return FALSE;
		case FREERDP_DECODER_FFMPEG:
#if defined(WITH_VIDEO_FFMPEG)
			return h264 || hevc;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_OPENH264:
#if defined(WITH_OPENH264)
			return h264;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_DAV1D:
#if defined(WITH_DAV1D)
			return av1;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_LIBAOM:
#if defined(WITH_LIBAOM) && !defined(WITH_DAV1D)
			return av1; /* av1.c decodes with libaom only without dav1d */
#else
			return FALSE;
#endif
		case FREERDP_DECODER_LIBAVM:
#if defined(WITH_LIBAVM)
			return av2;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_DAV2D:
#if defined(WITH_DAV2D) && !defined(WITH_LIBAVM)
			return av2;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_NVDEC:
#if defined(__linux__) && defined(WITH_VIDEO_FFMPEG) && defined(WITH_FFMPEG_HWACCEL)
			/* h264_ffmpeg.c: FFmpeg's nvdec on a CUDA device (libcuda loaded at run time) */
			return h264 || hevc;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_VIDEOTOOLBOX_SOFTWARE:
#if defined(WITH_APPLE_VIDEOTOOLBOX)
			/* h264_videotoolbox.m with Apple's software decoder alone, the last of the order */
			return h264 || hevc;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_D3D12VA:
#if defined(H264_WITH_D3D12VA)
			if (h264 || hevc) /* h264_ffmpeg.c: libavcodec with the D3D12VA device, 4:2:0 */
				return TRUE;
#endif
			return FALSE;
		case FREERDP_DECODER_MF_MICROSOFT:
#if defined(_WIN32) && defined(WITH_MEDIA_FOUNDATION)
			/* h264_mf.c: Microsoft's H.264 decoder and the first synchronous HEVC one, given a
			 * D3D11 device; hardware only when its first picture is a GPU texture. 4:2:0 8-bit */
			return h264 || hevc;
#else
			return FALSE;
#endif
		case FREERDP_DECODER_MF_VENDOR:
		default:
			/* no decoding code for these yet */
			return FALSE;
	}
}

FREERDP_DECODE_PLATFORM freerdp_decode_platform_native(void)
{
#if defined(__EMSCRIPTEN__)
	return FREERDP_DECODE_PLATFORM_BROWSER;
#elif defined(_WIN32)
	return FREERDP_DECODE_PLATFORM_WINDOWS;
#elif defined(__ANDROID__)
	return FREERDP_DECODE_PLATFORM_ANDROID;
#elif defined(__APPLE__)
	return FREERDP_DECODE_PLATFORM_MACOS;
#else
	return FREERDP_DECODE_PLATFORM_LINUX;
#endif
}

size_t freerdp_decode_order_native(const FREERDP_VIDEO_PROFILE* profile,
                                   FREERDP_DECODER_ENTRY* entries, size_t max)
{
	FREERDP_DECODER_ENTRY all[ARRAYSIZE(decoders)] = WINPR_C_ARRAY_INIT;
	const size_t n =
	    freerdp_decode_order(freerdp_decode_platform_native(), profile, all, ARRAYSIZE(all));
	WINPR_ASSERT(n <= ARRAYSIZE(all));
	size_t count = 0;
	for (size_t x = 0; x < n; x++)
	{
		if (!freerdp_decode_order_built(all[x].id, profile->codec))
			continue;
		if (entries && (count < max))
			entries[count] = all[x];
		count++;
	}
	return count;
}

void freerdp_decode_order_software_first(FREERDP_DECODER_ENTRY* entries, size_t count)
{
	if (!entries || (count < 2))
		return;
	FREERDP_DECODER_ENTRY sorted[ARRAYSIZE(decoders)] = WINPR_C_ARRAY_INIT;
	if (count > ARRAYSIZE(sorted))
		return;
	size_t n = 0;
	for (size_t x = 0; x < count; x++)
	{
		if (!entries[x].hardware)
			sorted[n++] = entries[x];
	}
	for (size_t x = 0; x < count; x++)
	{
		if (entries[x].hardware)
			sorted[n++] = entries[x];
	}
	for (size_t x = 0; x < count; x++)
		entries[x] = sorted[x];
}

const char* freerdp_decoder_name(FREERDP_DECODER_ID id)
{
	const size_t d = decoder_index(id);
	if (d >= ARRAYSIZE(decoders))
		return "unknown";
	return decoders[d].name;
}

const char* freerdp_video_codec_name(FREERDP_VIDEO_CODEC codec)
{
	switch (codec)
	{
		case FREERDP_VIDEO_CODEC_H264:
			return "H.264";
		case FREERDP_VIDEO_CODEC_HEVC:
			return "HEVC";
		case FREERDP_VIDEO_CODEC_AV1:
			return "AV1";
		case FREERDP_VIDEO_CODEC_AV2:
			return "AV2";
		default:
			return "unknown";
	}
}

const char* freerdp_video_profile_text(const FREERDP_VIDEO_PROFILE* profile, char* buffer,
                                       size_t size)
{
	if (!buffer || (size == 0))
		return "";
	if (!profile)
	{
		(void)_snprintf(buffer, size, "unknown");
		return buffer;
	}
	/* the decoder lines' prefix since they exist: "HEVC", "HEVC 4:4:4 10-bit", "AV1 4:4:4" (4:2:0
	 * and 8-bit go unsaid) */
	(void)_snprintf(buffer, size, "%s%s%s", freerdp_video_codec_name(profile->codec),
	                (profile->chroma == 444) ? " 4:4:4" : "",
	                (profile->bitDepth > 8) ? " 10-bit" : "");
	return buffer;
}

#define CHOICE_MAX ARRAYSIZE(decoders)
#define TEXT_SIZE 192

struct s_FREERDP_DECODE_CHOICE
{
	wLog* log;
	FREERDP_VIDEO_PROFILE profile;
	FREERDP_DECODER_ENTRY entries[CHOICE_MAX];
	char text[CHOICE_MAX][TEXT_SIZE]; /* why each declined or failed, what the chosen runs on */
	BOOL declined[CHOICE_MAX];
	BOOL failed[CHOICE_MAX];
	size_t count;
	size_t next;    /* the first entry select() asks */
	size_t current; /* the chosen one, count when none */
	BOOL proofKnown;
	BOOL proven;
	BOOL softwareFirst;
	char told[512]; /* the last line told at INFO */
};

FREERDP_DECODE_CHOICE* freerdp_decode_choice_new_ex(wLog* log, FREERDP_DECODE_PLATFORM platform,
                                                    const FREERDP_VIDEO_PROFILE* profile,
                                                    BOOL softwareFirst, BOOL builtOnly)
{
	if (!profile_valid(profile))
		return nullptr;
	FREERDP_DECODE_CHOICE* choice = calloc(1, sizeof(FREERDP_DECODE_CHOICE));
	if (!choice)
		return nullptr;
	choice->log = log ? log : WLog_Get(TAG);
	choice->profile = *profile;
	FREERDP_DECODER_ENTRY all[CHOICE_MAX] = WINPR_C_ARRAY_INIT;
	const size_t n = freerdp_decode_order(platform, profile, all, ARRAYSIZE(all));
	WINPR_ASSERT(n <= ARRAYSIZE(all));
	for (size_t x = 0; x < n; x++)
	{
		if (builtOnly && !freerdp_decode_order_built(all[x].id, profile->codec))
			continue;
		choice->entries[choice->count++] = all[x];
	}
	if (softwareFirst)
		freerdp_decode_order_software_first(choice->entries, choice->count);
	choice->softwareFirst = softwareFirst;
	choice->current = choice->count;
	return choice;
}

/* FREERDP_DECODER_SKIP=<name>[,<name>...] (the names of the order, any case: "D3D11VA",
 * "MediaFoundation-D3D11"): a test's way to reach a later decoder on a machine where an earlier
 * one takes every stream. Said at WARN for each decoder it takes out: never a quiet change. */
static void choice_skip_named(FREERDP_DECODE_CHOICE* choice)
{
	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	const char* env = getenv("FREERDP_DECODER_SKIP");
	if (!env || !env[0])
		return;
	char profile[64] = WINPR_C_ARRAY_INIT;
	(void)freerdp_video_profile_text(&choice->profile, profile, sizeof(profile));
	size_t kept = 0;
	for (size_t x = 0; x < choice->count; x++)
	{
		const char* name = choice->entries[x].name;
		const size_t len = strlen(name);
		BOOL skip = FALSE;
		for (const char* p = env; *p;)
		{
			const char* end = strchr(p, ',');
			const size_t n = end ? (size_t)(end - p) : strlen(p);
			if ((n == len) && (_strnicmp(p, name, n) == 0))
				skip = TRUE;
			p += n + (end ? 1 : 0);
		}
		if (skip)
		{
			WLog_Print(choice->log, WLOG_WARN, "%s decoder: %s skipped (FREERDP_DECODER_SKIP=%s)",
			           profile, name, env);
			continue;
		}
		choice->entries[kept++] = choice->entries[x];
	}
	choice->count = kept;
	choice->current = choice->count;
}

FREERDP_DECODE_CHOICE* freerdp_decode_choice_new(wLog* log, const FREERDP_VIDEO_PROFILE* profile,
                                                 BOOL softwareFirst)
{
	FREERDP_DECODE_CHOICE* choice = freerdp_decode_choice_new_ex(
	    log, freerdp_decode_platform_native(), profile, softwareFirst, TRUE);
	if (choice)
		choice_skip_named(choice);
	return choice;
}

void freerdp_decode_choice_free(FREERDP_DECODE_CHOICE* choice)
{
	free(choice);
}

/* "D3D12VA: <why>; MF: <why>" of the entries before the chosen one that declined or failed */
static void declines_text(const FREERDP_DECODE_CHOICE* choice, size_t upTo, char* buffer,
                          size_t size)
{
	buffer[0] = '\0';
	size_t off = 0;
	for (size_t x = 0; (x < upTo) && (x < choice->count); x++)
	{
		if (!choice->declined[x] && !choice->failed[x])
			continue;
		const int rc = _snprintf(&buffer[off], size - off, "%s%s%s: %s", off ? "; " : "",
		                         choice->entries[x].name, choice->failed[x] ? " failed" : "",
		                         choice->text[x][0] ? choice->text[x] : "declined");
		if ((rc < 0) || ((size_t)rc >= size - off))
			break;
		off += (size_t)rc;
	}
}

const FREERDP_DECODER_ENTRY* freerdp_decode_choice_select(FREERDP_DECODE_CHOICE* choice,
                                                          freerdp_decode_probe_fn probe,
                                                          void* context)
{
	if (!choice || !probe)
		return nullptr;
	char profile[64] = WINPR_C_ARRAY_INIT;
	(void)freerdp_video_profile_text(&choice->profile, profile, sizeof(profile));
	choice->current = choice->count;
	choice->proofKnown = FALSE;
	choice->proven = FALSE;
	for (size_t x = choice->next; x < choice->count; x++)
	{
		if (choice->failed[x])
			continue;
		choice->text[x][0] = '\0';
		if (!probe(context, &choice->entries[x], &choice->profile, choice->text[x], TEXT_SIZE))
		{
			choice->declined[x] = TRUE;
			WLog_Print(choice->log, WLOG_DEBUG, "%s decoder: %s declined: %s", profile,
			           choice->entries[x].name, choice->text[x][0] ? choice->text[x] : "no reason");
			continue;
		}
		choice->declined[x] = FALSE;
		choice->current = x;
		choice->next = x;
		/* told at INFO by freerdp_decode_choice_proven(), at the first picture */
		char line[512] = WINPR_C_ARRAY_INIT;
		WLog_Print(choice->log, WLOG_DEBUG, "%s decoder: %s", profile,
		           freerdp_decode_choice_text(choice, line, sizeof(line)));
		return &choice->entries[x];
	}
	char why[512] = WINPR_C_ARRAY_INIT;
	declines_text(choice, choice->count, why, sizeof(why));
	/* an answer, not an error: a codec check asks for every codec; the caller warns in a session */
	WLog_Print(choice->log, WLOG_DEBUG, "%s decoder: none takes the stream (%s)", profile,
	           why[0] ? why : "no decoder in this build");
	return nullptr;
}

void freerdp_decode_choice_proven(FREERDP_DECODE_CHOICE* choice, BOOL hardware)
{
	freerdp_decode_choice_proven_depth(choice, hardware, 0);
}

void freerdp_decode_choice_proven_depth(FREERDP_DECODE_CHOICE* choice, BOOL hardware,
                                        UINT32 bitDepth)
{
	if (!choice || (choice->current >= choice->count) || choice->proofKnown)
		return;
	const FREERDP_DECODER_ENTRY* e = &choice->entries[choice->current];
	choice->proofKnown = TRUE;
	choice->proven = e->hardware && hardware;

	/* "HEVC 4:2:0 10-bit decoder: D3D11VA (NVIDIA ...) (hardware; ...)": the choice's INFO line,
	 * again only when it changed (a reset of the same stream chooses the same decoder). The
	 * depth is the picture's: a decoder opened for 10 bits that decodes an 8-bit stream is
	 * "HEVC decoder: ...", as the session's live line says. */
	FREERDP_VIDEO_PROFILE decoded = choice->profile;
	if (bitDepth != 0)
		decoded.bitDepth = bitDepth;
	char profile[64] = WINPR_C_ARRAY_INIT;
	char text[448] = WINPR_C_ARRAY_INIT;
	char line[512] = WINPR_C_ARRAY_INIT;
	(void)freerdp_video_profile_text(&decoded, profile, sizeof(profile));
	(void)_snprintf(line, sizeof(line), "%s decoder: %s%s", profile,
	                freerdp_decode_choice_text(choice, text, sizeof(text)),
	                (e->hardware && !hardware) ? ", its first picture is not on the GPU" : "");
	const BOOL same = (strcmp(line, choice->told) == 0);
	WLog_Print(choice->log, same ? WLOG_DEBUG : WLOG_INFO, "%s", line);
	(void)_snprintf(choice->told, sizeof(choice->told), "%s", line);
}

void freerdp_decode_choice_restart(FREERDP_DECODE_CHOICE* choice)
{
	if (!choice)
		return;
	for (size_t x = 0; x < choice->count; x++)
	{
		choice->declined[x] = FALSE;
		if (!choice->failed[x])
			choice->text[x][0] = '\0';
	}
	choice->next = 0;
	choice->current = choice->count;
	choice->proofKnown = FALSE;
	choice->proven = FALSE;
}

const FREERDP_VIDEO_PROFILE* freerdp_decode_choice_profile(const FREERDP_DECODE_CHOICE* choice)
{
	return choice ? &choice->profile : nullptr;
}

void freerdp_decode_choice_failed(FREERDP_DECODE_CHOICE* choice, const char* why)
{
	if (!choice || (choice->current >= choice->count))
		return;
	const size_t x = choice->current;
	choice->failed[x] = TRUE;
	(void)_snprintf(choice->text[x], TEXT_SIZE, "%s", why ? why : "failed");
	char profile[64] = WINPR_C_ARRAY_INIT;
	(void)freerdp_video_profile_text(&choice->profile, profile, sizeof(profile));
	WLog_Print(choice->log, WLOG_WARN,
	           "%s decoder: %s failed (%s), the next decoder from the next key picture", profile,
	           choice->entries[x].name, choice->text[x]);
	choice->current = choice->count;
	choice->next = x + 1;
}

const FREERDP_DECODER_ENTRY* freerdp_decode_choice_current(const FREERDP_DECODE_CHOICE* choice)
{
	if (!choice || (choice->current >= choice->count))
		return nullptr;
	return &choice->entries[choice->current];
}

FREERDP_DECODE_HARDWARE freerdp_decode_choice_hardware(const FREERDP_DECODE_CHOICE* choice)
{
	const FREERDP_DECODER_ENTRY* e = freerdp_decode_choice_current(choice);
	if (!e)
		return FREERDP_DECODE_HARDWARE_UNKNOWN;
	if (!e->hardware)
		return FREERDP_DECODE_HARDWARE_NO;
	if (!e->needsProof)
		return FREERDP_DECODE_HARDWARE_YES;
	if (!choice->proofKnown)
		return FREERDP_DECODE_HARDWARE_UNKNOWN;
	return choice->proven ? FREERDP_DECODE_HARDWARE_YES : FREERDP_DECODE_HARDWARE_NO;
}

const char* freerdp_decode_choice_note(const FREERDP_DECODE_CHOICE* choice)
{
	const FREERDP_DECODER_ENTRY* e = freerdp_decode_choice_current(choice);
	if (!e || (freerdp_decode_choice_hardware(choice) != FREERDP_DECODE_HARDWARE_NO))
		return nullptr;
	if (e->hardware)
		return "its pictures are not on the GPU";
	BOOL anyHardware = FALSE;
	BOOL declined = FALSE;
	for (size_t x = 0; x < choice->count; x++)
	{
		if (!choice->entries[x].hardware)
			continue;
		anyHardware = TRUE;
		if (choice->failed[x])
			return "the GPU decoder failed";
		if (choice->declined[x])
			declined = TRUE;
	}
	if (choice->softwareFirst && anyHardware)
		return "/codec-first:software";
	if (declined)
		return "no GPU decoder takes this profile";
	if (!anyHardware)
		return "no GPU decoder in this build";
	return nullptr;
}

const char* freerdp_decode_choice_text(const FREERDP_DECODE_CHOICE* choice, char* buffer,
                                       size_t size)
{
	if (!buffer || (size == 0))
		return "";
	buffer[0] = '\0';
	if (!choice)
		return buffer;
	const FREERDP_DECODER_ENTRY* e = freerdp_decode_choice_current(choice);
	char why[384] = WINPR_C_ARRAY_INIT;
	declines_text(choice, e ? choice->current : choice->count, why, sizeof(why));
	if (!e)
	{
		(void)_snprintf(buffer, size, "none%s%s%s", why[0] ? " (" : "", why, why[0] ? ")" : "");
		return buffer;
	}
	const char* where = "software";
	switch (freerdp_decode_choice_hardware(choice))
	{
		case FREERDP_DECODE_HARDWARE_YES:
			where = "hardware";
			break;
		case FREERDP_DECODE_HARDWARE_UNKNOWN:
			where = "hardware unproven";
			break;
		default:
			break;
	}
	const char* detail = choice->text[choice->current];
	/* "D3D11VA 0 NVIDIA ... (hardware)", "dav1d (software), D3D11VA: <why>; ...": the shape the
	 * decoder lines always had ("<name> (<where>)", then what decided after a comma) */
	(void)_snprintf(buffer, size, "%s%s%s (%s)%s%s", e->name, detail[0] ? " " : "", detail, where,
	                why[0] ? ", " : "", why);
	return buffer;
}

size_t freerdp_decode_order_probe_all(const FREERDP_VIDEO_PROFILE* profile,
                                      freerdp_decode_probe_fn probe, void* context,
                                      FREERDP_DECODE_PROBE_RESULT* results, size_t max)
{
	if (!probe)
		return 0;
	FREERDP_DECODER_ENTRY entries[CHOICE_MAX] = WINPR_C_ARRAY_INIT;
	const size_t n = freerdp_decode_order_native(profile, entries, ARRAYSIZE(entries));
	for (size_t x = 0; (x < n) && results && (x < max); x++)
	{
		FREERDP_DECODE_PROBE_RESULT* r = &results[x];
		r->entry = entries[x];
		r->text[0] = '\0';
		r->takes = probe(context, &entries[x], profile, r->text, sizeof(r->text));
	}
	return n;
}
