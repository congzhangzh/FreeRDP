/* The stats socket (/stats-ipc): the same cases as the SDL client's TestSDLStatsIpc, and the
 * line with every client's newest period. On Windows the named pipe: the first and the newest
 * line, the ninth reader refused, the name taken, a bare name, the server's process id, the line
 * with the clients (built stand-alone for a real Windows: Wine's pipes differ). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/wtypes.h>
#include <winpr/winpr.h>

#include "../shadow_stats_ipc.h"
#include "../shadow_gfx_stats.h"

#if defined(_WIN32)
#include <windows.h>

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

static HANDLE pipe_reader(const char* path)
{
	WCHAR name[300] = { 0 };
	if (MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 299) <= 0)
		return INVALID_HANDLE_VALUE;
	for (int x = 0; x < 100; x++)
	{
		HANDLE h = CreateFileW(name, GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		if ((h != INVALID_HANDLE_VALUE) || (GetLastError() != ERROR_PIPE_BUSY))
			return h;
		Sleep(10);
	}
	return INVALID_HANDLE_VALUE;
}

/* the next line within ms (polled: a pipe read blocks) */
static BOOL pipe_line(HANDLE h, char* line, size_t size, DWORD ms)
{
	size_t at = 0;
	const UINT64 end = GetTickCount64() + ms;
	while ((at + 1 < size) && (GetTickCount64() < end))
	{
		DWORD available = 0;
		if (!PeekNamedPipe(h, nullptr, 0, nullptr, &available, nullptr))
			return FALSE;
		if (available == 0)
		{
			Sleep(5);
			continue;
		}
		char c = 0;
		DWORD n = 0;
		if (!ReadFile(h, &c, 1, &n, nullptr) || (n != 1))
			return FALSE;
		if (c == '\n')
		{
			line[at] = '\0';
			return TRUE;
		}
		line[at++] = c;
	}
	return FALSE;
}

