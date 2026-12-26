/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Keys held down on a line that hangs: when the server lets go of them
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

#include <string.h>

#include <winpr/assert.h>

#include "shadow_held.h"

WINPR_ATTR_NODISCARD
static BOOL held_has(const BYTE* keys, size_t key)
{
	WINPR_ASSERT(key < SHADOW_HELD_KEYS);
	return (keys[key / 8] & (1u << (key % 8))) != 0;
}

static void held_set(BYTE* keys, size_t key, BOOL on)
{
	WINPR_ASSERT(key < SHADOW_HELD_KEYS);
	const BYTE bit = (BYTE)(1u << (key % 8));
	if (on)
		keys[key / 8] |= bit;
	else
		keys[key / 8] &= (BYTE)~bit;
}

BOOL shadow_held_repeats(size_t key)
{
	if (key & SHADOW_HELD_EXTENDED1)
		return FALSE; /* Pause */

	switch (key & 0xFF)
	{
		case 0x2A: /* Shift */
		case 0x36:
		case 0x1D: /* Ctrl */
		case 0x38: /* Alt, AltGr */
		case 0x3A: /* Caps Lock */
		case 0x45: /* Num Lock */
		case 0x46: /* Scroll Lock */
			return FALSE;
		case 0x5B: /* Super */
		case 0x5C:
			return (key & SHADOW_HELD_EXTENDED) == 0;
		default:
			return TRUE;
	}
}

BOOL shadow_held_press(shadowHeld* held, size_t key)
{
	WINPR_ASSERT(held);

	if (!shadow_held_repeats(key))
		return TRUE;
	if (held_has(held->letGo, key))
	{
		/* No release came in between, so this is a repeat. Behind it the release may already be on
		 * its way, until the answer says that nothing older is. */
		if (held->line != SHADOW_HELD_LINE_LIVES)
			return FALSE;
		held_set(held->letGo, key, FALSE);
	}
	if (!held_has(held->down, key))
	{
		if (held->downCount == 0)
		{
			/* nobody looked while no key was down, and this press came over the line */
			held->seen = FALSE;
			held->silentMs = 0;
			held->line = SHADOW_HELD_LINE_LIVES;
		}
		held_set(held->down, key, TRUE);
		held->downCount++;
	}
	return TRUE;
}

BOOL shadow_held_release(shadowHeld* held, size_t key)
{
	WINPR_ASSERT(held);

	if (!shadow_held_repeats(key))
		return TRUE;
	if (held_has(held->down, key))
	{
		held_set(held->down, key, FALSE);
		held->downCount--;
	}
	if (!held_has(held->letGo, key))
		return TRUE;
	held_set(held->letGo, key, FALSE);
	return FALSE;
}

BOOL shadow_held_look(shadowHeld* held, UINT64 nowMs, const shadowHeldSigns* signs)
{
	WINPR_ASSERT(held);
	WINPR_ASSERT(signs);

	if (!signs->known)
	{
		/* A line that hung stays so: that the app answers no more is a part of it, and what it sent
		 * before may still come. */
		if (held->line == SHADOW_HELD_LINE_LIVES)
			held->seen = FALSE;
		held->silentMs = 0;
		return FALSE;
	}

	const BOOL first = !held->seen;
	const BOOL life = first || (signs->received != held->received) || (signs->acked != held->acked);
	const UINT64 passed = (first || (nowMs < held->lookedAt)) ? 0 : nowMs - held->lookedAt;
	held->seen = TRUE;
	held->lookedAt = nowMs;
	held->received = signs->received;
	held->acked = signs->acked;

	if (life || !signs->waiting)
	{
		held->silentMs = 0;
		/* only a sign ends a hang: nothing can be confirmed by a line that is owed nothing */
		if (life && !first && (held->line == SHADOW_HELD_LINE_HANGS))
			held->line = SHADOW_HELD_LINE_BACK;
		return FALSE;
	}

	/* A look that comes late says more about this computer than about the line: a stopped or busy
	 * server would take its own pause for a silence. */
	held->silentMs += (passed > 2 * SHADOW_HELD_LOOK_MS) ? 2 * SHADOW_HELD_LOOK_MS : passed;
	if ((held->line == SHADOW_HELD_LINE_HANGS) ||
	    (held->silentMs < shadow_held_limit(signs->rttMs)))
		return FALSE;
	/* also between the question and its answer: the next question counts then */
	held->line = SHADOW_HELD_LINE_HANGS;
	return TRUE;
}

size_t shadow_held_next(const shadowHeld* held, size_t key)
{
	WINPR_ASSERT(held);
	for (; key < SHADOW_HELD_KEYS; key++)
	{
		if (held_has(held->down, key) && !held_has(held->letGo, key))
			return key;
	}
	return SHADOW_HELD_KEYS;
}

void shadow_held_let_go(shadowHeld* held, size_t key)
{
	WINPR_ASSERT(held);
	if (held_has(held->down, key))
		held_set(held->letGo, key, TRUE);
}

UINT32 shadow_held_ask(shadowHeld* held)
{
	WINPR_ASSERT(held);
	if (held->line != SHADOW_HELD_LINE_BACK)
		return 0;
	held->line = SHADOW_HELD_LINE_ASKED;
	held->question++;
	if (held->question == 0)
		held->question = 1;
	return held->question;
}

void shadow_held_not_asked(shadowHeld* held, UINT32 question)
{
	WINPR_ASSERT(held);
	if ((held->line == SHADOW_HELD_LINE_ASKED) && (question == held->question))
		held->line = SHADOW_HELD_LINE_BACK;
}

void shadow_held_answer(shadowHeld* held, UINT32 question)
{
	WINPR_ASSERT(held);
	if ((held->line == SHADOW_HELD_LINE_ASKED) && (question == held->question))
		held->line = SHADOW_HELD_LINE_LIVES;
}

void shadow_held_forget(shadowHeld* held)
{
	WINPR_ASSERT(held);
	memset(held->down, 0, sizeof(held->down));
	memset(held->letGo, 0, sizeof(held->letGo));
	held->downCount = 0;
}

UINT32 shadow_held_limit(UINT32 rttMs)
{
	/* the confirmation of what was just sent needs a whole round trip */
	const UINT64 needed = rttMs + rttMs / 2ull + 100;
	if (needed > UINT32_MAX)
		return UINT32_MAX;
	return (needed > SHADOW_HELD_LIMIT_MS) ? (UINT32)needed : SHADOW_HELD_LIMIT_MS;
}
