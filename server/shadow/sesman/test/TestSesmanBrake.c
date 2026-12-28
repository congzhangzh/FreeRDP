#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../sesman_start.h"

/* what systemd-run --wait (systemd 262) writes; each start notes itself in $1/starts, and a good
 * server's socket is the file $1/socket */
#define NOTE "echo x >> \"$1/starts\"; "
#define UNIT \
	"printf 'Running as unit: freerdp-sesman-shadow-gnome.service; invocation ID: eb02\\n'; "
#define OVER                                                                              \
	"printf '          Finished with result: exit-code\nMain processes terminated with: " \
	"code=exited, status=255/EXCEPTION\n'; exit 255"
#define BAD NOTE UNIT OVER
#define BAD_SLOW NOTE UNIT "sleep 0.5; " OVER
#define GOOD NOTE UNIT "sleep 1; echo x > \"$1/socket\"; exec sleep 60"
/* the old unit is gone at the third try */
#define LATER                                                                                   \
	NOTE "[ $(wc -l < \"$1/starts\") -ge 3 ] || { printf 'Failed to start transient service "   \
	     "unit: Unit freerdp-sesman-shadow-gnome.service was already loaded or has a fragment " \
	     "file.\\n'; exit 1; }; " UNIT "echo x > \"$1/socket\"; exec sleep 60"

#define UID 1000

static char dir[300]; /* of this case */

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

static const char* in_dir(const char* name)
{
	static char path[400];
	(void)snprintf(path, sizeof(path), "%s/%s", dir, name);
	return path;
}

static int connect_file(void* context)
{
	(void)context;
	return open(in_dir("socket"), O_RDONLY | O_CLOEXEC);
}

static long starts(void)
{
	struct stat st = { 0 };
	return (stat(in_dir("starts"), &st) == 0) ? (long)(st.st_size / 2) : 0;
}

/* one connection: is it in, and after how long */
static int connection(const char* script, uid_t uid, int seconds, double* took)
{
	char text[1024];
	(void)snprintf(text, sizeof(text), "%s", script);
	char* argv[] = { "sh", "-c", text, "sh", dir, NULL };
	char reason[256] = { 0 };
	const double start = now();
	SesmanBrake brake;
	sesman_brake_open(&brake, dir, uid);
	const int fd =
	    sesman_start_wait(argv, connect_file, NULL, seconds, &brake, reason, sizeof(reason));
	sesman_brake_close(&brake);
	*took = now() - start;
	(void)fprintf(stderr, "%s: %s after %.2f s: %s\n", strrchr(dir, '/') + 1,
	              (fd >= 0) ? "in" : "not in", *took, reason);
	if (fd >= 0)
		close(fd);
	return fd >= 0;
}

static int near(double took, double from)
{
	/* room for a slow machine, but never as much as the shortest delay where none is due */
	return (took >= from - 0.02) && (took < from + ((from > 0) ? 3 : 0.95));
}

/* 0, then 1, 2, 4, 8, 10 s between the starts; another user does not wait */
static int case_delays(void)
{
	static const double wait[] = { 0, 1, 2, 4, 8, 10 };
	int ok = 1;
	double took = 0;
	for (size_t x = 0; x < sizeof(wait) / sizeof(wait[0]); x++)
	{
		ok &= check("a bad server", !connection(BAD, UID, 60, &took));
		ok &= check("the delay", near(took, wait[x]));
	}
	ok &= check("another user", !connection(BAD, UID + 1, 60, &took) && near(took, 0));
	return ok & check("each started once", starts() == 7);
}

static int ten(const char* script, int in, double from)
{
	int ok = 1;
	pid_t pids[10];
	for (size_t x = 0; x < 10; x++)
	{
		pids[x] = fork();
		if (pids[x] == 0)
		{
			double took = 0;
			const int got = connection(script, UID, 60, &took);
			_exit(((got == in) && near(took, from)) ? 0 : 1);
		}
	}
	for (size_t x = 0; x < 10; x++)
	{
		int status = 0;
		ok &= check("one of ten", (waitpid(pids[x], &status, 0) == pids[x]) && (status == 0));
	}
	return ok & check("one start for ten", starts() == 1);
}

static int case_ten_good(void)
{
	return ten(GOOD, 1, 1);
}

static int case_ten_bad(void)
{
	/* all ten come while the first one's server still tries */
	return ten(BAD_SLOW, 0, 0.5);
}

static int case_reset(void)
{
	double took = 0;
	int ok = check("bad 1", !connection(BAD, UID, 60, &took) && near(took, 0));
	ok &= check("bad 2", !connection(BAD, UID, 60, &took) && near(took, 1));
	/* repaired: in after the delay and the server's own second */
	ok &= check("good", connection(GOOD, UID, 60, &took) && near(took, 3));
	ok &= check("no socket", unlink(in_dir("socket")) == 0);
	return ok & check("no delay after it", !connection(BAD, UID, 60, &took) && near(took, 0));
}

