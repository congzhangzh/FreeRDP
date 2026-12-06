/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * What the server can encode: probed in the background, told to each client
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

#include <winpr/assert.h>
#include <winpr/collections.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/codec/h264.h>
#include <freerdp/codec/hevc.h>
#if defined(WITH_GFX_AV1)
#include <freerdp/codec/av1.h>
#endif
#if defined(WITH_GFX_AV2)
#include <freerdp/codec/av2.h>
#endif
#include <freerdp/log.h>
#if defined(CHANNEL_ASTATS_SERVER)
#include <freerdp/server/astats.h>
#endif

#include "shadow.h"
#include "shadow_abilities.h"
#include "shadow_encode_floor.h"

#define TAG SERVER_TAG("shadow")

/* the picture the probe opens encoders at: the size the HEVC open-chroma probe used */
#define PROBE_WIDTH 640u
#define PROBE_HEIGHT 480u
/* again at most this often, while clients are connected */
#define PROBE_AGAIN_MS 60000u

struct rdp_shadow_abilities
{
	CRITICAL_SECTION lock;
	SHADOW_ABILITY_LIST list; /* the newest probe's, under lock */
	UINT64 generation;        /* under lock: 0 until the first probe ended, +1 at each change */
	HANDLE thread;
	HANDLE stop;
	rdpShadowServer* server;
};

BYTE shadow_abilities_flags(const SHADOW_ABILITY_SWITCHES* switches, const char* codec,
                            UINT16 chroma, BYTE bitDepth)
{
	WINPR_ASSERT(switches);
	WINPR_ASSERT(codec);
	const BOOL i444 = (chroma == 444);
	BOOL on = FALSE;
	if (strcmp(codec, "AV2") == 0)
		on = switches->av2 && (!i444 || switches->av2High) && ((bitDepth <= 8) || switches->av210);
	else if (strcmp(codec, "AV1") == 0)
		on = switches->av1 && (!i444 || switches->av1High) && ((bitDepth <= 8) || switches->av110);
	else if (strcmp(codec, "HEVC") == 0)
		on =
		    switches->hevc && (!i444 || switches->hevc444) && ((bitDepth <= 8) || switches->hevc10);
	else if (strcmp(codec, "H.264") == 0)
		on = switches->h264 && (!i444 || switches->avc444) && (bitDepth <= 8);
	return on ? ASTATS_ABILITY_ON : 0;
}

BOOL shadow_abilities_same(const SHADOW_ABILITY_LIST* a, const SHADOW_ABILITY_LIST* b)
{
	WINPR_ASSERT(a);
	WINPR_ASSERT(b);
	if (a->count != b->count)
		return FALSE;
	for (size_t x = 0; x < a->count; x++)
	{
		const ASTATS_ABILITY* l = &a->list[x];
		const ASTATS_ABILITY* r = &b->list[x];
		if ((l->flags != r->flags) || (l->encoder.chroma != r->encoder.chroma) ||
		    (l->encoder.bitDepth != r->encoder.bitDepth) ||
		    (l->encoder.hardware != r->encoder.hardware) ||
		    (strcmp(l->encoder.codec, r->encoder.codec) != 0) ||
		    (strcmp(l->encoder.backend, r->encoder.backend) != 0))
			return FALSE;
	}
	return TRUE;
}

static void shadow_abilities_switches(const rdpShadowServer* server,
                                      SHADOW_ABILITY_SWITCHES* switches)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(switches);
	const rdpSettings* settings = server->settings;
	const SHADOW_ABILITY_SWITCHES s = {
		.av2 = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2),
		.av2High = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV2Profile) == 1,
		.av1 = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV1),
		.av1High = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV1Profile) == 1,
		.hevc = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC),
		.hevc444 = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444),
#if defined(WITH_GFX_AZURE)
		.hevc10 = server->HEVCBitDepth >= 10,
#else
		.hevc10 = FALSE,
#endif
#if defined(WITH_GFX_AV1)
		.av110 = server->AV1BitDepth != 8,
#else
		.av110 = FALSE,
#endif
#if defined(WITH_GFX_AV2)
		.av210 = server->AV2BitDepth != 8,
#else
		.av210 = FALSE,
#endif
		.h264 = freerdp_settings_get_bool(settings, FreeRDP_GfxH264),
		.avc444 = freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444) ||
		          freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444v2)
	};
	*switches = s;
}