static BOOL test_pipe(void)
{
	char path[300];
	char error[512] = { 0 };
	char line[8192];
	CHECK(shadow_stats_ipc_default_path(path, sizeof(path), error, sizeof(error)));
	char expected[300];
	(void)_snprintf(expected, sizeof(expected), "\\\\.\\pipe\\freerdp-shadow-%lu.stats",
	                (unsigned long)GetCurrentProcessId());
	CHECK(strcmp(path, expected) == 0);

	SHADOW_STATS_IPC* ipc = shadow_stats_ipc_open(path, error, sizeof(error));
	if (!ipc)
		(void)fprintf(stderr, "open: %s\n", error);
	CHECK(ipc);
	CHECK(strcmp(shadow_stats_ipc_path(ipc), path) == 0);

	/* the name is taken: a second server is refused */
	CHECK(!shadow_stats_ipc_open(path, error, sizeof(error)));
	(void)printf("second open refused: %s\n", error);

	/* the newest line at once, then each new one */
	shadow_stats_ipc_publish(ipc, "one");
	HANDLE r = pipe_reader(path);
	CHECK(r != INVALID_HANDLE_VALUE);
	ULONG serverPid = 0;
	CHECK(GetNamedPipeServerProcessId(r, &serverPid) && (serverPid == GetCurrentProcessId()));
	CHECK(pipe_line(r, line, sizeof(line), 2000));
	CHECK(strcmp(line, "one") == 0);
	shadow_stats_ipc_publish(ipc, "two");
	CHECK(pipe_line(r, line, sizeof(line), 2000));
	CHECK(strcmp(line, "two") == 0);

	/* eight readers, the ninth finds no instance */
	HANDLE more[SHADOW_STATS_IPC_MAX_READERS] = { 0 };
	for (size_t x = 1; x < SHADOW_STATS_IPC_MAX_READERS; x++)
	{
		more[x] = pipe_reader(path);
		CHECK(more[x] != INVALID_HANDLE_VALUE);
		CHECK(pipe_line(more[x], line, sizeof(line), 2000)); /* each gets the newest at once */
	}
	for (int x = 0; (x < 200) && (shadow_stats_ipc_readers(ipc) < SHADOW_STATS_IPC_MAX_READERS);
	     x++)
		Sleep(10);
	CHECK(shadow_stats_ipc_readers(ipc) == SHADOW_STATS_IPC_MAX_READERS);
	{
		WCHAR name[300] = { 0 };
		(void)MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 299);
		HANDLE ninth = CreateFileW(name, GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		const DWORD err = GetLastError();
		if (ninth != INVALID_HANDLE_VALUE)
			CloseHandle(ninth);
		CHECK((ninth == INVALID_HANDLE_VALUE) && (err == ERROR_PIPE_BUSY));
	}
	for (size_t x = 1; x < SHADOW_STATS_IPC_MAX_READERS; x++)
		CloseHandle(more[x]);

	/* the line with every client's newest period */
	shadow_stats_ipc_client_period(ipc, 1, "{\"connection_id\":\"1\",\"periods\":1}");
	CHECK(pipe_line(r, line, sizeof(line), 2000));
	{
		const char prefix[] = "{\"schema\":\"freerdp-shadow-stats\",\"version\":1,";
		CHECK(strncmp(line, prefix, sizeof(prefix) - 1) == 0);
	}
	CHECK(strstr(line, ",\"clients\":[{\"connection_id\":\"1\",\"periods\":1}]}"));
	CloseHandle(r);
	shadow_stats_ipc_free(ipc);

	/* the name is free again; a bare name gets the prefix */
	char bare[64];
	(void)_snprintf(bare, sizeof(bare), "freerdp-shadow-test-%lu",
	                (unsigned long)GetCurrentProcessId());
	ipc = shadow_stats_ipc_open(bare, error, sizeof(error));
	CHECK(ipc);
	CHECK(strncmp(shadow_stats_ipc_path(ipc), "\\\\.\\pipe\\", 9) == 0);
	shadow_stats_ipc_free(ipc);
	/* a backslash in the name is refused */
	CHECK(!shadow_stats_ipc_open("\\\\.\\pipe\\a\\b", error, sizeof(error)));
	return TRUE;
}

int TestShadowStatsIpc(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	const BOOL ok = test_pipe();
	(void)printf("named pipe: %s\n", ok ? "ok" : "FAILED");
	return ok ? 0 : -1;
}
#else
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <time.h>
#include <arpa/inet.h>
#include <netinet/in.h>

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

static char dir[256];

static void path_in(char* path, size_t size, const char* name)
{
	(void)snprintf(path, size, "%s/%s", dir, name);
}

static int connect_to(const char* path)
{
	struct sockaddr_un address = { 0 };
	address.sun_family = AF_UNIX;
	if (strlen(path) >= sizeof(address.sun_path))
		return -1;
	strcpy(address.sun_path, path);
	const int s = socket(AF_UNIX, SOCK_STREAM, 0);
	if (s < 0)
		return -1;
	if (connect(s, (const struct sockaddr*)&address, sizeof(address)) != 0)
	{
		close(s);
		return -1;
	}
	return s;
}

/* the next line (without its end) within ms, or an empty buffer at the end or the time out */
static BOOL read_line(int s, char* line, size_t size, int ms)
{
	size_t at = 0;
	line[0] = '\0';
	while (at + 1 < size)
	{
		struct pollfd fd = { s, POLLIN, 0 };
		if (poll(&fd, 1, ms) <= 0)
			return FALSE;
		char c = 0;
		const ssize_t n = recv(s, &c, 1, 0);
		if (n <= 0)
			return FALSE;
		if (c == '\n')
		{
			line[at] = '\0';
			return TRUE;
		}
		line[at++] = c;
	}
	return FALSE;
}

/* the peer closed (an end, no line) within ms */
static BOOL closed_by_peer(int s, int ms)
{
	struct pollfd fd = { s, POLLIN, 0 };
	if (poll(&fd, 1, ms) <= 0)
		return FALSE;
	char c = 0;
	return recv(s, &c, 1, 0) == 0;
}

