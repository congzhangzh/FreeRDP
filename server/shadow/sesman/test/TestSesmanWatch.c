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

/* what systemd-run --wait (systemd 262) writes; $1 is the case's directory. Its files say what is
 * there: "socket" a server that answers, "desktop" the desktop, "unit" the server's unit */
#define NOTE "echo x >> \"$1/starts\"; "
#define UNIT                                               \
	NOTE "echo x > \"$1/unit\"; printf 'Running as unit: " \
	     "freerdp-sesman-shadow-gnome.service\\n'; "
#define OVER                                                                                \
	"rm -f \"$1/unit\"; printf '          Finished with result: exit-code\nMain processes " \
	"terminated with: code=exited, status=255/EXCEPTION\n'; exit 255"
/* the unit ends after 0.5 s, and systemd-run, cut off from the bus, does not say so: it stays, or
 * goes without a word */
#define CUT_OFF_STAYS UNIT "sleep 0.5; rm -f \"$1/unit\"; exec sleep 60"
#define CUT_OFF_GOES UNIT "sleep 0.5; rm -f \"$1/unit\""
/* cut off before it could say that it started one; the second one is good */
#define CUT_OFF_EARLY                                                                  \
	NOTE "[ $(wc -l < \"$1/starts\") -ge 2 ] || exec sleep 60; echo x > \"$1/unit\"; " \
	     "echo x > \"$1/socket\"; exec sleep 60"
#define SLOW UNIT "sleep 4; echo x > \"$1/socket\"; exec sleep 60"
#define SLOW_CUT_OFF UNIT "(sleep 4; echo x > \"$1/socket\") &"
#define BAD UNIT OVER
#define HANGS UNIT "exec sleep 60"

#define UID 1000
#define LOOKS 0.5 /* s, for the desktop of a server that has ended */

static char dir[300]; /* of this case */
static char why[256]; /* the last connection was refused */

static int check(const char* what, int ok)
{
	if (!ok)
		(void)fprintf(stderr, "%s: %s: failed\n", strrchr(dir, '/') ? strrchr(dir, '/') + 1 : "-",
		              what);
	return ok;
}

static double now(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + ((double)ts.tv_nsec / 1e9);
}

static const char* in_dir(const char* name)
{
	static char path[400];
	(void)snprintf(path, sizeof(path), "%s/%s", dir, name);
	return path;
}