static void shadow_abilities_add(SHADOW_ABILITY_LIST* list, const SHADOW_ABILITY_SWITCHES* switches,
                                 const char* codec, const FREERDP_ENCODE_INFO* info)
{
	WINPR_ASSERT(list);
	WINPR_ASSERT(info);
	if (list->count >= ASTATS_MAX_ABILITIES)
		return;
	ASTATS_ABILITY* a = &list->list[list->count++];
	memset(a, 0, sizeof(*a));
	a->encoder.chroma = (UINT16)info->chroma;
	a->encoder.bitDepth = (BYTE)info->bitDepth;
	a->encoder.hardware = (BYTE)info->hardware;
	(void)_snprintf(a->encoder.codec, sizeof(a->encoder.codec), "%s", codec);
	(void)_snprintf(a->encoder.backend, sizeof(a->encoder.backend), "%s",
	                info->backend ? info->backend : "");
	a->flags = shadow_abilities_flags(switches, codec, a->encoder.chroma, a->encoder.bitDepth);
}

/* one probe answer: an encoder that opened is listed with what it says it makes; the asked
 * chroma and depth must be what it makes (an encoder that quietly makes less is not that
 * ability) */
static void shadow_abilities_found(SHADOW_ABILITY_LIST* list,
                                   const SHADOW_ABILITY_SWITCHES* switches, const char* codec,
                                   UINT16 chroma, BYTE bitDepth, BOOL opened,
                                   const FREERDP_ENCODE_INFO* info, const char* why)
{
	if (!opened || !info || !info->backend)
	{
		WLog_DBG(TAG, "abilities: %s %s %" PRIu8 "-bit: no encoder (%s)", codec,
		         (chroma == 444) ? "4:4:4" : "4:2:0", bitDepth, why ? why : "did not open");
		return;
	}
	if ((info->chroma != chroma) || (info->bitDepth != bitDepth))
	{
		WLog_DBG(TAG,
		         "abilities: %s %s %" PRIu8 "-bit: %s makes %" PRIu32 " %" PRIu32
		         "-bit, not listed",
		         codec, (chroma == 444) ? "4:4:4" : "4:2:0", bitDepth, info->backend, info->chroma,
		         info->bitDepth);
		return;
	}
	shadow_abilities_add(list, switches, codec, info);
}

#if defined(WITH_GFX_AV2)
static void shadow_abilities_av2(SHADOW_ABILITY_LIST* list, const SHADOW_ABILITY_SWITCHES* switches,
                                 BOOL i444, BYTE bitDepth)
{
	FREERDP_ENCODE_INFO info = WINPR_C_ARRAY_INIT;
	FREERDP_AV2_CONTEXT* av2 = freerdp_av2_context_new(TRUE);
	const char* why = nullptr;
	BOOL rc = av2 != nullptr;
	if (rc &&
	    !freerdp_av2_context_set_option(av2, FREERDP_AV2_CONTEXT_OPTION_PROFILE, i444 ? 1 : 0))
	{
		why = "profile refused";
		rc = FALSE;
	}
	if (rc && !freerdp_av2_context_set_option(av2, FREERDP_AV2_CONTEXT_OPTION_BIT_DEPTH, bitDepth))
	{
		why = "no encoder for the depth";
		rc = FALSE;
	}
	/* libavm opens at the reset */
	if (rc && !freerdp_av2_context_reset(av2, PROBE_WIDTH, PROBE_HEIGHT))
	{
		why = "reset failed";
		rc = FALSE;
	}
	if (rc)
		rc = freerdp_av2_context_get_encode_info(av2, &info);
	shadow_abilities_found(list, switches, "AV2", i444 ? 444 : 420, bitDepth, rc, &info, why);
	freerdp_av2_context_free(av2);
}
#endif