static SHADOW_STATS_IPC* open_at(const char* name, char* path, size_t size)
{
	char error[512] = { 0 };
	path_in(path, size, name);
	SHADOW_STATS_IPC* ipc = shadow_stats_ipc_open(path, error, sizeof(error));
	if (!ipc)
		(void)fprintf(stderr, "open %s: %s\n", path, error);
	return ipc;
}

static BOOL wait_readers(SHADOW_STATS_IPC* ipc, size_t count)
{
	for (int x = 0; x < 200; x++)
	{
		if (shadow_stats_ipc_readers(ipc) == count)
			return TRUE;
		usleep(5000);
	}
	return FALSE;
}

static BOOL test_first_and_newest(void)
{
	char path[512];
	char line[8192];
	SHADOW_STATS_IPC* ipc = open_at("a.sock", path, sizeof(path));
	CHECK(ipc);
	struct stat st = { 0 };
	CHECK(lstat(path, &st) == 0);
	CHECK(S_ISSOCK(st.st_mode));
	CHECK((st.st_mode & 0777) == 0600);
	CHECK(strcmp(shadow_stats_ipc_path(ipc), path) == 0);

	shadow_stats_ipc_publish(ipc, "one");
	const int s = connect_to(path);
	CHECK(s >= 0);
	/* the newest line at once */
	CHECK(read_line(s, line, sizeof(line), 2000));
	CHECK(strcmp(line, "one") == 0);
	shadow_stats_ipc_publish(ipc, "two");
	CHECK(read_line(s, line, sizeof(line), 2000));
	CHECK(strcmp(line, "two") == 0);
	/* what a reader sends is ignored */
	CHECK(send(s, "x\n", 2, 0) == 2);
	shadow_stats_ipc_publish(ipc, "three");
	CHECK(read_line(s, line, sizeof(line), 2000));
	CHECK(strcmp(line, "three") == 0);
	close(s);
	CHECK(wait_readers(ipc, 0));

	shadow_stats_ipc_free(ipc);
	/* the file goes with it */
	CHECK(lstat(path, &st) != 0);
	return TRUE;
}

static BOOL test_slow_reader(void)
{
	char path[512];
	SHADOW_STATS_IPC* ipc = open_at("slow.sock", path, sizeof(path));
	CHECK(ipc);
	const int s = connect_to(path);
	CHECK(s >= 0);
	CHECK(wait_readers(ipc, 1));

	/* 2000 lines of 4 KB while the reader reads nothing: far more than the socket holds */
	char* big = malloc(4097);
	CHECK(big);
	for (int x = 0; x < 2000; x++)
	{
		(void)snprintf(big, 4097, "%04d", x);
		memset(big + 4, 'a', 4092);
		big[4096] = '\0';
		shadow_stats_ipc_publish(ipc, big);
	}
	free(big);
	usleep(100000);

	size_t lines = 0;
	char* line = malloc(8192);
	CHECK(line);
	char last[8] = { 0 };
	while (read_line(s, line, 8192, 300))
	{
		CHECK(strlen(line) == 4096);
		memcpy(last, line, 4);
		lines++;
	}
	free(line);
	/* only some of them, never a queue, and the last one is the newest */
	CHECK(lines > 0);
	CHECK(lines < 2000);
	CHECK(strcmp(last, "1999") == 0);
	close(s);
	shadow_stats_ipc_free(ipc);
	return TRUE;
}

