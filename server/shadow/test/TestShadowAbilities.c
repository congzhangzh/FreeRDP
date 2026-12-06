/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * What the server can encode: the flags from its switches, a list compared, and one real probe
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

#include <winpr/sysinfo.h>

#include <freerdp/settings.h>

#include "../shadow.h"
#include "../shadow_abilities.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			goto fail;                                                       \
		}                                                                    \
	} while (0)

static int check_flags(void)
{
	SHADOW_ABILITY_SWITCHES s = { 0 };
	CHECK(shadow_abilities_flags(&s, "HEVC", 420, 8) == 0);
	s.hevc = TRUE;
	CHECK(shadow_abilities_flags(&s, "HEVC", 420, 8) == ASTATS_ABILITY_ON);
	CHECK(shadow_abilities_flags(&s, "HEVC", 444, 8) == 0);
	CHECK(shadow_abilities_flags(&s, "HEVC", 420, 10) == 0);
	s.hevc444 = TRUE;
	s.hevc10 = TRUE;
	CHECK(shadow_abilities_flags(&s, "HEVC", 444, 10) == ASTATS_ABILITY_ON);
	s.av1 = TRUE;
	CHECK(shadow_abilities_flags(&s, "AV1", 420, 8) == ASTATS_ABILITY_ON);
	CHECK(shadow_abilities_flags(&s, "AV1", 444, 8) == 0); /* profile low */
	s.av1High = TRUE;
	CHECK(shadow_abilities_flags(&s, "AV1", 444, 8) == ASTATS_ABILITY_ON);
	CHECK(shadow_abilities_flags(&s, "AV2", 420, 8) == 0);
	s.av2 = TRUE;
	CHECK(shadow_abilities_flags(&s, "AV2", 420, 8) == ASTATS_ABILITY_ON);
	CHECK(shadow_abilities_flags(&s, "AV2", 420, 10) == 0); /* av2:bit-depth:8 */
	s.av210 = TRUE;
	CHECK(shadow_abilities_flags(&s, "AV2", 420, 10) == ASTATS_ABILITY_ON);
	CHECK(shadow_abilities_flags(&s, "AV2", 444, 10) == 0); /* profile low */
	s.av2High = TRUE;
	CHECK(shadow_abilities_flags(&s, "AV2", 444, 10) == ASTATS_ABILITY_ON);
	s.h264 = TRUE;
	CHECK(shadow_abilities_flags(&s, "H.264", 420, 8) == ASTATS_ABILITY_ON);
	CHECK(shadow_abilities_flags(&s, "H.264", 444, 8) == 0);
	s.avc444 = TRUE;
	CHECK(shadow_abilities_flags(&s, "H.264", 444, 8) == ASTATS_ABILITY_ON);
	CHECK(shadow_abilities_flags(&s, "VP9", 420, 8) == 0);
	return 0;
fail:
	return -1;
}

static int check_same(void)
{
	SHADOW_ABILITY_LIST a = { 0 };
	SHADOW_ABILITY_LIST b = { 0 };
	CHECK(shadow_abilities_same(&a, &b));
	a.count = b.count = 1;
	(void)strcpy(a.list[0].encoder.codec, "HEVC");
	(void)strcpy(b.list[0].encoder.codec, "HEVC");
	(void)strcpy(a.list[0].encoder.backend, "Kvazaar");
	(void)strcpy(b.list[0].encoder.backend, "Kvazaar");
	CHECK(shadow_abilities_same(&a, &b));
	/* a GPU appeared: the backend changed */
	(void)strcpy(b.list[0].encoder.backend, "NVENC");
	CHECK(!shadow_abilities_same(&a, &b));
	(void)strcpy(b.list[0].encoder.backend, "Kvazaar");
	b.list[0].encoder.hardware = 2;
	CHECK(!shadow_abilities_same(&a, &b));
	b.list[0].encoder.hardware = 0;
	b.list[0].flags = ASTATS_ABILITY_ON;
	CHECK(!shadow_abilities_same(&a, &b));
	b.list[0].flags = 0;
	b.count = 2;
	CHECK(!shadow_abilities_same(&a, &b));
	return 0;
fail:
	return -1;
}

/* one real probe of this build: every entry well formed, H.264 4:4:4 only with 4:2:0, and it
 * prints what it found (the CI log shows it) */
static int check_probe(void)
{
	int rc = -1;
	rdpShadowServer* server = calloc(1, sizeof(*server));
	SHADOW_ABILITY_LIST* list = calloc(1, sizeof(*list));
	CHECK(server && list);
	server->settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
	CHECK(server->settings);
	CHECK(freerdp_settings_set_bool(server->settings, FreeRDP_GfxH264, TRUE));
	CHECK(freerdp_settings_set_bool(server->settings, FreeRDP_GfxAVC444, TRUE));

	const UINT64 start = GetTickCount64();
	shadow_abilities_probe(server, list);
	(void)printf("probe: %" PRIuz " entries in %" PRIu64 " ms\n", list->count,
	             GetTickCount64() - start);
	BOOL h264_420 = FALSE;
	BOOL h264_444 = FALSE;
	for (size_t x = 0; x < list->count; x++)
	{
		const ASTATS_ABILITY* a = &list->list[x];
		(void)printf("  %s %" PRIu16 " %" PRIu8 "-bit: %s (hardware %" PRIu8 ", flags %" PRIu8
		             ")\n",
		             a->encoder.codec, a->encoder.chroma, a->encoder.bitDepth, a->encoder.backend,
		             a->encoder.hardware, a->flags);
		CHECK((a->encoder.chroma == 420) || (a->encoder.chroma == 444));
		CHECK((a->encoder.bitDepth == 8) || (a->encoder.bitDepth == 10));
		CHECK(a->encoder.backend[0] != '\0');
		if (strcmp(a->encoder.codec, "H.264") == 0)
		{
			if (a->encoder.chroma == 420)
				h264_420 = TRUE;
			else
				h264_444 = TRUE;
			CHECK((a->flags & ASTATS_ABILITY_ON) != 0);
		}
	}
	CHECK(h264_444 == h264_420);
	rc = 0;
fail:
	if (server)
		freerdp_settings_free(server->settings);
	free(server);
	free(list);
	return rc;
}

int TestShadowAbilities(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	if (check_flags() != 0)
		return -1;
	if (check_same() != 0)
		return -1;
	return check_probe();
}