#if defined(WITH_GFX_AV1)
static void shadow_abilities_av1(const rdpShadowServer* server, SHADOW_ABILITY_LIST* list,
                                 const SHADOW_ABILITY_SWITCHES* switches, BOOL i444,
                                 BYTE bitDepth)
{
	FREERDP_ENCODE_INFO info = WINPR_C_ARRAY_INIT;
	FREERDP_AV1_CONTEXT* av1 = freerdp_av1_context_new(TRUE);
	const char* why = nullptr;
	BOOL rc = av1 != nullptr;
	if (rc &&
	    !freerdp_av1_context_set_option(av1, FREERDP_AV1_CONTEXT_OPTION_PROFILE, i444 ? 1 : 0))
	{
		why = "profile refused";
		rc = FALSE;
	}
	if (rc && !freerdp_av1_context_set_option(av1, FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH, bitDepth))
	{
		why = "no encoder for the depth";
		rc = FALSE;
	}
	/* the server's /codec-first decides hardware or software, as for a client */
	if (rc && !freerdp_av1_context_set_codec_first(av1, server->CodecFirst))
	{
		why = "codec-first refused";
		rc = FALSE;
	}
	/* libaom, and a hardware encoder (Media Foundation, VA-API), open at the reset */
	if (rc && !freerdp_av1_context_reset(av1, PROBE_WIDTH, PROBE_HEIGHT))
	{
		why = "reset failed";
		rc = FALSE;
	}
	if (rc)
		rc = freerdp_av1_context_get_encode_info(av1, &info);
	shadow_abilities_found(list, switches, "AV1", i444 ? 444 : 420, bitDepth, rc, &info, why);
	freerdp_av1_context_free(av1);
}
#endif

#if defined(WITH_GFX_AZURE)
static void shadow_abilities_hevc(SHADOW_ABILITY_LIST* list,
                                  const SHADOW_ABILITY_SWITCHES* switches, const BYTE* frame,
                                  BOOL i444, BYTE bitDepth)
{
	FREERDP_ENCODE_INFO info = WINPR_C_ARRAY_INIT;
	FREERDP_HEVC_CONTEXT* hevc = freerdp_hevc_context_new(TRUE);
	const char* why = nullptr;
	BOOL rc = hevc != nullptr;
	/* as shadow_encoder_init_hevc: the chroma, then the depth (refused when no encoder of this
	 * build makes it), then the reset */
	if (rc &&
	    !freerdp_hevc_context_set_option(hevc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE, i444 ? 1 : 0))
	{
		why = "no encoder for the chroma";
		rc = FALSE;
	}
	if (rc &&
	    !freerdp_hevc_context_set_option(hevc, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH, bitDepth))
	{
		why = "no encoder for the depth";
		rc = FALSE;
	}
	if (rc && !freerdp_hevc_context_reset(hevc, PROBE_WIDTH, PROBE_HEIGHT))
	{
		why = "reset failed";
		rc = FALSE;
	}
	/* Kvazaar and FFmpeg open their encoder at the first picture: one picture, so the answer is
	 * what really opens */
	if (rc)
	{
		const RECTANGLE_16 rect = { 0, 0, PROBE_WIDTH, PROBE_HEIGHT };
		BYTE* data = nullptr;
		UINT32 size = 0;
		RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
		const INT32 status =
		    freerdp_hevc_compress(hevc, frame, PIXEL_FORMAT_BGRX32, PROBE_WIDTH * 4, PROBE_WIDTH,
		                          PROBE_HEIGHT, &rect, &data, &size, &meta);
		free_h264_metablock(&meta);
		if (status < 0)
		{
			why = "the first picture failed";
			rc = FALSE;
		}
	}
	if (rc)
		rc = freerdp_hevc_context_get_encode_info(hevc, &info);
	shadow_abilities_found(list, switches, "HEVC", i444 ? 444 : 420, bitDepth, rc, &info, why);
	freerdp_hevc_context_free(hevc);
}
#endif