static BOOL test_too_many_readers(void)
{
	char path[512];
	char line[256];
	SHADOW_STATS_IPC* ipc = open_at("many.sock", path, sizeof(path));
	CHECK(ipc);
	shadow_stats_ipc_publish(ipc, "hello");
	int s[SHADOW_STATS_IPC_MAX_READERS + 1];
	for (size_t x = 0; x < SHADOW_STATS_IPC_MAX_READERS; x++)
	{
		s[x] = connect_to(path);
		CHECK(s[x] >= 0);
		CHECK(read_line(s[x], line, sizeof(line), 2000));
	}
	CHECK(wait_readers(ipc, SHADOW_STATS_IPC_MAX_READERS));
	s[SHADOW_STATS_IPC_MAX_READERS] = connect_to(path);
	CHECK(s[SHADOW_STATS_IPC_MAX_READERS] >= 0);
	/* the one more is closed at once */
	CHECK(closed_by_peer(s[SHADOW_STATS_IPC_MAX_READERS], 2000));
	for (size_t x = 0; x <= SHADOW_STATS_IPC_MAX_READERS; x++)
		close(s[x]);
	shadow_stats_ipc_free(ipc);
	return TRUE;
}

static BOOL test_paths(void)
{
	char path[512];
	char error[512];

	/* a file that is no socket is kept */
	path_in(path, sizeof(path), "file");
	FILE* f = fopen(path, "w");
	CHECK(f);
	(void)fputs("keep", f);
	(void)fclose(f);
	CHECK(!shadow_stats_ipc_open(path, error, sizeof(error)));
	struct stat st = { 0 };
	CHECK(lstat(path, &st) == 0);
	CHECK(S_ISREG(st.st_mode) && (st.st_size == 4));
	(void)unlink(path);

	/* a dead socket of ours is replaced */
	path_in(path, sizeof(path), "stale.sock");
	{
		struct sockaddr_un address = { 0 };
		address.sun_family = AF_UNIX;
		strcpy(address.sun_path, path);
		const int s = socket(AF_UNIX, SOCK_STREAM, 0);
		CHECK(s >= 0);
		CHECK(bind(s, (const struct sockaddr*)&address, sizeof(address)) == 0);
		close(s);
	}
	SHADOW_STATS_IPC* ipc = shadow_stats_ipc_open(path, error, sizeof(error));
	CHECK(ipc);
	/* one that listens is not */
	CHECK(!shadow_stats_ipc_open(path, error, sizeof(error)));
	CHECK(strstr(error, "listens"));
	shadow_stats_ipc_free(ipc);

	/* too long */
	char longPath[512];
	memset(longPath, 'x', sizeof(longPath) - 1);
	longPath[0] = '/';
	longPath[sizeof(longPath) - 1] = '\0';
	CHECK(!shadow_stats_ipc_open(longPath, error, sizeof(error)));
	CHECK(!shadow_stats_ipc_open("", error, sizeof(error)));

	/* a directory others may write to is refused, unless it is sticky */
	char open[512];
	path_in(open, sizeof(open), "open");
	CHECK(mkdir(open, 0700) == 0);
	CHECK(chmod(open, 0777) == 0);
	(void)snprintf(path, sizeof(path), "%s/x.sock", open);
	CHECK(!shadow_stats_ipc_open(path, error, sizeof(error)));
	CHECK(chmod(open, 01777) == 0);
	ipc = shadow_stats_ipc_open(path, error, sizeof(error));
	CHECK(ipc);
	shadow_stats_ipc_free(ipc);
	CHECK(rmdir(open) == 0);
	return TRUE;
}

static BOOL test_default_path(void)
{
	char path[512];
	char error[512];
	char expected[512];
	const char* old = getenv("XDG_RUNTIME_DIR");
	char* saved = old ? strdup(old) : nullptr;
	CHECK(setenv("XDG_RUNTIME_DIR", "/run/x//", 1) == 0);
	CHECK(shadow_stats_ipc_default_path(path, sizeof(path), error, sizeof(error)));
	(void)snprintf(expected, sizeof(expected), "/run/x/freerdp-shadow-%d.stats.sock",
	               (int)getpid());
	const BOOL same = strcmp(path, expected) == 0;
	if (saved)
		(void)setenv("XDG_RUNTIME_DIR", saved, 1);
	else
		(void)unsetenv("XDG_RUNTIME_DIR");
	free(saved);
	CHECK(same);
	return TRUE;
}