static int put(const char* name)
{
	const int fd = open(in_dir(name), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	return (fd >= 0) && (close(fd) == 0);
}

static int connect_file(void* context)
{
	(void)context;
	return open(in_dir("socket"), O_RDONLY | O_CLOEXEC);
}

static bool desktop(void* context)
{
	(void)context;
	return access(in_dir("desktop"), F_OK) == 0;
}

static SesmanUnitState unit(void* context)
{
	(void)context;
	return (access(in_dir("unit"), F_OK) == 0) ? SESMAN_UNIT_THERE : SESMAN_UNIT_GONE;
}

static SesmanUnitState unit_unknown(void* context)
{
	(void)context;
	return SESMAN_UNIT_UNKNOWN;
}

/* asked to end the server that was started here */
static int stopped = 0;

static void stop(void* context)
{
	(void)context;
	stopped++;
}

static long starts(void)
{
	struct stat st = { 0 };
	return (stat(in_dir("starts"), &st) == 0) ? (long)(st.st_size / 2) : 0;
}

static int connection(const char* script, SesmanUnitState (*look)(void*), int seconds, double* took)
{
	char text[1024];
	(void)snprintf(text, sizeof(text), "%s", script);
	char* argv[] = { "sh", "-c", text, "sh", dir, NULL };
	char* reason = why;
	const SesmanStartWatch watch = { .desktop = desktop, .unit = look, .stop = stop };
	const double start = now();
	SesmanBrake brake;
	sesman_brake_open(&brake, dir, UID);
	const int fd =
	    sesman_start_watch(argv, connect_file, NULL, &watch, seconds, &brake, reason, sizeof(why));
	sesman_brake_close(&brake);
	*took = now() - start;
	(void)fprintf(stderr, "%s: %d after %.2f s: %s\n", strrchr(dir, '/') + 1, (fd >= 0) ? 0 : fd,
	              *took, reason);
	if (fd >= 0)
		close(fd);
	return (fd >= 0) ? 0 : fd;
}

static int within(double took, double from, double to)
{
	return (took >= from - 0.02) && (took < to);
}

/* the unit is over and systemd-run does not say so: seen, and a failed start like any other */
static int cut_off(const char* script)
{
	double took = 0;
	int ok = check("not in", connection(script, unit, 20, &took) == -1);
	ok &= check("not the whole time", within(took, 0.5, 5));
	ok &= check("not in again", connection(BAD, unit, 20, &took) == -1);
	return ok & check("it counted: a delay of 1 s", within(took, 0.5, 5) && (starts() == 2));
}

static int case_cut_off_stays(void)
{
	return cut_off(CUT_OFF_STAYS);
}

static int case_cut_off_goes(void)
{
	return cut_off(CUT_OFF_GOES);
}

static int case_cut_off_early(void)
{
	double took = 0;
	int ok = check("in with the second", connection(CUT_OFF_EARLY, unit, 20, &took) == 0);
	return ok & check("soon", within(took, 0, 12) && (starts() == 2));
}

/* a slow start keeps its time, also when the user's manager does not answer */
static int case_slow(void)
{
	double took = 0;
	int ok = check("in", connection(SLOW, unit, 20, &took) == 0);
	ok &= check("after its 4 s", within(took, 4, 8) && (starts() == 1));
	ok &= check("no socket", unlink(in_dir("socket")) == 0);
	ok &= check("in, cut off", connection(SLOW_CUT_OFF, unit, 20, &took) == 0);
	ok &= check("after its 4 s, cut off", within(took, 4, 8) && (starts() == 2));
	return ok;
}

static int case_unknown(void)
{
	double took = 0;
	return check("the whole time",
	             (connection(CUT_OFF_STAYS, unit_unknown, 3, &took) == -1) && within(took, 3, 5));
}

/* the desktop goes while its server starts: known at once, no failed start, nobody else waits */
static int desktop_goes(const char* script)
{
	const pid_t pid = fork();
	if (pid == 0)
	{
		(void)usleep(700000);
		_exit(unlink(in_dir("desktop")) == 0 ? 0 : 1);
	}
	double took = 0;
	int ok = check("no desktop", connection(script, unit, 20, &took) == SESMAN_START_NO_DESKTOP);
	ok &= check("at once", within(took, 0.6, 2.5));
	ok &= check("its server is ended", stopped == 1);
	int status = 0;
	ok &= check("it went", (waitpid(pid, &status, 0) == pid) && (status == 0));
	ok &= check("a new desktop", put("desktop"));
	const long before = starts();
	ok &= check("a server for it", connection(BAD, unit, 20, &took) == -1);
	return ok & check("no delay", within(took, 0, 0.95) && (starts() == before + 1));
}

static int case_desktop_goes(void)
{
	return desktop_goes(HANGS);
}

/* its server ends with it, before it is seen */
static int case_desktop_goes_server_first(void)
{
	double took = 0;
	int ok = check("no desktop",
	               connection(NOTE "rm -f \"$1/desktop\"; printf 'Running as unit: x\\n'; " OVER,
	                          unit, 20, &took) == SESMAN_START_NO_DESKTOP);
	ok &= check("nothing to end", stopped == 0);
	ok &= check("a new desktop", put("desktop"));
	ok &= check("a server for it", connection(BAD, unit, 20, &took) == -1);
	return ok & check("no delay", within(took, 0, 0.95) && (starts() == 2));
}

/* a desktop lets go of the bus a moment before its process ends: its server is over first */
static int case_desktop_goes_after_server(void)
{
	double took = 0;
	int ok = check("no desktop",
	               connection(UNIT "(sleep 0.15; rm -f \"$1/desktop\") >/dev/null 2>&1 & " OVER,
	                          unit, 20, &took) == SESMAN_START_NO_DESKTOP);
	ok &= check("nothing to end", stopped == 0);
	ok &= check("a new desktop", put("desktop"));
	ok &= check("a server for it", connection(BAD, unit, 20, &took) == -1);
	return ok & check("no delay", within(took, 0, 0.95) && (starts() == 2));
}

/* a server that cannot start, and its desktop stays: refused with the server's own reason, and it
 * counts, once the desktop was looked at */
static int case_desktop_stays(void)
{
	double took = 0;
	int ok = check("not in", connection(BAD, unit, 20, &took) == -1);
	ok &= check("after the look, and soon", within(took, LOOKS, 0.95));
	ok &= check("its own reason", strcmp(why, "code=exited, status=255/EXCEPTION") == 0);
	ok &= check("not in again", connection(BAD, unit, 20, &took) == -1);
	return ok &
	       check("it counted: a delay of 1 s", within(took, 1 + LOOKS - 0.1, 5) && (starts() == 2));
}

/* another connection holds the lock and starts a server for that desktop: this one sees it too */
static int case_desktop_goes_waiting(void)
{
	SesmanBrake brake;
	sesman_brake_open(&brake, dir, UID);
	int ok = check("held", sesman_brake_state(&brake) == SESMAN_BRAKE_GO);
	ok &= check("it goes", unlink(in_dir("desktop")) == 0);
	double took = 0;
	ok &= check("no desktop", connection(HANGS, unit, 5, &took) == SESMAN_START_NO_DESKTOP);
	ok &= check("at once, nothing started", within(took, 0, 1) && (starts() == 0));
	/* that server is the other connection's, or an old one that still tells its clients */
	ok &= check("not ours to end", stopped == 0);
	sesman_brake_close(&brake);
	return ok;
}

/* the old server of that desktop still tells its clients why it ends: it is let to */
static int case_desktop_goes_old_server(void)
{
	const pid_t pid = fork();
	if (pid == 0)
	{
		(void)usleep(700000);
		_exit(unlink(in_dir("desktop")) == 0 ? 0 : 1);
	}
	double took = 0;
	int ok =
	    check("no desktop",
	          connection(NOTE "printf 'Failed to start transient service unit: Unit "
	                          "freerdp-sesman-shadow-gnome.service was already loaded or has a "
	                          "fragment file.\\n'; exit 1",
	                     unit, 20, &took) == SESMAN_START_NO_DESKTOP);
	int status = 0;
	ok &= check("it went", (waitpid(pid, &status, 0) == pid) && (status == 0));
	return ok & check("the old one is let alone", (stopped == 0) && (starts() == 1));
}

static int case_unit_text(void)
{
	int ok = check("active", sesman_unit_parse("active\n") == SESMAN_UNIT_THERE);
	ok &= check("activating", sesman_unit_parse("activating\n") == SESMAN_UNIT_THERE);
	ok &= check("deactivating", sesman_unit_parse("deactivating\n") == SESMAN_UNIT_THERE);
	ok &= check("inactive", sesman_unit_parse("inactive\n") == SESMAN_UNIT_GONE);
	ok &= check("failed", sesman_unit_parse("failed\n") == SESMAN_UNIT_GONE);
	ok &= check("nothing", sesman_unit_parse("") == SESMAN_UNIT_UNKNOWN);
	return ok & check("no bus", sesman_unit_parse("Failed to connect to user scope bus via machine "
	                                              "transport: inactive\n") == SESMAN_UNIT_UNKNOWN);
}

int TestSesmanWatch(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	static const struct
	{
		const char* name;
		int (*run)(void);
	} cases[] = { { "cut-off-stays", case_cut_off_stays },
		          { "cut-off-goes", case_cut_off_goes },
		          { "cut-off-early", case_cut_off_early },
		          { "slow", case_slow },
		          { "unknown", case_unknown },
		          { "desktop-goes", case_desktop_goes },
		          { "desktop-goes-server-first", case_desktop_goes_server_first },
		          { "desktop-goes-after-server", case_desktop_goes_after_server },
		          { "desktop-stays", case_desktop_stays },
		          { "desktop-goes-waiting", case_desktop_goes_waiting },
		          { "desktop-goes-old-server", case_desktop_goes_old_server },
		          { "unit-text", case_unit_text } };
	const size_t count = sizeof(cases) / sizeof(cases[0]);
	pid_t pids[sizeof(cases) / sizeof(cases[0])];
	int ok = 1;

	const char* tmp = getenv("TMPDIR");
	char root[256];
	(void)snprintf(root, sizeof(root), "%s/TestSesmanWatch.XXXXXX", tmp ? tmp : "/tmp");
	if (!check("mkdtemp", mkdtemp(root) != NULL))
		return -1;

	/* side by side */
	for (size_t x = 0; x < count; x++)
	{
		(void)snprintf(dir, sizeof(dir), "%s/%s", root, cases[x].name);
		ok &= check("mkdir", (mkdir(dir, 0700) == 0) && put("desktop"));
		pids[x] = fork();
		if (pids[x] == 0)
			_exit(cases[x].run() ? 0 : 1);
	}
	static const char* const files[] = { "starts", "socket", "desktop", "unit", "start-1000" };
	for (size_t x = 0; x < count; x++)
	{
		int status = 0;
		(void)snprintf(dir, sizeof(dir), "%s/%s", root, cases[x].name);
		const int good = (waitpid(pids[x], &status, 0) == pids[x]) && (status == 0);
		(void)fprintf(stderr, "case %s: %s\n", cases[x].name, good ? "ok" : "FAILED");
		ok &= good;
		for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); f++)
			(void)unlink(in_dir(files[f]));
		(void)rmdir(dir);
	}
	(void)rmdir(root);
	return ok ? 0 : -1;
}
