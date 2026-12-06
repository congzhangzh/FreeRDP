#include <dirent.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "../sesman_usb.h"
#include "../../shadow_usb_helper.h"

static char g_log[8192];
static bool g_grant = true;
static bool g_peer = true;

static void logcap(const char* fmt, ...)
{
	const size_t used = strlen(g_log);
	va_list ap;
	va_start(ap, fmt);
	(void)vsnprintf(g_log + used, sizeof(g_log) - used, fmt, ap);
	va_end(ap);
	(void)strncat(g_log, "\n", sizeof(g_log) - strlen(g_log) - 1);
}

static bool peer(void* custom, uid_t uid, pid_t pid, char* why, size_t size)
{
	(void)custom;
	if (g_peer && (uid == getuid()) && (pid == getpid()))
		return true;
	(void)snprintf(why, size, "not a shadow server this session manager started");
	return false;
}

static bool grant(void* custom, uid_t uid, pid_t pid, char* why, size_t size)
{
	(void)custom;
	(void)uid;
	(void)pid;
	if (g_grant)
		return true;
	(void)snprintf(why, size, "tester may not attach devices on this server (group freerdp-usb)");
	return false;
}

static int check(const char* what, int ok)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok;
}

/* serves every readable fd of the helper until none is */
static void serve(SesmanUsb* usb)
{
	for (int round = 0; round < 20; round++)
	{
		int fds[SESMAN_USB_CONNS_MAX + 1];
		const size_t n = sesman_usb_fds(usb, fds, SESMAN_USB_CONNS_MAX + 1);
		struct pollfd p[SESMAN_USB_CONNS_MAX + 1];
		for (size_t x = 0; x < n; x++)
			p[x] = (struct pollfd){ .fd = fds[x], .events = POLLIN };
		if (poll(p, n, 50) <= 0)
			return;
		for (size_t x = 0; x < n; x++)
		{
			if (p[x].revents)
				sesman_usb_ready(usb, p[x].fd);
		}
	}
}

static void write_file(const char* dir, const char* name, const char* text)
{
	char path[512];
	(void)snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE* f = fopen(path, "w");
	if (f)
	{
		(void)fputs(text, f);
		(void)fclose(f);
	}
}

static void read_file(const char* dir, const char* name, char* out, size_t size)
{
	char path[512];
	(void)snprintf(path, sizeof(path), "%s/%s", dir, name);
	out[0] = '\0';
	FILE* f = fopen(path, "r");
	if (!f)
		return;
	const size_t n = fread(out, 1, size - 1, f);
	out[n] = '\0';
	(void)fclose(f);
}

static size_t open_fds(void)
{
	size_t n = 0;
	DIR* d = opendir("/proc/self/fd");
	if (!d)
		return 0;
	for (struct dirent* e = readdir(d); e; e = readdir(d))
		n += (e->d_name[0] != '.');
	(void)closedir(d);
	return n;
}

/* ATTACH with a fresh socket (one end sent, both closed here): the answer */
static bool attach(SesmanUsb* usb, int conn, int speed, char* answer, size_t size)
{
	int sv[2] = { -1, -1 };
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0)
		return false;
	char line[64];
	(void)snprintf(line, sizeof(line), "ATTACH %d 65541 0781:5591", speed);
	if (!shadow_usb_helper_send(conn, line, sv[1]))
		return false;
	serve(usb);
	int extra = -1;
	const bool got = shadow_usb_helper_recv(conn, answer, size, &extra);
	close(sv[0]);
	close(sv[1]);
	return got && (extra < 0);
}

/* a connection whose answer never comes fails the check instead of hanging the test */
static int connect_timed(const char* path)
{
	const int fd = shadow_usb_helper_connect(path);
	const struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };
	if (fd >= 0)
		(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	return fd;
}

static bool ask(SesmanUsb* usb, int conn, const char* line, char* answer, size_t size)
{
	if (!shadow_usb_helper_send(conn, line, -1))
		return false;
	serve(usb);
	return shadow_usb_helper_recv(conn, answer, size, NULL);
}

