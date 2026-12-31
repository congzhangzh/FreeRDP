/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: a codec change that works, one refused, one that fails half way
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

#include <winpr/crt.h>

#include "../shadow_codec_switch.h"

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
	BOOL opens;
	BOOL newWorks; /* the new encoder's first picture */
	BOOL oldWorks;
	int gone; /* the confirm that finds the connection gone, 0: none */

	char did[64]; /* one letter per step */
	BOOL onNew;
	BYTE result;
	BYTE confirms;
	char text[64];
} fake_t;

static void step(fake_t* f, char c)
{
	const size_t n = strlen(f->did);
	if (n + 1 < sizeof(f->did))
		f->did[n] = c;
}

static BOOL fake_open(void* arg, const char** why)
{
	fake_t* f = arg;
	step(f, 'o');
	if (!f->opens)
		*why = "no such encoder";
	return f->opens;
}

static BOOL fake_confirm(void* arg, BOOL back)
{
	fake_t* f = arg;
	step(f, back ? 'b' : 'c');
	f->onNew = !back;
	f->confirms++;
	return f->gone != f->confirms;
}

static BOOL fake_picture(void* arg)
{
	fake_t* f = arg;
	step(f, f->onNew ? 'N' : 'O');
	return f->onNew ? f->newWorks : f->oldWorks;
}

static void fake_done(void* arg)
{
	step(arg, 'd');
}

static void fake_answer(void* arg, BYTE result, BYTE confirms, const char* text)
{
	fake_t* f = arg;
	step(f, (confirms == f->confirms) ? 'a' : '!');
	f->result = result;
	(void)_snprintf(f->text, sizeof(f->text), "%s", text ? text : "");
}

static const SHADOW_CODEC_SWITCH_STEPS steps = { fake_open, fake_confirm, fake_picture, fake_done,
	                                             fake_answer };

static BOOL test_steps(void)
{
	BOOL sent = FALSE;

	fake_t ok = { .opens = TRUE, .newWorks = TRUE, .oldWorks = TRUE };
	CHECK(shadow_codec_switch(&steps, &ok, &sent) && sent);
	CHECK(strcmp(ok.did, "ocNda") == 0);
	CHECK((ok.result == ASTATS_CODEC_DONE) && !ok.text[0]);

	/* refused: nothing on the graphics channel, the reason told */
	fake_t refused = { .newWorks = TRUE, .oldWorks = TRUE };
	CHECK(shadow_codec_switch(&steps, &refused, &sent) && !sent);
	CHECK(strcmp(refused.did, "oa") == 0);
	CHECK((refused.result == ASTATS_CODEC_CANT) && (strcmp(refused.text, "no such encoder") == 0));

	/* the encoder opens and fails on its first picture: the same way back, the session stays,
	 * and the old encoders were never freed */
	fake_t fails = { .opens = TRUE, .oldWorks = TRUE };
	CHECK(shadow_codec_switch(&steps, &fails, &sent) && sent);
	CHECK(strcmp(fails.did, "ocNbOa") == 0);
	CHECK((fails.result == ASTATS_CODEC_FAILED) && fails.text[0]);

	/* the connection goes: no answer, no endless way back */
	fake_t gone = { .opens = TRUE, .newWorks = TRUE, .oldWorks = TRUE, .gone = 1 };
	CHECK(!shadow_codec_switch(&steps, &gone, &sent) && !sent);
	CHECK(strcmp(gone.did, "oc") == 0);
	fake_t both = { .opens = TRUE };
	CHECK(!shadow_codec_switch(&steps, &both, &sent) && !sent);
	CHECK(strcmp(both.did, "ocNbO") == 0);
	return TRUE;
}

typedef struct
{
	int codecs; /* that are left */
	int works;  /* the round whose picture goes out, 0: none */
	int gone;   /* the round that finds the connection gone, 0: none */
	int round;
	char did[64];
} fall_t;

static void fall_step(fall_t* f, char c)
{
	const size_t n = strlen(f->did);
	if (n + 1 < sizeof(f->did))
		f->did[n] = c;
}

static BOOL fall_next(void* arg)
{
	fall_t* f = arg;
	fall_step(f, 'n');
	f->round++;
	return f->round <= f->codecs;
}

static BOOL fall_confirm(void* arg)
{
	fall_t* f = arg;
	fall_step(f, 'c');
	return f->round != f->gone;
}

static BOOL fall_picture(void* arg)
{
	fall_t* f = arg;
	fall_step(f, 'p');
	return f->round == f->works;
}

static BOOL test_fall_back(void)
{
	static const SHADOW_CODEC_FALL_STEPS fall = { fall_next, fall_confirm, fall_picture };
	BOOL left = FALSE;

	fall_t first = { .codecs = 3, .works = 1 };
	CHECK(shadow_codec_fall_back(&fall, &first, &left) && left);
	CHECK(strcmp(first.did, "ncp") == 0);

	/* the next one is broken too: the one after it, never round in a circle */
	fall_t second = { .codecs = 3, .works = 2 };
	CHECK(shadow_codec_fall_back(&fall, &second, &left) && left);
	CHECK(strcmp(second.did, "ncpncp") == 0);
	fall_t none = { .codecs = 2 };
	CHECK(!shadow_codec_fall_back(&fall, &none, &left) && !left);
	CHECK(strcmp(none.did, "ncpncpn") == 0);

	/* the connection goes: that is not "none left" */
	fall_t gone = { .codecs = 3, .works = 2, .gone = 1 };
	CHECK(!shadow_codec_fall_back(&fall, &gone, &left) && left);
	CHECK(strcmp(gone.did, "nc") == 0);
	return TRUE;
}

static BOOL test_wish(void)
{
	const ASTATS_CODEC_WISH any = { .codec = ASTATS_CODEC_AUTO };
	CHECK(shadow_codec_wish_met(&any, ASTATS_CODEC_H264, 420, 8));
	const ASTATS_CODEC_WISH hevc = { .codec = ASTATS_CODEC_HEVC };
	CHECK(shadow_codec_wish_met(&hevc, ASTATS_CODEC_HEVC, 444, 10));
	CHECK(!shadow_codec_wish_met(&hevc, ASTATS_CODEC_H264, 444, 8));
	const ASTATS_CODEC_WISH full = { .codec = ASTATS_CODEC_AV1, .chroma = 444, .bitDepth = 10 };
	CHECK(shadow_codec_wish_met(&full, ASTATS_CODEC_AV1, 444, 10));
	CHECK(!shadow_codec_wish_met(&full, ASTATS_CODEC_AV1, 420, 10));
	CHECK(!shadow_codec_wish_met(&full, ASTATS_CODEC_AV1, 444, 8));
	const ASTATS_CODEC_WISH colour = { .codec = ASTATS_CODEC_AUTO, .chroma = 444 };
	CHECK(!shadow_codec_wish_met(&colour, ASTATS_CODEC_HEVC, 420, 8));
	return TRUE;
}

int TestShadowCodecSwitch(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	return (test_steps() && test_fall_back() && test_wish()) ? 0 : -1;
}
