#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../sesman_peer.h"

static int check(const char* what, int ok)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok;
}

/* the start of a real /proc/<pid>/status, with the given state and CoreDumping line */
static void status_text(char* out, size_t size, const char* state, const char* dumping)
{
	(void)snprintf(out, size,
	               "Name:\tfreerdp-shadow-\nUmask:\t0002\nState:\t%s\nTgid:\t4242\nPid:\t4242\n"
	               "PPid:\t1900\nUid:\t1000\t1000\t1000\t1000\nGroups:\t24 27 1000 \n"
	               "VmRSS:\t  512000 kB\n%sThreads:\t42\n",
	               state, dumping);
}

static int write_status(const char* root, int pid, const char* text)
{
	char path[512];
	(void)snprintf(path, sizeof(path), "%s/%d", root, pid);
	if ((mkdir(path, 0700) < 0) && (errno != EEXIST))
		return 0;
	(void)snprintf(path, sizeof(path), "%s/%d/status", root, pid);
	FILE* f = fopen(path, "w");
	if (!f)
		return 0;
	const int ok = fputs(text, f) >= 0;
	return (fclose(f) == 0) && ok;
}

int TestSesmanPeer(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int ok = 1;
	char text[1024];

	/* the text: a crashed server writing its dump is not "running" */
	status_text(text, sizeof(text), "S (sleeping)", "CoreDumping:\t0\n");
	ok &= check("running", sesman_peer_parse(text) == SESMAN_PEER_RUNNING);
	status_text(text, sizeof(text), "D (disk sleep)", "CoreDumping:\t1\n");
	ok &= check("dumping", sesman_peer_parse(text) == SESMAN_PEER_DUMPING);
	status_text(text, sizeof(text), "Z (zombie)", "CoreDumping:\t0\n");
	ok &= check("zombie", sesman_peer_parse(text) == SESMAN_PEER_GONE);
	status_text(text, sizeof(text), "X (dead)", "");
	ok &= check("dead", sesman_peer_parse(text) == SESMAN_PEER_GONE);
	status_text(text, sizeof(text), "R (running)", ""); /* before Linux 4.15: no such line */
	ok &= check("old kernel", sesman_peer_parse(text) == SESMAN_PEER_RUNNING);
	ok &= check("empty", sesman_peer_parse("") == SESMAN_PEER_GONE);
	ok &= check("null", sesman_peer_parse(NULL) == SESMAN_PEER_GONE);
	/* a field name inside another line's value is no field */
	ok &=
	    check("not a field", sesman_peer_parse("Name:\tCoreDumping:\t1\nState:\tS (sleeping)\n") ==
	                             SESMAN_PEER_RUNNING);
	ok &= check("name", strcmp(sesman_peer_name(SESMAN_PEER_DUMPING), "writing a core dump") == 0);

	/* the file: a /proc of fixtures */
	const char* tmp = getenv("TMPDIR");
	char root[256];
	(void)snprintf(root, sizeof(root), "%s/TestSesmanPeer.XXXXXX", tmp ? tmp : "/tmp");
	if (!check("mkdtemp", mkdtemp(root) != NULL))
		return -1;
	status_text(text, sizeof(text), "D (disk sleep)", "CoreDumping:\t1\n");
	ok &= check("fixture", write_status(root, 4242, text));
	ok &= check("file dumping", sesman_peer_state(root, 4242) == SESMAN_PEER_DUMPING);
	ok &= check("file missing", sesman_peer_state(root, 4243) == SESMAN_PEER_GONE);
	ok &= check("no pid", sesman_peer_state(root, 0) == SESMAN_PEER_GONE);

	/* the real /proc: this process runs; a child that exited is gone, reaped or not */
	ok &= check("self", sesman_peer_state(NULL, getpid()) == SESMAN_PEER_RUNNING);
	const pid_t child = fork();
	if (child == 0)
		_exit(0);
	if (check("fork", child > 0))
	{
		/* a zombie until reaped: wait for it to exit without reaping it */
		siginfo_t info = { 0 };
		ok &= check("waitid", waitid(P_PID, (id_t)child, &info, WEXITED | WNOWAIT) == 0);
		ok &= check("zombie child", sesman_peer_state(NULL, child) == SESMAN_PEER_GONE);
		(void)waitpid(child, NULL, 0);
		ok &= check("reaped child", sesman_peer_state(NULL, child) == SESMAN_PEER_GONE);
	}

	char path[512];
	(void)snprintf(path, sizeof(path), "%s/4242/status", root);
	(void)unlink(path);
	(void)snprintf(path, sizeof(path), "%s/4242", root);
	(void)rmdir(path);
	(void)rmdir(root);
	return ok ? 0 : -1;
}
