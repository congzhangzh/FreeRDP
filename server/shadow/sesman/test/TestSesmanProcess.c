#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../sesman_brake.h"
#include "../sesman_process.h"

static char root[256];

static int check(const char* what, int ok)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok;
}

/* the first lines of a real /proc/<pid>/status (Linux 7.2) */
static int put_ns(int pid, const char* name, const char* state, unsigned real, unsigned effective,
                  const char* ns)
{
	char path[400];
	(void)snprintf(path, sizeof(path), "%s/%d", root, pid);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/%d/status", root, pid);
	FILE* f = fopen(path, "w");
	if (!f)
		return 0;
	(void)fprintf(f,
	              "Name:\t%s\nUmask:\t0022\nState:\t%s\nTgid:\t%d\nNgid:\t0\nPid:\t%d\n"
	              "PPid:\t1\nTracerPid:\t0\nUid:\t%u\t%u\t%u\t%u\nGid:\t1000\t1000\t1000\t1000\n"
	              "FDSize:\t256\nGroups:\t27 1000 \n%s",
	              name, state, pid, pid, real, effective, effective, effective, ns);
	return fclose(f) == 0;
}

static int put(int pid, const char* name, const char* state, unsigned real, unsigned effective)
{
	char ns[64];
	(void)snprintf(ns, sizeof(ns), "NStgid:\t%d\nNSpid:\t%d\n", pid, pid);
	return put_ns(pid, name, state, real, effective, ns);
}

static void drop(int pid)
{
	char path[400];
	(void)snprintf(path, sizeof(path), "%s/%d/status", root, pid);
	(void)unlink(path);
	(void)snprintf(path, sizeof(path), "%s/%d", root, pid);
	(void)rmdir(path);
}

static int test_process(void)
{
	int ok = check("none", sesman_process_find(root, 1000, "gnome-shell") == 0);
	ok &= check("put", put(10, "gnome-shell-cal", "S (sleeping)", 1000, 1000) &&
	                       put(11, "gnome-shell", "S (sleeping)", 120, 120));
	ok &=
	    check("another program, another user", sesman_process_find(root, 1000, "gnome-shell") == 0);
	ok &= check("put", put(12, "gnome-shell", "R (running)", 1000, 0));
	ok &= check("the user's", sesman_process_find(root, 1000, "gnome-shell") == 12);
	ok &= check("it is", sesman_process_is(root, 12, 1000, "gnome-shell"));
	ok &= check("not the user's", !sesman_process_is(root, 11, 1000, "gnome-shell"));
	/* it has ended, and its parent has not looked yet: no desktop to share */
	ok &= check("put", put(12, "gnome-shell", "Z (zombie)", 1000, 1000));
	ok &= check("a zombie is none", sesman_process_find(root, 1000, "gnome-shell") == 0);
	ok &= check("nor is it", !sesman_process_is(root, 12, 1000, "gnome-shell"));
	/* a container's, with the same user number: not this computer's desktop */
	ok &= check("put", put_ns(12, "gnome-shell", "S (sleeping)", 1000, 1000,
	                          "NStgid:\t12\t1\nNSpid:\t12\t1\n"));
	ok &= check("a container's is none", sesman_process_find(root, 1000, "gnome-shell") == 0);
	ok &= check("nor is it the user's", !sesman_process_is(root, 12, 1000, "gnome-shell"));
	ok &= check("put", put(13, "gnome-shell", "S (sleeping)", 1000, 1000));
	ok &= check("the one beside it is", sesman_process_find(root, 1000, "gnome-shell") == 13);
	drop(13);
	/* a kernel without PID namespaces */
	ok &= check("put", put_ns(12, "gnome-shell", "S (sleeping)", 1000, 1000, ""));
	ok &= check("no such line", sesman_process_find(root, 1000, "gnome-shell") == 12);
	/* the number belongs to another program by now */
	ok &= check("put", put(12, "bash", "S (sleeping)", 1000, 1000));
	ok &= check("another one", !sesman_process_is(root, 12, 1000, "gnome-shell"));
	ok &= check("gone", !sesman_process_is(root, 13, 1000, "gnome-shell"));
	ok &= check("no number", !sesman_process_is(root, 0, 1000, "gnome-shell"));
	for (int pid = 10; pid <= 12; pid++)
		drop(pid);
	return ok;
}

static int test_output(void)
{
	char text[16];
	char* lines[] = { "sh", "-c", "echo inactive; echo no >&2; echo active; exit 3", NULL };
	int ok = check("both lines", sesman_process_output(lines, 5000, text, sizeof(text)) &&
	                                 (strcmp(text, "inactive\nactive") == 0));
	char* none[] = { "/no/such/program", NULL };
	ok &= check("no program",
	            sesman_process_output(none, 5000, text, sizeof(text)) && (text[0] == '\0'));
	char* hangs[] = { "sleep", "30", NULL };
	const uint64_t start = sesman_brake_now();
	ok &= check("hangs", !sesman_process_output(hangs, 300, text, sizeof(text)));
	const uint64_t took = sesman_brake_now() - start;
	ok &= check("not waited for", (took >= 300) && (took < 3000));
	return ok & check("nor left behind", waitpid(-1, NULL, WNOHANG) < 0);
}

int TestSesmanProcess(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	const char* tmp = getenv("TMPDIR");
	(void)snprintf(root, sizeof(root), "%s/TestSesmanProcess.XXXXXX", tmp ? tmp : "/tmp");
	if (!check("mkdtemp", mkdtemp(root) != NULL))
		return -1;
	int ok = test_process();
	ok &= test_output();
	(void)rmdir(root);
	return ok ? 0 : -1;
}