/* each line carries every client's newest period, in the order they came */
static BOOL test_clients(void)
{
	char path[512];
	char line[8192];
	SHADOW_STATS_IPC* ipc = open_at("clients.sock", path, sizeof(path));
	CHECK(ipc);
	const int s = connect_to(path);
	CHECK(s >= 0);
	CHECK(wait_readers(ipc, 1));

	shadow_stats_ipc_client_period(ipc, 1, "{\"connection_id\":\"1\",\"periods\":1}");
	CHECK(read_line(s, line, sizeof(line), 2000));
	{
		const char prefix[] = "{\"schema\":\"freerdp-shadow-stats\",\"version\":1,\"seq\":1,\"time_ms\":";
		CHECK(strncmp(line, prefix, sizeof(prefix) - 1) == 0);
	}
	CHECK(strstr(line, ",\"clients\":[{\"connection_id\":\"1\",\"periods\":1}]}"));

	shadow_stats_ipc_client_period(ipc, 2, "{\"connection_id\":\"2\",\"periods\":1}");
	CHECK(read_line(s, line, sizeof(line), 2000));
	CHECK(strstr(line, "\"seq\":2,"));
	CHECK(strstr(line, "[{\"connection_id\":\"1\",\"periods\":1},{\"connection_id\":\"2\",\"periods\":1}]}"));

	shadow_stats_ipc_client_period(ipc, 1, "{\"connection_id\":\"1\",\"periods\":2}");
	CHECK(read_line(s, line, sizeof(line), 2000));
	CHECK(strstr(line, "[{\"connection_id\":\"1\",\"periods\":2},{\"connection_id\":\"2\",\"periods\":1}]}"));

	shadow_stats_ipc_client_gone(ipc, 1);
	shadow_stats_ipc_client_period(ipc, 2, "{\"connection_id\":\"2\",\"periods\":2}");
	CHECK(read_line(s, line, sizeof(line), 2000));
	CHECK(strstr(line, "\"clients\":[{\"connection_id\":\"2\",\"periods\":2}]}"));
	close(s);
	shadow_stats_ipc_free(ipc);
	return TRUE;
}

