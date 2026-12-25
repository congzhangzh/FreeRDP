/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A client connects to GNOME's session: the libei connection stays, and with it the mouse pointer,
 * unless a key or button is held or a release was not confirmed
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

/* ---- GNOME, played by the test as in TestShadowMutterInput: devices, and events with the time
 * they arrive at ---- */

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
static BOOL confirms = TRUE;     /* GNOME answers a ping, FALSE: it hangs */
static UINT64 answerAfter = 5;   /* ms */
static int busFd = -1;
static sentInput sent[64];
static size_t sentCount = 0;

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

struct ei_event* ei_peek_event(WINPR_ATTR_UNUSED struct ei* ei)
{
	return nullptr;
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
	if (confirms)
		tell(connections, EI_EVENT_PONG, nullptr, answerAfter, ping->id);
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

void ei_device_button_button(struct ei_device* device, uint32_t button, bool is_press)
{
	note(device, button, is_press);
}

void ei_device_keyboard_key(struct ei_device* device, uint32_t keycode, bool is_press)
{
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
}

void ei_device_scroll_delta(WINPR_ATTR_UNUSED struct ei_device* device, WINPR_ATTR_UNUSED double x,
                            WINPR_ATTR_UNUSED double y)
{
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

/* the input part of the subsystem thread, the server's own code */
static DWORD WINAPI subsystem_thread(WINPR_ATTR_UNUSED LPVOID arg)
{
	HANDLE eiEvent = nullptr;
	while (InterlockedCompareExchange(&stopped, 0, 0) == 0)
	{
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
	confirms = TRUE;
	answerAfter = 5;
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

/* Another client connects. TRUE: the libei connection was renewed so many times, and works */
static UINT64 took = 0; /* the client's connect, ms */
static BOOL connects(int renewed)
{
	const int before = connections;
	const UINT64 start = GetTickCount64();
	(void)mutter_input_client_connects(mutter);
	took = GetTickCount64() - start;
	(void)printf("      the client waited %" PRIu64 " ms\n", took);
	Sleep(50);
	for (int i = 0; (i < 200) && !ready(); i++)
		Sleep(5);
	return ready() && (connections == before + renewed);
}

/* a click after the client connected: once, on the pointer that is there now */
static BOOL click_arrives(void)
{
	const size_t before = sentCount;
	const struct ei_device* pointer = mutter->pointer;
	button(TRUE);
	button(FALSE);
	return (sentCount == before + 2) && was_sent(before, pointer, BTN_LEFT, TRUE) &&
	       was_sent(before + 1, pointer, BTN_LEFT, FALSE);
}

/* Without a new connection the seat keeps its pointer, and the clients see it */
static void test_connect_nothing_held(void)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
#if defined(WITH_LIBEI_PING)
	const int stays = 0;
#else
	const int stays = 1; /* this libei confirms no release: always a new one */
#endif
	const struct ei_device* pointer = mutter->pointer;
	const struct ei_device* keyboard = mutter->keyboard;
	check("the first client: the connection stays", connects(stays));
	ctrl(TRUE);
	button(TRUE);
	button(FALSE);
	ctrl(FALSE);
	Sleep(50);
	check("after a key and a click, both released: it stays", connects(stays));
	check("so do the devices, the other client loses nothing",
	      (stays != 0) || ((mutter->pointer == pointer) && (mutter->keyboard == keyboard)));
	const UINT64 before = GetTickCount64();
	check("its next click arrives", click_arrives());
	check("and does not wait", (stays != 0) || (GetTickCount64() - before < 90));
	stop();
}

static void test_connect_button_held(void)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	button(TRUE);
	check("one new connection", connects(1));
	check("the client does not wait for it", took < 150);
	check("nothing is held", nothing_held());
	check("a click arrives on the new pointer", click_arrives());
	stop();
}

static void test_connect_key_held(void)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	ctrl(TRUE);
	check("one new connection", connects(1));
	check("nothing is held", nothing_held());
	Sleep(50);
	stop();
}

#if defined(WITH_LIBEI_PING)
/* Another client, or this one before its line died, let go a moment ago: GNOME is not slow, its
 * answer is on the way. */
static void test_connect_answer_comes(BOOL key)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	answerAfter = 20;
	if (key)
	{
		ctrl(TRUE);
		ctrl(FALSE);
	}
	else
	{
		button(TRUE);
		button(FALSE);
	}
	check("the connection stays", connects(0));
	check("the client waited for the answer only", (took >= 10) && (took < 150));
	check("nothing is held", nothing_held());
	check("a click arrives", click_arrives());
	Sleep(50);
	stop();
}
#endif

