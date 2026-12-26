/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Keys and buttons while GNOME replaces or pauses its input devices: a press waits for the new
 * pointer, but not for ever, and nothing stays held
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

#include "../mutter_shadow.c"

#include <stdio.h>
#include <sys/eventfd.h>

#include <winpr/thread.h>

/* ---- GNOME, played by the test: devices, and events with the time they arrive at ---- */

struct ei
{
	int fd;
	int number; /* of the connection, from 1 */
};

struct ei_device
{
	BOOL keyboard;
	int connection;
};

struct ei_ping
{
	uint64_t id;
};

struct ei_event
{
	enum ei_event_type type;
	struct ei_device* device;
	struct ei_ping ping;
	UINT64 due;
	int connection;
	BOOL used;
};

typedef struct
{
	const struct ei_device* device;
	uint32_t code;
	BOOL down;
} sentInput;

static CRITICAL_SECTION gnomeLock;
static struct ei_device devices[32];
static size_t deviceCount = 0;
static struct ei_event events[64];
static struct ei_ping lastPing;
static int connections = 0;
static BOOL givesDevices = TRUE; /* a new connection gets its keyboard and pointer */
static int busFd = -1;
static sentInput sent[64];
static size_t sentCount = 0;
static int pointerMoves = 0;
static int emptyScrolls = 0;
static int realScrolls = 0;
/* GNOME hangs up: the next key or button cannot be sent, and libei closes the connection */
static BOOL hangsUp = FALSE;
static int closedConnection = 0;
static int pingsAfterEnd = 0; /* libei reads a null pointer then */
static int pings = 0;

static void tell(int connection, enum ei_event_type type, struct ei_device* device, UINT64 delay,
                 uint64_t ping)
{
	EnterCriticalSection(&gnomeLock);
	for (size_t i = 0; i < ARRAYSIZE(events); i++)
	{
		struct ei_event* e = &events[i];
		if (e->used)
			continue;
		e->used = TRUE;
		e->type = type;
		e->device = device;
		e->ping.id = ping;
		e->due = GetTickCount64() + delay;
		e->connection = connection;
		break;
	}
	LeaveCriticalSection(&gnomeLock);
}

static struct ei_device* give(int connection, BOOL keyboard, UINT64 delay)
{
	EnterCriticalSection(&gnomeLock);
	struct ei_device* device = &devices[deviceCount++ % ARRAYSIZE(devices)];
	device->keyboard = keyboard;
	device->connection = connection;
	LeaveCriticalSection(&gnomeLock);
	tell(connection, EI_EVENT_DEVICE_ADDED, device, delay, 0);
	tell(connection, EI_EVENT_DEVICE_RESUMED, device, delay, 0);
	return device;
}

static void note(const struct ei_device* device, uint32_t code, bool down)
{
	EnterCriticalSection(&gnomeLock);
	if (sentCount < ARRAYSIZE(sent))
	{
		sent[sentCount].device = device;
		sent[sentCount].code = code;
		sent[sentCount++].down = down;
	}
	LeaveCriticalSection(&gnomeLock);
}

struct ei* ei_new_sender(WINPR_ATTR_UNUSED void* user_data)
{
	struct ei* ei = calloc(1, sizeof(struct ei));
	if (!ei)
		return nullptr;
	ei->fd = -1;
	ei->number = ++connections;
	if (givesDevices)
	{
		(void)give(ei->number, TRUE, 10);
		(void)give(ei->number, FALSE, 10);
	}
	return ei;
}

struct ei* ei_unref(struct ei* ei)
{
	if (!ei)
		return nullptr;
	EnterCriticalSection(&gnomeLock);
	for (size_t i = 0; i < ARRAYSIZE(events); i++)
	{
		if (events[i].connection == ei->number)
			events[i].used = FALSE;
	}
	LeaveCriticalSection(&gnomeLock);
	if (ei->fd >= 0)
		close(ei->fd);
	free(ei);
	return nullptr;
}

