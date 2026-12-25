/* The server ends because its desktop's user logged off: its local socket goes before anything
 * else. The session manager looks for a server there, and a login that comes this soon must not be
 * handed to the one that ends. */
#include <freerdp/config.h>

#include <stdio.h>

#include <winpr/crt.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <freerdp/error.h>
#include <freerdp/server/server-common.h>
#include <freerdp/server/shadow.h>

static char* s_path = nullptr;
static BOOL s_there = FALSE; /* the socket's file, as the subsystem stops */
static BOOL s_stopped = FALSE;

WINPR_ATTR_NODISCARD
static UINT32 test_end_reason(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem)
{
	return ERRINFO_LOGOFF_BY_USER;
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
	if (!s_stopped)
		s_there = winpr_PathFileExists(s_path);
	s_stopped = TRUE;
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

WINPR_ATTR_NODISCARD
static BOOL test_socket(const char* config)
{
	BOOL rc = FALSE;
	rdpShadowServer* server = shadow_server_new();
	if (!server)
		return FALSE;
	server->authentication = FALSE;
	server->ConfigPath = _strdup(config);
	server->ipcSocket = _strdup(s_path);
	if (!server->ConfigPath || !server->ipcSocket)
		goto fail;
	if (shadow_server_init(server) < 0)
		goto fail;
	if (shadow_server_start(server) < 0)
		goto uninit;

	const BOOL before = winpr_PathFileExists(s_path);
	(void)SetEvent(server->StopEvent); /* as a subsystem does whose desktop left */
	(void)WaitForSingleObject(server->thread, INFINITE);
	(void)printf("the socket: there while the server runs %d, as it stops (%d) %d\n", before,
	             s_stopped, s_there);
	rc = before && s_stopped && !s_there;

uninit:
	(void)shadow_server_stop(server);
	(void)shadow_server_uninit(server);
fail:
	shadow_server_free(server);
	return rc;
}

int TestShadowEndSocket(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;

	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "TestShadowEndSocket-%" PRIu32, GetCurrentProcessId());
	char* config = GetKnownSubPath(KNOWN_PATH_TEMP, name);
	int rc = -1;
	if (config && winpr_PathMakePath(config, nullptr))
	{
		s_path = GetCombinedPath(config, "socket");
		shadow_subsystem_set_entry(test_entry);
		rc = (s_path && test_socket(config)) ? 0 : -1;
		(void)winpr_RemoveDirectory_RecursiveA(config);
	}
	free(s_path);
	free(config);
	WSACleanup();
	return rc;
}