/* GNOME hangs: the release may still lie before it, however long ago it was sent */
static void test_connect_unconfirmed(BOOL key)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
	confirms = FALSE;
	if (key)
	{
		ctrl(TRUE);
		ctrl(FALSE);
	}
	else
	{
		button(TRUE);
		button(FALSE);
	}
	Sleep(MUTTER_RELEASE_CONFIRM_MS + 100);
	check("a press would not wait for the release any more", nothing_held());
	check("one new connection", connects(1));
#if defined(WITH_LIBEI_PING)
	check("the client waited for the answer, not for ever", (took >= 190) && (took < 1000));
#endif
	confirms = TRUE;
	check("nothing is held", nothing_held());
	check("a click arrives on the new pointer", click_arrives());
	Sleep(50);
	check("the next client: the connection stays",
#if defined(WITH_LIBEI_PING)
	      connects(0)
#else
	      connects(1)
#endif
	);
	stop();
}

/* Another client got the focus a moment ago: it sends the release of a key that was never down, as
 * mstsc does. GNOME has not confirmed it yet, but nothing can stay held. */
static void test_connect_after_focus(void)
{
	if (!start())
	{
		check("start", FALSE);
		return;
	}
#if defined(WITH_LIBEI_PING)
	const int stays = 0;
#else
	const int stays = 1; /* this libei confirms no release: always a new one */
#endif
	confirms = FALSE;
	if (!mutter_shadow_input_keyboard_event(&mutter->common, client, KBD_FLAGS_RELEASE, 0x0F))
		failures++;
	button(FALSE);
	check("both releases go to GNOME, as ever", (sentCount == 2) &&
	                                                was_sent(0, nullptr, KEY_TAB, FALSE) &&
	                                                was_sent(1, nullptr, BTN_LEFT, FALSE));
	check("the connection stays", connects(stays));
	check("the next client does not wait", took < 150);
	confirms = TRUE;
	check("a click arrives", click_arrives());
	Sleep(50);
	stop();
}

int TestShadowMutterConnect(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	busFd = eventfd(0, EFD_CLOEXEC);
	if ((busFd < 0) || !InitializeCriticalSectionAndSpinCount(&gnomeLock, 4000))
		return -1;

	(void)printf("a client connects, nothing is held\n");
	test_connect_nothing_held();
	(void)printf("a client connects, another one just got the focus\n");
	test_connect_after_focus();
	(void)printf("a client connects, a button is held\n");
	test_connect_button_held();
	(void)printf("a client connects, a key is held\n");
	test_connect_key_held();
#if defined(WITH_LIBEI_PING)
	(void)printf("a client connects, GNOME is about to confirm a button's release\n");
	test_connect_answer_comes(FALSE);
	(void)printf("a client connects, GNOME is about to confirm a key's release\n");
	test_connect_answer_comes(TRUE);
#endif
	(void)printf("a client connects, GNOME has not confirmed a button's release\n");
	test_connect_unconfirmed(FALSE);
	(void)printf("a client connects, GNOME has not confirmed a key's release\n");
	test_connect_unconfirmed(TRUE);

	DeleteCriticalSection(&gnomeLock);
	close(busFd);
	return (failures == 0) ? 0 : -1;
}
