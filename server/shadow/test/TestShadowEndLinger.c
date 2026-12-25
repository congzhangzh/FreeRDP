/* A server that ends with a reason waits for its QUIC clients: until each has closed, not until its
 * bytes were sent or acknowledged, and for a second at most. The clients come through a relay that
 * loses datagrams and sees when either end closes its connection. */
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

#include <freerdp/error.h>
#include <freerdp/freerdp.h>
#include <freerdp/server/server-common.h>
#include <freerdp/server/shadow.h>

/* a client ends this soon after its server began to, at the latest */
#define TEST_END_MS 5000
/* the server waits 1000 ms for a silent client; less than this shows that it didn't, more than
 * that that something else held it (a busy computer gets the time in between) */
#define TEST_WAITS_MS 900
#define TEST_WAITED_MS 2500
/* the late client reads nothing for this long */
#define TEST_LATE_MS 300
/* what the server sends in this time from its first datagram on is lost: a flight, not the
 * retransmissions, which come after 25 ms at the earliest (the acknowledgement delay) */
#define TEST_LOST_MS 20
#define TEST_CLIENTS 2

typedef enum
{
	WAY_CLEAR,
	WAY_LOSES_ONCE, /* what the server sends as it begins to end; its close arrives */
	WAY_SILENT      /* nothing of the client arrives any more */
} TEST_WAY;

typedef struct
{
	TEST_WAY way;
	SOCKET front; /* the client's datagrams come here */
	UINT16 frontPort;
	SOCKET back; /* and go on from here */
	volatile LONG* stopAt;
	volatile LONG stop;
	UINT32 lost;
	UINT64 serverClosed; /* when the server closed the connection, 0: it did not */
	UINT64 clientClosed;
} TEST_RELAY;

typedef struct
{
	UINT16 port;
	UINT32 lateMs;
	BOOL connected;
	BOOL ended;       /* by itself, not by the time running out */
	UINT32 errorInfo; /* what the server said */
	UINT64 reads;     /* when it began to read after the server's end */
	volatile LONG* up;
	volatile LONG* stopAt; /* the server ends since then: not before */
	TEST_RELAY relay;
} TEST_CLIENT;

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

typedef struct
{
	BYTE data[2048];
	int len;
	UINT32 same; /* how often the very same came in a row */
} TEST_DATAGRAM;

/* QUIC never sends the same datagram twice, except its close: that goes out three times at once
 * (quic_conn_send_close). TRUE: this is the second one, so the connection was closed. */
WINPR_ATTR_NODISCARD
static BOOL is_close(TEST_DATAGRAM* last, const BYTE* data, int len)
{
	if ((len == last->len) && (memcmp(last->data, data, (size_t)len) == 0))
		return ++last->same == 1;
	memcpy(last->data, data, (size_t)len);
	last->len = len;
	last->same = 0;
	return FALSE;
}

WINPR_ATTR_NODISCARD
static DWORD WINAPI relay_thread(LPVOID arg)
{
	TEST_RELAY* relay = (TEST_RELAY*)arg;
	struct sockaddr_in client = WINPR_C_ARRAY_INIT;
	TEST_DATAGRAM* fromClient = calloc(1, sizeof(TEST_DATAGRAM));
	TEST_DATAGRAM* fromServer = calloc(1, sizeof(TEST_DATAGRAM));
	UINT64 firstAt = 0; /* the server's first datagram since its end */
	if (!fromClient || !fromServer)
		goto out;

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
		const BOOL ending = InterlockedCompareExchange(relay->stopAt, 0, 0) != 0;
		if (FD_ISSET(relay->front, &rset))
		{
			struct sockaddr_in from = WINPR_C_ARRAY_INIT;
			int fromLen = sizeof(from);
			const int len = _recvfrom(relay->front, (char*)data, sizeof(data), 0,
			                          (struct sockaddr*)&from, &fromLen);
			if (len > 0)
			{
				client = from;
				if (is_close(fromClient, data, len))
					relay->clientClosed = GetTickCount64();
				if (!ending || (relay->way != WAY_SILENT))
					(void)_send(relay->back, (const char*)data, len, 0);
			}
		}
		if (FD_ISSET(relay->back, &rset))
		{
			const int len = _recv(relay->back, (char*)data, sizeof(data), 0);
			if ((len <= 0) || (client.sin_port == 0))
				continue;
			if (is_close(fromServer, data, len))
				relay->serverClosed = GetTickCount64();
			if (ending && (firstAt == 0))
				firstAt = GetTickCount64();
			if (ending && (relay->way == WAY_LOSES_ONCE) && (fromServer->same == 0) &&
			    (GetTickCount64() - firstAt < TEST_LOST_MS))
			{
				relay->lost++;
				continue;
			}
			(void)_sendto(relay->front, (const char*)data, len, 0, (struct sockaddr*)&client,
			              sizeof(client));
		}
	}
out:
	free(fromClient);
	free(fromServer);
	return 0;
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
	    freerdp_settings_set_bool(settings, FreeRDP_QuicTransport, TRUE) &&
	    freerdp_settings_set_uint32(settings, FreeRDP_QuicPort, test->relay.frontPort) &&
	    freerdp_settings_set_uint32(settings, FreeRDP_TransportMode, FREERDP_TRANSPORT_MODE_QUIC) &&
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
		if ((last == 0) && (InterlockedCompareExchange(test->stopAt, 0, 0) != 0))
		{
			last = GetTickCount64() + TEST_END_MS;
			Sleep(test->lateMs); /* its QUIC goes on beside this: it acknowledges */
			test->reads = GetTickCount64();
		}
		test->ended =
		    !freerdp_check_event_handles(context) || freerdp_shall_disconnect_context(context);
		if ((last != 0) && (GetTickCount64() > last))
			break;
	}
	test->errorInfo = freerdp_error_info(instance);
	(void)freerdp_disconnect(instance);
	freerdp_context_free(instance);
	freerdp_free(instance);
	return 0;
}

