/* The server ends, and the reason takes a while to find. The desktop closed the sharing: the
 * clients' sessions end at once, nothing they type arrives any more, not even from one that asks
 * for control again, and they are told the reason, over TCP and over QUIC. The server is stopped:
 * the reason is asked for first, as ever, while the sessions still run. */
#include <freerdp/config.h>

#include <stdio.h>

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

#include <freerdp/error.h>
#include <freerdp/freerdp.h>
#include <freerdp/channels/encomsp.h>
#include <freerdp/server/encomsp.h>
#include <freerdp/server/server-common.h>
#include <freerdp/server/shadow.h>

/* a client ends this soon after its server began to, at the latest (1.5 s, and time to run) */
#define TEST_END_MS 5000

typedef struct
{
	const char* name;
	BOOL quic;
	UINT16 port;
	BOOL connected;
	BOOL ended;       /* by itself, not by the time running out */
	UINT32 errorInfo; /* what the server said */
	volatile LONG* up;
	volatile LONG* stopAt; /* the server ends since then: not before */
	UINT64 endedAt;
} TEST_CLIENT;

static UINT32 s_reason = ERRINFO_SUCCESS;
static volatile LONG s_asked = 0;
static volatile LONG s_keys = 0;      /* that reached the desktop since the server began to end */
static volatile LONG s_early = 0;     /* before the reason was asked for */
static volatile LONG s_searching = 0; /* the reason is looked for */
static volatile LONG s_ending = 0;

/* one client's thread is busy with a key while the server begins to end */
enum
{
	HOLD_NONE,
	HOLD_NEXT, /* the next key's */
	HOLD_NOW,
	HOLD_ASKED /* it asked for control, and typed again */
};
static volatile LONG s_hold = HOLD_NONE;
static rdpShadowClient* s_held = nullptr;
static LONG s_again = 0; /* the keys it typed then that reached the desktop */

/* the subsystem looks this long for the reason; keys of the first moment don't count */
#define TEST_SEARCH_MS 2000
#define TEST_AT_ONCE_MS 300

WINPR_ATTR_NODISCARD
static UINT32 test_end_reason(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem)
{
	(void)InterlockedIncrement(&s_asked);
	Sleep(TEST_AT_ONCE_MS);
	(void)InterlockedExchange(&s_searching, 1);
	Sleep(TEST_SEARCH_MS - TEST_AT_ONCE_MS);
	(void)InterlockedExchange(&s_searching, 0);
	return s_reason;
}

/* waits for value, 5 s at most */
WINPR_ATTR_NODISCARD
static BOOL test_wait(volatile LONG* what, LONG value)
{
	for (UINT32 x = 0; x < 500; x++)
	{
		if (InterlockedCompareExchange(what, 0, 0) >= value)
			return TRUE;
		Sleep(10);
	}
	return FALSE;
}

/* On the client's thread, in a key of its: it waits until the reason is looked for, asks for
 * control over its channel, and types. */
static void test_ask_for_control(rdpShadowClient* client)
{
	const BOOL searching = test_wait(&s_asked, 1);
	EncomspServerContext* encomsp = client->encomsp;
	if (!searching || !encomsp || !encomsp->ChangeParticipantControlLevel)
	{
		(void)printf("FAILED: %s\n", searching ? "no control channel" : "no reason asked for");
		return;
	}
	ENCOMSP_CHANGE_PARTICIPANT_CONTROL_LEVEL_PDU pdu = WINPR_C_ARRAY_INIT;
	pdu.Flags = ENCOMSP_REQUEST_VIEW | ENCOMSP_REQUEST_INTERACT;
	if (encomsp->ChangeParticipantControlLevel(encomsp, &pdu) != CHANNEL_RC_OK)
		return;
	rdpInput* input = client->context.input;
	s_held = client;
	(void)InterlockedExchange(&s_hold, HOLD_ASKED);
	(void)input->KeyboardEvent(input, 0, 0x1E);
	(void)input->KeyboardEvent(input, KBD_FLAGS_RELEASE, 0x1E);
	s_held = nullptr;
}