int ei_setup_backend_fd(struct ei* ei, int fd)
{
	ei->fd = fd;
	return 0;
}

int ei_get_fd(struct ei* ei)
{
	return ei->fd;
}

static struct ei_event* next_event(struct ei* ei)
{
	struct ei_event* next = nullptr;
	const UINT64 now = GetTickCount64();
	EnterCriticalSection(&gnomeLock);
	for (size_t i = 0; i < ARRAYSIZE(events); i++)
	{
		struct ei_event* e = &events[i];
		if (e->used && (e->connection == ei->number) && (e->due <= now) &&
		    (!next || (e->due < next->due)))
			next = e;
	}
	LeaveCriticalSection(&gnomeLock);
	return next;
}

struct ei_event* ei_get_event(struct ei* ei)
{
	return next_event(ei);
}

/* it stays in the queue, whoever looks at it (ei_event_unref) */
static struct ei_event peeked;
struct ei_event* ei_peek_event(struct ei* ei)
{
	return next_event(ei) ? &peeked : nullptr;
}

struct ei_event* ei_event_unref(struct ei_event* event)
{
	if (event)
		event->used = FALSE;
	return nullptr;
}

enum ei_event_type ei_event_get_type(struct ei_event* event)
{
	return event->type;
}

struct ei_device* ei_event_get_device(struct ei_event* event)
{
	return event->device;
}

struct ei_seat* ei_event_get_seat(WINPR_ATTR_UNUSED struct ei_event* event)
{
	return nullptr;
}

uint32_t ei_event_keyboard_get_xkb_mods_locked(WINPR_ATTR_UNUSED struct ei_event* event)
{
	return 0;
}

const char* ei_event_type_to_string(WINPR_ATTR_UNUSED enum ei_event_type type)
{
	return "event";
}

#if defined(WITH_LIBEI_PING)
struct ei_ping* ei_new_ping(WINPR_ATTR_UNUSED struct ei* ei)
{
	lastPing.id++;
	return &lastPing;
}

uint64_t ei_ping_get_id(struct ei_ping* ping)
{
	return ping->id;
}

void ei_ping(struct ei_ping* ping)
{
	pings++;
	if (connections == closedConnection)
	{
		pingsAfterEnd++;
		return;
	}
	tell(connections, EI_EVENT_PONG, nullptr, 5, ping->id);
}

struct ei_ping* ei_ping_unref(WINPR_ATTR_UNUSED struct ei_ping* ping)
{
	return nullptr;
}

struct ei_ping* ei_event_pong_get_ping(struct ei_event* event)
{
	return &event->ping;
}
#endif

bool ei_device_has_capability(struct ei_device* device, enum ei_device_capability cap)
{
	return device->keyboard ? (cap == EI_DEVICE_CAP_KEYBOARD) : (cap != EI_DEVICE_CAP_KEYBOARD);
}

const char* ei_device_get_name(struct ei_device* device)
{
	return device->keyboard ? "keyboard" : "pointer";
}

struct ei_device* ei_device_ref(struct ei_device* device)
{
	return device;
}

struct ei_device* ei_device_unref(WINPR_ATTR_UNUSED struct ei_device* device)
{
	return nullptr;
}

/* as libei's: nothing goes out, and the end is in the queue before the call returns */
static BOOL is_closed(const struct ei_device* device)
{
	if (device->connection == closedConnection)
		return TRUE;
	if (!hangsUp)
		return FALSE;
	hangsUp = FALSE;
	closedConnection = device->connection;
	tell(device->connection, EI_EVENT_DISCONNECT, nullptr, 0, 0);
	return TRUE;
}

void ei_device_button_button(struct ei_device* device, uint32_t button, bool is_press)
{
	if (is_closed(device))
		return;
	note(device, button, is_press);
}

void ei_device_keyboard_key(struct ei_device* device, uint32_t keycode, bool is_press)
{
	if (is_closed(device))
		return;
	note(device, keycode, is_press);
}

