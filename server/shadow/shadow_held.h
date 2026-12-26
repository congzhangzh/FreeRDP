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

#ifndef FREERDP_SERVER_SHADOW_HELD_H
#define FREERDP_SERVER_SHADOW_HELD_H

#include <stddef.h>

#include <winpr/wtypes.h>

/* A key goes down in the app, the line hangs, the release can't arrive: the desktop repeats the
 * key until it does. So the server lets go of the keys that repeat as soon as the line hangs. It
 * never presses one by itself: when the line is back and the app has answered a question that was
 * sent after that, everything the app sent before is read, and its next repeat presses the key.
 *
 * This file only decides, with the clock and the signs of life that it is given. It takes no lock:
 * the caller holds one around each call and the desktop's input that follows from it. */

/* A key as in rdpShadowClient::keysDown: the scan code and its extended flags */
#define SHADOW_HELD_EXTENDED 0x100u
#define SHADOW_HELD_EXTENDED1 0x200u
#define SHADOW_HELD_KEYS 0x400u

/* how often shadow_held_look() is due while a key that repeats is down */
#define SHADOW_HELD_LOOK_MS 50u
/* the line hangs after this time without a sign of life, longer on a long line; GNOME begins to
 * repeat a key after 500 ms */
#define SHADOW_HELD_LIMIT_MS 300u

typedef enum
{
	SHADOW_HELD_LINE_LIVES, /* or nothing is known about it */
	SHADOW_HELD_LINE_HANGS,
	SHADOW_HELD_LINE_BACK, /* a question is due */
	SHADOW_HELD_LINE_ASKED /* its answer is missing */
} shadowHeldLine;

typedef struct
{
	BYTE down[SHADOW_HELD_KEYS / 8];  /* the keys that repeat and that the app holds */
	BYTE letGo[SHADOW_HELD_KEYS / 8]; /* those of them that are up on the desktop */
	size_t downCount;
	shadowHeldLine line;
	UINT32 question; /* the number of the last one */

	BOOL seen; /* the values below are from an earlier look */
	UINT64 lookedAt;
	UINT64 received;
	UINT64 acked;
	UINT64 silentMs;
} shadowHeld;

/* What a look found out about the connection, see freerdp_get_life() */
typedef struct
{
	BOOL known;
	UINT64 received;
	UINT64 acked;
	BOOL waiting;
	UINT32 rttMs; /* the lowest round trip, 0 unknown */
} shadowHeldSigns;

/* FALSE for the keys that don't repeat: Shift, Ctrl, Alt, AltGr, Super, Caps, Num and Scroll Lock,
 * Pause. The server never lets go of them. */
WINPR_ATTR_NODISCARD
BOOL shadow_held_repeats(size_t key);

/* The app pressed the key. FALSE: a repeat from before the answer, it must not reach the desktop.
 */
WINPR_ATTR_NODISCARD
BOOL shadow_held_press(shadowHeld* held, size_t key);

/* The app released the key. FALSE: the server let go of it, it is up on the desktop already. */
WINPR_ATTR_NODISCARD
BOOL shadow_held_release(shadowHeld* held, size_t key);

/* A look at the connection; FALSE for signs->known keeps everything as it was without this file.
 * TRUE: the line hangs since this look, let go of every key that shadow_held_next() gives. */
WINPR_ATTR_NODISCARD
BOOL shadow_held_look(shadowHeld* held, UINT64 nowMs, const shadowHeldSigns* signs);

/* The next key from the given one on that is down on the desktop and repeats, SHADOW_HELD_KEYS for
 * none. */
WINPR_ATTR_NODISCARD
size_t shadow_held_next(const shadowHeld* held, size_t key);

/* The server let go of the key. */
void shadow_held_let_go(shadowHeld* held, size_t key);

/* The number of the question that is due now, 0 for none. It counts as sent. */
WINPR_ATTR_NODISCARD
UINT32 shadow_held_ask(shadowHeld* held);

/* The question with this number could not go, or its answer is given up: it is due again. */
void shadow_held_not_asked(shadowHeld* held, UINT32 question);

/* The app answered the question with this number. */
void shadow_held_answer(shadowHeld* held, UINT32 question);

/* The app starts its keyboard over, or it is gone: no key is down. */
void shadow_held_forget(shadowHeld* held);

/* How long a line of this round trip may be silent. */
WINPR_ATTR_NODISCARD
UINT32 shadow_held_limit(UINT32 rttMs);

#endif /* FREERDP_SERVER_SHADOW_HELD_H */
