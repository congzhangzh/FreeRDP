/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: what differs between the systems: Windows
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

#include "hub_os.h"

#include <fcntl.h>
#include <iphlpapi.h>
#include <mmsystem.h>
#include <mstcpip.h>
#include <mswsock.h>
#include <process.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define WAIT_MAX 250 /* ms; Ctrl+C doesn't interrupt a wait here */

/* The callers read errno. What is not in this list is only "it didn't work" for them. */
static int failed(void)
{
	const int error = WSAGetLastError();
	switch (error)
	{
		case WSAEWOULDBLOCK:
			errno = EAGAIN;
			break;
		case WSAEINTR:
			errno = EINTR;
			break;
		case WSAECONNREFUSED:
			errno = ECONNREFUSED;
			break;
		case WSAETIMEDOUT:
			errno = ETIMEDOUT;
			break;
		case WSAEHOSTUNREACH:
			errno = EHOSTUNREACH;
			break;
		case WSAENETUNREACH:
			errno = ENETUNREACH;
			break;
		case WSAEADDRINUSE:
		case WSAEACCES: /* somebody has it for themselves */
			errno = EADDRINUSE;
			break;
		case WSAECONNRESET:
		case WSAECONNABORTED:
			errno = ECONNRESET;
			break;
		default:
			errno = EIO;
			break;
	}
	return -1;
}

int hub_os_start(void)
{
	WSADATA data;
	/* waits of a millisecond, not of fifteen */
	(void)timeBeginPeriod(1);
	/* here a line is not written when it ends, only when the buffer is full */
	(void)setvbuf(stdout, NULL, _IONBF, 0);
	return WSAStartup(MAKEWORD(2, 2), &data) == 0 ? 0 : -1;
}

uint64_t hub_os_now(void)
{
	LARGE_INTEGER per;
	LARGE_INTEGER at;
	(void)QueryPerformanceFrequency(&per);
	(void)QueryPerformanceCounter(&at);
	const uint64_t f = (uint64_t)per.QuadPart;
	const uint64_t t = (uint64_t)at.QuadPart;
	return (t / f) * 1000000000ULL + (t % f) * 1000000000ULL / f;
}

int hub_os_utc(time_t at, struct tm* out)
{
	return gmtime_s(out, &at) == 0 ? 0 : -1;
}

static void (*stopHandler)(int sig) = NULL;

static BOOL WINAPI on_console(DWORD what)
{
	stopHandler((int)what);
	/* the terminal is closed: the program is ended when this returns, so its line gets a moment to
	 * say goodbye */
	if ((what != CTRL_C_EVENT) && (what != CTRL_BREAK_EVENT))
		Sleep(4 * WAIT_MAX);
	return TRUE;
}

/* ---- as a service ---- */

#define LOG_MAX (1024 * 1024)

static struct
{
	const char* log; /* NULL: not a service */
	int (*run)(int argc, char* argv[]);
	int argc;
	char** argv;
	SERVICE_STATUS_HANDLE handle;
	volatile LONG asked; /* somebody wants it to end */
	int result;
} service;

static void service_state(DWORD state, DWORD error)
{
	SERVICE_STATUS now = { .dwServiceType = SERVICE_WIN32_OWN_PROCESS,
		                   .dwCurrentState = state,
		                   .dwWin32ExitCode = error };
	if (state == SERVICE_RUNNING)
		now.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
	else if (state != SERVICE_STOPPED)
		now.dwWaitHint = 10000;
	(void)SetServiceStatus(service.handle, &now);
}

static DWORD WINAPI on_service(DWORD what, DWORD type, LPVOID data, LPVOID user)
{
	(void)type;
	(void)data;
	(void)user;
	if (what == SERVICE_CONTROL_INTERROGATE)
		return NO_ERROR;
	if ((what != SERVICE_CONTROL_STOP) && (what != SERVICE_CONTROL_SHUTDOWN))
		return ERROR_CALL_NOT_IMPLEMENTED;
	service_state(SERVICE_STOP_PENDING, NO_ERROR);
	(void)InterlockedExchange(&service.asked, 1);
	if (stopHandler)
		stopHandler((int)what);
	return NO_ERROR;
}

static void service_log(void)
{
	char old[MAX_PATH];
	WIN32_FILE_ATTRIBUTE_DATA at;
	if (GetFileAttributesExA(service.log, GetFileExInfoStandard, &at) &&
	    (at.nFileSizeHigh || (at.nFileSizeLow > LOG_MAX)) &&
	    (snprintf(old, sizeof(old), "%s.old", service.log) < (int)sizeof(old)))
		(void)hub_replace(service.log, old);
	(void)freopen(service.log, "a", stdout);
	(void)freopen(service.log, "a", stderr);
	(void)setvbuf(stderr, NULL, _IONBF, 0);
}

