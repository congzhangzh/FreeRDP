/* No channel before the password is accepted: a real server on 127.0.0.1 with a stand-in
 * subsystem, and a client that joins the sound, clipboard and dynamic channels. The subsystem's
 * own password check looks which channels the server made for that client so far: none. With the
 * right password they are all there when the subsystem is told of the client; with a wrong one a
 * second thread looks at the client until it is gone and must never see one. The invented account
 * exists nowhere but here. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/collections.h>
#include <winpr/crt.h>
#include <winpr/file.h>
#include <winpr/interlocked.h>
#include <winpr/path.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include <freerdp/freerdp.h>
#include <freerdp/channels/cliprdr.h>
#include <freerdp/channels/rdpsnd.h>
#include <freerdp/server/server-common.h>
#include <freerdp/server/shadow.h>

#define TEST_USER "tester"
#define TEST_PASSWORD "right-password"
#define TEST_DRDYNVC "drdynvc"

static volatile LONG s_asked = 0;     /* password checks */
static volatile LONG s_early = 0;     /* of them: a channel was there already */
static volatile LONG s_connected = 0; /* clients the subsystem was told of */
static volatile LONG s_complete = 0;  /* of them: with every channel */
static volatile LONG s_looked = 0;    /* looks at a client after its wrong password */
static volatile LONG s_seen = 0;      /* looks that saw a channel, before or after it */
static volatile LONG s_stop = 0;      /* ends the thread that looks */

WINPR_ATTR_NODISCARD
static unsigned made_channels(const rdpShadowClient* client, const char* when)
{
	const struct
	{
		const char* name;
		const void* context;
	} channels[] = { { "sound", client->rdpsnd },
		             { "clipboard", client->cliprdr },
		             { "graphics", client->rdpgfx },
		             { "display", client->disp } };
	unsigned made = 0;
	for (size_t x = 0; x < ARRAYSIZE(channels); x++)
	{
		if (!channels[x].context)
			continue;
		made++;
		if (when)
			printf("%s: %s is there\n", when, channels[x].name);
	}
	return made;
}

WINPR_ATTR_NODISCARD
static int test_authenticate(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                             rdpShadowClient* client, const char* user,
                             WINPR_ATTR_UNUSED const char* domain, const char* password)
{
	(void)InterlockedIncrement(&s_asked);
	if (made_channels(client, "at the password check") > 0)
		(void)InterlockedIncrement(&s_early);
	const BOOL right = user && password && (strcmp(user, TEST_USER) == 0) &&
	                   (strcmp(password, TEST_PASSWORD) == 0);
	return right ? 1 : -1;
}

/* the answer FALSE ends the connection here: the pictures are not this test's matter */
WINPR_ATTR_NODISCARD
static BOOL test_client_connect(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                                rdpShadowClient* client)
{
	if (made_channels(client, "after the login") == 4)
		(void)InterlockedIncrement(&s_complete);
	(void)InterlockedIncrement(&s_connected);
	return FALSE;
}