WINPR_ATTR_NODISCARD
static BOOL test_keyboard(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                          WINPR_ATTR_UNUSED UINT16 flags, WINPR_ATTR_UNUSED UINT8 code)
{
	if (InterlockedCompareExchange(&s_hold, HOLD_NOW, HOLD_NEXT) == HOLD_NEXT)
		test_ask_for_control(client);
	else if (client == s_held)
	{
		s_again++;
		return TRUE;
	}

	if (InterlockedCompareExchange(&s_ending, 0, 0) == 0)
		(void)InterlockedIncrement(&s_early);
	else if (InterlockedCompareExchange(&s_searching, 0, 0) != 0)
		(void)InterlockedIncrement(&s_keys);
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
	subsystem->EndReason = test_end_reason;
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

/* the channel a client asks for control on: here, for connecting starts with no channels */
WINPR_ATTR_NODISCARD
static BOOL test_load_channels(freerdp* instance)
{
	rdpSettings* settings = instance->context->settings;
	CHANNEL_DEF* channel =
	    freerdp_settings_get_pointer_array_writable(settings, FreeRDP_ChannelDefArray, 0);
	if (!channel)
		return FALSE;
	(void)strncpy(channel->name, ENCOMSP_SVC_CHANNEL_NAME, CHANNEL_NAME_LEN);
	channel->options = CHANNEL_OPTION_INITIALIZED;
	return freerdp_settings_set_uint32(settings, FreeRDP_ChannelCount, 1);
}

/* connects, says so, and types until the server ends the connection */
WINPR_ATTR_NODISCARD
static DWORD WINAPI client_thread(LPVOID arg)
{
	TEST_CLIENT* test = (TEST_CLIENT*)arg;
	freerdp* instance = freerdp_new();
	if (!instance)
		return 0;
	instance->ContextSize = sizeof(rdpContext);
	instance->LoadChannels = test_load_channels;
	if (!freerdp_context_new(instance))
	{
		freerdp_free(instance);
		return 0;
	}

	rdpContext* context = instance->context;
	rdpSettings* settings = context->settings;
	if (freerdp_settings_set_string(settings, FreeRDP_ServerHostname, "127.0.0.1") &&
	    freerdp_settings_set_uint32(settings, FreeRDP_ServerPort, test->port) &&
	    freerdp_settings_set_bool(settings, FreeRDP_QuicTransport, test->quic) &&
	    freerdp_settings_set_uint32(settings, FreeRDP_QuicPort, test->port) &&
	    freerdp_settings_set_uint32(settings, FreeRDP_TransportMode,
	                                test->quic ? FREERDP_TRANSPORT_MODE_QUIC
	                                           : FREERDP_TRANSPORT_MODE_TCP) &&
	    test_set_user(settings) &&
	    freerdp_settings_set_string(settings, FreeRDP_Password, "password") &&
	    freerdp_settings_set_bool(settings, FreeRDP_IgnoreCertificate, TRUE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_DeactivateClientDecoding, TRUE))
		test->connected = freerdp_connect(instance);
	(void)InterlockedIncrement(test->up);

	UINT64 last = 0;
	while (test->connected && !test->ended)
	{
		HANDLE events[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
		const DWORD count = freerdp_get_event_handles(context, events, ARRAYSIZE(events));
		if (count > 0)
			(void)WaitForMultipleObjects(count, events, FALSE, 20);
		(void)freerdp_input_send_keyboard_event(context->input, KBD_FLAGS_DOWN, 0x1E);
		(void)freerdp_input_send_keyboard_event(context->input, KBD_FLAGS_RELEASE, 0x1E);
		test->ended =
		    !freerdp_check_event_handles(context) || freerdp_shall_disconnect_context(context);
		if ((last == 0) && (InterlockedCompareExchange(test->stopAt, 0, 0) != 0))
			last = GetTickCount64() + TEST_END_MS;
		if ((last != 0) && (GetTickCount64() > last))
			break;
	}
	test->endedAt = GetTickCount64();
	test->errorInfo = freerdp_error_info(instance);
	(void)freerdp_disconnect(instance);
	freerdp_context_free(instance);
	freerdp_free(instance);
	return 0;
}

WINPR_ATTR_NODISCARD
static BOOL test_end(const char* config, const char* name, UINT32 reason, BOOL closed)
{
	BOOL rc = FALSE;
	const UINT16 port = free_port();
	volatile LONG up = 0;
	volatile LONG stopAt = 0;
	TEST_CLIENT clients[] = {
		{ "TCP", FALSE, port, FALSE, FALSE, 0, &up, &stopAt },
		{ "a second one", FALSE, port, FALSE, FALSE, 0, &up, &stopAt },
#if defined(WITH_QUIC)
		{ "QUIC", TRUE, port, FALSE, FALSE, 0, &up, &stopAt },
#endif
	};
	HANDLE threads[ARRAYSIZE(clients)] = WINPR_C_ARRAY_INIT;

	s_reason = reason;
	(void)InterlockedExchange(&s_asked, 0);
	(void)InterlockedExchange(&s_early, 0);
	(void)InterlockedExchange(&s_keys, 0);
	(void)InterlockedExchange(&s_ending, 0);
	(void)InterlockedExchange(&s_hold, HOLD_NONE);
	s_again = 0;
	rdpShadowServer* server = shadow_server_new();
	if (!server || (port == 0))
		goto fail;
	server->port = port;
	server->authentication = FALSE;
	server->ConfigPath = _strdup(config);
	server->ipcSocket = _strdup("bind-address,127.0.0.1");
	if (!server->ConfigPath || !server->ipcSocket ||
	    !freerdp_settings_set_bool(server->settings, FreeRDP_NlaSecurity, FALSE) ||
	    !freerdp_settings_set_bool(server->settings, FreeRDP_ExtSecurity, FALSE))
		goto fail;
#if defined(WITH_QUIC)
	if (!freerdp_settings_set_bool(server->settings, FreeRDP_QuicTransport, TRUE))
		goto fail;
#endif
	if (shadow_server_init(server) < 0)
		goto fail;
	if (shadow_server_start(server) < 0)
		goto uninit;

	rc = TRUE;
	for (size_t x = 0; x < ARRAYSIZE(clients); x++)
	{
		threads[x] = CreateThread(nullptr, 0, client_thread, &clients[x], 0, nullptr);
		if (!threads[x])
		{
			(void)InterlockedIncrement(&up);
			rc = FALSE;
		}
	}
	while (InterlockedCompareExchange(&up, 0, 0) < (LONG)ARRAYSIZE(clients))
		Sleep(10);
	Sleep(300); /* the sessions run */
	(void)InterlockedExchange(&s_hold, HOLD_NEXT);
	rc = test_wait(&s_hold, HOLD_NOW) && rc;

	const UINT64 start = GetTickCount64();
	(void)InterlockedExchange(&stopAt, 1);
	(void)InterlockedExchange(&s_ending, 1);
	if (closed)
		shadow_server_sharing_closed(server); /* as a subsystem does whose desktop closed it */
	else
		(void)SetEvent(server->StopEvent); /* as whoever stops the server */
	(void)WaitForSingleObject(server->thread, INFINITE);
	const UINT64 took = GetTickCount64() - start;

	for (size_t x = 0; x < ARRAYSIZE(clients); x++)
	{
		if (threads[x])
		{
			(void)WaitForSingleObject(threads[x], INFINITE);
			(void)CloseHandle(threads[x]);
		}
		const BOOL ok = clients[x].connected && clients[x].ended &&
		                (clients[x].errorInfo == reason) &&
		                (clients[x].endedAt >= start + TEST_SEARCH_MS - 50) &&
		                (clients[x].endedAt <= start + TEST_SEARCH_MS + 1500);
		(void)printf("%s: %s, %s: connected %d, ended %d after %" PRIu64 " ms, told 0x%08" PRIX32
		             "\n",
		             ok ? "ok" : "FAILED", name, clients[x].name, clients[x].connected,
		             clients[x].ended, clients[x].endedAt - start, clients[x].errorInfo);
		rc = rc && ok;
	}
	(void)printf("%s: %s: the server took %" PRIu64 " ms, asked for the reason %ld time(s)\n",
	             (s_asked == 1) ? "ok" : "FAILED", name, took, (long)s_asked);
	rc = rc && (s_asked == 1);
	/* a server that is stopped asks first, and its clients go on typing meanwhile */
	const BOOL quiet = (s_early > 0) && ((s_keys == 0) == closed);
	(void)printf("%s: %s: %" PRId32 " keys before, %" PRId32 " while the reason is looked for\n",
	             quiet ? "ok" : "FAILED", name, (INT32)s_early, (INT32)s_keys);
	rc = rc && quiet;
	const BOOL asked = InterlockedCompareExchange(&s_hold, 0, 0) == HOLD_ASKED;
	const BOOL refused = asked && ((s_again == 0) == closed);
	(void)printf("%s: %s: a client asks for control then%s, %" PRId32 " of its keys arrive\n",
	             refused ? "ok" : "FAILED", name, asked ? "" : " (it did not)", (INT32)s_again);
	rc = rc && refused;

uninit:
	(void)shadow_server_stop(server);
	(void)shadow_server_uninit(server);
fail:
	shadow_server_free(server);
	return rc;
}

int TestShadowEndPending(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;

	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "TestShadowEndPending-%" PRIu32, GetCurrentProcessId());
	char* config = GetKnownSubPath(KNOWN_PATH_TEMP, name);
	int rc = -1;
	if (config)
	{
		shadow_subsystem_set_entry(test_entry);
		const BOOL told = test_end(config, "closed, with a reason",
		                           ERRINFO_RPC_INITIATED_DISCONNECT_BY_USER, TRUE);
		const BOOL silent = test_end(config, "closed, no reason", ERRINFO_SUCCESS, TRUE);
		const BOOL stopped = test_end(config, "stopped", ERRINFO_SUCCESS, FALSE);
		rc = (told && silent && stopped) ? 0 : -1;
		(void)winpr_RemoveDirectory_RecursiveA(config);
	}
	free(config);
	WSACleanup();
	return rc;
}