static VOID WINAPI service_main(DWORD argc, LPSTR* argv)
{
	(void)argc;
	(void)argv;
	service.handle = RegisterServiceCtrlHandlerExA("", on_service, NULL);
	if (!service.handle)
		return;
	service_log();
	service_state(SERVICE_RUNNING, NO_ERROR);
	service.result = service.run(service.argc, service.argv);
	service_state(SERVICE_STOPPED, service.asked ? NO_ERROR : ERROR_PROCESS_ABORTED);
}

int hub_os_service(const char* log, int (*run)(int argc, char* argv[]), int argc, char* argv[])
{
	static char name[] = "";
	const SERVICE_TABLE_ENTRYA table[] = { { name, service_main }, { NULL, NULL } };
	service.log = log;
	service.run = run;
	service.argc = argc;
	service.argv = argv;
	if (!StartServiceCtrlDispatcherA(table))
	{
		(void)fprintf(stderr, "only Windows' service manager starts it so (error %lu)\n",
		              GetLastError());
		return 1;
	}
	return service.result;
}

void hub_os_on_stop(void (*handler)(int sig))
{
	stopHandler = handler;
	if (!service.log)
		(void)SetConsoleCtrlHandler(on_console, TRUE);
	else if (service.asked) /* before there was a handler. With a console's one, somebody who logs
	                         * off would end the service */
		handler(SERVICE_CONTROL_STOP);
}

static int socket_ready(SOCKET s)
{
	u_long on = 1;
	if (s == INVALID_SOCKET)
		return failed();
	(void)SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
	if (ioctlsocket(s, (long)FIONBIO, &on) != 0)
	{
		(void)failed();
		(void)closesocket(s);
		return -1;
	}
	return (int)s;
}

int hub_socket(int family, int type)
{
	const int s = socket_ready(
	    WSASocketW(family, type, 0, NULL, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT));
	if ((s >= 0) && (type == SOCK_DGRAM))
	{
		/* a packet that found nobody would else be told by the next receive, as its error */
		BOOL off = FALSE;
		DWORD len = 0;
		(void)WSAIoctl((SOCKET)s, SIO_UDP_CONNRESET, &off, sizeof(off), NULL, 0, &len, NULL, NULL);
	}
	return s;
}

int hub_accept(int listener, struct sockaddr_storage* from, socklen_t* fromLen)
{
	return socket_ready(accept((SOCKET)listener, (struct sockaddr*)from, fromLen));
}

void hub_close(int s)
{
	const int error = errno;
	(void)closesocket((SOCKET)s);
	errno = error;
}

int hub_set(int s, int level, int name, int value)
{
	return setsockopt((SOCKET)s, level, name, (const char*)&value, sizeof(value)) == 0 ? 0
	                                                                                   : failed();
}

int hub_connect(int s, const struct sockaddr* to, socklen_t toLen)
{
	if (connect((SOCKET)s, to, toLen) == 0)
		return 0;
	(void)failed();
	if (errno == EAGAIN)
		errno = EINPROGRESS;
	return -1;
}

int hub_result(int s)
{
	int error = 0;
	socklen_t len = sizeof(error);
	if (getsockopt((SOCKET)s, SOL_SOCKET, SO_ERROR, (char*)&error, &len) == 0)
	{
		if (error == 0)
			return 0;
		WSASetLastError(error);
	}
	(void)failed();
	return errno;
}

ssize_t hub_send(int s, const uint8_t* data, size_t len)
{
	const int n = send((SOCKET)s, (const char*)data, (int)len, 0);
	return n >= 0 ? n : failed();
}

ssize_t hub_send_to(int s, const uint8_t* data, size_t len, const struct sockaddr* to,
                    socklen_t toLen)
{
	const int n = sendto((SOCKET)s, (const char*)data, (int)len, 0, to, toLen);
	return n >= 0 ? n : failed();
}

ssize_t hub_receive(int s, uint8_t* data, size_t size)
{
	const int n = recv((SOCKET)s, (char*)data, (int)size, 0);
	return n >= 0 ? n : failed();
}

ssize_t hub_peek(int s, uint8_t* data, size_t size)
{
	const int n = recv((SOCKET)s, (char*)data, (int)size, MSG_PEEK);
	return n >= 0 ? n : failed();
}