static BOOL test_json(void)
{
	SHADOW_GFX_STATS stats = { 0 };
	stats.captured = 300;
	stats.sent = 290;
	stats.held = 10;
	stats.merged = 9;
	stats.acks = 288;
	stats.ackDelays = 2;
	stats.ackDelaySumNs = 401000000;   /* avg 200.5 ms -> 201 */
	stats.ackDelayMaxNs = 250400000;   /* 250 */
	stats.ackDelayMinNs = 150600000;   /* 151 */
	stats.encodeSumNs = 290ull * 12345678ull; /* avg 12345.678 us -> 12346 */
	stats.encodeMaxNs = 41000400;      /* 41000 */
	stats.maxInFlight = 7;

	SHADOW_GFX_VALUES values = { 0 };
	shadow_gfx_stats_capture(&stats, 18000400);                   /* 18000 us */
	shadow_gfx_stats_capture(&stats, 20001600);                   /* avg 19001 us, max 20002 */
	shadow_gfx_stats_round(&stats, 1000000000ull, 1050000600ull); /* 50001 us */
	shadow_gfx_stats_round(&stats, 0, 5);                         /* no capture start: none */
	shadow_gfx_stats_round(&stats, 9, 5);                         /* backwards: none */
	stats.firstFrameId = 100;
	stats.lastFrameId = 389;
	shadow_gfx_stats_values(&stats, 12, 5003, 383, &values);
	CHECK(values.ackDelayAvgMs == 201);
	CHECK(values.ackDelayMinMs == 151);
	CHECK(values.encodeAvgUs == 12346);

	const SHADOW_GFX_PERIOD_INFO info = { .connectionId = 0x00ab00cd00ef0012ull,
		                                  .peer = "127.0.0.1:43210",
		                                  .startedAt = "2026-11-21T10:31:05-05:00",
		                                  .connectedMs = 1763700000000ull,
		                                  .periods = 3,
		                                  .timeMs = 1763700015003ull,
		                                  .ns = 987654321012ull,
		                                  .acksSuspended = FALSE,
		                                  .fps = 50,
		                                  .maxFps = 60 };
	char object[1024];
	CHECK(shadow_gfx_stats_json(&values, &info, object, sizeof(object)));
	const char* expected =
	    "{\"connection_id\":\"00ab00cd00ef0012\",\"peer\":\"127.0.0.1:43210\",\"connected_ms\":"
	    "1763700000000,"
	    "\"started_at\":\"2026-11-21T10:31:05-05:00\",\"periods\":3,"
	    "\"time_ms\":1763700015003,\"ns\":987654321012,\"period_ms\":5003,\"acks_suspended\":false,"
	    "\"fps\":50,"
	    "\"max_fps\":60,\"counters\":{\"GFX_PERIOD_MS\":5003,\"GFX_CAPTURED\":300,"
	    "\"GFX_SENT\":290,\"GFX_HELD\":10,\"GFX_MERGED\":9,\"GFX_ACKS\":288,"
	    "\"GFX_ACK_DELAY_AVG_MS\":201,\"GFX_ACK_DELAY_MAX_MS\":250,\"GFX_ACK_DELAY_MIN_MS\":151,"
	    "\"GFX_ENCODE_AVG_US\":12346,\"GFX_ENCODE_MAX_US\":41000,\"GFX_IN_FLIGHT_MAX\":7,"
	    "\"GFX_IN_FLIGHT_LIMIT\":12,\"GFX_FRAME_ID_FIRST\":100,\"GFX_FRAME_ID_LAST\":389,"
	    "\"GFX_CAPTURE_AVG_US\":19001,\"GFX_CAPTURE_MAX_US\":20002,\"GFX_ROUND_AVG_US\":50001,"
	    "\"GFX_ROUND_MAX_US\":50001,\"GFX_FRAME_ID_ACKED_LAST\":383}}";
	if (strcmp(object, expected) != 0)
	{
		(void)fprintf(stderr, "got      %s\nexpected %s\n", object, expected);
		return FALSE;
	}
	/* the channel's report: the same numbers by id, the period's number last */
	{
		ASTATS_VALUE report[ASTATS_ID_LAST] = { 0 };
		const size_t count = shadow_gfx_stats_report(&values, 3, report, ARRAYSIZE(report));
		CHECK(count == ASTATS_ID_LAST - 2); /* no process CPU, no host load */
		CHECK((report[2].id == ASTATS_ID_SENT) && (report[2].value == 290));
		CHECK((report[count - 1].id == ASTATS_ID_PERIOD_NUMBER) && (report[count - 1].value == 3));
		BOOL first = FALSE;
		for (size_t x = 0; x < count; x++)
			first =
			    first || ((report[x].id == ASTATS_ID_FRAME_ID_FIRST) && (report[x].value == 100));
		CHECK(first);
		/* a smaller array takes what fits */
		CHECK(shadow_gfx_stats_report(&values, 3, report, 4) == 4);
	}
	/* the process's CPU and the host's load, when known: in the JSON and the report */
	{
		SHADOW_GFX_VALUES cpu = values;
		cpu.hasProcessCpu = TRUE;
		cpu.processCpuMs = 4321;
		cpu.hasHostLoad = TRUE;
		cpu.hostLoadX100 = 975;
		char text[1200];
		CHECK(shadow_gfx_stats_json(&cpu, &info, text, sizeof(text)));
		CHECK(strstr(text, ",\"GFX_PROCESS_CPU_MS\":4321,\"GFX_HOST_LOAD_X100\":975,"));
		ASTATS_VALUE report[ASTATS_ID_LAST] = { 0 };
		CHECK(shadow_gfx_stats_report(&cpu, 3, report, ARRAYSIZE(report)) == ASTATS_ID_LAST);
		CHECK((report[ASTATS_ID_LAST - 1].id == ASTATS_ID_HOST_LOAD_X100) &&
		      (report[ASTATS_ID_LAST - 1].value == 975));
		UINT64 ns = 0;
		CHECK(shadow_gfx_stats_process_cpu(&ns) && (ns > 0));
#if defined(__linux__)
		UINT64 load = 0;
		CHECK(shadow_gfx_stats_host_load(&load));
#endif
	}
	/* too small a buffer is refused, not cut */
	CHECK(!shadow_gfx_stats_json(&values, &info, object, 100));

	/* nothing to average */
	SHADOW_GFX_STATS none = { 0 };
	shadow_gfx_stats_values(&none, 0, 0, 0, &values);
	CHECK((values.ackDelayAvgMs == 0) && (values.encodeAvgUs == 0) && (values.inFlightLimit == 0));
	CHECK((values.frameIdFirst == 0) && (values.frameIdLast == 0));
	/* a period that sent nothing has no frame ids, not 0 */
	CHECK(shadow_gfx_stats_json(&values, &info, object, sizeof(object)));
	CHECK(!strstr(object, "GFX_FRAME_ID_FIRST") && !strstr(object, "GFX_FRAME_ID_LAST"));
	CHECK(!strstr(object, "GFX_CAPTURE_") && !strstr(object, "GFX_ROUND_"));
	{
		/* no frame ids, capture or round times in the report either */
		ASTATS_VALUE report[ASTATS_ID_LAST] = { 0 };
		const size_t count = shadow_gfx_stats_report(&values, 1, report, ARRAYSIZE(report));
		CHECK(count == ASTATS_ID_LAST - 8);
		for (size_t x = 0; x < count; x++)
			CHECK((report[x].id != ASTATS_ID_FRAME_ID_FIRST) &&
			      (report[x].id != ASTATS_ID_CAPTURE_AVG_US) &&
			      (report[x].id != ASTATS_ID_ROUND_MAX_US));
	}
	CHECK(strstr(object, ",\"GFX_FRAME_ID_ACKED_LAST\":0}}"));

	/* the camera object goes after the counters; without one nothing changes */
	{
		SHADOW_GFX_PERIOD_INFO withCamera = info;
		withCamera.camera = "{\"sink\":\"file\",\"readers\":1,\"devices\":[]}";
		char camera[1200] = { 0 };
		CHECK(shadow_gfx_stats_json(&values, &withCamera, camera, sizeof(camera)));
		CHECK(strstr(camera, ",\"GFX_FRAME_ID_ACKED_LAST\":0},\"camera\":{\"sink\":\"file\","
		                     "\"readers\":1,\"devices\":[]}}"));
		const size_t length = strlen(camera);
		CHECK((length > 2) && (strcmp(&camera[length - 2], "]}") != 0) &&
		      (strcmp(&camera[length - 3], "]}}") == 0));
		/* the rest is the same line */
		CHECK(strncmp(camera, object, strlen(object) - 1) == 0);
		/* too small for the camera too: refused, not cut */
		CHECK(!shadow_gfx_stats_json(&values, &withCamera, camera, strlen(object) + 5));
	}

	/* the channels' traffic goes last, after the camera; without it nothing changes */
	{
		SHADOW_GFX_PERIOD_INFO withTraffic = info;
		withTraffic.camera = "{\"sink\":\"file\",\"readers\":1,\"devices\":[]}";
		withTraffic.traffic = "{\"channels\":{\"rdpdr\":{\"rx\":5,\"tx\":7}}}";
		char traffic[1400] = { 0 };
		CHECK(shadow_gfx_stats_json(&values, &withTraffic, traffic, sizeof(traffic)));
		CHECK(strstr(traffic, "\"devices\":[]},\"traffic\":{\"channels\":{\"rdpdr\":"
		                      "{\"rx\":5,\"tx\":7}}}}"));
		const size_t length = strlen(traffic);
		CHECK((length > 4) && (strcmp(&traffic[length - 4], "}}}}") == 0));
		/* too small for it: refused, not cut */
		CHECK(!shadow_gfx_stats_json(&values, &withTraffic, traffic, length));
	}

	/* a peer that is no address is left out */
	SHADOW_GFX_PERIOD_INFO odd = info;
	odd.peer = "a\"b";
	CHECK(shadow_gfx_stats_json(&values, &odd, object, sizeof(object)));
	CHECK(strstr(object, "\"peer\":null,"));
	odd.peer = "[::1]:3389";
	CHECK(shadow_gfx_stats_json(&values, &odd, object, sizeof(object)));
	CHECK(strstr(object, "\"peer\":\"[::1]:3389\","));
	return TRUE;
}

