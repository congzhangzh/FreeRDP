/* A key held down while the client's line hangs: it goes up on the desktop before the desktop would
 * repeat it, a short press stays one press, and a key that is still held comes back with the app's
 * own repeats. Over QUIC through a relay that drops every datagram for a while; on a line that
 * works nothing of this is seen, over QUIC and over TCP. A TCP line can't hang here: whatever
 * stands between the two confirms what it takes. */
#include <freerdp/config.h>

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/file.h>
#include <winpr/interlocked.h>
#include <winpr/path.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#if !defined(_WIN32)
#include <pwd.h>
#include <unistd.h>
#endif

#include <freerdp/freerdp.h>
#include <freerdp/server/server-common.h>
#include <freerdp/server/shadow.h>

#define KEY_W 0x11
#define KEY_SHIFT 0x2A

#define REPEAT_AFTER_MS 300
#define REPEAT_EVERY_MS 30
/* after the line hung: 300 ms of silence, 50 ms between two questions and 50 ms between two looks,
 * and time to run. The desktop begins to repeat 500 ms after the press. */
#define LET_GO_MS 440

/* what the person and the line do, in ms since the key went down; 0 for the line: it never hangs */
typedef struct
{
	const char* name;
	BOOL quic;
	BOOL repeats;
	UINT64 cutAt;
	UINT64 backAt;
	UINT64 releaseAt;
	UINT64 endAt;
	/* what the desktop must see */
	BOOL letGo;     /* the key goes up in time after the line hangs */
	BOOL comesBack; /* and down again once the line is back */
} TEST_ROW;

typedef struct
{
	SOCKET front; /* the client's datagrams come here */
	UINT16 frontPort;
	SOCKET back; /* and go on from here */
	volatile LONG cut;
	volatile LONG stop;
} TEST_RELAY;

typedef struct
{
	const TEST_ROW* row;
	UINT16 port;
	TEST_RELAY relay;
	BOOL connected;
	BOOL stayed; /* the connection was there until the end */
	UINT64 pressedAt;
} TEST_CLIENT;

/* what the desktop got; written on the client's threads one after the other, read when they ended
 */
typedef struct
{
	UINT64 at;
	BOOL down;
	UINT8 code;
} TEST_KEY;
static CRITICAL_SECTION s_lock;
static TEST_KEY s_keys[1024];
static size_t s_keyCount = 0;