void ei_dispatch(WINPR_ATTR_UNUSED struct ei* ei)
{
}

void ei_configure_name(WINPR_ATTR_UNUSED struct ei* ei, WINPR_ATTR_UNUSED const char* name)
{
}

uint64_t ei_now(WINPR_ATTR_UNUSED struct ei* ei)
{
	return GetTickCount64() * 1000;
}

void ei_seat_bind_capabilities(WINPR_ATTR_UNUSED struct ei_seat* seat, ...)
{
}

void ei_device_frame(WINPR_ATTR_UNUSED struct ei_device* device, WINPR_ATTR_UNUSED uint64_t time)
{
}

void ei_device_start_emulating(WINPR_ATTR_UNUSED struct ei_device* device,
                               WINPR_ATTR_UNUSED uint32_t sequence)
{
}

void ei_device_pointer_motion_absolute(WINPR_ATTR_UNUSED struct ei_device* device,
                                       WINPR_ATTR_UNUSED double x, WINPR_ATTR_UNUSED double y)
{
	pointerMoves++;
}

void ei_device_scroll_delta(WINPR_ATTR_UNUSED struct ei_device* device, double x, double y)
{
	emptyScrolls++;
	if ((x < 0.0) || (x > 0.0) || (y < 0.0) || (y > 0.0))
		realScrolls++;
}

void ei_device_scroll_discrete(WINPR_ATTR_UNUSED struct ei_device* device,
                               WINPR_ATTR_UNUSED int32_t x, WINPR_ATTR_UNUSED int32_t y)
{
}

struct ei_region* ei_device_get_region(WINPR_ATTR_UNUSED struct ei_device* device,
                                       WINPR_ATTR_UNUSED size_t index)
{
	return nullptr;
}

const char* ei_region_get_mapping_id(WINPR_ATTR_UNUSED struct ei_region* region)
{
	return nullptr;
}

uint32_t ei_region_get_x(WINPR_ATTR_UNUSED struct ei_region* region)
{
	return 0;
}

uint32_t ei_region_get_y(WINPR_ATTR_UNUSED struct ei_region* region)
{
	return 0;
}

uint32_t ei_region_get_width(WINPR_ATTR_UNUSED struct ei_region* region)
{
	return 0;
}

uint32_t ei_region_get_height(WINPR_ATTR_UNUSED struct ei_region* region)
{
	return 0;
}

/* the session bus: ConnectToEIS always gives a connection */
int sd_bus_message_new_method_call(WINPR_ATTR_UNUSED sd_bus* bus, sd_bus_message** ret,
                                   WINPR_ATTR_UNUSED const char* destination,
                                   WINPR_ATTR_UNUSED const char* path,
                                   WINPR_ATTR_UNUSED const char* interface,
                                   WINPR_ATTR_UNUSED const char* member)
{
	*ret = nullptr;
	return 0;
}

int sd_bus_message_append(WINPR_ATTR_UNUSED sd_bus_message* m, WINPR_ATTR_UNUSED const char* types,
                          ...)
{
	return 0;
}

int sd_bus_call(WINPR_ATTR_UNUSED sd_bus* bus, WINPR_ATTR_UNUSED sd_bus_message* m,
                WINPR_ATTR_UNUSED uint64_t usec, WINPR_ATTR_UNUSED sd_bus_error* error,
                sd_bus_message** reply)
{
	*reply = nullptr;
	return 0;
}

int sd_bus_message_read(WINPR_ATTR_UNUSED sd_bus_message* m, const char* types, ...)
{
	va_list ap = WINPR_C_ARRAY_INIT;
	va_start(ap, types);
	if (strcmp(types, "h") == 0)
		*va_arg(ap, int*) = busFd;
	va_end(ap);
	return 1;
}

sd_bus_message* sd_bus_message_unref(WINPR_ATTR_UNUSED sd_bus_message* m)
{
	return nullptr;
}

/* ---- the server's side ---- */

static int failures = 0;

