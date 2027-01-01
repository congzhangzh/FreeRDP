/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: tests of the whole program, between a page and a desktop server made here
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

/* TestGwRun <the program> <the same with short times>
 * All ports are chosen by the system: a desktop server may run on this computer. */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../gw_frame.h"

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

#define PAGE "https://page.example"
#define MUCH (8U * 1024 * 1024)
#define FDS 1024

static const char* usual;
static const char* hasty;

/* the gateway that runs, and the server it goes to */
static struct
{
	pid_t pid;
	int out; /* what it says */
	char said[65536];
	size_t saidLen;
	uint16_t port;
	int server;
	uint16_t serverPort;
} g;

static uint64_t now_ms(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000U) + ((uint64_t)ts.tv_nsec / 1000000U);
}

static void sleep_ms(unsigned ms)
{
	const struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
	(void)nanosleep(&ts, NULL);
}

static int readable(int fd, int ms)
{
	struct pollfd p = { fd, POLLIN, 0 };
	return poll(&p, 1, ms) > 0;
}

/* has it said this? It gets 5 s to do so */
static int said(const char* text)
{
	for (const uint64_t end = now_ms() + 5000; !strstr(g.said, text);)
	{
		if ((now_ms() >= end) || (g.saidLen + 1 >= sizeof(g.said)))
			return 0;
		if (!readable(g.out, 100))
			continue;
		const ssize_t got = read(g.out, &g.said[g.saidLen], sizeof(g.said) - 1 - g.saidLen);
		if (got <= 0)
			return strstr(g.said, text) != NULL;
		g.saidLen += (size_t)got;
	}
	return 1;
}

static int server_open(int backlog)
{
	struct sockaddr_in at = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t len = sizeof(at);
	g.server = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if ((g.server < 0) || (bind(g.server, (struct sockaddr*)&at, sizeof(at)) != 0) ||
	    (listen(g.server, backlog) != 0) ||
	    (getsockname(g.server, (struct sockaddr*)&at, &len) != 0))
		return -1;
	g.serverPort = ntohs(at.sin_port);
	return 0;
}

/* @param given sockets to hand over as systemd does, "count" of them
 * @param wrong as if they were meant for another process */
static pid_t run_given(const char* program, const char* const options[], rlim_t files, int* out,
                       const int given[], int count, int wrong)
{
	int pipes[2];
	char* argv[16] = { (char*)program };
	for (size_t x = 0; options[x] && (x < 14); x++)
		argv[x + 1] = (char*)options[x];
	if (pipe2(pipes, O_CLOEXEC) != 0)
		return -1;
	const pid_t pid = fork();
	if (pid == 0)
	{
		char text[32];
		const struct rlimit limit = { files, files };
		(void)dup2(pipes[1], STDERR_FILENO);
		for (int x = 0; x < count; x++) /* out of the way first */
			(void)dup2(given[x], 200 + x);
		for (int x = 0; x < count; x++)
			(void)dup2(200 + x, 3 + x);
		for (int x = 3 + count; x < 300; x++)
			(void)close(x);
		if (files > 0)
			(void)setrlimit(RLIMIT_NOFILE, &limit);
		(void)snprintf(text, sizeof(text), "%d", (int)getpid() + wrong);
		(void)setenv("LISTEN_PID", text, 1);
		(void)snprintf(text, sizeof(text), "%d", count);
		(void)setenv("LISTEN_FDS", text, 1);
		(void)execv(program, argv);
		_exit(127);
	}
	(void)close(pipes[1]);
	*out = pipes[0];
	return pid;
}

static pid_t run(const char* program, const char* const options[], rlim_t files, int* out)
{
	return run_given(program, options, files, out, NULL, 0, 1);
}

/* @return 0: it listens, and g knows where */
static int start_with(const char* program, const char* listen, rlim_t files)
{
	char server[32];
	if (server_open(16) != 0)
		return -1;
	(void)snprintf(server, sizeof(server), "127.0.0.1:%u", g.serverPort);
	const char* const options[] = {
		"--origins", "https://other.example," PAGE, "--listen", listen, "--server", server, NULL
	};
	g.saidLen = 0;
	memset(g.said, 0, sizeof(g.said));
	g.pid = run(program, options, files, &g.out);
	if ((g.pid < 0) || !said("listening on ") || !said("\n"))
		return -1;
	g.port =
	    (uint16_t)atoi(strchr(strstr(g.said, "listening on ") + 13 + strlen(listen) - 2, ':') + 1);
	return g.port == 0 ? -1 : 0;
}

static int start(const char* program)
{
	return start_with(program, "127.0.0.1:0", 0);
}

static int exit_code(pid_t pid, struct rusage* used)
{
	int status = 0;
	for (const uint64_t end = now_ms() + 10000; now_ms() < end; sleep_ms(10))
	{
		if (wait4(pid, &status, WNOHANG, used) == pid)
			return WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
	}
	(void)kill(pid, SIGKILL);
	(void)waitpid(pid, &status, 0);
	return -1;
}

/* whatever a test left behind; every gateway has to end well */
static int stop(void)
{
	struct rusage used;
	int rc = 0;
	if (g.pid > 0)
	{
		(void)kill(g.pid, SIGTERM);
		rc = exit_code(g.pid, &used);
		(void)said("no such words: reads the rest");
		if (rc != 0)
			(void)printf("     the gateway ended with %d\n%.1000s\n", rc, g.said);
		(void)close(g.out);
	}
	if (g.server >= 0)
		(void)close(g.server);
	for (int x = 3; x < FDS; x++)
		(void)close(x);
	g.pid = 0;
	g.server = -1;
	return rc;
}