static void shadow_abilities_h264(const rdpShadowServer* server, SHADOW_ABILITY_LIST* list,
                                  const SHADOW_ABILITY_SWITCHES* switches, const BYTE* frame)
{
	FREERDP_ENCODE_INFO info = WINPR_C_ARRAY_INIT;
	H264_CONTEXT* h264 = h264_context_new_hw(TRUE, server->h264HwAccel);
	const char* why = nullptr;
	BOOL rc = h264 != nullptr;
	/* as shadow_encoder_init_h264 */
	if (rc && !h264_context_reset(h264, PROBE_WIDTH, PROBE_HEIGHT))
	{
		why = "reset failed";
		rc = FALSE;
	}
	if (rc &&
	    !h264_context_set_option(h264, H264_CONTEXT_OPTION_HW_ACCEL, (UINT32)server->h264HwAccel))
	{
		why = "hardware option refused";
		rc = FALSE;
	}
	if (rc)
	{
		const RECTANGLE_16 rect = { 0, 0, PROBE_WIDTH, PROBE_HEIGHT };
		BYTE* data = nullptr;
		UINT32 size = 0;
		RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
		const INT32 status = avc420_compress(h264, frame, PIXEL_FORMAT_BGRX32, PROBE_WIDTH * 4,
		                                     PROBE_WIDTH, PROBE_HEIGHT, &rect, &data, &size, &meta);
		free_h264_metablock(&meta);
		if (status < 0)
		{
			why = "the first picture failed";
			rc = FALSE;
		}
	}
	if (rc)
		rc = h264_context_get_encode_info(h264, &info);
	shadow_abilities_found(list, switches, "H.264", 420, 8, rc, &info, why);
	/* AVC444 is two AVC420 streams of the same encoder (MS-RDPEGFX
	 * RFX_AVC444_BITMAP_STREAM): it can when 4:2:0 opened */
	if (rc && info.backend && (info.chroma == 420))
	{
		info.chroma = 444;
		shadow_abilities_found(list, switches, "H.264", 444, 8, TRUE, &info, nullptr);
	}
	h264_context_free(h264);
}

void shadow_abilities_probe(const rdpShadowServer* server, SHADOW_ABILITY_LIST* list)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(list);
	memset(list, 0, sizeof(*list));
	SHADOW_ABILITY_SWITCHES switches = WINPR_C_ARRAY_INIT;
	shadow_abilities_switches(server, &switches);

	/* a grey picture: what an encoder gets first does not matter, only that it opens */
	BYTE* frame = malloc(4ull * PROBE_WIDTH * PROBE_HEIGHT);
	if (frame)
		memset(frame, 0x80, 4ull * PROBE_WIDTH * PROBE_HEIGHT);

	/* the order the server prefers them in (shadow_encoder_info.h) */
#if defined(WITH_GFX_AV2)
	/* each form as the line names it: 4:2:0 and 4:4:4, 8 and 10-bit */
	for (size_t x = 0; x < 4; x++)
		shadow_abilities_av2(list, &switches, (x & 1) != 0, (x & 2) ? 10 : 8);
#endif
#if defined(WITH_GFX_AV1)
	/* each form as the line names it: 4:2:0 and 4:4:4, 8 and 10-bit */
	for (size_t x = 0; x < 4; x++)
		shadow_abilities_av1(server, list, &switches, (x & 1) != 0, (x & 2) ? 10 : 8);
#endif
	if (frame)
	{
#if defined(WITH_GFX_AZURE)
		for (size_t x = 0; x < 4; x++)
			shadow_abilities_hevc(list, &switches, frame, (x & 1) != 0, (x & 2) ? 10 : 8);
#endif
		shadow_abilities_h264(server, list, &switches, frame);
	}
	else
		WLog_WARN(TAG, "abilities: no memory for the probe picture, HEVC and H.264 not probed");
	free(frame);
}

static void shadow_abilities_log(const char* what, const SHADOW_ABILITY_LIST* list, UINT64 ms)
{
	char line[2048] = WINPR_C_ARRAY_INIT;
	size_t used = 0;
	for (size_t x = 0; x < list->count; x++)
	{
		const ASTATS_ABILITY* a = &list->list[x];
		const char* hardware = "unknown";
		if (a->encoder.hardware == FREERDP_DECODE_HARDWARE_NO)
			hardware = "software";
		else if (a->encoder.hardware == FREERDP_DECODE_HARDWARE_YES)
			hardware = "hardware";
		const int n = _snprintf(&line[used], sizeof(line) - used,
		                        "%s%s %s %" PRIu8 "-bit: %s (%s%s)", (x > 0) ? "; " : "",
		                        a->encoder.codec, (a->encoder.chroma == 444) ? "4:4:4" : "4:2:0",
		                        a->encoder.bitDepth, a->encoder.backend, hardware,
		                        ((a->flags & ASTATS_ABILITY_ON) != 0) ? "" : ", off");
		if ((n < 0) || ((size_t)n >= sizeof(line) - used))
			break;
		used += (size_t)n;
	}
	WLog_INFO(TAG, "abilities %s in %" PRIu64 " ms, %" PRIuz " entries: %s", what, ms, list->count,
	          (list->count > 0) ? line : "no video encoder");
}

