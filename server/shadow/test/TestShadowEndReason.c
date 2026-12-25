/* The server ends: with a reason (its desktop's user logged off) every client is told, over TCP and
 * over QUIC, before its connection goes; without one it only sees the connection end, as ever. The
 * order matters for QUIC: closing the listener ends its connections (shadow_server_thread). */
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
} TEST_CLIENT;

static UINT32 s_reason = ERRINFO_SUCCESS;
static volatile LONG s_asked = 0;

WINPR_ATTR_NODISCARD
static UINT32 test_end_reason(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem)
{
	(void)InterlockedIncrement(&s_asked);
	return s_reason;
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

/* connects, says so, and stays until the server ends the connection */
WINPR_ATTR_NODISCARD
static DWORD WINAPI client_thread(LPVOID arg)
{
	TEST_CLIENT* test = (TEST_CLIENT*)arg;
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
			(void)WaitForMultipleObjects(count, events, FALSE, 100);
		test->ended =
		    !freerdp_check_event_handles(context) || freerdp_shall_disconnect_context(context);
		if ((last == 0) && (InterlockedCompareExchange(test->stopAt, 0, 0) != 0))
			last = GetTickCount64() + TEST_END_MS;
		if ((last != 0) && (GetTickCount64() > last))
			break;
	}
	test->errorInfo = freerdp_error_info(instance);
	(void)freerdp_disconnect(instance);
	freerdp_context_free(instance);
	freerdp_free(instance);
	return 0;
}

WINPR_ATTR_NODISCARD
static BOOL test_end(const char* config, const char* name, UINT32 reason)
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

	const UINT64 start = GetTickCount64();
	(void)InterlockedExchange(&stopAt, 1);
	(void)SetEvent(server->StopEvent); /* as a subsystem does whose desktop left */
	(void)WaitForSingleObject(server->thread, INFINITE);
	const UINT64 took = GetTickCount64() - start;

	for (size_t x = 0; x < ARRAYSIZE(clients); x++)
	{
		if (threads[x])
		{
			(void)WaitForSingleObject(threads[x], INFINITE);
			(void)CloseHandle(threads[x]);
		}
		const BOOL ok =
		    clients[x].connected && clients[x].ended && (clients[x].errorInfo == reason);
		(void)printf("%s: %s, %s: connected %d, ended %d, told 0x%08" PRIX32 "\n",
		             ok ? "ok" : "FAILED", name, clients[x].name, clients[x].connected,
		             clients[x].ended, clients[x].errorInfo);
		rc = rc && ok;
	}
	(void)printf("%s: %s: the server took %" PRIu64 " ms, asked for the reason %ld time(s)\n",
	             (s_asked == 1) ? "ok" : "FAILED", name, took, (long)s_asked);
	rc = rc && (s_asked == 1);

uninit:
	(void)shadow_server_stop(server);
	(void)shadow_server_uninit(server);
fail:
	shadow_server_free(server);
	return rc;
}

int TestShadowEndReason(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;

	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "TestShadowEndReason-%" PRIu32, GetCurrentProcessId());
	char* config = GetKnownSubPath(KNOWN_PATH_TEMP, name);
	int rc = -1;
	if (config)
	{
		shadow_subsystem_set_entry(test_entry);
		const BOOL told = test_end(config, "the user logged off", ERRINFO_LOGOFF_BY_USER);
		const BOOL silent = test_end(config, "no reason", ERRINFO_SUCCESS);
		rc = (told && silent) ? 0 : -1;
		(void)winpr_RemoveDirectory_RecursiveA(config);
	}
	free(config);
	WSACleanup();
	return rc;
}
