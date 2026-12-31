/* First packets of new QUIC clients kept for the next server (freerdp_udp_listener_keep_other(),
 * udpother.h): 16, one per address, 4 s each; whom nobody serves by then is answered as before. */

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/winsock.h>

#include "../udplistener.h"
#include "../udplistener_internal.h"
#include "../quicticket.h"
#include "../udpother.h"

#define SIZE 1200

#define TEST(cond)                                                           \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

/* the session manager's refusal, for a first packet of these tests */
static size_t answer_no(WINPR_ATTR_UNUSED void* custom,
                        WINPR_ATTR_UNUSED const struct sockaddr* from, const BYTE* data,
                        size_t length, BYTE* out, WINPR_ATTR_UNUSED size_t size)
{
	if (!udpother_is_quic_initial(data, length))
		return 0;
	memcpy(out, "no", 2);
	return 2;
}

static int recv_within(SOCKET sockfd, BYTE* data, size_t size, DWORD ms)
{
	u_long nonBlocking = 1;
	if (_ioctlsocket(sockfd, FIONBIO, &nonBlocking) != 0)
		return -1;
	const UINT64 end = GetTickCount64() + ms;
	do
	{
		const int rc = _recv(sockfd, (char*)data, WINPR_ASSERTING_INT_CAST(int, size), 0);
		if (rc >= 0)
			return rc;
		Sleep(5);
	} while (GetTickCount64() < end);
	return -1;
}

static BOOL refused(SOCKET client, DWORD ms)
{
	BYTE got[64] = WINPR_C_ARRAY_INIT;
	return (recv_within(client, got, sizeof(got), ms) == 2) && (memcmp(got, "no", 2) == 0);
}

#define ANN 1000
#define BOB 0 /* root counts as a user like the others */

/* a session manager's: the ticket's second byte says whom it is for, the third is its number */
static BOOL g_used[256];
static LONG g_made = 0;

static INT64 who(void* custom, const BYTE* ticket, BOOL* comes)
{
	WINPR_UNUSED(custom);
	if ((ticket[1] == 0) || g_used[ticket[2]])
		return -1;
	g_used[ticket[2]] = TRUE;
	*comes = (ticket[1] == 'B');
	return (ticket[1] == 'a') ? ANN : BOB;
}

static BOOL make(void* custom, BYTE* ticket)
{
	WINPR_UNUSED(custom);
	memset(ticket, 0x11, QUICTICKET_LEN);
	ticket[0] = QUICTICKET_MARK;
	return InterlockedIncrement(&g_made) < 3;
}

/* the client's first packet; its last byte says which one it is, and is its ticket's number. whose:
 * 'a' or 'b', 'B' when the session manager wants a server for bob now, 0: a ticket nobody knows;
 * -1: none */
static BOOL come_for(SOCKET client, BYTE which, int whose)
{
	BYTE first[SIZE];
	memset(first, 0x5A, sizeof(first));
	const BYTE head[5] = { 0xC3, 0, 0, 0, 1 };
	memcpy(first, head, sizeof(head));
	/* two IDs of 18 bytes, then the token */
	first[5] = 18;
	first[24] = 18;
	first[43] = (whose >= 0) ? QUICTICKET_LEN : 0;
	if (whose >= 0)
	{
		first[44] = QUICTICKET_MARK;
		first[45] = (BYTE)whose;
		first[46] = which;
	}
	first[SIZE - 1] = which;
	const int rc = _send(client, (const char*)first, sizeof(first), 0);
	Sleep(20); /* in order: one listener, many sockets */
	return rc == SIZE;
}

static BOOL come(SOCKET client, BYTE which)
{
	return come_for(client, which, -1);
}

/* the server's end of the relay gets this client's first packet */
static BOOL arrives(int fd, BYTE which)
{
	BYTE m[UDPOTHER_HEADER + UDPFLOW_MAX_DATAGRAM] = WINPR_C_ARRAY_INIT;
	const int rc = recv_within((SOCKET)fd, m, sizeof(m), 2000);
	return (rc == UDPOTHER_HEADER + SIZE) && (m[0] == UDPOTHER_VERSION) && (m[rc - 1] == which);
}

static BOOL told(int fd, BYTE keeps)
{
	BYTE m[UDPOTHER_HEADER + 1] = WINPR_C_ARRAY_INIT;
	return (recv_within((SOCKET)fd, m, sizeof(m), 2000) == UDPOTHER_HEADER) &&
	       (m[0] == UDPOTHER_KEEPS) && (m[1] == keeps);
}