/* an update: the old server is not gone yet. That is no failed start */
static int case_old_unit(void)
{
	double took = 0;
	int ok = check("in at the third try", connection(LATER, UID, 60, &took) && near(took, 2));
	ok &= check("no socket", unlink(in_dir("socket")) == 0);
	/* never started and never answered count as little */
	ok &= check("not started", !connection("exit 1", UID, 2, &took) && near(took, 2));
	ok &= check("no answer", !connection(UNIT "exec sleep 60", UID, 2, &took) && near(took, 2));
	return ok & check("no delay after it", !connection(BAD, UID, 60, &took) && near(took, 0));
}

/* the one that holds the lock dies; one that holds it for good blocks nobody for good */
static int case_holder(void)
{
	SesmanBrake brake;
	double took = 0;
	int ready[2];
	if (pipe(ready) < 0)
		return 0;
	const pid_t pid = fork();
	if (pid == 0)
	{
		sesman_brake_open(&brake, dir, UID);
		if (sesman_brake_state(&brake) == SESMAN_BRAKE_GO)
			(void)!write(ready[1], "x", 1);
		(void)pause();
		_exit(0);
	}
	char c = 0;
	int ok = check("held", read(ready[0], &c, 1) == 1);
	ok &= check("the time is over", !connection(GOOD, UID, 2, &took) && near(took, 2));
	ok &= check("no start of its own", starts() == 0);
	(void)kill(pid, SIGKILL);
	(void)waitpid(pid, NULL, 0);
	return ok & check("in after its death", connection(GOOD, UID, 60, &took) && near(took, 1));
}

static int put(const char* name, const char* text)
{
	FILE* f = fopen(in_dir(name), "w");
	if (!f)
		return 0;
	const int ok = fputs(text, f) >= 0;
	return (fclose(f) == 0) && ok;
}

/* a file that says nonsense, one from a time to come, a link: nobody waits */
static int case_file(void)
{
	double took = 0;
	int ok = check("write", put("start-1000", "what is this"));
	ok &= check("nonsense", !connection(BAD, UID, 60, &took) && near(took, 0));
	ok &= check("write", put("start-1000", "5 99999999999999\n"));
	ok &= check("a time to come", !connection(BAD, UID, 60, &took) && near(took, 0));

	struct stat st = { 0 };
	ok &= check("ours only", (stat(in_dir("start-1000"), &st) == 0));
	ok &= check("write", put("target", "keep"));
	char target[400];
	(void)snprintf(target, sizeof(target), "%s", in_dir("target"));
	ok &= check("link", symlink(target, in_dir("start-1001")) == 0);
	ok &= check("a link is no brake", !connection(BAD, UID + 1, 60, &took) && near(took, 0));
	ok &= check("nor written to", (stat(target, &st) == 0) && (st.st_size == 4));

	/* made by the brake: nobody else reads or writes it */
	ok &= check("another", !connection(BAD, UID + 2, 60, &took));
	return ok &
	       check("mode", (stat(in_dir("start-1002"), &st) == 0) && ((st.st_mode & 0777) == 0600));
}

int TestSesmanBrake(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	static const struct
	{
		const char* name;
		int (*run)(void);
	} cases[] = { { "delays", case_delays },     { "ten-good", case_ten_good },
		          { "ten-bad", case_ten_bad },   { "reset", case_reset },
		          { "old-unit", case_old_unit }, { "holder", case_holder },
		          { "file", case_file } };
	const size_t count = sizeof(cases) / sizeof(cases[0]);
	pid_t pids[sizeof(cases) / sizeof(cases[0])];
	int ok = 1;

	const char* tmp = getenv("TMPDIR");
	char root[256];
	(void)snprintf(root, sizeof(root), "%s/TestSesmanBrake.XXXXXX", tmp ? tmp : "/tmp");
	if (!check("mkdtemp", mkdtemp(root) != NULL))
		return -1;

	/* side by side: the longest takes 25 s */
	for (size_t x = 0; x < count; x++)
	{
		(void)snprintf(dir, sizeof(dir), "%s/%s", root, cases[x].name);
		ok &= check("mkdir", mkdir(dir, 0700) == 0);
		pids[x] = fork();
		if (pids[x] == 0)
			_exit(cases[x].run() ? 0 : 1);
	}
	static const char* const files[] = { "starts",     "socket",     "target",
		                                 "start-1000", "start-1001", "start-1002" };
	for (size_t x = 0; x < count; x++)
	{
		int status = 0;
		ok &= check(cases[x].name, (waitpid(pids[x], &status, 0) == pids[x]) && (status == 0));
		(void)snprintf(dir, sizeof(dir), "%s/%s", root, cases[x].name);
		for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); f++)
			(void)unlink(in_dir(files[f]));
		(void)rmdir(dir);
	}
	(void)rmdir(root);
	return ok ? 0 : -1;
}
