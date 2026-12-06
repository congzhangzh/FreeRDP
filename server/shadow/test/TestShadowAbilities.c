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
	/* the same backend on another GPU, or another reason */
	(void)strcpy(b.list[0].detail, "Intel(R) UHD Graphics 770");
	CHECK(!shadow_abilities_same(&a, &b));
	b.list[0].detail[0] = '\0';
	b.count = 2;
	CHECK(!shadow_abilities_same(&a, &b));
	return 0;
fail:
	return -1;
}

/* the brief's case (codec-system design v5 §2c, §3.3): each form has both rounds, and a host
 * without a GPU says why it has no hardware encoder */
static int check_add_form(void)
{
	int rc = -1;
	SHADOW_ABILITY_LIST* list = calloc(1, sizeof(*list));
	CHECK(list);
	SHADOW_ABILITY_SWITCHES s = { 0 };
	s.hevc = TRUE;
	s.h264 = TRUE;
	const FREERDP_CODEC_FORM* forms = nullptr;
	CHECK(freerdp_codec_forms(&forms) == 14);

	/* HEVC 4:2:0 8-bit on a GPU-less host: no hardware encoder, and why; Kvazaar in software */
	const FREERDP_CODEC_ROUND_ANSWER noGpu[2] = {
		{ FALSE, "", "VA-API: no render node (/dev/dri/renderD*), NVENC: not in this build" },
		{ TRUE, "Kvazaar", "" }
	};
	CHECK(forms[2].number == 3);
	shadow_abilities_add_form(list, &s, &forms[2], noGpu);
	CHECK(list->count == 2);
	const ASTATS_ABILITY* hw = &list->list[0];
	const ASTATS_ABILITY* sw = &list->list[1];
	CHECK(strcmp(hw->encoder.codec, "HEVC") == 0);
	CHECK((hw->encoder.chroma == 420) && (hw->encoder.bitDepth == 8));
	CHECK(hw->encoder.hardware == 2);
	CHECK(hw->encoder.backend[0] == '\0');
	CHECK(strcmp(hw->detail, noGpu[0].text) == 0);
	CHECK(hw->flags == ASTATS_ABILITY_ON);
	CHECK(sw->encoder.hardware == 1);
	CHECK(strcmp(sw->encoder.backend, "Kvazaar") == 0);
	CHECK(sw->detail[0] == '\0');

	/* AVC444 (form 2) is named H.264 4:4:4; with a GPU the hardware round names it */
	const FREERDP_CODEC_ROUND_ANSWER gpu[2] = { { TRUE, "VA-API", "Intel(R) UHD Graphics 770" },
		                                        { FALSE, "", "OpenH264: not in this build" } };
	CHECK(forms[1].avc444);
	shadow_abilities_add_form(list, &s, &forms[1], gpu);
	CHECK(list->count == 4);
	CHECK(strcmp(list->list[2].encoder.codec, "H.264") == 0);
	CHECK(list->list[2].encoder.chroma == 444);
	CHECK(strcmp(list->list[2].encoder.backend, "VA-API") == 0);
	CHECK(strcmp(list->list[2].detail, "Intel(R) UHD Graphics 770") == 0);
	CHECK(list->list[2].flags == 0); /* AVC444 is off in these switches */
	CHECK(list->list[3].encoder.backend[0] == '\0');
	CHECK(strcmp(list->list[3].detail, "OpenH264: not in this build") == 0);

	/* the list's limit holds */
	list->count = ASTATS_MAX_ABILITIES - 1;
	shadow_abilities_add_form(list, &s, &forms[0], gpu);
	CHECK(list->count == ASTATS_MAX_ABILITIES);
	rc = 0;
fail:
	free(list);
	return rc;
}

/* one real probe of this build: every form twice, the hardware round then the software round,
 * each with a backend or why not, and it prints what it found (the CI log shows it) */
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
	CHECK(list->count == 28);
	for (size_t x = 0; x < list->count; x++)
	{
		const ASTATS_ABILITY* a = &list->list[x];
		(void)printf("  %s %" PRIu16 " %" PRIu8 "-bit: %s (hardware %" PRIu8 ", flags %" PRIu8
		             ") %s\n",
		             a->encoder.codec, a->encoder.chroma, a->encoder.bitDepth, a->encoder.backend,
		             a->encoder.hardware, a->flags, a->detail);
		CHECK((a->encoder.chroma == 420) || (a->encoder.chroma == 444));
		CHECK((a->encoder.bitDepth == 8) || (a->encoder.bitDepth == 10));
		CHECK(a->encoder.hardware == (((x % 2) == 0) ? 2 : 1));
		/* no backend: always a reason */
		CHECK((a->encoder.backend[0] != '\0') || (a->detail[0] != '\0'));
		if (strcmp(a->encoder.codec, "H.264") == 0)
			CHECK((a->flags & ASTATS_ABILITY_ON) != 0);
	}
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
	if (check_add_form() != 0)
		return -1;
	return check_probe();
}