static BOOL quiet(SOCKET sockfd)
{
	BYTE m[64] = WINPR_C_ARRAY_INIT;
	return recv_within(sockfd, m, sizeof(m), 100) < 0;
}

static BOOL ends(freerdp_udp_listener* listener, int fd)
{
	(void)_send((SOCKET)fd, "", 0, MSG_NOSIGNAL);
	closesocket((SOCKET)fd);
	for (int x = 0; x < 200; x++)
	{
		if (!freerdp_udp_listener_has_other(listener))
			return TRUE;
		Sleep(5);
	}
	return FALSE;
}

/* freerdp_udp_listener_set_other_user(): a server that waits for ann, on a computer where bob can
 * be meant too */
static BOOL run_user(freerdp_udp_listener* listener, SOCKET clients[])
{
	int pair[2] = { -1, -1 };
	BYTE m[UDPOTHER_HEADER + SIZE] = WINPR_C_ARRAY_INIT;

	freerdp_udp_listener_set_other_tickets(listener, who, make, nullptr);

	/* the next server is on its way: only ann's client is kept, the others hear no at once */
	freerdp_udp_listener_keep_other(listener, TRUE);
	freerdp_udp_listener_set_other_user(listener, ANN, FALSE);
	TEST(come_for(clients[0], 50, 'a'));
	TEST(come_for(clients[1], 51, 'b'));
	TEST(come_for(clients[2], 52, 0));
	TEST(come(clients[3], 53));
	TEST(quiet(clients[0]));
	TEST(refused(clients[1], 1000));
	TEST(refused(clients[2], 1000));
	TEST(refused(clients[3], 1000));

	/* it waits at the door: the same */
	freerdp_udp_listener_set_other_user(listener, ANN, TRUE);
	TEST(freerdp_udp_socket_pair(pair));
	TEST(freerdp_udp_listener_set_other(listener, pair[1]));
	TEST(told(pair[0], 1));
	TEST(arrives(pair[0], 50));
	TEST(come_for(clients[1], 54, 'b'));
	TEST(come_for(clients[2], 55, 0));
	TEST(come(clients[3], 56));
	TEST(refused(clients[1], 1000));
	TEST(refused(clients[2], 1000));
	TEST(refused(clients[3], 1000));
	TEST(come_for(clients[4], 57, 'a'));
	TEST(arrives(pair[0], 57));

	/* a server for bob is to take its place: his packets, a client's first message has two, are
	 * kept, and he hears no at once when nothing comes of it */
	TEST(come_for(clients[9], 71, 'B'));
	TEST(come_for(clients[9], 71, 'B'));
	TEST(quiet(clients[9]));
	TEST(quiet((SOCKET)pair[0]));
	freerdp_udp_listener_set_other_user(listener, ANN, TRUE);
	TEST(refused(clients[9], 1000));

	/* or it goes: never the old server, his own gets it */
	TEST(come_for(clients[9], 72, 'B'));
	TEST(come_for(clients[9], 72, 'B'));
	TEST(quiet((SOCKET)pair[0]));
	TEST(ends(listener, pair[0]));
	freerdp_udp_listener_set_other_user(listener, BOB, FALSE);
	TEST(come_for(clients[10], 73, 'a'));
	TEST(refused(clients[10], 1000));
	TEST(freerdp_udp_socket_pair(pair));
	TEST(freerdp_udp_listener_set_other(listener, pair[1]));
	TEST(told(pair[0], 1));
	TEST(arrives(pair[0], 72));
	TEST(quiet((SOCKET)pair[0]));
	freerdp_udp_listener_set_other_user(listener, ANN, TRUE);
	TEST(come_for(clients[4], 74, 'a'));
	TEST(arrives(pair[0], 74));

	/* one use: the same ticket from somebody else is none */
	TEST(come_for(clients[7], 57, 'a'));
	TEST(refused(clients[7], 1000));

	/* who is in stays in, whatever the packet: after a Retry ann's client comes again with an ID
	 * that the server chose */
	TEST(come(clients[4], 58));
	TEST(arrives(pair[0], 58));
	TEST(quiet((SOCKET)pair[0]));

	/* nobody else can be meant any more: every client is taken */
	freerdp_udp_listener_set_other_user(listener, -1, TRUE);
	TEST(come_for(clients[1], 59, 'b'));
	TEST(arrives(pair[0], 59));

	/* its desktop is open: every client is taken too, the server looks at the cookie */
	freerdp_udp_listener_set_other_user(listener, ANN, FALSE);
	TEST(come(clients[3], 60));
	TEST(arrives(pair[0], 60));
	/* the server asks for tickets, and gets what there is */
	const BYTE ask[UDPOTHER_HEADER] = { UDPOTHER_TICKET };
	for (int x = 0; x < 3; x++)
		TEST(_send((SOCKET)pair[0], (const char*)ask, sizeof(ask), MSG_NOSIGNAL) > 0);
	for (int x = 0; x < 2; x++)
	{
		TEST(recv_within((SOCKET)pair[0], m, sizeof(m), 1000) == UDPOTHER_HEADER + QUICTICKET_LEN);
		TEST(m[0] == UDPOTHER_TICKET);
		TEST(quicticket_is(&m[UDPOTHER_HEADER], QUICTICKET_LEN));
	}
	TEST(quiet((SOCKET)pair[0]));

	/* everybody was taken, bob's ticket is used all the same */
	TEST(!g_used[70]);
	TEST(come_for(clients[8], 70, 'b'));
	TEST(arrives(pair[0], 70));
	TEST(g_used[70]);

	/* its desktop ends, it gives bob's packet back: that is not kept for ann's next server */
	TEST(come_for(clients[5], 61, 'b'));
	TEST(recv_within((SOCKET)pair[0], m, sizeof(m), 2000) == UDPOTHER_HEADER + SIZE);
	TEST(m[sizeof(m) - 1] == 61);
	m[0] = UDPOTHER_KEEP;
	TEST(_send((SOCKET)pair[0], (const char*)m, sizeof(m), MSG_NOSIGNAL) > 0);
	TEST(refused(clients[5], 1000));
	TEST(ends(listener, pair[0]));

	/* kept, and only then somebody else can be meant */
	freerdp_udp_listener_set_other_user(listener, -1, FALSE);
	TEST(come(clients[6], 62));
	freerdp_udp_listener_set_other_user(listener, ANN, TRUE);
	TEST(freerdp_udp_socket_pair(pair));
	TEST(freerdp_udp_listener_set_other(listener, pair[1]));
	TEST(told(pair[0], 1));
	TEST(refused(clients[6], 1000));
	TEST(quiet((SOCKET)pair[0]));
	TEST(ends(listener, pair[0]));

	freerdp_udp_listener_set_other_user(listener, -1, FALSE);
	freerdp_udp_listener_keep_other(listener, FALSE);
	return TRUE;
}

