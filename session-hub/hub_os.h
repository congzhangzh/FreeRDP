/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: what differs between Linux, macOS and Windows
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

#ifndef FREERDP_SESSION_HUB_OS_H
#define FREERDP_SESSION_HUB_OS_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <io.h>
typedef ADDRESS_FAMILY sa_family_t;
typedef ULONG nfds_t;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

/* Everything here says its errors in errno, on Windows too. A socket is an int everywhere: Windows
 * has handles there, whose upper half is not used. */

/** Once, before anything else. */
int hub_os_start(void);
/** ns, monotonic */
uint64_t hub_os_now(void);
/** @return 0 */
int hub_os_utc(time_t at, struct tm* out);
/** Somebody wants this program to end: Ctrl+C, a signal, a closed terminal. It interrupts
 * hub_os_wait(), or that ends by itself soon after. */
void hub_os_on_stop(void (*handler)(int sig));
#if defined(_WIN32)
/** Runs this program as a Windows service: from here on only the service manager can end it. What
 * it says goes to the file \b log, and one older file is kept beside it. A program that ends
 * without being asked to is an error for the service manager, which starts it again when it was
 * told so.
 * @param run the program itself, with argc and argv as in main() */
int hub_os_service(const char* log, int (*run)(int argc, char* argv[]), int argc, char* argv[]);
#endif

/** A socket that doesn't block and is not handed to other programs. @return it, or -1 */
int hub_socket(int family, int type);
int hub_accept(int listener, struct sockaddr_storage* from, socklen_t* fromLen);
void hub_close(int s);
int hub_set(int s, int level, int name, int value);
/** @return 0; -1 with EINPROGRESS: hub_os_wait() says when it is decided, hub_result() how */
int hub_connect(int s, const struct sockaddr* to, socklen_t toLen);
int hub_result(int s);
/** A side that is gone is an error here, never a signal. */
ssize_t hub_send(int s, const uint8_t* data, size_t len);
ssize_t hub_send_to(int s, const uint8_t* data, size_t len, const struct sockaddr* to,
                    socklen_t toLen);
ssize_t hub_receive(int s, uint8_t* data, size_t size);
/** the same, and what came stays there */
ssize_t hub_peek(int s, uint8_t* data, size_t size);
ssize_t hub_receive_from(int s, uint8_t* data, size_t size, struct sockaddr_storage* from,
                         socklen_t* fromLen);
void hub_shut_send(int s);
/** Closing it tells the other side a break, not a proper end. */
void hub_close_breaks(int s);

/** The road must not cut packets into pieces: then a size that arrives is a size that fits.
 * macOS can't say that for IPv4 on a socket that has both. */
void hub_whole_packets(int s, int family);

/** The port may be taken although a connection of a program that has ended still hangs there. */
int hub_port_again(int s, int again);
/** bind() for a port that other devices call: no other program here can have it as well. */
int hub_port_take(int s, const struct sockaddr* at, socklen_t len);
/** Several sockets of ours share one port: one that listens, others that call from it. */
int hub_port_many(int s);

/** poll(), to the nanosecond where the system can. It may come back early with nothing. */
int hub_os_wait(struct pollfd* fds, nfds_t count, uint64_t ns);

/* Which of this computer's addresses a packet came to: the answer leaves from there. A computer
 * with two networks would else answer from the one it prefers, and the other side drops that. */
typedef struct
{
	int family; /* 0: not known, the system chooses */
	struct in_addr four;
	struct in6_addr six; /* on an IPv6 socket, for IPv4 too */
	unsigned network;    /* of a link-local address, or 0: the way there is the system's choice */
} hubOwnPlace;

/** For the hub's socket, before it is bound. */
int hub_place_ask(int s, int family);
ssize_t hub_place_receive(int s, uint8_t* data, size_t size, struct sockaddr_storage* from,
                          socklen_t* fromLen, hubOwnPlace* own);
void hub_place_send(int s, const uint8_t* data, size_t len, const struct sockaddr* to,
                    socklen_t toLen, const hubOwnPlace* own);

/* The door: a TCP port of 127.0.0.1 that stays ours all the time, and takes connections only while
 * it is open. Closed it refuses, as a port nobody has; on macOS it gives no answer, as a computer
 * that is switched off. The app takes both for "not there" and asks again. */
#if defined(_WIN32)
#define HUB_DOOR_ASKED_CLOSED 1 /* the refusing is our own work: it is waited for then too */
#else
#define HUB_DOOR_ASKED_CLOSED 0
#endif
int hub_door_new(const struct sockaddr* at, socklen_t len);
/** @param door may be another socket afterwards */
int hub_door_set(int* door, int open);
/** @return a connection, or -1 */
int hub_door_accept(int door, int open);

/** A program that listens makes Windows ask the user about its firewall. An app can do without:
 * it calls, and the computer listens. */
#if defined(_WIN32)
#define HUB_APP_LISTENS 0
#else
#define HUB_APP_LISTENS 1
#endif

/** Is somebody at a keyboard? */
int hub_keyboard(void);
/** What becomes readable when they have typed a line; then hub_keyboard_line() doesn't block. */
int hub_keyboard_wait(void);
/** @return the line, or NULL */
char* hub_keyboard_line(char* line, int size);

/** The same for a program in front of a window that holds the other end of our stdin. Its answer is
 * all it ever writes there, and whole only when it has closed it: so one that comes twice is
 * another answer. What becomes readable, then hub_answer_read() doesn't block. */
int hub_answer_wait(void);
/** @return 1: this is all of it (empty: it was too long); 0: more may come */
int hub_answer_read(char* text, size_t size);

/** The reading end of a pipe whose other end the program holds that started this one: a number
 * (Windows: of a handle). @return what becomes readable when that program is gone, or -1 */
int hub_parent_wait(const char* pipe);

/* for the two files behind this one */
#define HUB_ANSWER_MAX 128
/** @param text stays empty when the answer doesn't fit, or has a zero in it */
static inline void hub_answer_take(char* text, size_t size, const char* all, size_t len)
{
	const int fits = (len < size) && !memchr(all, '\0', len);
	if (fits)
		memcpy(text, all, len);
	text[fits ? len : 0] = '\0';
}

/** For reading ("r") or writing ("w"). */
FILE* hub_open(const char* name, const char* mode);
/** A new file, which may not exist yet; its owner's only, unless others may read it. On Windows
 * the folder says who may read: it is in the user's profile. @return a descriptor, or -1 */
int hub_open_new(const char* name, int othersRead);
/** Waits until nobody else holds it. close() lets it go. */
int hub_open_lock(const char* name);
int hub_sync(FILE* f);
int hub_replace(const char* from, const char* to);
int hub_folder(const char* name);
/** Another one when the file is another one, or was written since; zeros: there is none. */
void hub_stamp(const char* name, uint64_t stamp[3]);

#endif /* FREERDP_SESSION_HUB_OS_H */
