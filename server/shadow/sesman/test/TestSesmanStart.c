#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../sesman_start.h"

/* what systemd-run --wait (systemd 262) writes */
#define UNIT \
	"Running as unit: freerdp-sesman-shadow-gnome.service; invocation ID: eb020e7f1a734638\n"
#define OVER                                                              \
	"          Finished with result: exit-code\n"                         \
	"Main processes terminated with: code=exited, status=255/EXCEPTION\n" \
	"               Service runtime: 46ms\n"
#define THERE                                                                               \
	"Failed to start transient service unit: Unit freerdp-sesman-shadow-gnome.service was " \
	"already "                                                                              \
	"loaded or has a fragment file.\n"

static int check(const char* what, int ok)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok;
}

static double now(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + ((double)ts.tv_nsec / 1e9);
}

/* a server whose socket is there from a time on (0: never) */
static int connect_from(void* context)
{
	const double* from = context;
	return ((*from > 0) && (now() >= *from)) ? open("/dev/null", O_RDONLY | O_CLOEXEC) : -1;
}

typedef struct
{
	const char* name;
	const char* script; /* systemd-run, $1 is a file of its own */
	double socket;      /* seconds until the socket is there, 0: never */
	int limit;
	int in; /* the client gets in */
	double from;
	double to; /* when the wait is over */
	const char* reason;
} Case;

static const Case cases[] = {
	{ "ends at once", "printf '" UNIT OVER "'; exit 255", 0, 30, 0, 0, 1,
	  "code=exited, status=255/EXCEPTION" },
	{ "ends after 3 s", "printf '" UNIT "'; sleep 3; printf '" OVER "'; exit 255", 0, 30, 0, 3, 4,
	  "code=exited, status=255/EXCEPTION" },
	{ "slow but good, 20 s", "printf '" UNIT "'; exec sleep 60", 20, 40, 1, 20, 21, NULL },
	/* another connection started a server while ours ended */
	{ "ended, a socket is there", "printf '" UNIT "'; sleep 0.2; printf '" OVER "'", 0.1, 30, 1,
	  0.1, 1, NULL },
	/* the old unit is not gone yet: asked again, then up */
	{ "started at the third try",
	  "echo x >> \"$1\"; [ $(wc -l < \"$1\") -ge 3 ] || { printf '" THERE
	  "'; exit 1; }; printf '" UNIT "'; exec sleep 60",
	  3, 30, 1, 3, 4, NULL },
	{ "never started", "printf '" THERE "'; exit 1", 0, 3, 0, 3, 4,
	  "Failed to start transient service unit: Unit freerdp-sesman-shadow-gnome.service was "
	  "already "
	  "loaded or has a fragment file." },
	/* systemd-run lost its connection: the unit may be up, its socket decides */
	{ "systemd-run gone, server good", "printf '" UNIT "'; exit 1", 3, 30, 1, 3, 4, NULL },
	{ "runs, no socket", "printf '" UNIT "'; exec sleep 60", 0, 3, 0, 3, 4,
	  "no answer within 3 s" },
};

/* systemd-run is ended with the wait: no sleep of ours may be left */
static int run_case(const Case* c, const char* file)
{
	char script[1024];
	(void)snprintf(script, sizeof(script), "%s", c->script);
	char* argv[] = { "sh", "-c", script, "sh", (char*)file, NULL };
	char reason[256] = { 0 };
	const double start = now();
	double socket = (c->socket > 0) ? start + c->socket : 0;
	SesmanBrake brake = { .fd = -1 }; /* none here, see TestSesmanBrake */
	const int fd =
	    sesman_start_wait(argv, connect_from, &socket, c->limit, &brake, reason, sizeof(reason));
	const double took = now() - start;

	int ok = check("in or not", (fd >= 0) == c->in);
	ok &= check("time", (took >= c->from) && (took < c->to));
	if (c->reason)
		ok &= check("reason", strcmp(reason, c->reason) == 0);
	ok &= check("nothing left", (waitpid(-1, NULL, WNOHANG) < 0) && (errno == ECHILD));
	(void)fprintf(stderr, "%s: %s after %.2f s, %s: %s\n", c->name, (fd >= 0) ? "in" : "not in",
	              took, reason, ok ? "ok" : "FAILED");
	if (fd >= 0)
		close(fd);
	return ok;
}

int TestSesmanStart(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int ok = 1;

	ok &= check("ended", sesman_start_parse(UNIT OVER) == SESMAN_START_ENDED);
	ok &= check("not started", sesman_start_parse(THERE) == SESMAN_START_NOT_STARTED);
	ok &= check("nothing said", sesman_start_parse("") == SESMAN_START_NOT_STARTED);
	ok &= check("unknown", sesman_start_parse(UNIT) == SESMAN_START_UNKNOWN);

	char reason[64];
	sesman_start_reason(UNIT "Finished with result: signal\nMain processes terminated with: "
	                         "code=killed, status=9/KILL\n",
	                    reason, sizeof(reason));
	ok &= check("a signal", strcmp(reason, "code=killed, status=9/KILL") == 0);
	sesman_start_reason(UNIT "Finished with result: timeout\n", reason, sizeof(reason));
	ok &= check("a result only", strcmp(reason, "timeout") == 0);
	sesman_start_reason("", reason, sizeof(reason));
	ok &= check("no text", reason[0] == '\0');

	/* side by side: the longest takes 20 s */
	const char* tmp = getenv("TMPDIR");
	char dir[256];
	(void)snprintf(dir, sizeof(dir), "%s/TestSesmanStart.XXXXXX", tmp ? tmp : "/tmp");
	if (!check("mkdtemp", mkdtemp(dir) != NULL))
		return -1;
	const size_t count = sizeof(cases) / sizeof(cases[0]);
	pid_t pids[sizeof(cases) / sizeof(cases[0])];
	for (size_t x = 0; x < count; x++)
	{
		pids[x] = fork();
		if (pids[x] == 0)
		{
			char file[300];
			(void)snprintf(file, sizeof(file), "%s/%zu", dir, x);
			const int good = run_case(&cases[x], file);
			(void)unlink(file);
			_exit(good ? 0 : 1);
		}
		ok &= check("fork", pids[x] > 0);
	}
	for (size_t x = 0; x < count; x++)
	{
		int status = 0;
		if (pids[x] > 0)
			ok &= check(cases[x].name, (waitpid(pids[x], &status, 0) == pids[x]) &&
			                               WIFEXITED(status) && (WEXITSTATUS(status) == 0));
	}
	(void)rmdir(dir);
	return ok ? 0 : -1;
}