static LONG g_ended = 0;

static void other_ended(void* custom)
{
	LONG* count = custom;
	(void)InterlockedIncrement(count);
}

static BOOL run(freerdp_udp_listener* listener, SOCKET clients[], size_t count)
{
	int pair[2] = { -1, -1 };

	/* off: as before */
	TEST(come(clients[0], 0));
	TEST(refused(clients[0], 1000));

	/* kept, one per address, and the next server gets them in their order, after it was told */
	freerdp_udp_listener_keep_other(listener, TRUE);
	TEST(come(clients[0], 10));
	TEST(come(clients[1], 11));
	TEST(come(clients[0], 12));
	TEST(quiet(clients[0]));
	TEST(freerdp_udp_socket_pair(pair));
	TEST(freerdp_udp_listener_set_other(listener, pair[1]));
	TEST(told(pair[0], 1));
	TEST(arrives(pair[0], 10));
	TEST(arrives(pair[0], 11));
	TEST(quiet((SOCKET)pair[0]));

	/* and it can answer them */
	{
		BYTE m[UDPOTHER_HEADER + SIZE] = WINPR_C_ARRAY_INIT;
		TEST(come(clients[1], 13));
		TEST(recv_within((SOCKET)pair[0], m, sizeof(m), 2000) == UDPOTHER_HEADER + SIZE);
		TEST(_send((SOCKET)pair[0], (const char*)m, UDPOTHER_HEADER + 40, MSG_NOSIGNAL) > 0);
		TEST(recv_within(clients[1], m, sizeof(m), 2000) == 40);
	}

	/* a server whose desktop ends gives a new client's packet back: the next server gets it */
	{
		BYTE m[UDPOTHER_HEADER + SIZE] = WINPR_C_ARRAY_INIT;
		TEST(come(clients[2], 20));
		TEST(recv_within((SOCKET)pair[0], m, sizeof(m), 2000) == UDPOTHER_HEADER + SIZE);
		m[0] = UDPOTHER_KEEP;
		TEST(_send((SOCKET)pair[0], (const char*)m, sizeof(m), MSG_NOSIGNAL) > 0);
		TEST(quiet(clients[2]));
		TEST(ends(listener, pair[0]));
		TEST(freerdp_udp_socket_pair(pair));
		TEST(freerdp_udp_listener_set_other(listener, pair[1]));
		TEST(told(pair[0], 1));
		TEST(arrives(pair[0], 20));
	}

	/* an address that went away meanwhile: its client's packet is dropped, the others are not */
	TEST(ends(listener, pair[0]));
	TEST(come(clients[4], 40));
	TEST(come(clients[5], 41));
	EnterCriticalSection(&listener->lock);
	listener->other.kept[0].from.sockfd = INVALID_SOCKET;
	LeaveCriticalSection(&listener->lock);
	TEST(freerdp_udp_socket_pair(pair));
	TEST(freerdp_udp_listener_set_other(listener, pair[1]));
	TEST(told(pair[0], 1));
	TEST(arrives(pair[0], 41));
	TEST(quiet((SOCKET)pair[0]));

	/* it learns when that ends */
	freerdp_udp_listener_keep_other(listener, FALSE);
	TEST(told(pair[0], 0));
	TEST(ends(listener, pair[0]));

	/* sixteen; the next one is answered at once, and turning it off answers the others */
	freerdp_udp_listener_keep_other(listener, TRUE);
	TEST(count > UDPLISTENER_KEPT);
	for (size_t x = 0; x < UDPLISTENER_KEPT; x++)
		TEST(come(clients[x], (BYTE)x));
	TEST(come(clients[UDPLISTENER_KEPT], 99));
	TEST(refused(clients[UDPLISTENER_KEPT], 1000));
	TEST(quiet(clients[0]));
	freerdp_udp_listener_keep_other(listener, FALSE);
	for (size_t x = 0; x < UDPLISTENER_KEPT; x++)
		TEST(refused(clients[x], 1000));

	/* nobody came for it: 4 s, then the answer, in time for a client that waits 5 s */
	freerdp_udp_listener_keep_other(listener, TRUE);
	const UINT64 start = GetTickCount64();
	TEST(come(clients[3], 30));
	TEST(refused(clients[3], 6000));
	const UINT64 took = GetTickCount64() - start;
	(void)printf("answered after %" PRIu64 " ms\n", took);
	TEST((took >= UDPLISTENER_KEPT_MS - 50) && (took < 4800));
	/* no trace of it: the next server gets nothing */
	TEST(freerdp_udp_socket_pair(pair));
	TEST(freerdp_udp_listener_set_other(listener, pair[1]));
	TEST(told(pair[0], 1));
	TEST(quiet((SOCKET)pair[0]));
	TEST(ends(listener, pair[0]));

	/* told of each of the four relays' end */
	for (int x = 0; (InterlockedCompareExchange(&g_ended, 0, 0) < 4) && (x < 200); x++)
		Sleep(5);
	TEST(InterlockedCompareExchange(&g_ended, 0, 0) == 4);
	return run_user(listener, clients);
}

