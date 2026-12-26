/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Test: keys held down on a line that hangs, with a clock and a line of its own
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

#include "../shadow_held.h"

#define KEY_A 0x1E
#define KEY_B 0x30
#define KEY_SHIFT 0x2A

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

/* the server around the module: the desktop's keys, and a line that confirms or hangs */
typedef struct
{
	shadowHeld held;
	shadowHeldSigns signs;
	UINT64 now;
	size_t presses[SHADOW_HELD_KEYS];
	size_t releases[SHADOW_HELD_KEYS];
} rig;

static void rig_init(rig* r)
{
	memset(r, 0, sizeof(*r));
	r->now = 1000;
	r->signs.known = TRUE;
	r->signs.waiting = TRUE;
}

static BOOL on_desktop(const rig* r, size_t key)
{
	return r->presses[key] > r->releases[key];
}

static void press(rig* r, size_t key)
{
	if (shadow_held_press(&r->held, key))
		r->presses[key]++;
}

static void release(rig* r, size_t key)
{
	if (shadow_held_release(&r->held, key))
		r->releases[key]++;
}

/* time passes, a look every step; TRUE once the line hung in it */
static BOOL pass(rig* r, UINT64 ms, UINT64 step, BOOL lives)
{
	BOOL hung = FALSE;
	for (UINT64 t = 0; t < ms; t += step)
	{
		r->now += step;
		if (lives)
			r->signs.acked++;
		if (!shadow_held_look(&r->held, r->now, &r->signs))
			continue;
		hung = TRUE;
		for (size_t key = shadow_held_next(&r->held, 0); key < SHADOW_HELD_KEYS;
		     key = shadow_held_next(&r->held, key + 1))
		{
			r->releases[key]++;
			shadow_held_let_go(&r->held, key);
		}
	}
	return hung;
}

static BOOL test_short_press(void)
{
	rig r;
	rig_init(&r);
	press(&r, KEY_A);
	CHECK(!pass(&r, 100, 50, TRUE));
	CHECK(!pass(&r, 250, 50, FALSE));
	CHECK(on_desktop(&r, KEY_A));
	CHECK(pass(&r, 100, 50, FALSE)); /* up before GNOME repeats it at 500 ms */
	CHECK(!on_desktop(&r, KEY_A));
	CHECK(!pass(&r, 5000, 50, FALSE)); /* once only */

	/* the line is back, the late release goes to nobody */
	CHECK(!pass(&r, 50, 50, TRUE));
	release(&r, KEY_A);
	CHECK((r.presses[KEY_A] == 1) && (r.releases[KEY_A] == 1));
	CHECK(r.held.downCount == 0);
	return TRUE;
}

static BOOL test_still_held(void)
{
	rig r;
	rig_init(&r);
	press(&r, KEY_A);
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(shadow_held_ask(&r.held) == 0);
	CHECK(pass(&r, 1000, 50, FALSE));
	CHECK(shadow_held_ask(&r.held) == 0); /* no question into a line that hangs */

	CHECK(!pass(&r, 50, 50, TRUE));
	press(&r, KEY_A); /* repeats from the time of the hang */
	press(&r, KEY_A);
	CHECK(!on_desktop(&r, KEY_A));
	const UINT32 question = shadow_held_ask(&r.held);
	CHECK(question != 0);
	CHECK(shadow_held_ask(&r.held) == 0); /* one */
	press(&r, KEY_A);
	CHECK(!on_desktop(&r, KEY_A));

	shadow_held_answer(&r.held, question);
	CHECK(!on_desktop(&r, KEY_A)); /* the server never presses by itself */
	press(&r, KEY_A);
	CHECK(on_desktop(&r, KEY_A));
	release(&r, KEY_A);
	CHECK(!on_desktop(&r, KEY_A));
	CHECK((r.presses[KEY_A] == 2) && (r.releases[KEY_A] == 2));
	return TRUE;
}

