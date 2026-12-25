/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Input that is held back: nothing arrives, and what the server knows to be pressed is released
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

#include <winpr/crt.h>
#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/client.h>
#include <freerdp/freerdp.h>
#include <freerdp/input.h>

#include "../connection.h"
#include "../input.h"
#include "../rdp.h"

#define SOON_MS 10000

/* all that arrived, one word each */
static char s_log[2048] = WINPR_C_ARRAY_INIT;
/* the write of the next key stands until this is set */
static HANDLE s_hang = nullptr;
static HANDLE s_hangs = nullptr;
static volatile LONG s_hangNext = 0;

WINPR_ATTR_FORMAT_ARG(1, 2)
static BOOL arrived(WINPR_FORMAT_ARG const char* fmt, ...)
{
	const size_t len = strnlen(s_log, sizeof(s_log));
	va_list ap = WINPR_C_ARRAY_INIT;
	va_start(ap, fmt);
	(void)vsnprintf(&s_log[len], sizeof(s_log) - len, fmt, ap);
	va_end(ap);
	return TRUE;
}

static BOOL on_sync(WINPR_ATTR_UNUSED rdpInput* input, UINT32 flags)
{
	return arrived("sync%" PRIu32 " ", flags);
}

static BOOL on_key(WINPR_ATTR_UNUSED rdpInput* input, UINT16 flags, UINT8 code)
{
	if (InterlockedExchange(&s_hangNext, 0) != 0)
	{
		(void)SetEvent(s_hangs);
		(void)WaitForSingleObject(s_hang, SOON_MS);
	}
	return arrived("%s%s%02" PRIx8 " ", (flags & KBD_FLAGS_RELEASE) ? "-" : "+",
	               (flags & KBD_FLAGS_EXTENDED1)  ? "e1:"
	               : (flags & KBD_FLAGS_EXTENDED) ? "e0:"
	                                              : "",
	               code);
}

static BOOL on_unicode(WINPR_ATTR_UNUSED rdpInput* input, WINPR_ATTR_UNUSED UINT16 flags,
                       UINT16 code)
{
	return arrived("u%" PRIx16 " ", code);
}

static BOOL on_mouse(WINPR_ATTR_UNUSED rdpInput* input, UINT16 flags, UINT16 x, UINT16 y)
{
	return arrived("m%04" PRIx16 "@%" PRIu16 ",%" PRIu16 " ", flags, x, y);
}

static BOOL on_rel(WINPR_ATTR_UNUSED rdpInput* input, UINT16 flags, INT16 x, INT16 y)
{
	return arrived("r%04" PRIx16 "@%" PRId16 ",%" PRId16 " ", flags, x, y);
}

static BOOL on_ext(WINPR_ATTR_UNUSED rdpInput* input, UINT16 flags, UINT16 x, UINT16 y)
{
	return arrived("x%04" PRIx16 "@%" PRIu16 ",%" PRIu16 " ", flags, x, y);
}

static BOOL on_focus(WINPR_ATTR_UNUSED rdpInput* input, UINT16 flags)
{
	return arrived("focus%" PRIu16 " ", flags);
}

static BOOL on_pause(WINPR_ATTR_UNUSED rdpInput* input)
{
	return arrived("pause ");
}

static BOOL on_qoe(WINPR_ATTR_UNUSED rdpInput* input, UINT32 timestamp)
{
	return arrived("qoe%" PRIu32 " ", timestamp);
}

/* what arrived since the last look */
static BOOL is(const char* what, int line)
{
	const BOOL rc = strcmp(s_log, what) == 0;
	if (!rc)
		(void)fprintf(stderr, "line %d: arrived \"%s\", expected \"%s\"\n", line, s_log, what);
	s_log[0] = '\0';
	return rc;
}

#define ARRIVED(what)            \
	do                           \
	{                            \
		if (!is(what, __LINE__)) \
			goto fail;           \
	} while (0)