static void check(const char* what, BOOL ok)
{
	(void)printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

static mutterShadowSubsystem* mutter = nullptr;
static rdpShadowClient* const client = (rdpShadowClient*)&failures; /* only compared to null */
static HANDLE subsystem = nullptr;
static volatile LONG stopped = 0;

enum
{
	ASK_NOTHING,
	ASK_WHOLE_FRAME,
	ASK_ALLOWED,
	ASK_REFUSED
};
static volatile LONG asked = ASK_NOTHING;

/* The input part of the subsystem thread, and what it does for a whole frame: the stream pauses,
 * and MUTTER_WHOLE_FRAME_PAUSE_MS later it streams again, which makes GNOME replace the pointer.
 * There is no stream here, the rest is the server's own code. */
static DWORD WINAPI subsystem_thread(WINPR_ATTR_UNUSED LPVOID arg)
{
	HANDLE eiEvent = nullptr;
	mutterOutput output = WINPR_C_ARRAY_INIT;
	output.mutter = mutter;
	while (InterlockedCompareExchange(&stopped, 0, 0) == 0)
	{
		if (InterlockedCompareExchange(&asked, 0, 0) == ASK_WHOLE_FRAME)
		{
			const BOOL allowed = mutter_pointer_hold_buttons(mutter);
			if (allowed)
				output.wholeFrameResumeAt = GetTickCount64() + MUTTER_WHOLE_FRAME_PAUSE_MS;
			(void)InterlockedExchange(&asked, allowed ? ASK_ALLOWED : ASK_REFUSED);
		}
		mutter_whole_frame_check(&output);
		mutter_input_check(mutter, &eiEvent);
		EnterCriticalSection(&mutter->eiLock);
		if (mutter->ei && !mutter->inputGone)
			mutter_process_ei_events(mutter);
		LeaveCriticalSection(&mutter->eiLock);
		Sleep(3);
	}
	if (eiEvent)
		(void)CloseHandle(eiEvent);
	return 0;
}

static BOOL ready(void)
{
	EnterCriticalSection(&mutter->eiLock);
	const BOOL rc = mutter->ei && mutter->keyboardReady && mutter->pointerReady;
	LeaveCriticalSection(&mutter->eiLock);
	return rc;
}

static BOOL start(void)
{
	givesDevices = TRUE;
	sentCount = 0;
	mutter = calloc(1, sizeof(mutterShadowSubsystem));
	if (!mutter)
		return FALSE;
	mutter->common.MsgPipe = MessagePipe_New();
	if (!mutter->common.MsgPipe || !InitializeCriticalSectionAndSpinCount(&mutter->eiLock, 4000) ||
	    !mutter_input_connect(mutter))
		return FALSE;
	(void)InterlockedExchange(&stopped, 0);
	subsystem = CreateThread(nullptr, 0, subsystem_thread, nullptr, 0, nullptr);
	for (int i = 0; subsystem && (i < 200) && !ready(); i++)
		Sleep(5);
	return subsystem && ready();
}

static void stop(void)
{
	(void)InterlockedExchange(&stopped, 1);
	(void)WaitForSingleObject(subsystem, INFINITE);
	(void)CloseHandle(subsystem);
	mutter->ei = ei_unref(mutter->ei);
	DeleteCriticalSection(&mutter->eiLock);
	MessagePipe_Free(mutter->common.MsgPipe);
	free(mutter);
	mutter = nullptr;
}

static void button(BOOL down)
{
	const UINT16 flags = PTR_FLAGS_BUTTON1 | (down ? PTR_FLAGS_DOWN : 0);
	if (!mutter_shadow_input_mouse_event(&mutter->common, client, flags, 10, 10))
		failures++;
}

static void ctrl(BOOL down)
{
	if (!mutter_shadow_input_keyboard_event(&mutter->common, client, down ? 0 : KBD_FLAGS_RELEASE,
	                                        0x1D))
		failures++;
}

static BOOL was_sent(size_t index, const struct ei_device* device, uint32_t code, BOOL down)
{
	return (index < sentCount) && (!device || (sent[index].device == device)) &&
	       (sent[index].code == code) && (sent[index].down == down);
}

static BOOL nothing_held(void)
{
	EnterCriticalSection(&mutter->eiLock);
	const BOOL rc = !mutter_buttons_held(mutter) && !mutter_keys_held(mutter) &&
	                (mutter->buttonsLate == 0) && !mutter->inputRenew;
	LeaveCriticalSection(&mutter->eiLock);
	return rc;
}

/* the server asks for a whole frame: from now on a press waits for GNOME's new pointer */
static BOOL whole_frame(void)
{
	(void)InterlockedExchange(&asked, ASK_WHOLE_FRAME);
	while (InterlockedCompareExchange(&asked, 0, 0) == ASK_WHOLE_FRAME)
		Sleep(1);
	return InterlockedExchange(&asked, ASK_NOTHING) == ASK_ALLOWED;
}

static void test_swap(void)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	struct ei_device* old = mutter->pointer;
	check("a whole frame may be asked for", whole_frame());
	tell(connections, EI_EVENT_DEVICE_REMOVED, old, 60, 0);
	const struct ei_device* fresh = give(connections, FALSE, 61);
	const UINT64 before = GetTickCount64();
	ctrl(TRUE);
	button(TRUE);
	const UINT64 waited = GetTickCount64() - before;
	button(FALSE);
	ctrl(FALSE);
	(void)printf("      the press waited %" PRIu64 " ms\n", waited);
	check("the press waits for the new pointer", (waited >= 50) && (waited < 200));
	check("key, click and key arrive once and in order, the click on the new pointer",
	      (sentCount == 4) && was_sent(0, nullptr, KEY_LEFTCTRL, TRUE) &&
	          was_sent(1, fresh, BTN_LEFT, TRUE) && was_sent(2, fresh, BTN_LEFT, FALSE) &&
	          was_sent(3, nullptr, KEY_LEFTCTRL, FALSE));
	check("this GNOME is known to replace the pointer", mutter->pointerReplaces);
	Sleep(50);
	check("nothing is held", nothing_held());
	stop();
}