static BOOL test_let_go_meanwhile(void)
{
	rig r;
	rig_init(&r);
	press(&r, KEY_A);
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(pass(&r, 1000, 50, FALSE));
	CHECK(!pass(&r, 50, 50, TRUE));
	press(&r, KEY_A);
	release(&r, KEY_A);
	const UINT32 question = shadow_held_ask(&r.held);
	shadow_held_answer(&r.held, question);
	CHECK((r.presses[KEY_A] == 1) && (r.releases[KEY_A] == 1));

	/* released and pressed again: a new press, at once, also before the answer */
	rig_init(&r);
	press(&r, KEY_A);
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(pass(&r, 1000, 50, FALSE));
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(shadow_held_ask(&r.held) != 0);
	release(&r, KEY_A);
	press(&r, KEY_A);
	CHECK(on_desktop(&r, KEY_A));
	release(&r, KEY_A);
	CHECK((r.presses[KEY_A] == 2) && (r.releases[KEY_A] == 2));
	return TRUE;
}

static BOOL test_second_hang(void)
{
	rig r;
	rig_init(&r);
	press(&r, KEY_A);
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(pass(&r, 1000, 50, FALSE));
	CHECK(!pass(&r, 50, 50, TRUE));
	const UINT32 first = shadow_held_ask(&r.held);
	CHECK(first != 0);
	CHECK(pass(&r, 1000, 50, FALSE)); /* again, before the answer */
	shadow_held_answer(&r.held, first);
	press(&r, KEY_A);
	CHECK(!on_desktop(&r, KEY_A));
	CHECK(!pass(&r, 50, 50, TRUE));
	const UINT32 second = shadow_held_ask(&r.held);
	CHECK((second != 0) && (second != first));
	shadow_held_answer(&r.held, first); /* late, and it doesn't count */
	press(&r, KEY_A);
	CHECK(!on_desktop(&r, KEY_A));
	shadow_held_answer(&r.held, second);
	press(&r, KEY_A);
	CHECK(on_desktop(&r, KEY_A));
	return TRUE;
}

static BOOL test_long_hang(void)
{
	/* after 10 s without an answer the server doesn't know any more whether the app answers */
	rig r;
	rig_init(&r);
	press(&r, KEY_A);
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(pass(&r, 10000, 50, FALSE));
	r.signs.known = FALSE;
	CHECK(!pass(&r, 5000, 50, FALSE));
	press(&r, KEY_A); /* a repeat from the time of the hang */
	CHECK(!on_desktop(&r, KEY_A));
	r.signs.known = TRUE;
	CHECK(!pass(&r, 50, 50, TRUE));

	/* no place for the question: it is due again */
	const UINT32 lost = shadow_held_ask(&r.held);
	CHECK(lost != 0);
	shadow_held_not_asked(&r.held, lost);
	press(&r, KEY_A);
	CHECK(!on_desktop(&r, KEY_A));
	const UINT32 question = shadow_held_ask(&r.held);
	CHECK((question != 0) && (question != lost));
	/* an older one that is given up changes nothing for this one */
	shadow_held_not_asked(&r.held, lost);
	CHECK(shadow_held_ask(&r.held) == 0);
	release(&r, KEY_A);
	shadow_held_answer(&r.held, question);
	CHECK((r.presses[KEY_A] == 1) && (r.releases[KEY_A] == 1));
	return TRUE;
}

static BOOL test_next_key(void)
{
	/* the line hung and nobody looked any more: the next key doesn't wait for an answer, and the
	 * time in between is no silence */
	rig r;
	rig_init(&r);
	press(&r, KEY_A);
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(pass(&r, 1000, 50, FALSE));
	release(&r, KEY_A);
	r.now += 60000;
	press(&r, KEY_B);
	CHECK(on_desktop(&r, KEY_B));
	CHECK(shadow_held_ask(&r.held) == 0);
	CHECK(!pass(&r, 250, 50, FALSE));
	CHECK(on_desktop(&r, KEY_B));
	CHECK(pass(&r, 150, 50, FALSE)); /* and it is watched as the first one */
	CHECK(!on_desktop(&r, KEY_B));
	return TRUE;
}