/* one server, its clients each over a way of its own, and its end */
WINPR_ATTR_NODISCARD
static BOOL test_end(const char* config, const char* name, TEST_WAY way, size_t count,
                     UINT32 lateMs)
{
	BOOL rc = FALSE;
	const UINT16 port = free_port();
	volatile LONG up = 0;
	volatile LONG stopAt = 0;
	TEST_CLIENT clients[TEST_CLIENTS] = WINPR_C_ARRAY_INIT;
	HANDLE relays[TEST_CLIENTS] = WINPR_C_ARRAY_INIT;
	HANDLE threads[TEST_CLIENTS] = WINPR_C_ARRAY_INIT;

	rdpShadowServer* server = shadow_server_new();
	if (!server || (port == 0) || (count > ARRAYSIZE(clients)))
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

	rc = TRUE;
	for (size_t x = 0; x < count; x++)
	{
		TEST_CLIENT* client = &clients[x];
		client->port = port;
		client->lateMs = lateMs;
		client->up = &up;
		client->stopAt = &stopAt;
		client->relay.way = way;
		client->relay.stopAt = &stopAt;
		client->relay.front = udp_socket(&client->relay.frontPort, 0);
		client->relay.back = udp_socket(nullptr, port);
		if ((client->relay.front != INVALID_SOCKET) && (client->relay.back != INVALID_SOCKET))
			relays[x] = CreateThread(nullptr, 0, relay_thread, &client->relay, 0, nullptr);
		if (relays[x])
			threads[x] = CreateThread(nullptr, 0, client_thread, client, 0, nullptr);
		if (!threads[x])
		{
			(void)InterlockedIncrement(&up);
			rc = FALSE;
		}
	}
	while (InterlockedCompareExchange(&up, 0, 0) < (LONG)count)
		Sleep(10);
	Sleep(300); /* the sessions run */

	const UINT64 start = GetTickCount64();
	(void)InterlockedExchange(&stopAt, 1);
	(void)SetEvent(server->StopEvent); /* as a subsystem does whose desktop left */
	(void)WaitForSingleObject(server->thread, INFINITE);
	const UINT64 took = GetTickCount64() - start;

	for (size_t x = 0; x < count; x++)
	{
		const TEST_CLIENT* client = &clients[x];
		if (threads[x])
		{
			(void)WaitForSingleObject(threads[x], INFINITE);
			(void)CloseHandle(threads[x]);
		}
		(void)InterlockedExchange(&clients[x].relay.stop, 1);
		if (relays[x])
		{
			(void)WaitForSingleObject(relays[x], INFINITE);
			(void)CloseHandle(relays[x]);
		}
		closesocket(client->relay.front);
		closesocket(client->relay.back);

		const BOOL told =
		    client->connected && client->ended && (client->errorInfo == ERRINFO_LOGOFF_BY_USER);
		/* a browser drops what its page has not read when the server closes */
		const BOOL waited =
		    (client->relay.serverClosed == 0) || (client->relay.serverClosed >= client->reads);
		const BOOL lost = (way != WAY_LOSES_ONCE) || (client->relay.lost > 0);
		const BOOL ok = told && waited && lost;
		(void)printf(
		    "%s: %s, client %" PRIuz ": connected %d, ended %d, told 0x%08" PRIX32 ", %" PRIu32
		    " datagrams lost; after the server began to end: it read after %" PRId64
		    " ms, closed after %" PRId64 " ms, the server closed after %" PRId64
		    " ms (-1: never)\n",
		    ok ? "ok" : "FAILED", name, x, client->connected, client->ended, client->errorInfo,
		    client->relay.lost, client->reads ? (INT64)(client->reads - start) : -1,
		    client->relay.clientClosed ? (INT64)(client->relay.clientClosed - start) : -1,
		    client->relay.serverClosed ? (INT64)(client->relay.serverClosed - start) : -1);
		rc = rc && ok;
	}
	const BOOL inTime = (took < TEST_WAITED_MS) && ((way != WAY_SILENT) || (took >= TEST_WAITS_MS));
	(void)printf("%s: %s: the server took %" PRIu64 " ms\n", inTime ? "ok" : "FAILED", name, took);
	rc = rc && inTime;

uninit:
	(void)shadow_server_stop(server);
	(void)shadow_server_uninit(server);
fail:
	shadow_server_free(server);
	return rc;
}

int TestShadowEndLinger(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;

	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "TestShadowEndLinger-%" PRIu32, GetCurrentProcessId());
	char* config = GetKnownSubPath(KNOWN_PATH_TEMP, name);
	int rc = -1;
	if (config)
	{
		shadow_subsystem_set_entry(test_entry);
		BOOL ok = test_end(config, "nothing lost", WAY_CLEAR, 1, 0);
		ok = test_end(config, "the reason lost once", WAY_LOSES_ONCE, 1, 0) && ok;
		ok = test_end(config, "read late", WAY_CLEAR, 1, TEST_LATE_MS) && ok;
		ok = test_end(config, "a silent client", WAY_SILENT, 1, 0) && ok;
		ok = test_end(config, "two silent clients", WAY_SILENT, 2, 0) && ok;
		rc = ok ? 0 : -1;
		(void)winpr_RemoveDirectory_RecursiveA(config);
	}
	free(config);
	WSACleanup();
	return rc;
}
