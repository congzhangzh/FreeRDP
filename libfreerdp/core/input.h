/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Input PDUs
 *
 * Copyright 2011 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#ifndef FREERDP_LIB_CORE_INPUT_H
#define FREERDP_LIB_CORE_INPUT_H

#include "rdp.h"
#include "fastpath.h"
#include "message.h"

#include <freerdp/input.h>
#include <freerdp/freerdp.h>
#include <freerdp/api.h>

#include <winpr/stream.h>

typedef struct
{
	rdpInput common;
	/* Internal */

	rdpInputProxy* proxy;
	wMessageQueue* queue;

	UINT64 lastInputTimestamp;
	UINT16 lastX;
	UINT16 lastY;
	wLog* log;

	/* An input function takes this before it tests for an active session and keeps it until
	 * its PDU is written. The disconnect takes it to leave the active state. See input_lock. */
	CRITICAL_SECTION sendLock;

	/* freerdp_input_hold(): 0 or the number of the hold, atomic, set without sendLock */
	volatile LONG held;
	volatile LONG holds; /* counted */

	/* What the server knows to be pressed: noted when it was sent. With sendLock. */
	BYTE keysDown[3 * 256]; /* the scancode, + 256 extended, + 512 extended1 */
	UINT16 buttonsDown;     /* PTR_FLAGS_BUTTON1 to 3 */
	UINT16 xButtonsDown;    /* PTR_XFLAGS_BUTTON1 and 2 */
	UINT16 pointerX;
	UINT16 pointerY;
	BOOL pointerRelative; /* the last event was one */
} rdp_input_internal;

WINPR_ATTR_NODISCARD
static inline rdp_input_internal* input_cast(rdpInput* input)
{
	union
	{
		rdpInput* pub;
		rdp_input_internal* internal;
	} cnv;

	WINPR_ASSERT(input);
	cnv.pub = input;
	return cnv.internal;
}

/* The session is over: the next one knows of no pressed key. The caller holds the input lock. */
FREERDP_LOCAL void input_forget_pressed(rdpInput* input);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL input_recv(rdpInput* input, wStream* s);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL int input_process_events(rdpInput* input);

WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL input_register_client_callbacks(rdpInput* input);

/* The freerdp_input_send_* functions are called from threads other than the one that
 * disconnects. Each of them holds this lock from the test for an active session until its PDU
 * is written, and rdp_client_disconnect() leaves the active state while holding it. So the
 * disconnect waits for input that is already on its way before rdp_reset() frees the transport,
 * fastpath and mcs that input uses, and input that arrives afterwards is skipped. */
FREERDP_LOCAL void input_lock(rdpInput* input);
FREERDP_LOCAL void input_unlock(rdpInput* input);

FREERDP_LOCAL void input_free(rdpInput* input);

WINPR_ATTR_MALLOC(input_free, 1)
WINPR_ATTR_NODISCARD
FREERDP_LOCAL rdpInput* input_new(rdpRdp* rdp);

#endif /* FREERDP_LIB_CORE_INPUT_H */