int TestUdpKept(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = -1;
	SOCKET clients[UDPLISTENER_KEPT + 1];
	for (size_t x = 0; x < ARRAYSIZE(clients); x++)
		clients[x] = INVALID_SOCKET;
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	freerdp_udp_listener* listener = nullptr;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return -1;

	struct sockaddr_in addr = WINPR_C_ARRAY_INIT;
	int length = sizeof(addr);
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	const SOCKET server = _socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if ((server == INVALID_SOCKET) ||
	    (_bind(server, (const struct sockaddr*)&addr, sizeof(addr)) != 0) ||
	    (_getsockname(server, (struct sockaddr*)&addr, &length) != 0))
		goto out;
	for (size_t x = 0; x < ARRAYSIZE(clients); x++)
	{
		clients[x] = _socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		if ((clients[x] == INVALID_SOCKET) ||
		    (_connect(clients[x], (const struct sockaddr*)&addr, sizeof(addr)) != 0))
			goto out;
	}
	listener = freerdp_udp_listener_new();
	if (!listener || !freerdp_udp_listener_open_from_socket(listener, (int)server) ||
	    !freerdp_udp_listener_start(listener))
		goto out;
	freerdp_udp_listener_set_other_answer(listener, answer_no, nullptr);
	freerdp_udp_listener_set_other_ended(listener, other_ended, &g_ended);
	if (run(listener, clients, ARRAYSIZE(clients)))
		rc = 0;
out:
	freerdp_udp_listener_free(listener);
	for (size_t x = 0; x < ARRAYSIZE(clients); x++)
	{
		if (clients[x] != INVALID_SOCKET)
			closesocket(clients[x]);
	}
	WSACleanup();
	return rc;
}