#define TEST(cond)                                                          \
	do                                                                      \
	{                                                                       \
		if (!(cond))                                                        \
		{                                                                   \
			(void)fprintf(stderr, "line %d: %s failed\n", __LINE__, #cond); \
			goto fail;                                                      \
		}                                                                   \
	} while (0)

static BOOL key(rdpInput* input, BOOL down, UINT32 code)
{
	return freerdp_input_send_keyboard_event_ex(input, down, FALSE, code);
}

static BOOL all_kinds(rdpInput* i)
{
	return freerdp_input_send_synchronize_event(i, 1) && key(i, TRUE, 0x1E) &&
	       key(i, FALSE, 0x1E) && freerdp_input_send_unicode_keyboard_event(i, 0, 0xE9) &&
	       freerdp_input_send_mouse_event(i, PTR_FLAGS_MOVE, 5, 6) &&
	       freerdp_input_send_rel_mouse_event(i, PTR_FLAGS_MOVE, -1, 2) &&
	       freerdp_input_send_extended_mouse_event(i, PTR_XFLAGS_BUTTON1, 7, 8) &&
	       freerdp_input_send_focus_in_event(i, 2) && freerdp_input_send_keyboard_pause_event(i) &&
	       freerdp_input_send_qoe_timestamp(i, 9);
}

static DWORD WINAPI press_a(LPVOID arg)
{
	return key(arg, TRUE, 0x1E) ? 0 : 1;
}

static DWORD WINAPI end_hold(LPVOID arg)
{
	return freerdp_input_hold(arg, FALSE) ? 0 : 1;
}

static BOOL activate(rdpContext* context)
{
	rdpInput* i = context->input;
	if (!rdp_client_transition_to_state(context->rdp, CONNECTION_STATE_ACTIVE))
		return FALSE;
	i->SynchronizeEvent = on_sync;
	i->KeyboardEvent = on_key;
	i->UnicodeKeyboardEvent = on_unicode;
	i->MouseEvent = on_mouse;
	i->RelMouseEvent = on_rel;
	i->ExtendedMouseEvent = on_ext;
	i->FocusInEvent = on_focus;
	i->KeyboardPauseEvent = on_pause;
	i->QoEEvent = on_qoe;
	return TRUE;
}

int TestInputHeld(int argc, char* argv[])
{
	static const char everything[] =
	    "sync1 +1e -1e ue9 m0800@5,6 r0800@-1,2 x0001@7,8 focus2 pause qoe9 ";
	int rc = -1;
	HANDLE thread = nullptr;
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	RDP_CLIENT_ENTRY_POINTS clientEntryPoints = WINPR_C_ARRAY_INIT;
	clientEntryPoints.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	clientEntryPoints.Version = RDP_CLIENT_INTERFACE_VERSION;
	clientEntryPoints.ContextSize = sizeof(rdpClientContext);

	rdpContext* context = freerdp_client_context_new(&clientEntryPoints);
	if (!context)
		return -1;
	rdpInput* i = context->input;
	s_hang = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	s_hangs = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	TEST(s_hang && s_hangs && activate(context));

	/* off, held, off again; the end of a hold that never was does nothing */
	TEST(!freerdp_input_is_held(i) && all_kinds(i));
	ARRIVED(everything);
	TEST(freerdp_input_hold(i, FALSE));
	ARRIVED("");
	TEST(freerdp_input_hold(i, TRUE) && freerdp_input_is_held(i) && all_kinds(i));
	ARRIVED("");
	TEST(freerdp_input_hold(i, FALSE) && !freerdp_input_is_held(i));
	ARRIVED("");
	TEST(all_kinds(i));
	ARRIVED(everything);

	/* down, held, up, off: exactly one release, though the keyboard says up long since */
	TEST(key(i, TRUE, 0x1E) && freerdp_input_hold(i, TRUE) && key(i, FALSE, 0x1E));
	ARRIVED("+1e ");
	TEST(freerdp_input_hold(i, FALSE));
	ARRIVED("-1e ");
	TEST(freerdp_input_hold(i, TRUE) && freerdp_input_hold(i, FALSE));
	ARRIVED("");

	/* released before the hold, or pressed only while held: nothing to release */
	TEST(key(i, TRUE, 0x1E) && key(i, FALSE, 0x1E) && freerdp_input_hold(i, TRUE));
	TEST(key(i, TRUE, 0x1F) && freerdp_input_hold(i, FALSE));
	ARRIVED("+1e -1e ");

	/* control, right control (not the same key), shift, E and a drag: the modifiers last */
	TEST(key(i, TRUE, 0x1D) && key(i, TRUE, 0x11D) && key(i, TRUE, 0x2A) && key(i, TRUE, 0x12));
	TEST(freerdp_input_send_mouse_event(i, PTR_FLAGS_BUTTON1 | PTR_FLAGS_DOWN, 10, 11));
	TEST(freerdp_input_send_mouse_event(i, PTR_FLAGS_MOVE, 20, 21));
	TEST(freerdp_input_send_mouse_event(i, PTR_FLAGS_WHEEL | 0x78, 0, 0));
	ARRIVED("+1d +e0:1d +2a +12 m9000@10,11 m0800@20,21 m0278@0,0 ");
	TEST(freerdp_input_hold(i, TRUE));
	TEST(freerdp_input_send_mouse_event(i, PTR_FLAGS_BUTTON1, 30, 31));
	TEST(freerdp_input_hold(i, FALSE));
	ARRIVED("m1000@20,21 -12 -1d -2a -e0:1d ");

	/* the fourth button, and one of a relative mouse */
	TEST(freerdp_input_send_extended_mouse_event(i, PTR_XFLAGS_BUTTON2 | PTR_XFLAGS_DOWN, 1, 2));
	TEST(freerdp_input_hold(i, TRUE) && freerdp_input_hold(i, FALSE));
	ARRIVED("x8002@1,2 x0002@1,2 ");
	TEST(freerdp_input_send_rel_mouse_event(i, PTR_FLAGS_BUTTON2 | PTR_FLAGS_DOWN, 3, 4));
	TEST(freerdp_input_hold(i, TRUE) && freerdp_input_hold(i, FALSE));
	ARRIVED("ra000@3,4 r2000@0,0 ");

	/* A key whose write hangs: the hold does not wait for it. It was before the hold, arrives
	 * and is released. */
	(void)InterlockedExchange(&s_hangNext, 1);
	thread = CreateThread(nullptr, 0, press_a, i, 0, nullptr);
	TEST(thread && (WaitForSingleObject(s_hangs, SOON_MS) == WAIT_OBJECT_0));
	{
		const UINT64 t0 = GetTickCount64();
		TEST(freerdp_input_hold(i, TRUE) && freerdp_input_is_held(i));
		TEST(GetTickCount64() - t0 < 500);
	}
	(void)SetEvent(s_hang);
	TEST(WaitForSingleObject(thread, SOON_MS) == WAIT_OBJECT_0);
	TEST(key(i, TRUE, 0x1F));
	TEST(freerdp_input_hold(i, FALSE));
	ARRIVED("+1e -1e ");

	/* The hold ends, the write of its release hangs because the line died again, and input is held
	 * anew: that second hold is not lost when the write goes on */
	(void)WaitForSingleObject(thread, INFINITE);
	(void)CloseHandle(thread);
	thread = nullptr;
	(void)ResetEvent(s_hang);
	(void)ResetEvent(s_hangs);
	TEST(key(i, TRUE, 0x1E) && freerdp_input_hold(i, TRUE));
	(void)InterlockedExchange(&s_hangNext, 1);
	thread = CreateThread(nullptr, 0, end_hold, i, 0, nullptr);
	TEST(thread && (WaitForSingleObject(s_hangs, SOON_MS) == WAIT_OBJECT_0));
	TEST(freerdp_input_hold(i, TRUE));
	(void)SetEvent(s_hang);
	TEST(WaitForSingleObject(thread, SOON_MS) == WAIT_OBJECT_0);
	TEST(freerdp_input_is_held(i) && key(i, TRUE, 0x1F));
	ARRIVED("+1e -1e ");
	TEST(freerdp_input_hold(i, FALSE) && !freerdp_input_is_held(i));
	ARRIVED("");

	/* another connection: the hold stays, but its server knows of no pressed key */
	TEST(key(i, TRUE, 0x1E) && freerdp_input_hold(i, TRUE));
	ARRIVED("+1e ");
	TEST(rdp_client_disconnect(context->rdp));
	TEST(activate(context) && freerdp_input_is_held(i) && key(i, TRUE, 0x1F));
	TEST(freerdp_input_hold(i, FALSE));
	ARRIVED("");
	TEST(key(i, TRUE, 0x1F));
	ARRIVED("+1f ");

	printf("held: all kinds, releases, a write that hangs, held anew, another connection\n");
	rc = 0;
fail:
	if (s_hang)
		(void)SetEvent(s_hang);
	if (thread)
	{
		(void)WaitForSingleObject(thread, INFINITE);
		(void)CloseHandle(thread);
	}
	freerdp_client_context_free(context);
	if (s_hang)
		(void)CloseHandle(s_hang);
	if (s_hangs)
		(void)CloseHandle(s_hangs);
	return rc;
}
