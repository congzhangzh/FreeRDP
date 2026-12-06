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

#include <freerdp/codec/codec_system.h>
#include <freerdp/log.h>
#if defined(CHANNEL_ASTATS_SERVER)
#include <freerdp/server/astats.h>
#endif

#include "shadow.h"
#include "shadow_abilities.h"
#include "shadow_encode_floor.h"

#define TAG SERVER_TAG("shadow")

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
		    (strcmp(l->encoder.backend, r->encoder.backend) != 0) ||
		    (strcmp(l->detail, r->detail) != 0))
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

void shadow_abilities_add_form(SHADOW_ABILITY_LIST* list, const SHADOW_ABILITY_SWITCHES* switches,
                               const FREERDP_CODEC_FORM* form,
                               const FREERDP_CODEC_ROUND_ANSWER answers[2])
{
	WINPR_ASSERT(list);
	WINPR_ASSERT(switches);
	WINPR_ASSERT(form);
	WINPR_ASSERT(answers);
	const char* codec = "";
	switch (form->profile.codec)
	{
		case FREERDP_VIDEO_CODEC_H264:
			codec = "H.264";
			break;
		case FREERDP_VIDEO_CODEC_HEVC:
			codec = "HEVC";
			break;
		case FREERDP_VIDEO_CODEC_AV1:
			codec = "AV1";
			break;
		case FREERDP_VIDEO_CODEC_AV2:
			codec = "AV2";
			break;
		default:
			return;
	}
	/* AVC444 is two 4:2:0 streams (MS-RDPEGFX RFX_AVC444_BITMAP_STREAM): the line names it
	 * H.264 4:4:4, as the client's list does */
	const UINT16 chroma = form->avc444 ? 444 : (UINT16)form->profile.chroma;
	const BYTE bitDepth = (BYTE)form->profile.bitDepth;
	for (size_t round = 0; round < 2; round++)
	{
		if (list->count >= ASTATS_MAX_ABILITIES)
			return;
		const FREERDP_CODEC_ROUND_ANSWER* r = &answers[round];
		ASTATS_ABILITY* a = &list->list[list->count++];
		memset(a, 0, sizeof(*a));
		a->encoder.chroma = chroma;
		a->encoder.bitDepth = bitDepth;
		/* the round, also when no backend takes the form */
		a->encoder.hardware =
		    (round == 0) ? FREERDP_DECODE_HARDWARE_YES : FREERDP_DECODE_HARDWARE_NO;
		(void)_snprintf(a->encoder.codec, sizeof(a->encoder.codec), "%s", codec);
		(void)_snprintf(a->encoder.backend, sizeof(a->encoder.backend), "%s",
		                r->takes ? r->backend : "");
		(void)_snprintf(a->detail, sizeof(a->detail), "%s", r->text);
		a->flags = shadow_abilities_flags(switches, codec, chroma, bitDepth);
	}
}

void shadow_abilities_probe(const rdpShadowServer* server, SHADOW_ABILITY_LIST* list)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(list);
	memset(list, 0, sizeof(*list));
	SHADOW_ABILITY_SWITCHES switches = WINPR_C_ARRAY_INIT;
	shadow_abilities_switches(server, &switches);

	/* every form, both rounds: the same answer as /codec-list (docs/codec-system.md) */
	const FREERDP_CODEC_FORM* forms = nullptr;
	const size_t count = freerdp_codec_forms(&forms);
	for (size_t f = 0; forms && (f < count); f++)
	{
		FREERDP_CODEC_ROUND_ANSWER answers[2] = WINPR_C_ARRAY_INIT;
		if (!freerdp_codec_form_rounds(&forms[f], FREERDP_CODEC_ENCODE, answers))
			continue;
		shadow_abilities_add_form(list, &switches, &forms[f], answers);
	}
}

static void shadow_abilities_log(const char* what, const SHADOW_ABILITY_LIST* list, UINT64 ms)
{
	WLog_INFO(TAG, "abilities %s in %" PRIu64 " ms, %" PRIuz " entries%s", what, ms, list->count,
	          (list->count > 0) ? ":" : ", no video encoder");
	/* one line per form and round, as the server's /codec-list says it */
	for (size_t x = 0; x < list->count; x++)
	{
		const ASTATS_ABILITY* a = &list->list[x];
		const char* round =
		    (a->encoder.hardware == FREERDP_DECODE_HARDWARE_YES) ? "hardware" : "software";
		const char* off = ((a->flags & ASTATS_ABILITY_ON) != 0) ? "" : " (off)";
		if (a->encoder.backend[0])
			WLog_INFO(TAG, "  %s %s %" PRIu8 "-bit, %s: %s%s%s%s", a->encoder.codec,
			          (a->encoder.chroma == 444) ? "4:4:4" : "4:2:0", a->encoder.bitDepth, round,
			          a->encoder.backend, a->detail[0] ? " on " : "", a->detail, off);
		else
			WLog_INFO(TAG, "  %s %s %" PRIu8 "-bit, %s: no, %s%s", a->encoder.codec,
			          (a->encoder.chroma == 444) ? "4:4:4" : "4:2:0", a->encoder.bitDepth, round,
			          a->detail, off);
	}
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