ssize_t hub_receive_from(int s, uint8_t* data, size_t size, struct sockaddr_storage* from,
                         socklen_t* fromLen)
{
	*fromLen = sizeof(*from);
	const int n = recvfrom((SOCKET)s, (char*)data, (int)size, 0, (struct sockaddr*)from, fromLen);
	/* more than we take: elsewhere the rest is dropped, here it is an error too */
	if ((n < 0) && (WSAGetLastError() == WSAEMSGSIZE))
		return (ssize_t)size;
	return n >= 0 ? n : failed();
}

void hub_shut_send(int s)
{
	(void)shutdown((SOCKET)s, SD_SEND);
}

void hub_close_breaks(int s)
{
	const struct linger now = { .l_onoff = 1, .l_linger = 0 };
	(void)setsockopt((SOCKET)s, SOL_SOCKET, SO_LINGER, (const char*)&now, sizeof(now));
}

void hub_whole_packets(int s, int family)
{
	/* an IPv6 socket on :: carries IPv4 too */
	(void)hub_set(s, IPPROTO_IP, IP_DONTFRAGMENT, 1);
	if (family == AF_INET6)
		(void)hub_set(s, IPPROTO_IPV6, IPV6_DONTFRAG, 1);
}

int hub_port_again(int s, int again)
{
	/* a port whose program has ended is free here anyway; SO_REUSEADDR means something else */
	(void)s;
	(void)again;
	return 0;
}

int hub_port_take(int s, const struct sockaddr* at, socklen_t len)
{
	/* without it another program could take the port too, by asking for it with SO_REUSEADDR */
	if (hub_set(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1) != 0)
		return -1;
	return bind((SOCKET)s, at, len) == 0 ? 0 : failed();
}

int hub_port_many(int s)
{
	return hub_set(s, SOL_SOCKET, SO_REUSEADDR, 1);
}

int hub_os_wait(struct pollfd* fds, nfds_t count, uint64_t ns)
{
	const uint64_t ms = (ns + 999999ULL) / 1000000ULL;
	const int most = ms > WAIT_MAX ? WAIT_MAX : (int)ms;
	nfds_t x = 0;
	while ((x < count) && (fds[x].fd == INVALID_SOCKET))
		x++;
	if (x == count) /* nobody to wait for: here that is an error, not a sleep */
	{
		Sleep((DWORD)most);
		return 0;
	}
	const int rc = WSAPoll(fds, count, most);
	return rc >= 0 ? rc : failed();
}

/* ---- the packet's own address ---- */

static LPFN_WSARECVMSG receive_message =
    NULL; /* Windows hands it out by a number, not by its name */

int hub_place_ask(int s, int family)
{
	GUID which = WSAID_WSARECVMSG;
	DWORD len = 0;
	if (WSAIoctl((SOCKET)s, SIO_GET_EXTENSION_FUNCTION_POINTER, &which, sizeof(which),
	             &receive_message, sizeof(receive_message), &len, NULL, NULL) != 0)
		return failed();
	if (family == AF_INET)
		return hub_set(s, IPPROTO_IP, IP_PKTINFO, 1);
	/* an IPv6 socket that carries IPv4 too tells each in its own way */
	(void)hub_set(s, IPPROTO_IP, IP_PKTINFO, 1);
	return hub_set(s, IPPROTO_IPV6, IPV6_PKTINFO, 1);
}

ssize_t hub_place_receive(int s, uint8_t* data, size_t size, struct sockaddr_storage* from,
                          socklen_t* fromLen, hubOwnPlace* own)
{
	_Alignas(WSACMSGHDR) char
	    control[WSA_CMSG_SPACE(sizeof(IN_PKTINFO)) + WSA_CMSG_SPACE(sizeof(IN6_PKTINFO))];
	WSABUF part = { .len = (ULONG)size, .buf = (char*)data };
	WSAMSG m = { .name = (struct sockaddr*)from,
		         .namelen = sizeof(*from),
		         .lpBuffers = &part,
		         .dwBufferCount = 1,
		         .Control = { .len = sizeof(control), .buf = control } };
	DWORD n = 0;
	own->family = 0;
	if (receive_message((SOCKET)s, &m, &n, NULL, NULL) != 0)
	{
		/* more than we take: elsewhere the rest is dropped, here it is an error too */
		if (WSAGetLastError() != WSAEMSGSIZE)
			return failed();
		n = (DWORD)size;
	}
	*fromLen = m.namelen;
	for (WSACMSGHDR* c = WSA_CMSG_FIRSTHDR(&m); c; c = WSA_CMSG_NXTHDR(&m, c))
	{
		if ((c->cmsg_level == IPPROTO_IP) && (c->cmsg_type == IP_PKTINFO))
		{
			IN_PKTINFO at;
			memcpy(&at, WSA_CMSG_DATA(c), sizeof(at));
			*own = (hubOwnPlace){ .family = AF_INET, .four = at.ipi_addr };
		}
		else if ((c->cmsg_level == IPPROTO_IPV6) && (c->cmsg_type == IPV6_PKTINFO))
		{
			IN6_PKTINFO at;
			memcpy(&at, WSA_CMSG_DATA(c), sizeof(at));
			*own = (hubOwnPlace){ .family = AF_INET6, .six = at.ipi6_addr };
			if (IN6_IS_ADDR_LINKLOCAL(&at.ipi6_addr))
				own->network = at.ipi6_ifindex;
		}
	}
	return (ssize_t)n;
}