/* the peer of a loopback TCP connection is what that side's getsockname says */
static BOOL test_peer_name(void)
{
	const int listener = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(listener >= 0);
	struct sockaddr_in address = { 0 };
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	CHECK(bind(listener, (struct sockaddr*)&address, sizeof(address)) == 0);
	CHECK(listen(listener, 1) == 0);
	socklen_t length = sizeof(address);
	CHECK(getsockname(listener, (struct sockaddr*)&address, &length) == 0);
	const int c = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(c >= 0);
	CHECK(connect(c, (struct sockaddr*)&address, sizeof(address)) == 0);
	const int s = accept(listener, nullptr, nullptr);
	CHECK(s >= 0);
	struct sockaddr_in local = { 0 };
	length = sizeof(local);
	CHECK(getsockname(c, (struct sockaddr*)&local, &length) == 0);
	char expected[64];
	(void)snprintf(expected, sizeof(expected), "127.0.0.1:%u", (unsigned)ntohs(local.sin_port));
	char name[64];
	CHECK(shadow_stats_ipc_peer_name(s, name, sizeof(name)));
	const BOOL same = strcmp(name, expected) == 0;
	CHECK(!shadow_stats_ipc_peer_name(listener, name, sizeof(name))); /* not connected */
	close(s);
	close(c);
	close(listener);
	CHECK(same);
	return TRUE;
}