/* GNOME never gives the new pointer, but answers a new connection */
static void test_no_pointer(void)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	const int first = connections;
	mutter->pointerReplaces = TRUE;
	check("a whole frame may be asked for", whole_frame());
	const UINT64 before = GetTickCount64();
	button(TRUE);
	const UINT64 waited = GetTickCount64() - before;
	button(FALSE);
	(void)printf("      the press waited %" PRIu64 " ms\n", waited);
	check("the wait ends", (waited >= 1900) && (waited < 3000));
	check("the server connected again, once", connections == first + 1);
	check("the click arrives once, on the new connection",
	      (sentCount == 2) && was_sent(0, nullptr, BTN_LEFT, TRUE) &&
	          (sent[0].device->connection == connections) &&
	          was_sent(1, sent[0].device, BTN_LEFT, FALSE));
	Sleep(50);
	check("nothing is held", nothing_held());
	stop();
}

/* nor does it give a new connection any device: no click can arrive then */
static void test_refused(void)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	mutter->pointerReplaces = TRUE;
	check("a whole frame may be asked for", whole_frame());
	givesDevices = FALSE;
	const UINT64 before = GetTickCount64();
	button(TRUE);
	const UINT64 waited = GetTickCount64() - before;
	button(FALSE);
	(void)printf("      the press waited %" PRIu64 " ms\n", waited);
	check("the wait ends", waited < 4600);
	check("nothing was sent, nothing is held", (sentCount == 0) && nothing_held());

	(void)give(connections, TRUE, 0);
	const struct ei_device* pointer = give(connections, FALSE, 0);
	for (int i = 0; (i < 200) && !ready(); i++)
		Sleep(5);
	button(TRUE);
	button(FALSE);
	check("with devices again the next click arrives, the lost one does not",
	      (sentCount == 2) && was_sent(0, pointer, BTN_LEFT, TRUE) &&
	          was_sent(1, pointer, BTN_LEFT, FALSE));
	Sleep(50);
	check("nothing is held", nothing_held());
	stop();
}