int TestSesmanUsb(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int ok = 1;
	char dir[256];
	const char* tmp = getenv("TMPDIR");
	(void)snprintf(dir, sizeof(dir), "%s/TestSesmanUsb.XXXXXX", tmp ? tmp : "/tmp");
	if (!check("mkdtemp", mkdtemp(dir) != NULL))
		return -1;
	/* port 0 used, 1-10 free high speed, 11 free super speed */
	char status[2048] = "hub port sta spd dev      sockfd local_busid\n"
	                    "hs  0000 006 003 00010005 000179 2-1\n";
	for (int p = 1; p <= 10; p++)
	{
		char l[64];
		(void)snprintf(l, sizeof(l), "hs  %04d 004 000 00000000 000000 0-0\n", p);
		(void)strncat(status, l, sizeof(status) - strlen(status) - 1);
	}
	(void)strncat(
	    status,
	    "hub port sta spd dev      sockfd local_busid\nss  0011 004 000 00000000 000000 0-0\n",
	    sizeof(status) - strlen(status) - 1);
	write_file(dir, "status", status);
	write_file(dir, "attach", "");
	write_file(dir, "detach", "");

	/* the port choice alone */
	const int taken[] = { 1, 2 };
	ok &= check("free port", sesman_usb_free_port(dir, 3, NULL, 0) == 1);
	ok &= check("free port taken", sesman_usb_free_port(dir, 3, taken, 2) == 3);
	ok &= check("free port super", sesman_usb_free_port(dir, 5, NULL, 0) == 11);
	ok &= check("free port none", sesman_usb_free_port("/nonexistent", 3, NULL, 0) == -1);

	SesmanUsb* usb = sesman_usb_new(dir, peer, grant, NULL, logcap);
	/* each attached port's owner, for the system's polkit rule: <owners>/<vhci name>.<port> */
	char owners[512];
	(void)snprintf(owners, sizeof(owners), "%s/owners", dir);
	ok &= check("owners dir", mkdir(owners, 0755) == 0);
	ok &= check("owners set", sesman_usb_set_owners(usb, owners));
	const char* vname = strrchr(dir, '/') + 1;
	char rec[640];
	char want[32];
	(void)snprintf(want, sizeof(want), "%u\n", (unsigned)getuid());
	char sock[512];
	(void)snprintf(sock, sizeof(sock), "%s/usb.sock", dir);
	ok &= check("listen", usb && (sesman_usb_listen(usb, sock) >= 0));

	const int a = connect_timed(sock);
	ok &= check("connect", a >= 0);
	serve(usb);
	char answer[SHADOW_USB_HELPER_LINE];

	ok &= check("ping",
	            ask(usb, a, "PING", answer, sizeof(answer)) && (strncmp(answer, "OK", 2) == 0));

	/* attach: the first free port, written with the helper's own fd number, which it closes */
	write_file(dir, "attach", "");
	const size_t before = open_fds();
	ok &=
	    check("attach", attach(usb, a, 3, answer, sizeof(answer)) && (strcmp(answer, "OK 1") == 0));
	ok &= check("fd closed", open_fds() == before);
	char text[128];
	int port = -1;
	int fd = -1;
	unsigned long devid = 0;
	int speed = 0;
	read_file(dir, "attach", text, sizeof(text));
	ok &= check("attach text", (sscanf(text, "%d %d %lu %d", &port, &fd, &devid, &speed) == 4) &&
	                               (port == 1) && (fd >= 0) && (devid == 65541) && (speed == 3));
	(void)snprintf(rec, sizeof(rec), "%s.1", vname);
	read_file(owners, rec, text, sizeof(text));
	ok &= check("owner recorded", strcmp(text, want) == 0);

	/* a port held is not given again, though the status file still says free */
	ok &= check("attach 2",
	            attach(usb, a, 3, answer, sizeof(answer)) && (strcmp(answer, "OK 2") == 0));
	ok &= check("attach super",
	            attach(usb, a, 5, answer, sizeof(answer)) && (strcmp(answer, "OK 11") == 0));

	/* detach: its own port only */
	write_file(dir, "detach", "");
	ok &= check("detach",
	            ask(usb, a, "DETACH 2", answer, sizeof(answer)) && (strcmp(answer, "OK") == 0));
	read_file(dir, "detach", text, sizeof(text));
	ok &= check("detach text", strcmp(text, "2") == 0);
	(void)snprintf(rec, sizeof(rec), "%s/%s.2", owners, vname);
	ok &= check("owner gone on detach", access(rec, F_OK) != 0);
	(void)snprintf(rec, sizeof(rec), "%s/%s.11", owners, vname);
	ok &= check("owner kept for 11", access(rec, F_OK) == 0);
	ok &= check("detach not own",
	            ask(usb, a, "DETACH 0", answer, sizeof(answer)) && (strncmp(answer, "NO", 2) == 0));

	/* another session cannot unplug this one's device */
	const int b = connect_timed(sock);
	serve(usb);
	ok &= check("other session", ask(usb, b, "DETACH 1", answer, sizeof(answer)) &&
	                                 (strncmp(answer, "NO port 1 is not this session's", 31) == 0));

	/* no socket with ATTACH; an unknown request */
	ok &= check("no fd", ask(usb, b, "ATTACH 3 65541 0781:5591", answer, sizeof(answer)) &&
	                         (strcmp(answer, "NO the request is malformed") == 0));
	ok &= check("unknown", ask(usb, b, "FORMAT /", answer, sizeof(answer)) &&
	                           (strcmp(answer, "NO unknown request") == 0));

	/* no grant: refused with the reason, logged */
	g_grant = false;
	ok &= check("refused", attach(usb, b, 3, answer, sizeof(answer)) &&
	                           (strstr(answer, "may not attach devices on this server (group "
	                                           "freerdp-usb)") != NULL));
	ok &= check("refused ping",
	            ask(usb, b, "PING", answer, sizeof(answer)) && (strncmp(answer, "NO", 2) == 0));
	ok &= check("refused log", strstr(g_log, "refused 0781:5591") != NULL);
	g_grant = true;

	/* a failed attach (no attach file) leaves no record for the port it tried: 2, free again */
	(void)snprintf(rec, sizeof(rec), "%s/attach", dir);
	(void)unlink(rec);
	ok &= check("attach fails", attach(usb, b, 3, answer, sizeof(answer)) &&
	                                (strncmp(answer, "NO the server cannot open", 25) == 0));
	(void)snprintf(rec, sizeof(rec), "%s/%s.2", owners, vname);
	ok &= check("no record after a failed attach", access(rec, F_OK) != 0);
	write_file(dir, "attach", "");

	/* the rate limit: 4 attaches so far, 4 more pass, the 9th within 10 s does not */
	for (int x = 0; x < 4; x++)
		ok &= check("rate pass",
		            attach(usb, b, 3, answer, sizeof(answer)) && (strncmp(answer, "OK", 2) == 0));
	ok &= check("rate limit", attach(usb, b, 3, answer, sizeof(answer)) &&
	                              (strncmp(answer, "NO more than 8 devices", 22) == 0));

	/* a process that is not a shadow server it started: refused at once, connection closed */
	g_peer = false;
	const int c = connect_timed(sock);
	serve(usb);
	ok &=
	    check("peer refused", (c >= 0) && shadow_usb_helper_recv(c, answer, sizeof(answer), NULL) &&
	                              (strncmp(answer, "NO not a shadow server", 22) == 0));
	ok &= check("peer closed", !shadow_usb_helper_recv(c, answer, sizeof(answer), NULL));
	g_peer = true;
	if (c >= 0)
		close(c);

	/* the session's end unplugs what it still holds: ports 1 and 11 of a */
	g_log[0] = '\0';
	close(a);
	serve(usb);
	ok &= check("end unplugs 1", strstr(g_log, "vhci port 1 unplugged") != NULL);
	ok &= check("end unplugs 11", strstr(g_log, "vhci port 11 unplugged") != NULL);
	ok &= check("end keeps b's", strstr(g_log, "port 3 unplugged") == NULL);
	(void)snprintf(rec, sizeof(rec), "%s/%s.11", owners, vname);
	ok &= check("owner gone at end", access(rec, F_OK) != 0);
	(void)snprintf(rec, sizeof(rec), "%s/%s.3", owners, vname);
	ok &= check("b's owner kept", access(rec, F_OK) == 0);

	close(b);
	serve(usb);
	sesman_usb_free(usb);
	/* b's ports were unplugged by free: no record left */
	ok &= check("no records left", rmdir(owners) == 0);
	char path[512];
	for (const char* const* f =
	         (const char* const[]){ "status", "attach", "detach", "usb.sock", NULL };
	     *f; f++)
	{
		(void)snprintf(path, sizeof(path), "%s/%s", dir, *f);
		(void)unlink(path);
	}
	(void)rmdir(dir);
	return ok ? 0 : -1;
}