static int page_connect(void)
{
	const int on = 1;
	const struct timeval tv = { .tv_sec = 15 };
	const struct sockaddr_in at = { .sin_family = AF_INET,
		                            .sin_port = htons(g.port),
		                            .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if ((fd >= 0) && (connect(fd, (const struct sockaddr*)&at, sizeof(at)) != 0))
	{
		(void)close(fd);
		return -1;
	}
	(void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
	(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	return fd;
}

static int all_send(int fd, const void* data, size_t len)
{
	for (size_t at = 0; at < len;)
	{
		const ssize_t sent = send(fd, (const char*)data + at, len - at, MSG_NOSIGNAL);
		if (sent <= 0)
			return -1;
		at += (size_t)sent;
	}
	return 0;
}

static int all_read(int fd, void* data, size_t len)
{
	for (size_t at = 0; at < len;)
	{
		const ssize_t got = recv(fd, (char*)data + at, len - at, 0);
		if (got <= 0)
			return -1;
		at += (size_t)got;
	}
	return 0;
}

/* @return 1: the other side has closed (or broken off), and sent nothing before */
static int ended(int fd)
{
	char byte = 0;
	const ssize_t got = recv(fd, &byte, 1, 0);
	return (got == 0) || ((got < 0) && (errno == ECONNRESET));
}

/* reads the answer, up to its empty line. @return its status, 0: none came */
static int answer(int fd)
{
	char text[1024] = { 0 };
	for (size_t x = 0; x < sizeof(text) - 1; x++)
	{
		if (all_read(fd, &text[x], 1) != 0)
			return 0;
		if (strstr(text, "\r\n\r\n"))
			return atoi(&text[9]);
	}
	return 0;
}

static int request_send(int fd, const char* path, const char* origin)
{
	char text[1024];
	(void)snprintf(text, sizeof(text),
	               "GET %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nUpgrade: websocket\r\n"
	               "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
	               "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
	               "Sec-WebSocket-Protocol: binary\r\n%s%s%s\r\n",
	               path, g.port, origin ? "Origin: " : "", origin ? origin : "",
	               origin ? "\r\n" : "");
	return all_send(fd, text, strlen(text));
}

static int request(int fd, const char* path, const char* origin)
{
	return request_send(fd, path, origin) != 0 ? 0 : answer(fd);
}

/* a page that is in, and the server's end of it */
static int pair(int* page, int* server)
{
	struct sockaddr_in from = { 0 };
	socklen_t len = sizeof(from);
	const struct timeval tv = { .tv_sec = 15 };
	*page = page_connect();
	CHECK(*page >= 0);
	CHECK(request(*page, "/", PAGE) == 101);
	*server = accept4(g.server, (struct sockaddr*)&from, &len, SOCK_CLOEXEC);
	CHECK(*server >= 0);
	CHECK(ntohl(from.sin_addr.s_addr) == 0x7f215a01); /* never 127.0.0.1 */
	(void)setsockopt(*server, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	return 0;
}

static int frame_send(int fd, uint8_t first, const void* data, size_t len)
{
	static const uint8_t mask[4] = { 0x12, 0x34, 0x56, 0x78 };
	uint8_t out[8 + 65535] = { first, (uint8_t)(0x80 | (len < 126 ? len : 126)) };
	size_t at = 2;
	if (len >= 126)
	{
		out[at++] = (uint8_t)(len >> 8);
		out[at++] = (uint8_t)len;
	}
	memcpy(&out[at], mask, 4);
	at += 4;
	for (size_t x = 0; x < len; x++)
		out[at + x] = ((const uint8_t*)data)[x] ^ mask[x % 4];
	return all_send(fd, out, at + len);
}

/* @return what the frame carries, -1: none came; *first: its first byte */
static ssize_t frame_read(int fd, uint8_t* first, uint8_t data[65535])
{
	uint8_t head[4];
	if (all_read(fd, head, 2) != 0)
		return -1;
	*first = head[0];
	size_t len = head[1];
	if (len == 126)
	{
		if (all_read(fd, &head[2], 2) != 0)
			return -1;
		len = ((size_t)head[2] << 8) | head[3];
	}
	else if (len > 126) /* a mask, or a length we never send */
		return -1;
	return all_read(fd, data, len) != 0 ? -1 : (ssize_t)len;
}

/* the next frame is a close with this code, and then the connection ends */
static int closes(int fd, uint16_t code)
{
	static uint8_t data[65535];
	uint8_t first = 0;
	CHECK(frame_read(fd, &first, data) == 2);
	CHECK(first == 0x88);
	CHECK(((data[0] << 8) | data[1]) == code);
	CHECK(ended(fd));
	return 0;
}

static uint8_t pattern(size_t at, uint8_t way)
{
	return (uint8_t)(at * 31 + (at >> 13) + way);
}

typedef struct
{
	int fd;
	int slow;
	size_t done;
	int wrong;
} job;

static void* page_writes(void* arg)
{
	job* j = arg;
	static uint8_t data[65535];
	for (size_t at = 0, size = 1; at < MUCH; at += size, size = size * 5 % 65535 + 1)
	{
		size = size > MUCH - at ? MUCH - at : size;
		for (size_t x = 0; x < size; x++)
			data[x] = pattern(at + x, 1);
		if (frame_send(j->fd, 0x82, data, size) != 0)
			return NULL;
		j->done = at + size;
	}
	return NULL;
}

static void* server_writes(void* arg)
{
	job* j = arg;
	static uint8_t data[100000];
	for (size_t at = 0; at < MUCH; at += sizeof(data))
	{
		const size_t size = sizeof(data) > MUCH - at ? MUCH - at : sizeof(data);
		for (size_t x = 0; x < size; x++)
			data[x] = pattern(at + x, 2);
		if (all_send(j->fd, data, size) != 0)
			return NULL;
		j->done = at + size;
	}
	return NULL;
}

static void* server_reads(void* arg)
{
	job* j = arg;
	static uint8_t data[65536];
	sleep_ms(j->slow ? 500 : 0);
	while (j->done < MUCH)
	{
		const ssize_t got = recv(j->fd, data, sizeof(data), 0);
		if (got <= 0)
			return NULL;
		for (ssize_t x = 0; x < got; x++)
			j->wrong |= data[x] != pattern(j->done++, 1);
		sleep_ms(j->slow ? 2 : 0);
	}
	return NULL;
}

static void* page_reads(void* arg)
{
	job* j = arg;
	static uint8_t data[65535];
	sleep_ms(j->slow ? 500 : 0);
	while (j->done < MUCH)
	{
		uint8_t first = 0;
		const ssize_t got = frame_read(j->fd, &first, data);
		if ((got <= 0) || (first != 0x82))
			return NULL;
		for (ssize_t x = 0; x < got; x++)
			j->wrong |= data[x] != pattern(j->done++, 2);
		sleep_ms(j->slow ? 2 : 0);
	}
	return NULL;
}

/* 8 MB each way at the same time, every byte right, with readers that take their time */
static int test_both_ways(void)
{
	for (int slow = 0; slow < 2; slow++)
	{
		int page = -1;
		int server = -1;
		pthread_t threads[4];
		CHECK(start(usual) == 0);
		CHECK(pair(&page, &server) == 0);
		job jobs[4] = { { page, slow, 0, 0 },
			            { server, slow, 0, 0 },
			            { server, slow, 0, 0 },
			            { page, slow, 0, 0 } };
		static void* (*const work[4])(void*) = { page_writes, server_writes, server_reads,
			                                     page_reads };
		for (int x = 0; x < 4; x++)
			CHECK(pthread_create(&threads[x], NULL, work[x], &jobs[x]) == 0);
		for (int x = 0; x < 4; x++)
			CHECK(pthread_join(threads[x], NULL) == 0);
		for (int x = 0; x < 4; x++)
			CHECK((jobs[x].done == MUCH) && !jobs[x].wrong);
		CHECK(stop() == 0);
	}
	return 0;
}

static int refused(const char* path, const char* origin, int status)
{
	const int page = page_connect();
	CHECK(page >= 0);
	CHECK(request(page, path, origin) == status);
	CHECK(ended(page));
	(void)close(page);
	return 0;
}

static int test_refused(void)
{
	CHECK(start(usual) == 0);
	CHECK(refused("/", "https://evil.example", 403) == 0);
	CHECK(said("page \"https://evil.example\": this page is not on the list"));
	CHECK(refused("/", NULL, 403) == 0);
	CHECK(said("no Origin"));
	CHECK(refused("/rdp", PAGE, 404) == 0);

	/* more than the request, in one piece with it */
	int page = page_connect();
	CHECK(all_send(page, "GET / HTTP/1.1\r\n\r\n\x82\x80", 20) == 0);
	CHECK(answer(page) == 400);
	CHECK(ended(page));
	page = page_connect();
	CHECK(all_send(page, "\x16\x03\x01\x02", 4) == 0);
	CHECK(answer(page) == 400);

	CHECK(!readable(g.server, 200)); /* the server heard of none of them */
	return 0;
}

static int test_control_frames(void)
{
	int page = -1;
	int server = -1;
	uint8_t first = 0;
	uint8_t byte = 0;
	static uint8_t data[65535];
	CHECK(start(usual) == 0);

	CHECK(pair(&page, &server) == 0);
	CHECK(frame_send(page, 0x89, "are you there", 13) == 0);
	CHECK(frame_read(page, &first, data) == 13);
	CHECK((first == 0x8a) && (memcmp(data, "are you there", 13) == 0));
	/* a message in two pieces, a ping between them */
	CHECK(frame_send(page, 0x02, "a", 1) == 0);
	CHECK(frame_send(page, 0x89, "", 0) == 0);
	CHECK(frame_send(page, 0x80, "b", 1) == 0);
	CHECK(frame_read(page, &first, data) == 0);
	CHECK(first == 0x8a);
	CHECK((all_read(server, data, 2) == 0) && (memcmp(data, "ab", 2) == 0));
	/* text: a close, and the server hears of the end */
	CHECK(frame_send(page, 0x81, "text", 4) == 0);
	CHECK(closes(page, 1003) == 0);
	CHECK(ended(server));

	CHECK(pair(&page, &server) == 0);
	CHECK(all_send(page, "\x82\x01x", 3) == 0); /* no mask */
	CHECK(closes(page, 1002) == 0);
	CHECK(recv(server, &byte, 1, 0) == 0);

	CHECK(pair(&page, &server) == 0);
	CHECK(all_send(page, "\x89\xfe", 2) == 0); /* a ping of more than 125 */
	CHECK(closes(page, 1002) == 0);
	(void)close(page);
	(void)close(server);
	CHECK(said("a control frame that is too long"));
	return 0;
}

/* pings without end, and a page that reads no answer: the newest counts, nothing piles up */
static int test_ping_flood(void)
{
	int page = -1;
	int server = -1;
	uint8_t byte = 0;
	char flood[6 * 1000];
	CHECK(start(usual) == 0);
	CHECK(pair(&page, &server) == 0);
	for (size_t x = 0; x < sizeof(flood); x += 6)
		memcpy(&flood[x], "\x89\x80\0\0\0\0", 6);
	for (int x = 0; x < 2000; x++)
		CHECK(all_send(page, flood, sizeof(flood)) == 0);
	CHECK(frame_send(page, 0x82, "x", 1) == 0);
	CHECK((all_read(server, &byte, 1) == 0) && (byte == 'x'));
	return 0;
}

static int test_server_closes(void)
{
	static uint8_t data[65535];
	int page = -1;
	int server = -1;
	size_t got = 0;
	uint8_t first = 0;
	CHECK(start(usual) == 0);
	CHECK(pair(&page, &server) == 0);
	job last = { server, 0, 0, 0 };
	pthread_t writer;
	CHECK(pthread_create(&writer, NULL, server_writes, &last) == 0);
	sleep_ms(300); /* everybody's buffers are full */
	while (got < MUCH)
	{
		const ssize_t len = frame_read(page, &first, data);
		CHECK((len > 0) && (first == 0x82));
		for (ssize_t x = 0; x < len; x++)
			CHECK(data[x] == pattern(got + (size_t)x, 2));
		got += (size_t)len;
		if (last.done == MUCH)
			(void)shutdown(server, SHUT_WR);
	}
	CHECK(pthread_join(writer, NULL) == 0);
	(void)shutdown(server, SHUT_WR);
	CHECK(frame_read(page, &first, data) == 2);
	CHECK((first == 0x88) && (data[0] == 0x03) && (data[1] == 0xe8));
	/* what the page said before it heard of it still arrives */
	CHECK(frame_send(page, 0x82, "late", 4) == 0);
	CHECK(frame_send(page, 0x88, "\x03\xe8", 2) == 0);
	CHECK((all_read(server, data, 4) == 0) && (memcmp(data, "late", 4) == 0));
	CHECK(ended(server));
	CHECK(ended(page));
	(void)close(page);
	CHECK(said("the server closed"));

	/* and broken off: nobody is left hanging */
	CHECK(pair(&page, &server) == 0);
	const struct linger hard = { 1, 0 };
	(void)setsockopt(server, SOL_SOCKET, SO_LINGER, &hard, sizeof(hard));
	(void)close(server);
	CHECK(closes(page, 1011) == 0);
	return 0;
}

static int test_page_closes(void)
{
	static uint8_t data[65535];
	int page = -1;
	int server = -1;
	uint8_t first = 0;
	CHECK(start(usual) == 0);

	/* with a close: the server gets everything before it, the page its own code back */
	CHECK(pair(&page, &server) == 0);
	memset(data, 'z', 60000);
	CHECK(frame_send(page, 0x82, data, 60000) == 0);
	CHECK(frame_send(page, 0x88,
	                 "\x0f\xa0"
	                 "bye",
	                 5) == 0);
	CHECK(closes(page, 4000) == 0);
	CHECK(all_read(server, data, 60000) == 0);
	CHECK(ended(server));
	(void)close(server);
	(void)close(page);
	CHECK(said("the page closed"));

	/* a close without a code is answered with one without */
	CHECK(pair(&page, &server) == 0);
	CHECK(frame_send(page, 0x88, "", 0) == 0);
	CHECK((frame_read(page, &first, data) == 0) && (first == 0x88));
	CHECK(ended(page));

	/* only its sending side: the server hears it and may still answer */
	CHECK(pair(&page, &server) == 0);
	CHECK(frame_send(page, 0x82, "last", 4) == 0);
	(void)shutdown(page, SHUT_WR);
	CHECK((all_read(server, data, 4) == 0) && ended(server));
	CHECK(all_send(server, "words", 5) == 0);
	CHECK((frame_read(page, &first, data) == 5) && (memcmp(data, "words", 5) == 0));
	(void)close(server);
	CHECK(closes(page, 1000) == 0);

	/* gone without a word */
	CHECK(pair(&page, &server) == 0);
	(void)close(page);
	CHECK(ended(server));
	(void)close(server);
	return 0;
}

static int test_no_server(void)
{
	CHECK(start(usual) == 0);
	(void)close(g.server);
	g.server = -1;
	CHECK(refused("/", PAGE, 503) == 0);
	CHECK(said("the server can't be reached"));
	return stop();
}

/* a server that hangs: its queue is full, and nobody answers */
static int server_hangs(void)
{
	const struct sockaddr_in at = { .sin_family = AF_INET,
		                            .sin_port = htons(g.serverPort),
		                            .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	CHECK(listen(g.server, 0) == 0);
	for (int x = 0; x < 3; x++)
	{
		const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
		(void)connect(fd, (const struct sockaddr*)&at, sizeof(at));
	}
	sleep_ms(100);
	return 0;
}

static int test_hanging_server(void)
{
	CHECK(start(hasty) == 0);
	CHECK(server_hangs() == 0);
	CHECK(refused("/", PAGE, 503) == 0);
	CHECK(said("the server doesn't answer"));
	CHECK(stop() == 0);

	/* it answers after all; but the page didn't wait for that */
	CHECK(start(usual) == 0);
	CHECK(server_hangs() == 0);
	const int page = page_connect();
	CHECK(request_send(page, "/", PAGE) == 0);
	sleep_ms(100);
	CHECK(frame_send(page, 0x82, "early", 5) == 0);
	while (!readable(page, 0) && readable(g.server, 5000))
	{
		(void)accept4(g.server, NULL, NULL, SOCK_CLOEXEC);
		sleep_ms(20);
	}
	CHECK(answer(page) == 400);
	CHECK(said("more bytes before the answer"));
	return 0;
}

/* somebody who speaks only after a while. @return 1: let in */
static int late_user(unsigned ms)
{
	const int page = page_connect();
	sleep_ms(ms);
	const int in = request(page, "/", PAGE) == 101;
	(void)close(page);
	return in;
}

static int test_silent(void)
{
	int silent[17];
	CHECK(start(hasty) == 0);
	const uint64_t begun = now_ms();
	for (int x = 0; x < 16; x++)
	{
		CHECK((silent[x] = page_connect()) >= 0);
		sleep_ms(20);
	}
	/* all places are taken, and who comes now waits a little, but gets in */
	CHECK(late_user(50));
	for (int x = 0; x < 16; x++)
		CHECK(!readable(silent[x], 0));
	/* one more silent one: the oldest has to go, and only after its time */
	CHECK((silent[16] = page_connect()) >= 0);
	CHECK(ended(silent[0]));
	CHECK(now_ms() - begun >= 1400);
	CHECK(!readable(silent[1], 0) && !readable(silent[16], 0));
	CHECK(said("silent for the longest time of 16"));
	/* nobody may be silent for ever */
	CHECK(ended(silent[1]));
	const uint64_t took = now_ms() - begun;
	CHECK((took >= 2400) && (took < 8000));
	CHECK(ended(silent[15]));
	return 0;
}

static volatile int holding;

/* keeps 30 silent connections, and comes back at once when one is closed */
static void* hold(void* arg)
{
	struct pollfd fds[30];
	(void)arg;
	for (size_t x = 0; x < 30; x++)
		fds[x] = (struct pollfd){ page_connect(), POLLIN, 0 };
	while (holding)
	{
		if (poll(fds, 30, 20) <= 0)
			continue;
		for (size_t x = 0; x < 30; x++)
		{
			if (!fds[x].revents)
				continue;
			(void)close(fds[x].fd);
			fds[x].fd = page_connect();
		}
	}
	for (size_t x = 0; x < 30; x++)
		(void)close(fds[x].fd);
	return NULL;
}

/* 30 that only hold places, and come back: with room for them all, and with room for 16 */
static int test_holders(void)
{
	for (int few = 0; few < 2; few++)
	{
		pthread_t holder;
		int in = 0;
		CHECK(start(few ? hasty : usual) == 0);
		holding = 1;
		CHECK(pthread_create(&holder, NULL, hold, NULL) == 0);
		sleep_ms(300);
		const uint64_t begun = now_ms();
		for (int x = 0; x < 6; x++)
			in += late_user(50);
		for (int x = 0; x < 3; x++)
			in += late_user(1000);
		const uint64_t took = now_ms() - begun;
		holding = 0;
		CHECK(pthread_join(holder, NULL) == 0);
		(void)printf("     %d of 9 let in, %llu ms\n", in, (unsigned long long)took);
		CHECK(in == 9);
		if (few)
			CHECK(said("silent for the longest time")); /* else there was no crowd */
		CHECK(stop() == 0);
	}
	return 0;
}

/* 200 that begin a request and don't go on */
static int test_askers(void)
{
	static int askers[200];
	int page = -1;
	int server = -1;
	uint8_t byte = 0;
	int gone = 0;
	CHECK(start(usual) == 0);
	CHECK(pair(&page, &server) == 0);
	for (int x = 0; x < 200; x++)
	{
		CHECK((askers[x] = page_connect()) >= 0);
		CHECK(all_send(askers[x], "G", 1) == 0);
	}
	const uint64_t begun = now_ms();
	for (int x = 0; x < 5; x++)
		CHECK(late_user(0) && late_user(50));
	CHECK(now_ms() - begun < 5000); /* before their 10 s are over */
	for (int x = 0; x < 200; x++)
	{
		const int ends = readable(askers[x], 0);
		gone += ends;
		CHECK(ends || (x >= 100)); /* the oldest went */
	}
	CHECK((gone >= 130) && (gone < 200));
	CHECK(frame_send(page, 0x82, "x", 1) == 0);
	CHECK((all_read(server, &byte, 1) == 0) && (byte == 'x'));
	return 0;
}

/* @return how often it was said so far */
static unsigned count(const char* text)
{
	unsigned times = 0;
	for (const char* at = g.said; (at = strstr(at, text)); at++)
		times++;
	return times;
}

/* a flood of refusals: a few lines, and how many more there were; who is let in is always named */
static int test_log(void)
{
	unsigned all = 0;
	CHECK(start(usual) == 0);
	const uint64_t begun = now_ms();
	for (int x = 0; x < 300; x++)
	{
		const int page = page_connect();
		CHECK(request(page, "/", "https://evil.example") == 403);
		(void)close(page);
		if (x % 100 == 50)
			CHECK(late_user(0));
	}
	const unsigned seconds = 2 + (unsigned)((now_ms() - begun) / 1000);
	sleep_ms(1200);
	CHECK(said("more lines like these") && !said("no such words"));
	CHECK(count("refused (403)") <= 5 * seconds);
	CHECK(count("is let in") == 3);
	for (const char* at = g.said; (at = strstr(at, "\nand ")); at++)
		all += (unsigned)atoi(at + 5);
	CHECK(all + count("refused (403)") >= 300);
	return 0;
}

/* a byte now and then doesn't make the time longer */
static int test_slow_request(void)
{
	CHECK(start(hasty) == 0);
	const int page = page_connect();
	const uint64_t begun = now_ms();
	static const char text[] = "GET / HTTP/1.1\r\nHost: localhost\r\nX: yyyyyyyyyyyyyyyyyyyyyyyyyy";
	size_t at = 0;
	while (!readable(page, 100) && (at < sizeof(text) - 1))
		(void)all_send(page, &text[at++], 1);
	const uint64_t took = now_ms() - begun;
	CHECK((took >= 900) && (took < 4000) && ended(page));
	CHECK(said("no whole request in"));
	return 0;
}

/* somebody takes nothing any more: not kept for ever */
static int test_stall(void)
{
	static uint8_t data[65535];
	const struct timeval tv = { .tv_sec = 1 };
	int page = -1;
	int server = -1;
	CHECK(start(hasty) == 0);
	for (int x = 0; x < 2; x++)
	{
		CHECK(pair(&page, &server) == 0);
		const int from = x == 0 ? server : page;
		(void)setsockopt(from, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		const uint64_t begun = now_ms();
		while ((now_ms() - begun < 10000) &&
		       ((x == 0 ? all_send(from, data, sizeof(data))
		                : frame_send(from, 0x82, data, sizeof(data))) == 0 ||
		        (errno == EAGAIN)))
			;
		CHECK((errno == EPIPE) || (errno == ECONNRESET));
		CHECK(now_ms() - begun < 9000);
	}
	CHECK(said("one side took nothing any more"));
	return 0;
}

/* 64 are in; one more is told so, and nobody who is in notices, whoever else comes */
static int test_all_places(void)
{
	static int pages[64];
	static int servers[64];
	CHECK(start(usual) == 0);
	for (int x = 0; x < 64; x++)
		CHECK(pair(&pages[x], &servers[x]) == 0);
	CHECK(refused("/", PAGE, 503) == 0);
	CHECK(said("no place for one more page"));
	for (int x = 0; x < 340; x++)
		CHECK(page_connect() >= 0);
	(void)close(pages[7]);
	(void)close(servers[7]);
	sleep_ms(100);
	CHECK(pair(&pages[7], &servers[7]) == 0);
	for (int x = 0; x < 64; x++)
	{
		uint8_t byte = 0;
		CHECK(frame_send(pages[x], 0x82, "x", 1) == 0);
		CHECK((all_read(servers[x], &byte, 1) == 0) && (byte == 'x'));
	}
	return 0;
}

/* Calls that end leave their port behind for a minute. In a network of our own with 10 ports: 20
 * calls in 3 s, which needs each port again. */
static int calls_in_a_row(void)
{
	struct ifreq lo = { .ifr_name = "lo", .ifr_flags = IFF_UP };
	static const char range[] = "40000 40009";
	const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	const int file = open("/proc/sys/net/ipv4/ip_local_port_range", O_WRONLY | O_CLOEXEC);
	if ((ioctl(s, SIOCSIFFLAGS, &lo) != 0) ||
	    (write(file, range, sizeof(range) - 1) != (ssize_t)sizeof(range) - 1))
		return 77;
	CHECK(start(usual) == 0);
	for (int x = 0; x < 20; x++)
	{
		int page = -1;
		int server = -1;
		CHECK(pair(&page, &server) == 0);
		CHECK(frame_send(page, 0x88, "\x03\xe8", 2) == 0);
		CHECK(closes(page, 1000) == 0);
		CHECK(ended(server));
		(void)close(server);
		(void)close(page);
		sleep_ms(150);
	}
	return stop();
}

static int test_ports(void)
{
	int status = 0;
	(void)fflush(stdout);
	const pid_t pid = fork();
	if (pid == 0)
	{
		const int rc = unshare(CLONE_NEWUSER | CLONE_NEWNET) != 0 ? 77 : calls_in_a_row();
		if ((rc != 0) && (g.pid > 0))
			(void)kill(g.pid, SIGKILL);
		(void)fflush(stdout);
		_exit(rc);
	}
	CHECK(waitpid(pid, &status, 0) == pid);
	if (WIFEXITED(status) && (WEXITSTATUS(status) == 77))
	{
		(void)printf("     no network of our own here: left out\n");
		return 0;
	}
	CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 0));
	return 0;
}

/* no more sockets: it waits without turning in circles, and goes on when there are some */
static int test_no_sockets(void)
{
	struct rusage used = { 0 };
	int pages[12];
	CHECK(start_with(usual, "127.0.0.1:0", 10) == 0);
	for (int x = 0; x < 12; x++)
		CHECK((pages[x] = page_connect()) >= 0);
	CHECK(said("nobody can come in for a moment"));
	/* it looks again once a second, and says so; 5 s of that */
	size_t times = 0;
	(void)said("no such words");
	for (const char* at = g.said; (at = strstr(at, "nobody can come in")); at++)
		times++;
	CHECK((times >= 2) && (times < 10));
	for (int x = 0; x < 11; x++)
		(void)close(pages[x]);
	CHECK(request(pages[11], "/rdp", PAGE) == 404);
	(void)kill(g.pid, SIGTERM);
	CHECK(exit_code(g.pid, &used) == 0);
	g.pid = 0;
	const long ms = (used.ru_utime.tv_sec + used.ru_stime.tv_sec) * 1000 +
	                (used.ru_utime.tv_usec + used.ru_stime.tv_usec) / 1000;
	CHECK(ms < 700);
	return 0;
}

static int test_stop(void)
{
	static uint8_t data[65535];
	int page = -1;
	int server = -1;
	struct rusage used;
	CHECK(start(usual) == 0);
	const int silent = page_connect();
	CHECK(pair(&page, &server) == 0);
	CHECK(all_send(server, "picture", 7) == 0);
	sleep_ms(100);
	const uint64_t begun = now_ms();
	(void)kill(g.pid, SIGTERM);
	uint8_t first = 0;
	CHECK((frame_read(page, &first, data) == 7) && (first == 0x82));
	CHECK((frame_read(page, &first, data) == 2) && (first == 0x88) && (data[1] == 0xe9));
	CHECK(ended(silent));
	CHECK(frame_send(page, 0x88, "\x03\xe9", 2) == 0);
	CHECK(ended(server));
	(void)close(server);
	CHECK(ended(page));
	(void)close(page);
	CHECK(exit_code(g.pid, &used) == 0);
	CHECK(now_ms() - begun < 1500);
	g.pid = 0;
	(void)close(g.server);

	/* a page that doesn't answer isn't waited for long */
	CHECK(start(usual) == 0);
	CHECK(pair(&page, &server) == 0);
	const uint64_t again = now_ms();
	(void)kill(g.pid, SIGTERM);
	CHECK(exit_code(g.pid, &used) == 0);
	CHECK(now_ms() - again < 4000);
	g.pid = 0;
	return 0;
}

static int test_six(void)
{
	const int s = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_in6 at = { .sin6_family = AF_INET6, .sin6_addr = in6addr_loopback };
	if ((s < 0) || (bind(s, (struct sockaddr*)&at, sizeof(at)) != 0))
	{
		(void)printf("     no IPv6 here: left out\n");
		return 0;
	}
	(void)close(s);
	CHECK(start_with(usual, "[::1]:0", 0) == 0);
	const int page = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
	at.sin6_port = htons(g.port);
	CHECK(connect(page, (struct sockaddr*)&at, sizeof(at)) == 0);
	CHECK(request(page, "/", PAGE) == 101);
	CHECK(said("[::1]:"));
	return 0;
}

static int listen_on(const char* address, uint16_t* port)
{
	struct sockaddr_in at = { .sin_family = AF_INET };
	socklen_t len = sizeof(at);
	const int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	(void)inet_pton(AF_INET, address, &at.sin_addr);
	if ((bind(s, (struct sockaddr*)&at, sizeof(at)) != 0) || (listen(s, 16) != 0) ||
	    (getsockname(s, (struct sockaddr*)&at, &len) != 0))
		return -1;
	*port = ntohs(at.sin_port);
	return s;
}

/* somebody has one of the two addresses: the other one is served all the same */
static int test_one_taken(void)
{
	uint16_t port = 0;
	char taken[32];
	char server[32];
	CHECK(server_open(4) == 0);
	CHECK(listen_on("127.0.0.3", &port) >= 0);
	(void)snprintf(taken, sizeof(taken), "127.0.0.3:%u", port);
	(void)snprintf(server, sizeof(server), "127.0.0.1:%u", g.serverPort);
	const char* const options[] = { "--origins",   PAGE,       "--listen", taken, "--listen",
		                            "127.0.0.1:0", "--server", server,     NULL };
	memset(g.said, 0, sizeof(g.said));
	g.saidLen = 0;
	CHECK((g.pid = run(usual, options, 0, &g.out)) > 0);
	CHECK(said("can't listen on 127.0.0.3:") && said("going on with 1 of 2 addresses"));
	CHECK(said("listening on 127.0.0.1:"));
	g.port = (uint16_t)atoi(strstr(g.said, "listening on 127.0.0.1:") + 23);
	CHECK(refused("/rdp", PAGE, 404) == 0);
	return 0;
}

/* The port stays ours while the program is started anew, and who comes meanwhile is served. */
static int test_given(void)
{
	char server[32];
	char text[32];
	struct rusage used;
	uint16_t any = 0;
	int out = -1;
	CHECK(server_open(4) == 0);
	(void)snprintf(server, sizeof(server), "127.0.0.1:%u", g.serverPort);
	const char* const options[] = { "--origins", PAGE, "--server", server, NULL };
	const int ours = listen_on("127.0.0.1", &g.port);
	(void)snprintf(text, sizeof(text), "listening on 127.0.0.1:%u", g.port);
	for (int x = 0; x < 2; x++)
	{
		const int early = page_connect(); /* nobody is there yet */
		memset(g.said, 0, sizeof(g.said));
		g.saidLen = 0;
		CHECK((g.pid = run_given(usual, options, 0, &g.out, &ours, 1, 0)) > 0);
		CHECK(said(text));
		CHECK(request(early, "/", PAGE) == 101);
		(void)kill(g.pid, SIGTERM);
		CHECK(exit_code(g.pid, &used) == 0);
		g.pid = 0;
		(void)close(g.out);
		(void)close(accept4(g.server, NULL, NULL, SOCK_CLOEXEC));
	}

	/* what isn't for us is left alone: it listens by itself, as it was told */
	const char* const own[] = { "--listen", "127.0.0.1:0", "--origins", PAGE, NULL };
	memset(g.said, 0, sizeof(g.said));
	g.saidLen = 0;
	CHECK((g.pid = run_given(usual, own, 0, &g.out, &ours, 1, 1)) > 0);
	CHECK(said("listening on ") && !strstr(g.said, text));
	CHECK(stop() == 0);

	/* and what would open the door to others is refused, like both ways at once */
	const int wide = listen_on("0.0.0.0", &any);
	CHECK(exit_code(run_given(usual, options, 0, &out, &wide, 1, 0), &used) == 2);
	const int right = listen_on("127.0.0.1", &any);
	CHECK(exit_code(run_given(usual, own, 0, &out, &right, 1, 0), &used) == 2);
	const int silent = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	CHECK(exit_code(run_given(usual, options, 0, &out, &silent, 1, 0), &used) == 2);
	(void)snprintf(server, sizeof(server), "127.0.0.1:%u", any);
	CHECK(exit_code(run_given(usual, options, 0, &out, &right, 1, 0), &used) == 2);
	return 0;
}

static int test_options(void)
{
	static const struct
	{
		const char* options[7];
		int code;
	} wrong[] = {
		{ { "--listen", "0.0.0.0:0" }, 2 },
		{ { "--listen", "192.0.2.1:0" }, 2 },
		{ { "--listen", "[::]:0" }, 2 },
		{ { "--listen", "[::ffff:127.0.0.1]:0" }, 2 },
		{ { "--listen", "::1:0" }, 2 },
		{ { "--listen", "localhost:0" }, 2 },
		{ { "--listen", "127.0.0.1" }, 2 },
		{ { "--listen", "127.0.0.1:65536" }, 2 },
		{ { "--listen", "127.0.0.1:x" }, 2 },
		{ { "--from", "127.0.0.1" }, 2 },
		{ { "--from", "192.0.2.1" }, 2 },
		{ { "--from", "::1" }, 2 },
		{ { "--server", "192.0.2.1:3388" }, 2 },
		{ { "--server", "[::1]:3388" }, 2 },
		{ { "--server", "127.0.0.1:0" }, 2 },
		{ { "--origins", "*" }, 2 },
		{ { "--origins", "https://page.example/" }, 2 },
		{ { "--listen", "127.0.0.1:0", "more" }, 2 },
		{ { "--unknown" }, 2 },
		{ { "--origins", PAGE, "--origins", "https://b", "--listen", "127.0.0.1:0" }, 2 },
		{ { "--origins", "", "--origins", PAGE, "--listen", "127.0.0.1:0" }, 2 },
		{ { "--listen", "127.0.0.1:4", "--server", "127.0.0.1:4" }, 2 },
		{ { "--server", "127.0.0.1:4", "--listen", "127.0.0.1:0", "--listen", "127.0.0.1:4" }, 2 },
	};
	int out = -1;
	for (size_t x = 0; x < sizeof(wrong) / sizeof(wrong[0]); x++)
	{
		struct rusage used;
		const int code = exit_code(run(hasty, wrong[x].options, 0, &out), &used);
		if (code != wrong[x].code)
			(void)printf("     %s %s: %d\n", wrong[x].options[0], wrong[x].options[1], code);
		CHECK(code == wrong[x].code);
		(void)close(out);
	}

	/* somebody else has the port */
	char taken[32];
	struct rusage used;
	CHECK(server_open(1) == 0);
	(void)snprintf(taken, sizeof(taken), "127.0.0.1:%u", g.serverPort);
	const char* const options[] = { "--listen", taken, NULL };
	CHECK(exit_code(run(hasty, options, 0, &out), &used) == 1);
	return 0;
}

int main(int argc, char* argv[])
{
	static const struct
	{
		const char* name;
		int (*run)(void);
	} tests[] = {
		{ "options", test_options },
		{ "8 MB each way, fast and slow readers", test_both_ways },
		{ "pages that are refused", test_refused },
		{ "pings, pieces, text, no mask", test_control_frames },
		{ "pings without end", test_ping_flood },
		{ "the server closes first", test_server_closes },
		{ "the page closes first", test_page_closes },
		{ "no server", test_no_server },
		{ "a server that hangs", test_hanging_server },
		{ "silent connections", test_silent },
		{ "30 that hold places and come back", test_holders },
		{ "200 that never finish their request", test_askers },
		{ "a flood of refusals in the log", test_log },
		{ "a slow request", test_slow_request },
		{ "a side that takes nothing", test_stall },
		{ "all places taken", test_all_places },
		{ "no more sockets", test_no_sockets },
		{ "many short calls", test_ports },
		{ "one address taken", test_one_taken },
		{ "sockets from systemd", test_given },
		{ "IPv6", test_six },
		{ "SIGTERM", test_stop },
	};
	int failed = 0;
	if (argc < 3)
		return 2;
	usual = argv[1];
	hasty = argv[2];
	g.server = -1;
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	for (size_t x = 0; x < sizeof(tests) / sizeof(tests[0]); x++)
	{
		const uint64_t begun = now_ms();
		if ((argc > 3) && !strstr(tests[x].name, argv[3]))
			continue;
		int rc = tests[x].run();
		rc |= stop();
		(void)printf("%s %s (%llu ms)\n", rc == 0 ? "ok  " : "FAIL", tests[x].name,
		             (unsigned long long)(now_ms() - begun));
		failed += rc != 0 ? 1 : 0;
	}
	return failed == 0 ? 0 : 1;
}