/* a subsystem with a clipboard: only then the server makes that channel */
WINPR_ATTR_NODISCARD
static BOOL test_clipboard_offer(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                                 WINPR_ATTR_UNUSED const char* const* mimeTypes,
                                 WINPR_ATTR_UNUSED size_t count)
{
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL test_clipboard_read(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                                WINPR_ATTR_UNUSED const char* mimeType)
{
	return FALSE;
}

WINPR_ATTR_NODISCARD
static BOOL test_clipboard_provide(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                                   WINPR_ATTR_UNUSED UINT32 request,
                                   WINPR_ATTR_UNUSED const BYTE* data,
                                   WINPR_ATTR_UNUSED size_t size)
{
	return TRUE;
}

/* a subsystem that can resize: only then the server makes the display channel */
WINPR_ATTR_NODISCARD
static BOOL test_client_resize(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                               WINPR_ATTR_UNUSED rdpShadowClient* client,
                               WINPR_ATTR_UNUSED UINT32 width, WINPR_ATTR_UNUSED UINT32 height)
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
	subsystem->Authenticate = test_authenticate;
	subsystem->ClientConnect = test_client_connect;
	subsystem->ClientResize = test_client_resize;
	subsystem->ClipboardOffer = test_clipboard_offer;
	subsystem->ClipboardRead = test_clipboard_read;
	subsystem->ClipboardProvide = test_clipboard_provide;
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

/* the channels a real client joins; no plugin behind them is needed to have them made. Here, not
 * in PreConnect: the list is emptied after it */
WINPR_ATTR_NODISCARD
static BOOL test_load_channels(freerdp* instance)
{
	const char* names[] = { RDPSND_CHANNEL_NAME, CLIPRDR_SVC_CHANNEL_NAME, TEST_DRDYNVC };
	rdpSettings* settings = instance->context->settings;
	for (size_t x = 0; x < ARRAYSIZE(names); x++)
	{
		CHANNEL_DEF def = WINPR_C_ARRAY_INIT;
		(void)_snprintf(def.name, sizeof(def.name), "%s", names[x]);
		def.options = CHANNEL_OPTION_INITIALIZED | CHANNEL_OPTION_ENCRYPT_RDP;
		if (!freerdp_settings_set_pointer_array(settings, FreeRDP_ChannelDefArray, x, &def))
			return FALSE;
	}
	return freerdp_settings_set_uint32(settings, FreeRDP_ChannelCount, ARRAYSIZE(names));
}

WINPR_ATTR_NODISCARD
static BOOL wait_for(volatile LONG* counter, LONG value)
{
	const UINT64 end = GetTickCount64() + 20000;
	while ((InterlockedCompareExchange(counter, 0, 0) < value) && (GetTickCount64() < end))
		Sleep(10);
	return InterlockedCompareExchange(counter, 0, 0) == value;
}

/* connects, and stays until the server has done what \b counter counts */
WINPR_ATTR_NODISCARD
static BOOL test_connect(UINT16 port, const char* password, volatile LONG* counter, LONG value)
{
	BOOL rc = FALSE;
	freerdp* instance = freerdp_new();
	if (!instance)
		return FALSE;
	instance->ContextSize = sizeof(rdpContext);
	instance->LoadChannels = test_load_channels;
	if (!freerdp_context_new(instance))
	{
		freerdp_free(instance);
		return FALSE;
	}

	rdpSettings* settings = instance->context->settings;
	if (freerdp_settings_set_string(settings, FreeRDP_ServerHostname, "127.0.0.1") &&
	    freerdp_settings_set_uint32(settings, FreeRDP_ServerPort, port) &&
	    freerdp_settings_set_string(settings, FreeRDP_Username, TEST_USER) &&
	    freerdp_settings_set_string(settings, FreeRDP_Password, password) &&
	    freerdp_settings_set_bool(settings, FreeRDP_AutoLogonEnabled, TRUE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_IgnoreCertificate, TRUE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_SupportDynamicChannels, TRUE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_SupportGraphicsPipeline, TRUE) &&
	    freerdp_settings_set_bool(settings, FreeRDP_DeactivateClientDecoding, TRUE))
	{
		/* the server ends both kinds of connection, so what the client makes of it is not asked */
		(void)freerdp_connect(instance);
		rc = wait_for(counter, value);
		Sleep(100); /* a server that makes channels late gets the time to */
		(void)freerdp_disconnect(instance);
	}

	freerdp_context_free(instance);
	freerdp_free(instance);
	return rc;
}

/* looks at every client the server has; the list's lock keeps a client from being freed */
WINPR_ATTR_NODISCARD
static DWORD WINAPI look_thread(LPVOID arg)
{
	wArrayList* clients = ((rdpShadowServer*)arg)->clients;
	while (InterlockedCompareExchange(&s_stop, 0, 0) == 0)
	{
		ArrayList_Lock(clients);
		for (size_t x = 0; x < ArrayList_Count(clients); x++)
		{
			const rdpShadowClient* client = ArrayList_GetItem(clients, x);
			const BOOL refused = InterlockedCompareExchange(&s_asked, 0, 0) > 0;
			if (refused)
				(void)InterlockedIncrement(&s_looked);
			if ((made_channels(client, nullptr) > 0) && (InterlockedIncrement(&s_seen) == 1))
				(void)made_channels(client, refused ? "after the wrong password"
				                                    : "before the wrong password");
		}
		ArrayList_Unlock(clients);
		Sleep(1);
	}
	ExitThread(0);
	return 0;
}

/* a wrong password, watched from before the connection until the server has let the client go */
WINPR_ATTR_NODISCARD
static BOOL test_wrong_password(rdpShadowServer* server, UINT16 port)
{
	HANDLE thread = CreateThread(nullptr, 0, look_thread, server, 0, nullptr);
	if (!thread)
		return FALSE;
	const BOOL rc = test_connect(port, "wrong-password", &s_asked, 1);
	const UINT64 end = GetTickCount64() + 20000;
	while ((ArrayList_Count(server->clients) > 0) && (GetTickCount64() < end))
		Sleep(10);
	const BOOL gone = ArrayList_Count(server->clients) == 0;
	(void)InterlockedExchange(&s_stop, 1);
	(void)WaitForSingleObject(thread, INFINITE);
	(void)CloseHandle(thread);
	printf("wrong password: %ld looks after it, %ld saw a channel, the client is %s\n",
	       (long)s_looked, (long)s_seen, gone ? "gone" : "still there");
	return rc && gone && (s_looked > 0);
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

int TestShadowLoginOrder(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int rc = -1;
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;

	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "TestShadowLoginOrder-%" PRIu32, GetCurrentProcessId());
	char* config = GetKnownSubPath(KNOWN_PATH_TEMP, name);
	const UINT16 port = free_port();

	shadow_subsystem_set_entry(test_entry);
	rdpShadowServer* server = shadow_server_new();
	if (!config || !server || (port == 0))
		goto fail;

	/* the server's own login, as with /sec:tls; its certificate goes to a folder of this test */
	server->port = port;
	server->ConfigPath = _strdup(config);
	server->ipcSocket = _strdup("bind-address,127.0.0.1");
	if (!server->ConfigPath || !server->ipcSocket ||
	    !freerdp_settings_set_bool(server->settings, FreeRDP_NlaSecurity, FALSE) ||
	    !freerdp_settings_set_bool(server->settings, FreeRDP_ExtSecurity, FALSE))
		goto fail;
	if (shadow_server_init(server) < 0)
	{
		(void)fprintf(stderr, "the server does not initialize\n");
		goto fail;
	}
	if (shadow_server_start(server) < 0)
	{
		(void)fprintf(stderr, "the server does not start\n");
		goto uninit;
	}

	if (!test_wrong_password(server, port))
	{
		(void)fprintf(stderr, "the wrong password was not checked, or not watched to its end\n");
		goto uninit;
	}
	if (!test_connect(port, TEST_PASSWORD, &s_connected, 1) || !wait_for(&s_asked, 2))
	{
		(void)fprintf(stderr, "the right password did not get in\n");
		goto uninit;
	}

	rc = 0;
	if (s_early != 0)
	{
		(void)fprintf(stderr, "%ld of %ld clients had channels before the password check\n",
		              (long)s_early, (long)s_asked);
		rc = -1;
	}
	if (s_seen != 0)
	{
		(void)fprintf(stderr, "a client with a wrong password had channels\n");
		rc = -1;
	}
	if (s_complete != 1)
	{
		(void)fprintf(stderr, "a client with the right password lacks channels\n");
		rc = -1;
	}

uninit:
	shadow_server_stop(server);
	if (s_connected > 1)
	{
		(void)fprintf(stderr, "a wrong password got in\n");
		rc = -1;
	}
	shadow_server_uninit(server);
fail:
	shadow_server_free(server);
	if (config)
		(void)winpr_RemoveDirectory_RecursiveA(config);
	free(config);
	WSACleanup();
	return rc;
}