void hub_place_send(int s, const uint8_t* data, size_t len, const struct sockaddr* to,
                    socklen_t toLen, const hubOwnPlace* own)
{
	_Alignas(WSACMSGHDR) char control[WSA_CMSG_SPACE(sizeof(IN6_PKTINFO))] = { 0 };
	WSABUF part = { .len = (ULONG)len, .buf = (char*)data };
	WSAMSG m = {
		.name = (struct sockaddr*)to, .namelen = toLen, .lpBuffers = &part, .dwBufferCount = 1
	};
	DWORD n = 0;
	if (own->family != 0)
	{
		const int four = own->family == AF_INET;
		const IN_PKTINFO v4 = { .ipi_addr = own->four };
		const IN6_PKTINFO v6 = { .ipi6_addr = own->six, .ipi6_ifindex = own->network };
		const size_t size = four ? sizeof(v4) : sizeof(v6);
		m.Control.buf = control;
		m.Control.len = (ULONG)WSA_CMSG_SPACE(size);
		WSACMSGHDR* c = WSA_CMSG_FIRSTHDR(&m);
		c->cmsg_level = four ? IPPROTO_IP : IPPROTO_IPV6;
		c->cmsg_type = four ? IP_PKTINFO : IPV6_PKTINFO;
		c->cmsg_len = WSA_CMSG_LEN(size);
		memcpy(WSA_CMSG_DATA(c), four ? (const void*)&v4 : (const void*)&v6, size);
	}
	(void)WSASendMsg((SOCKET)s, &m, 0, &n, NULL, NULL);
}

/* ---- the door ---- */

/* It listens all the time, and each caller waits until we have said yes or no. */
int hub_door_new(const struct sockaddr* at, socklen_t len)
{
	const int s = hub_socket(at->sa_family, SOCK_STREAM);
	if (s < 0)
		return -1;
	/* Wine doesn't know it: there a caller is let in and dropped at once */
	(void)hub_set(s, SOL_SOCKET, SO_CONDITIONAL_ACCEPT, 1);
	if ((hub_set(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1) == 0) &&
	    ((bind((SOCKET)s, at, len) == 0) || (failed() == 0)) &&
	    ((listen((SOCKET)s, 8) == 0) || (failed() == 0)))
		return s;
	hub_close(s);
	return -1;
}

int hub_door_set(int* door, int open)
{
	(void)door;
	(void)open;
	return 0;
}

static int CALLBACK door_may(LPWSABUF from, LPWSABUF fromData, LPQOS qos, LPQOS groupQos,
                             LPWSABUF to, LPWSABUF toData, GROUP* group, DWORD_PTR open)
{
	(void)from;
	(void)fromData;
	(void)qos;
	(void)groupQos;
	(void)to;
	(void)toData;
	(void)group;
	return open ? CF_ACCEPT : CF_REJECT;
}

int hub_door_accept(int door, int open)
{
	return socket_ready(WSAAccept((SOCKET)door, NULL, NULL, door_may, (DWORD_PTR)open));
}

/* ---- the user and the program that started this one ---- */

/* Neither a keyboard nor a pipe can be waited for together with sockets. So a thread waits, and
 * tells it through a socket. */
typedef struct
{
	HANDLE pipe; /* NULL: the keyboard */
	int say;
	char line[64];
	char all[HUB_ANSWER_MAX]; /* what came through the pipe */
	size_t len;
	int bad; /* more than that */
} watcher;

static watcher keys = { .say = -1 };
static watcher parent = { .say = -1 };
static watcher answer = { .say = -1 };

static unsigned __stdcall watch(void* arg)
{
	watcher* w = arg;
	char byte = 0;
	DWORD n = 0;
	if (w->pipe)
	{
		while (ReadFile(w->pipe, &byte, 1, &n, NULL) && (n > 0))
		{
			if (w->len < sizeof(w->all))
				w->all[w->len++] = byte;
			else
				w->bad = 1;
		}
	}
	else if (!fgets(w->line, sizeof(w->line), stdin))
		w->line[0] = '\0';
	(void)send((SOCKET)w->say, "", 1, 0);
	return 0;
}