static DWORD WINAPI shadow_abilities_thread(LPVOID arg)
{
	struct rdp_shadow_abilities* abilities = arg;
	WINPR_ASSERT(abilities);
	SHADOW_ABILITY_LIST* list = calloc(1, sizeof(*list));
	if (!list)
	{
		WLog_ERR(TAG, "abilities: no memory, the server tells none");
		return 0;
	}
	BOOL first = TRUE;
	do
	{
		/* again only while someone can be told */
		if (!first && (ArrayList_Count(abilities->server->clients) == 0))
			continue;
		/* the quality floor first (once a process): an encoder under it is passed by in the
		 * probe and the sessions alike */
		if (first)
			shadow_encode_floor_measure(abilities->server);
		const UINT64 start = GetTickCount64();
		shadow_abilities_probe(abilities->server, list);
		const UINT64 ms = GetTickCount64() - start;

		EnterCriticalSection(&abilities->lock);
		const BOOL changed = first || !shadow_abilities_same(&abilities->list, list);
		if (changed)
		{
			abilities->list = *list;
			abilities->generation++;
		}
		LeaveCriticalSection(&abilities->lock);
		if (changed)
			shadow_abilities_log(first ? "probed" : "changed", list, ms);
		else
			WLog_DBG(TAG, "abilities probed again in %" PRIu64 " ms, unchanged", ms);
		first = FALSE;
	} while (WaitForSingleObject(abilities->stop, PROBE_AGAIN_MS) == WAIT_TIMEOUT);
	free(list);
	return 0;
}

BOOL shadow_abilities_start(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	if (server->abilities)
		return TRUE;
	struct rdp_shadow_abilities* abilities = calloc(1, sizeof(*abilities));
	if (!abilities)
		return FALSE;
	abilities->server = server;
	if (!InitializeCriticalSectionAndSpinCount(&abilities->lock, 4000))
	{
		free(abilities);
		return FALSE;
	}
	abilities->stop = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (abilities->stop)
		abilities->thread =
		    CreateThread(nullptr, 0, shadow_abilities_thread, abilities, 0, nullptr);
	if (!abilities->thread)
	{
		if (abilities->stop)
			(void)CloseHandle(abilities->stop);
		DeleteCriticalSection(&abilities->lock);
		free(abilities);
		return FALSE;
	}
	server->abilities = abilities;
	return TRUE;
}

void shadow_abilities_stop(rdpShadowServer* server)
{
	if (!server || !server->abilities)
		return;
	struct rdp_shadow_abilities* abilities = server->abilities;
	server->abilities = nullptr;
	(void)SetEvent(abilities->stop);
	(void)WaitForSingleObject(abilities->thread, INFINITE);
	(void)CloseHandle(abilities->thread);
	(void)CloseHandle(abilities->stop);
	DeleteCriticalSection(&abilities->lock);
	free(abilities);
}

void shadow_abilities_check(rdpShadowClient* client)
{
#if defined(CHANNEL_ASTATS_SERVER)
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;
	struct rdp_shadow_abilities* abilities = client->server ? client->server->abilities : nullptr;
	if (!encoder || !abilities || !astats_server_context_is_open(encoder->astats))
		return;

	/* cheap while nothing is new: one look at the generation */
	EnterCriticalSection(&abilities->lock);
	const UINT64 generation = abilities->generation;
	if ((generation == 0) || (generation == encoder->abilitiesTold))
	{
		LeaveCriticalSection(&abilities->lock);
		return;
	}
	SHADOW_ABILITY_LIST* list = malloc(sizeof(*list));
	if (list)
		*list = abilities->list;
	LeaveCriticalSection(&abilities->lock);
	if (!list)
		return;

	EnterCriticalSection(&client->vcmLock);
	const BOOL told = astats_server_context_abilities(encoder->astats, list->list, list->count);
	LeaveCriticalSection(&client->vcmLock);
	if (told)
	{
		encoder->abilitiesTold = generation;
		WLog_DBG(TAG, "abilities told the client: %" PRIuz " entries, list %" PRIu64, list->count,
		         generation);
	}
	free(list);
#else
	WINPR_UNUSED(client);
#endif
}