WINPR_ATTR_NODISCARD
static BOOL test_keyboard(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                          WINPR_ATTR_UNUSED rdpShadowClient* client, UINT16 flags, UINT8 code)
{
	EnterCriticalSection(&s_lock);
	if (s_keyCount < ARRAYSIZE(s_keys))
	{
		s_keys[s_keyCount].at = GetTickCount64();
		s_keys[s_keyCount].down = (flags & KBD_FLAGS_RELEASE) == 0;
		s_keys[s_keyCount++].code = code;
	}
	LeaveCriticalSection(&s_lock);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL test_client_connect(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                                WINPR_ATTR_UNUSED rdpShadowClient* client)
{
	return TRUE;
}

WINPR_ATTR_NODISCARD
static UINT32 test_enum_monitors(MONITOR_DEF* monitors, UINT32 maxMonitors)
{
	if (maxMonitors < 1)
		return 0;
	const MONITOR_DEF monitor = { 0, 0, 640, 480, 1 };
	monitors[0] = monitor;
	return 1;
}

WINPR_ATTR_NODISCARD
static rdpShadowSubsystem* test_new(void)
{
	rdpShadowSubsystem* subsystem = calloc(1, sizeof(rdpShadowSubsystem));
	if (!subsystem)
		return nullptr;
	subsystem->ClientConnect = test_client_connect;
	subsystem->KeyboardEvent = test_keyboard;
	return subsystem;
}

static void test_free(rdpShadowSubsystem* subsystem)
{
	free(subsystem);
}

WINPR_ATTR_NODISCARD
static int test_init(rdpShadowSubsystem* subsystem)
{
	subsystem->numMonitors =
	    test_enum_monitors(subsystem->monitors, ARRAYSIZE(subsystem->monitors));
	subsystem->virtualScreen = subsystem->monitors[0];
	subsystem->nRdpsndFormats = server_rdpsnd_get_formats(&subsystem->rdpsndFormats);
	return ((subsystem->numMonitors == 1) && (subsystem->nRdpsndFormats > 0)) ? 1 : -1;
}

WINPR_ATTR_NODISCARD
static int test_uninit(rdpShadowSubsystem* subsystem)
{
	audio_formats_free(subsystem->rdpsndFormats, subsystem->nRdpsndFormats);
	subsystem->rdpsndFormats = nullptr;
	subsystem->nRdpsndFormats = 0;
	return 1;
}

WINPR_ATTR_NODISCARD
static int test_start(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem)
{
	return 1;
}

WINPR_ATTR_NODISCARD
static int test_stop(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem)
{
	return 1;
}

WINPR_ATTR_NODISCARD
static int test_entry(RDP_SHADOW_ENTRY_POINTS* ep)
{
	ep->New = test_new;
	ep->Free = test_free;
	ep->Init = test_init;
	ep->Uninit = test_uninit;
	ep->Start = test_start;
	ep->Stop = test_stop;
	ep->EnumMonitors = test_enum_monitors;
	return 1;
}

/* a port of 127.0.0.1 nobody uses now */
WINPR_ATTR_NODISCARD
static UINT16 free_port(void)
{
	struct sockaddr_in addr = WINPR_C_ARRAY_INIT;
	int len = sizeof(addr);
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	SOCKET s = _socket(AF_INET, SOCK_STREAM, 0);
	if (s == INVALID_SOCKET)
		return 0;
	UINT16 port = 0;
	if ((_bind(s, (struct sockaddr*)&addr, sizeof(addr)) == 0) &&
	    (_getsockname(s, (struct sockaddr*)&addr, &len) == 0))
		port = ntohs(addr.sin_port);
	closesocket(s);
	return port;
}

/* the server's own user: QUIC is for nobody else (rdp_server_quic_cookie_is_owner) */
WINPR_ATTR_NODISCARD
static BOOL test_set_user(rdpSettings* settings)
{
	const char* name = "tester";
#if !defined(_WIN32)
	struct passwd pwd = WINPR_C_ARRAY_INIT;
	struct passwd* owner = nullptr;
	char buf[1024] = WINPR_C_ARRAY_INIT;
	if ((getpwuid_r(geteuid(), &pwd, buf, sizeof(buf), &owner) == 0) && owner && owner->pw_name)
		name = owner->pw_name;
#endif
	return freerdp_settings_set_string(settings, FreeRDP_Username, name);
}

/* a UDP socket of 127.0.0.1 */
WINPR_ATTR_NODISCARD
static SOCKET udp_socket(UINT16* port, UINT16 to)
{
	struct sockaddr_in addr = WINPR_C_ARRAY_INIT;
	int len = sizeof(addr);
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	SOCKET s = _socket(AF_INET, SOCK_DGRAM, 0);
	if (s == INVALID_SOCKET)
		return s;
	BOOL ok = (_bind(s, (struct sockaddr*)&addr, sizeof(addr)) == 0) &&
	          (_getsockname(s, (struct sockaddr*)&addr, &len) == 0);
	if (port)
		*port = ntohs(addr.sin_port);
	if (ok && (to != 0))
	{
		addr.sin_port = htons(to);
		ok = _connect(s, (struct sockaddr*)&addr, sizeof(addr)) == 0;
	}
	if (!ok)
	{
		closesocket(s);
		return INVALID_SOCKET;
	}
	return s;
}

WINPR_ATTR_NODISCARD
static DWORD WINAPI relay_thread(LPVOID arg)
{
	TEST_RELAY* relay = (TEST_RELAY*)arg;
	struct sockaddr_in client = WINPR_C_ARRAY_INIT;

	while (InterlockedCompareExchange(&relay->stop, 0, 0) == 0)
	{
		BYTE data[2048] = WINPR_C_ARRAY_INIT;
		fd_set rset;
		struct timeval tv = { 0, 5000 };
		FD_ZERO(&rset);
		FD_SET(relay->front, &rset);
		FD_SET(relay->back, &rset);
		const SOCKET most = (relay->front > relay->back) ? relay->front : relay->back;
		if (select((int)most + 1, &rset, nullptr, nullptr, &tv) <= 0)
			continue;
		const BOOL cut = InterlockedCompareExchange(&relay->cut, 0, 0) != 0;
		if (FD_ISSET(relay->front, &rset))
		{
			struct sockaddr_in from = WINPR_C_ARRAY_INIT;
			int fromLen = sizeof(from);
			const int len = _recvfrom(relay->front, (char*)data, sizeof(data), 0,
			                          (struct sockaddr*)&from, &fromLen);
			if (len > 0)
				client = from;
			if ((len > 0) && !cut)
				(void)_send(relay->back, (const char*)data, len, 0);
		}
		if (FD_ISSET(relay->back, &rset))
		{
			const int len = _recv(relay->back, (char*)data, sizeof(data), 0);
			if ((len > 0) && (client.sin_port != 0) && !cut)
				(void)_sendto(relay->front, (const char*)data, len, 0, (struct sockaddr*)&client,
				              sizeof(client));
		}
	}
	return 0;
}

/* connects, presses Shift and W, and does what the row says */
WINPR_ATTR_NODISCARD
static DWORD WINAPI client_thread(LPVOID arg)
{
	TEST_CLIENT* test = (TEST_CLIENT*)arg;
	const TEST_ROW* row = test->row;
	freerdp* instance = freerdp_new();
	if (!instance)
		return 0;
	instance->ContextSize = sizeof(rdpContext);
	if (!freerdp_context_new(instance))
	{
		freerdp_free(instance);
		return 0;
	}

	rdpContext* context = instance->context;
	rdpSettings* settings = context->settings;
	if (freerdp_settings_set_string(settings, FreeRDP_ServerHostname, "127.0.0.1") &&
	    freerdp_settings_set_uint32(settings, FreeRDP_ServerPort, test->port) &&
	    freerdp_settings_set_bool(settings, FreeRDP_QuicTransport, row->quic) &&
	    freerdp_settings_set_uint32(settings, FreeRDP_QuicPort, test->relay.frontPort) &&
	    freerdp_settings_set_uint32(settings, FreeRDP_TransportMode,
	                                row->quic ? FREERDP_TRANSPORT_MODE_QUIC
	                                          : FREERDP_TRANSPORT_MODE_TCP) &&
	    test_set_user(settings) &&
	    freerdp_settings_set_string(settings, FreeRDP_Password, "password") &&
	    freerdp_settings_set_bool(settings, FreeRDP_IgnoreCertificate, TRUE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_NetworkAutoDetect, TRUE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_DeactivateClientDecoding, TRUE))
		test->connected = freerdp_connect(instance);

	const UINT64 up = GetTickCount64();
	UINT64 next = 0; /* the next repeat */
	BOOL released = FALSE;
	BOOL there = test->connected;
	while (there)
	{
		HANDLE events[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
		const DWORD count = freerdp_get_event_handles(context, events, ARRAYSIZE(events));
		if (count > 0)
			(void)WaitForMultipleObjects(count, events, FALSE, 5);
		there = freerdp_check_event_handles(context) && !freerdp_shall_disconnect_context(context);

		const UINT64 now = GetTickCount64();
		if (test->pressedAt == 0)
		{
			if (now - up < 500) /* the session runs */
				continue;
			test->pressedAt = now;
			next = now + REPEAT_AFTER_MS;
			(void)freerdp_input_send_keyboard_event(context->input, KBD_FLAGS_DOWN, KEY_SHIFT);
			(void)freerdp_input_send_keyboard_event(context->input, KBD_FLAGS_DOWN, KEY_W);
			continue;
		}
		const UINT64 at = now - test->pressedAt;
		(void)InterlockedExchange(&test->relay.cut,
		                          ((at >= row->cutAt) && (at < row->backAt)) ? 1 : 0);
		if (!released && (at >= row->releaseAt))
		{
			released = TRUE;
			(void)freerdp_input_send_keyboard_event(context->input, KBD_FLAGS_RELEASE, KEY_W);
		}
		else if (!released && row->repeats && (now >= next))
		{
			next = now + REPEAT_EVERY_MS;
			(void)freerdp_input_send_keyboard_event(context->input, KBD_FLAGS_DOWN, KEY_W);
		}
		if (at >= row->endAt)
			break;
	}
	test->stayed = there;
	/* now, before the server releases what the client leaves down */
	EnterCriticalSection(&s_lock);
	const size_t seen = s_keyCount;
	LeaveCriticalSection(&s_lock);
	(void)freerdp_disconnect(instance);
	freerdp_context_free(instance);
	freerdp_free(instance);
	return (DWORD)seen;
}

/* what the desktop saw, against the row */
WINPR_ATTR_NODISCARD
static BOOL test_judge(const TEST_CLIENT* client, size_t seen)
{
	const TEST_ROW* row = client->row;
	const UINT64 t0 = client->pressedAt;
	size_t releases = 0;
	size_t shiftReleases = 0;
	UINT64 firstRelease = 0;
	UINT64 lastRelease = 0;
	UINT64 pressAfter = 0; /* the first press after the first release */
	BOOL down = FALSE;
	for (size_t x = 0; x < seen; x++)
	{
		const TEST_KEY* key = &s_keys[x];
		const UINT64 at = (key->at > t0) ? key->at - t0 : 0;
		if (key->code == KEY_SHIFT)
		{
			shiftReleases += key->down ? 0 : 1;
			continue;
		}
		down = key->down;
		if (!key->down)
		{
			releases++;
			lastRelease = at;
			if (releases == 1)
				firstRelease = at;
		}
		else if ((releases > 0) && (pressAfter == 0))
			pressAfter = at;
	}

	const BOOL inTime = !row->letGo || (firstRelease < row->cutAt + LET_GO_MS);
	const BOOL notEarly = !row->letGo || (firstRelease >= row->cutAt);
	const BOOL back = row->comesBack ? ((pressAfter >= row->backAt) && (releases == 2) &&
	                                    (lastRelease >= row->releaseAt))
	                                 : ((pressAfter == 0) && (releases == 1));
	const BOOL untouched = row->letGo || (firstRelease >= row->releaseAt);
	const BOOL ok = client->connected && client->stayed && inTime && notEarly && back &&
	                untouched && !down && (shiftReleases == 0);
	(void)printf("%s: %s: connected %d, stayed %d; W up after %" PRIu64
	             " ms, down again after %" PRIu64 " ms (0: never), up %" PRIuz
	             " time(s), the last after %" PRIu64 " ms; Shift up %" PRIuz
	             " time(s); the line hung from %" PRIu64 " to %" PRIu64 " ms\n",
	             ok ? "ok" : "FAILED", row->name, client->connected, client->stayed, firstRelease,
	             pressAfter, releases, lastRelease, shiftReleases, row->cutAt, row->backAt);
	return ok;
}

WINPR_ATTR_NODISCARD
static BOOL test_row(const char* config, const TEST_ROW* row)
{
	BOOL rc = FALSE;
	const UINT16 port = free_port();
	TEST_CLIENT client = WINPR_C_ARRAY_INIT;
	HANDLE relay = nullptr;
	HANDLE thread = nullptr;
	client.row = row;
	client.port = port;
	client.relay.front = client.relay.back = INVALID_SOCKET;
	s_keyCount = 0;

	rdpShadowServer* server = shadow_server_new();
	if (!server || (port == 0))
		goto fail;
	server->port = port;
	server->authentication = FALSE;
	server->ConfigPath = _strdup(config);
	server->ipcSocket = _strdup("bind-address,127.0.0.1");
	if (!server->ConfigPath || !server->ipcSocket ||
	    !freerdp_settings_set_bool(server->settings, FreeRDP_NlaSecurity, FALSE) ||
	    !freerdp_settings_set_bool(server->settings, FreeRDP_ExtSecurity, FALSE) ||
	    !freerdp_settings_set_bool(server->settings, FreeRDP_QuicTransport, TRUE))
		goto fail;
	if (shadow_server_init(server) < 0)
		goto fail;
	if (shadow_server_start(server) < 0)
		goto uninit;

	client.relay.front = udp_socket(&client.relay.frontPort, 0);
	client.relay.back = udp_socket(nullptr, port);
	if ((client.relay.front != INVALID_SOCKET) && (client.relay.back != INVALID_SOCKET))
		relay = CreateThread(nullptr, 0, relay_thread, &client.relay, 0, nullptr);
	if (relay)
		thread = CreateThread(nullptr, 0, client_thread, &client, 0, nullptr);
	if (thread)
	{
		DWORD seen = 0;
		(void)WaitForSingleObject(thread, INFINITE);
		rc = GetExitCodeThread(thread, &seen);
		(void)CloseHandle(thread);
		EnterCriticalSection(&s_lock);
		rc = test_judge(&client, seen) && rc;
		LeaveCriticalSection(&s_lock);
	}
	(void)InterlockedExchange(&client.relay.stop, 1);
	if (relay)
	{
		(void)WaitForSingleObject(relay, INFINITE);
		(void)CloseHandle(relay);
	}
	if (client.relay.front != INVALID_SOCKET)
		closesocket(client.relay.front);
	if (client.relay.back != INVALID_SOCKET)
		closesocket(client.relay.back);

	(void)SetEvent(server->StopEvent);
	(void)WaitForSingleObject(server->thread, INFINITE);
uninit:
	(void)shadow_server_stop(server);
	(void)shadow_server_uninit(server);
fail:
	shadow_server_free(server);
	return rc;
}

int TestShadowHeldLine(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	static const TEST_ROW rows[] = {
		/* name, QUIC, repeats, cut, back, released, end, let go, comes back */
		{ "a short press, the line hangs for 2 s", TRUE, FALSE, 60, 2060, 110, 3500, TRUE, FALSE },
		{ "held over a hang", TRUE, TRUE, 1000, 2200, 4200, 4700, TRUE, TRUE },
		{ "let go while the line hangs", TRUE, TRUE, 1000, 2200, 1500, 4000, TRUE, FALSE },
		{ "held on a good line, QUIC", TRUE, TRUE, 0, 0, 5000, 5500, FALSE, FALSE },
		{ "held on a good line, TCP", FALSE, TRUE, 0, 0, 5000, 5500, FALSE, FALSE },
	};
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;
	if (!InitializeCriticalSectionAndSpinCount(&s_lock, 4000))
	{
		WSACleanup();
		return -1;
	}

	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "TestShadowHeldLine-%" PRIu32, GetCurrentProcessId());
	char* config = GetKnownSubPath(KNOWN_PATH_TEMP, name);
	int rc = config ? 0 : -1;
	if (config)
	{
		shadow_subsystem_set_entry(test_entry);
		for (size_t x = 0; x < ARRAYSIZE(rows); x++)
		{
			if (!test_row(config, &rows[x]))
				rc = -1;
		}
		(void)winpr_RemoveDirectory_RecursiveA(config);
	}
	free(config);
	DeleteCriticalSection(&s_lock);
	WSACleanup();
	return rc;
}