static void test_paused(void)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	struct ei_device* keyboard = mutter->keyboard;
	struct ei_device* pointer = mutter->pointer;
	ctrl(TRUE);
	button(TRUE);
	tell(connections, EI_EVENT_DEVICE_PAUSED, keyboard, 0, 0);
	tell(connections, EI_EVENT_DEVICE_PAUSED, pointer, 0, 0);
	Sleep(50);
	button(FALSE);
	ctrl(FALSE);
	check("nothing goes to a paused device", sentCount == 2);
	tell(connections, EI_EVENT_DEVICE_RESUMED, keyboard, 0, 0);
	tell(connections, EI_EVENT_DEVICE_RESUMED, pointer, 0, 0);
	Sleep(100);
	check("both releases go out when it takes input again",
	      (sentCount == 4) && was_sent(2, keyboard, KEY_LEFTCTRL, FALSE) &&
	          was_sent(3, pointer, BTN_LEFT, FALSE));
	check("nothing is held", nothing_held());
	stop();
}

/* a client connects: GNOME's screen wakes, and the pointer stays where it is */
static void test_wake(void)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	mutter->width = 1280;
	mutter->height = 800;
	pointerMoves = emptyScrolls = realScrolls = 0;
	mutter_wake_screen(mutter);
	check("GNOME gets some input", (pointerMoves > 0) || (emptyScrolls > 0));
	check("the pointer does not move, nobody knows where it is", pointerMoves == 0);
	button(TRUE);
	button(FALSE);
	const int moved = pointerMoves;
	mutter_wake_screen(mutter);
	check("nor after a client used it", pointerMoves == moved);
	check("nothing scrolls", realScrolls == 0);
	Sleep(50);
	check("no key and no button goes along", (sentCount == 2) && nothing_held());
	stop();
}

/* GNOME ends the connection just as a key or a button goes up */
static void test_hangs_up(BOOL key)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	pingsAfterEnd = pings = 0;
	if (key)
		ctrl(TRUE);
	else
		button(TRUE);
	const int first = connections;
	EnterCriticalSection(&gnomeLock);
	hangsUp = TRUE;
	LeaveCriticalSection(&gnomeLock);
	if (key)
		ctrl(FALSE);
	else
		button(FALSE);
	check("GNOME is not asked over a connection that closed", pingsAfterEnd == 0);
	for (int i = 0; (i < 400) && ((connections == first) || !ready()); i++)
		Sleep(5);
	check("the input is connected again", (connections > first) && ready() && nothing_held());
	ctrl(TRUE);
	ctrl(FALSE);
	check("and works, with a question for the release", pings == 1);
	for (int i = 0; (i < 40) && !nothing_held(); i++)
		Sleep(5);
	check("which GNOME answers", nothing_held() && (pingsAfterEnd == 0));
	stop();
}

int TestShadowMutterInput(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	busFd = eventfd(0, EFD_CLOEXEC);
	if ((busFd < 0) || !InitializeCriticalSectionAndSpinCount(&gnomeLock, 4000))
		return -1;

	(void)printf("a client wakes the screen\n");
	test_wake();
	(void)printf("GNOME replaces the pointer\n");
	test_swap();
	(void)printf("the new pointer never comes\n");
	test_no_pointer();
	(void)printf("a new connection gets no devices either\n");
	test_refused();
	(void)printf("GNOME pauses the devices\n");
	test_paused();
#if defined(WITH_LIBEI_PING)
	(void)printf("GNOME hangs up as a key goes up\n");
	test_hangs_up(TRUE);
	(void)printf("GNOME hangs up as a button goes up\n");
	test_hangs_up(FALSE);
#endif

	DeleteCriticalSection(&gnomeLock);
	close(busFd);
	return (failures == 0) ? 0 : -1;
}