/* ISO 8601 with the offset, in two zones */
static BOOL test_local_time(void)
{
	char text[64] = { 0 };
	const char* old = getenv("TZ");
	char* saved = old ? strdup(old) : nullptr;
	BOOL ok = TRUE;
	(void)setenv("TZ", "UTC0", 1);
	tzset();
	ok = ok && shadow_gfx_stats_local_time(1763739065123ull, text, sizeof(text)) &&
	     (strcmp(text, "2025-11-21T15:31:05+00:00") == 0);
	(void)setenv("TZ", "EST5", 1);
	tzset();
	ok = ok && shadow_gfx_stats_local_time(1763739065123ull, text, sizeof(text)) &&
	     (strcmp(text, "2025-11-21T10:31:05-05:00") == 0);
	ok = ok && !shadow_gfx_stats_local_time(1763739065123ull, text, 20);
	if (!ok)
		(void)fprintf(stderr, "local time: %s\n", text);
	if (saved)
		(void)setenv("TZ", saved, 1);
	else
		(void)unsetenv("TZ");
	tzset();
	free(saved);
	return ok;
}

int TestShadowStatsIpc(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	const char* base = getenv("TMPDIR");
	(void)snprintf(dir, sizeof(dir), "%s/TestShadowStatsIpc.XXXXXX",
	               (base && *base) ? base : "/tmp");
	if (!mkdtemp(dir))
		return -1;

	const BOOL ok = test_json() && test_first_and_newest() && test_slow_reader() &&
	                test_too_many_readers() && test_paths() && test_default_path() &&
	                test_clients() && test_peer_name() &&
	                test_local_time();
	(void)rmdir(dir);
	return ok ? 0 : -1;
}
#endif