static BOOL test_other_keys(void)
{
	static const size_t never[] = { KEY_SHIFT,
		                            0x36,
		                            0x1D,
		                            0x38,
		                            0x3A,
		                            0x45,
		                            0x46,
		                            SHADOW_HELD_EXTENDED | 0x1D,
		                            SHADOW_HELD_EXTENDED | 0x38,
		                            SHADOW_HELD_EXTENDED | 0x5B,
		                            SHADOW_HELD_EXTENDED | 0x5C,
		                            SHADOW_HELD_EXTENDED1 | 0x1D };
	rig r;
	for (size_t x = 0; x < ARRAYSIZE(never); x++)
	{
		rig_init(&r);
		press(&r, never[x]);
		CHECK(on_desktop(&r, never[x]));
		CHECK(!pass(&r, 50, 50, TRUE));
		(void)pass(&r, 5000, 50, FALSE);
		CHECK(on_desktop(&r, never[x]));
		release(&r, never[x]);
		CHECK(!on_desktop(&r, never[x]));
	}

	/* a capital letter: the letter goes up, Shift stays. The arrows are extended keys */
	rig_init(&r);
	press(&r, KEY_SHIFT);
	press(&r, KEY_A);
	press(&r, SHADOW_HELD_EXTENDED | 0x4B);
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(pass(&r, 500, 50, FALSE));
	CHECK(on_desktop(&r, KEY_SHIFT));
	CHECK(!on_desktop(&r, KEY_A));
	CHECK(!on_desktop(&r, SHADOW_HELD_EXTENDED | 0x4B));

	/* another key, pressed for the first time, goes through before the answer */
	CHECK(!pass(&r, 50, 50, TRUE));
	press(&r, KEY_B);
	CHECK(on_desktop(&r, KEY_B));

	/* the app starts over: a press is a press */
	shadow_held_forget(&r.held);
	press(&r, KEY_A);
	CHECK(on_desktop(&r, KEY_A));
	CHECK(r.held.downCount == 1);
	return TRUE;
}

static BOOL test_living_line(void)
{
	rig r;

	/* a picture crosses a narrow line: the app says nothing for 10 s, but it confirms */
	rig_init(&r);
	press(&r, KEY_A);
	for (int x = 0; x < 50; x++)
		CHECK(!pass(&r, 150, 50, FALSE) && !pass(&r, 50, 50, TRUE));
	CHECK(on_desktop(&r, KEY_A));

	/* everything is confirmed: the silence says nothing */
	rig_init(&r);
	r.signs.waiting = FALSE;
	press(&r, KEY_A);
	CHECK(!pass(&r, 10000, 50, FALSE));
	r.signs.waiting = TRUE; /* and it is not counted afterwards */
	CHECK(!pass(&r, 200, 50, FALSE));
	CHECK(on_desktop(&r, KEY_A));

	/* 250 ms there and back */
	rig_init(&r);
	r.signs.rttMs = 250;
	press(&r, KEY_A);
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(!pass(&r, 400, 50, FALSE));
	CHECK(pass(&r, 100, 50, FALSE));
	CHECK(shadow_held_limit(0) == SHADOW_HELD_LIMIT_MS);
	CHECK(shadow_held_limit(250) == 475);
	CHECK(shadow_held_limit(UINT32_MAX) == UINT32_MAX);

	/* nothing is known about the connection: as without all this */
	rig_init(&r);
	r.signs.known = FALSE;
	press(&r, KEY_A);
	CHECK(!pass(&r, 10000, 50, FALSE));
	CHECK(on_desktop(&r, KEY_A));
	return TRUE;
}

static BOOL test_late_look(void)
{
	/* the server itself stood still for 5 s: no hang from one look */
	rig r;
	rig_init(&r);
	press(&r, KEY_A);
	CHECK(!pass(&r, 50, 50, TRUE));
	CHECK(!pass(&r, 5000, 5000, FALSE));
	CHECK(on_desktop(&r, KEY_A));
	/* and a clock that goes back is not a silence */
	r.now -= 3000;
	CHECK(!pass(&r, 50, 50, FALSE));
	CHECK(on_desktop(&r, KEY_A));
	return TRUE;
}

int TestShadowHeld(int argc, char* argv[])
{
	(void)argc;
	(void)argv;

	BOOL ok = TRUE;
	ok = test_short_press() && ok;
	ok = test_still_held() && ok;
	ok = test_let_go_meanwhile() && ok;
	ok = test_second_hang() && ok;
	ok = test_long_hang() && ok;
	ok = test_next_key() && ok;
	ok = test_other_keys() && ok;
	ok = test_living_line() && ok;
	ok = test_late_look() && ok;
	return ok ? 0 : -1;
}