/* @return the socket that hears it, or -1. Both ends know each other: nobody else is heard. */
static int watch_start(watcher* w)
{
	struct sockaddr_in at[2] = { 0 };
	int s[2] = { -1, -1 };
	for (int x = 0; x < 2; x++)
	{
		socklen_t len = sizeof(at[x]);
		at[x].sin_family = AF_INET;
		at[x].sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		s[x] = hub_socket(AF_INET, SOCK_DGRAM);
		if ((s[x] < 0) || (bind((SOCKET)s[x], (struct sockaddr*)&at[x], len) != 0) ||
		    (getsockname((SOCKET)s[x], (struct sockaddr*)&at[x], &len) != 0))
			goto fail;
	}
	for (int x = 0; x < 2; x++)
	{
		if (connect((SOCKET)s[x], (struct sockaddr*)&at[1 - x], sizeof(at[0])) != 0)
			goto fail;
	}
	w->say = s[1];
	const uintptr_t thread = _beginthreadex(NULL, 0, watch, w, 0, NULL);
	if (thread == 0)
		goto fail;
	(void)CloseHandle((HANDLE)thread);
	return s[0];
fail:
	for (int x = 0; x < 2; x++)
	{
		if (s[x] >= 0)
			hub_close(s[x]);
	}
	w->say = -1;
	return -1;
}

int hub_keyboard(void)
{
	/* _isatty() says yes for NUL too */
	DWORD mode = 0;
	return GetConsoleMode((HANDLE)_get_osfhandle(_fileno(stdin)), &mode) != 0;
}

int hub_keyboard_wait(void)
{
	static int heard = -1;
	if (heard < 0)
		heard = watch_start(&keys);
	return heard;
}

char* hub_keyboard_line(char* line, int size)
{
	if (keys.say < 0)
		return fgets(line, size, stdin);
	(void)snprintf(line, (size_t)size, "%s", keys.line);
	return line[0] ? line : NULL;
}

int hub_answer_wait(void)
{
	static int heard = -1;
	if (heard < 0)
	{
		answer.pipe = (HANDLE)_get_osfhandle(_fileno(stdin));
		heard = watch_start(&answer);
	}
	return heard;
}

int hub_answer_read(char* text, size_t size)
{
	hub_answer_take(text, size, answer.all, answer.bad ? 0 : answer.len);
	return 1; /* it is heard only at its end */
}

int hub_parent_wait(const char* pipe)
{
	char* end = NULL;
	const unsigned long long handle = strtoull(pipe, &end, 10);
	if ((end == pipe) || (*end != '\0') || (handle == 0) ||
	    (GetFileType((HANDLE)(uintptr_t)handle) != FILE_TYPE_PIPE))
		return -1;
	parent.pipe = (HANDLE)(uintptr_t)handle;
	return watch_start(&parent);
}

/* ---- files ---- */

FILE* hub_open(const char* name, const char* mode)
{
	return fopen(name, mode[0] == 'r' ? "rN" : "wN");
}

int hub_open_new(const char* name, int othersRead)
{
	(void)othersRead;
	return _open(name, _O_WRONLY | _O_CREAT | _O_EXCL | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
}

int hub_open_lock(const char* name)
{
	OVERLAPPED at = { 0 };
	const int fd = _open(name, _O_RDWR | _O_CREAT | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
	if ((fd >= 0) && !LockFileEx((HANDLE)_get_osfhandle(fd), LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &at))
	{
		(void)_close(fd);
		return -1;
	}
	return fd;
}

int hub_sync(FILE* f)
{
	return _commit(_fileno(f));
}

int hub_replace(const char* from, const char* to)
{
	return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}

int hub_folder(const char* name)
{
	return CreateDirectoryA(name, NULL) ? 0 : -1;
}

void hub_stamp(const char* name, uint64_t stamp[3])
{
	WIN32_FILE_ATTRIBUTE_DATA at;
	memset(stamp, 0, 3 * sizeof(stamp[0]));
	if (!GetFileAttributesExA(name, GetFileExInfoStandard, &at))
		return;
	stamp[0] = 1;
	stamp[1] = ((uint64_t)at.nFileSizeHigh << 32) | at.nFileSizeLow;
	stamp[2] =
	    ((uint64_t)at.ftLastWriteTime.dwHighDateTime << 32) | at.ftLastWriteTime.dwLowDateTime;
}
