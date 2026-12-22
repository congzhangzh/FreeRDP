#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* nftw */
#endif

#include <dirent.h>
#include <ftw.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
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

static int rm_one(const char* path, const struct stat* st, int flag, struct FTW* ftw)
{
	(void)st;
	(void)flag;
	(void)ftw;
	return remove(path);
}

static void rm_tree(const char* dir)
{
	(void)nftw(dir, rm_one, 16, FTW_DEPTH | FTW_PHYS);
}

static void mkdirs(const char* path)
{
	char p[1024];
	(void)snprintf(p, sizeof(p), "%s", path);
	for (char* s = p + 1; *s; s++)
	{
		if (*s != '/')
			continue;
		*s = '\0';
		(void)mkdir(p, 0755);
		*s = '/';
	}
	(void)mkdir(p, 0755);
}

/* the status file with ports 1-6 free but those in used[] (bus ids "5-1"...) in use */
static void status_with(const char* dir, const char* const used[7])
{
	char status[1024] = "hub port sta spd dev      sockfd local_busid\n";
	for (int p = 1; p <= 6; p++)
	{
		char l[64];
		if (used[p])
			(void)snprintf(l, sizeof(l), "hs  %04d 006 003 0005000%d 00000%d %s\n", p, p, p,
			               used[p]);
		else
			(void)snprintf(l, sizeof(l), "hs  %04d 004 000 00000000 000000 0-0\n", p);
		(void)strncat(status, l, sizeof(status) - strlen(status) - 1);
	}
	write_file(dir, "status", status);
}

/* a SCSI disk below the device <busid>: partitions as given ("" for none) */
static void fake_disk(const char* dir, const char* busid, const char* disk, const char* parts)
{
	char path[1024];
	(void)snprintf(path, sizeof(path), "%s/usb5/%s/%s:1.0/host2/target2:0:0/2:0:0:0/block/%s", dir,
	               busid, busid, disk);
	mkdirs(path);
	write_file(path, "dev", "8:16\n");
	char list[128];
	(void)snprintf(list, sizeof(list), "%s", parts);
	char* save = NULL;
	for (char* part = strtok_r(list, ",", &save); part; part = strtok_r(NULL, ",", &save))
	{
		char sub[1100];
		(void)snprintf(sub, sizeof(sub), "%s/%s", path, part);
		mkdirs(sub);
		write_file(sub, "dev", "8:17\n");
		write_file(sub, "partition", "1\n");
	}
	/* sysfs links back up the tree everywhere: a walk that followed them would never end */
	char link[1100];
	(void)snprintf(link, sizeof(link), "%s/usb5/%s/subsystem", dir, busid);
	(void)symlink("..", link);
}

static double since(const struct timespec* t0)
{
	struct timespec t1;
	(void)clock_gettime(CLOCK_MONOTONIC, &t1);
	return (double)(t1.tv_sec - t0->tv_sec) + (double)(t1.tv_nsec - t0->tv_nsec) / 1e9;
}

/* DISKCHECK: once a device's disk shows, polkit (pkcheck, as root) is asked once whether its
 * user would need an administrator's password; only for the connection's own ports */
static int disk_checks(void)
{
	int ok = 1;
	char dir[256];
	const char* tmp = getenv("TMPDIR");
	(void)snprintf(dir, sizeof(dir), "%s/TestSesmanUsbDisk.XXXXXX", tmp ? tmp : "/tmp");
	if (!check("mkdtemp disk", mkdtemp(dir) != NULL))
		return 0;
	const char* none[7] = { 0 };
	status_with(dir, none);
	write_file(dir, "attach", "");
	write_file(dir, "detach", "");
	/* a pkcheck that writes what it was asked and exits with the code in pk.code */
	char pk[512];
	char args[512];
	char code[512];
	char rule[512];
	(void)snprintf(pk, sizeof(pk), "%s/pkcheck", dir);
	(void)snprintf(args, sizeof(args), "%s/pk.args", dir);
	(void)snprintf(code, sizeof(code), "%s/pk.code", dir);
	(void)snprintf(rule, sizeof(rule), "%s/49-rule.rules", dir);
	char script[2048];
	(void)snprintf(script, sizeof(script),
	               "#!/bin/sh\necho \"$*\" > '%s'\nc=$(cat '%s')\n"
	               "[ \"$c\" = hang ] && exec sleep 30\nexit $c\n",
	               args, code);
	write_file(dir, "pkcheck", script);
	(void)chmod(pk, 0755);
	const char* fix = "rdp-kit-server install --enable-usb=0781:5591";

	SesmanUsb* usb = sesman_usb_new(dir, peer, grant, NULL, logcap);
	ok &= check("relative pkcheck refused", !sesman_usb_set_disk_check(usb, "pkcheck", rule, fix));
	char longfix[128];
	(void)memset(longfix, 'x', 101);
	longfix[101] = '\0';
	ok &= check("long fix refused", !sesman_usb_set_disk_check(usb, pk, rule, longfix));
	ok &= check("disk check set", sesman_usb_set_disk_check(usb, pk, rule, fix));
	char sock[512];
	(void)snprintf(sock, sizeof(sock), "%s/usb.sock", dir);
	ok &= check("listen disk", usb && (sesman_usb_listen(usb, sock) >= 0));
	const int a = connect_timed(sock);
	const int b = connect_timed(sock);
	serve(usb);
	char answer[SHADOW_USB_HELPER_LINE];

	/* a's device on port 1 (5-1): no disk yet → WAIT, pkcheck not run */
	ok &= check("disk attach 1",
	            attach(usb, a, 3, answer, sizeof(answer)) && (strcmp(answer, "OK 1") == 0));
	const char* used1[7] = { NULL, "5-1" };
	status_with(dir, used1);
	ok &= check("wait", ask(usb, a, "DISKCHECK 1", answer, sizeof(answer)) &&
	                        (strcmp(answer, "WAIT") == 0));
	ok &= check("no pkcheck before the disk", access(args, F_OK) != 0);

	/* its disk shows (sdb, partitions sdb1, sdb2, sdb10); the rule's file is missing and polkit
	 * wants a password (2): the line names the fix */
	fake_disk(dir, "5-1", "sdb", "sdb2,sdb10,sdb1");
	write_file(dir, "pk.code", "2\n");
	ok &= check("password, rule missing",
	            ask(usb, a, "DISKCHECK 1", answer, sizeof(answer)) &&
	                (strcmp(answer, "OK opening this disk will ask for an administrator's password "
	                                "on this server; the server's admin can remove the prompt "
	                                "with: rdp-kit-server install --enable-usb=0781:5591") == 0));
	char got[512];
	read_file(dir, "pk.args", got, sizeof(got));
	char want[256];
	(void)snprintf(want, sizeof(want),
	               "--action-id org.freedesktop.udisks2.filesystem-mount-other-seat --process "
	               "%d,",
	               (int)getpid());
	ok &= check("pkcheck asked about the shadow's process", strncmp(got, want, strlen(want)) == 0);
	/* its start time is /proc/<pid>/stat's field 22 (a wrong one: pkcheck fails, nothing said) */
	char stat[1024] = "";
	read_file("/proc/self", "stat", stat, sizeof(stat));
	const char* after = strrchr(stat, ')');
	unsigned long long start = 0;
	ok &= check("own start time",
	            after && (sscanf(after + 2,
	                             "%*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s "
	                             "%*s %*s %*s %*s %llu",
	                             &start) == 1));
	(void)snprintf(want, sizeof(want), "--process %d,%llu,%u ", (int)getpid(), start,
	               (unsigned)getuid());
	ok &= check("pkcheck's start time", strstr(got, want) != NULL);
	(void)snprintf(want, sizeof(want), ",%u --detail device /dev/sdb1\n", (unsigned)getuid());
	ok &= check("pkcheck asked about the first partition", strstr(got, want) != NULL);

	/* the longest line fits the client's notice (ASTATS_NOTICE_MAX 255, with "USB: ") */
	ok &= check("line 1 fits", strlen("USB: ") + strlen(answer + 3) + (100 - strlen(fix)) <= 255);

	/* once per attach: asked again, refused, pkcheck not run */
	(void)unlink(args);
	ok &= check("once", ask(usb, a, "DISKCHECK 1", answer, sizeof(answer)) &&
	                        (strcmp(answer, "NO port 1 was checked already") == 0));
	/* another connection's port: refused, logged, pkcheck not run */
	g_log[0] = '\0';
	ok &= check("not b's port", ask(usb, b, "DISKCHECK 1", answer, sizeof(answer)) &&
	                                (strcmp(answer, "NO port 1 is not this session's") == 0));
	ok &= check("not b's port logged", strstr(g_log, "asked about port 1, not its own") != NULL);
	ok &= check("malformed", ask(usb, b, "DISKCHECK x", answer, sizeof(answer)) &&
	                             (strcmp(answer, "NO the request is malformed") == 0));
	ok &= check("no pkcheck for refusals", access(args, F_OK) != 0);

	/* port 2 (5-2): a disk without partitions, the rule's file there, still a password (SELinux,
	 * a site's own rule): the neutral line, about the whole disk */
	ok &= check("disk attach 2",
	            attach(usb, a, 3, answer, sizeof(answer)) && (strcmp(answer, "OK 2") == 0));
	const char* used2[7] = { NULL, "5-1", "5-2" };
	status_with(dir, used2);
	fake_disk(dir, "5-2", "sdc", "");
	write_file(dir, "rule", "");
	write_file(dir, "49-rule.rules", "// the rule\n");
	ok &= check("password, rule there",
	            ask(usb, a, "DISKCHECK 2", answer, sizeof(answer)) &&
	                (strcmp(answer, "OK this server's security policy still asks for an "
	                                "administrator's password to open USB disks; the disk works "
	                                "after the password is given") == 0));
	read_file(dir, "pk.args", got, sizeof(got));
	ok &= check("whole disk", strstr(got, "--detail device /dev/sdc\n") != NULL);

	/* port 3: polkit says yes → nothing to say; port 4: no (1) → nothing true to say */
	const char* used4[7] = { NULL, "5-1", "5-2", "5-3", "5-4" };
	ok &= check("disk attach 3",
	            attach(usb, a, 3, answer, sizeof(answer)) && (strcmp(answer, "OK 3") == 0));
	ok &= check("disk attach 4",
	            attach(usb, a, 3, answer, sizeof(answer)) && (strcmp(answer, "OK 4") == 0));
	status_with(dir, used4);
	fake_disk(dir, "5-3", "sdd", "sdd1");
	fake_disk(dir, "5-4", "sde", "sde1");
	write_file(dir, "pk.code", "0\n");
	ok &= check("no password",
	            ask(usb, a, "DISKCHECK 3", answer, sizeof(answer)) && (strcmp(answer, "OK") == 0));
	write_file(dir, "pk.code", "1\n");
	g_log[0] = '\0';
	ok &= check("not authorized: silent",
	            ask(usb, a, "DISKCHECK 4", answer, sizeof(answer)) && (strcmp(answer, "OK") == 0));
	ok &= check("not authorized logged", strstr(g_log, " 1, no notice") != NULL);

	/* unplugged and plugged again on port 1: a new device, checked again; a pkcheck that hangs is
	 * killed after SESMAN_USB_PKCHECK_MS, and nothing is said */
	ok &= check("detach 1",
	            ask(usb, a, "DETACH 1", answer, sizeof(answer)) && (strcmp(answer, "OK") == 0));
	const char* used5[7] = { NULL, NULL, "5-2", "5-3", "5-4" };
	status_with(dir, used5);
	ok &= check("attach 1 again",
	            attach(usb, a, 3, answer, sizeof(answer)) && (strcmp(answer, "OK 1") == 0));
	const char* used6[7] = { NULL, "5-1", "5-2", "5-3", "5-4" };
	status_with(dir, used6);
	write_file(dir, "pk.code", "hang\n");
	struct timespec t0;
	(void)clock_gettime(CLOCK_MONOTONIC, &t0);
	g_log[0] = '\0';
	ok &= check("hang: silent",
	            ask(usb, a, "DISKCHECK 1", answer, sizeof(answer)) && (strcmp(answer, "OK") == 0));
	const double took = since(&t0);
	ok &= check("hang: killed in time", (took >= 2.5) && (took < 5.0));
	ok &= check("hang logged", strstr(g_log, " 254, no notice") != NULL);
	/* port 2 kept its own "checked" through the swap in unplug */
	ok &= check("2 still checked", ask(usb, a, "DISKCHECK 2", answer, sizeof(answer)) &&
	                                   (strcmp(answer, "NO port 2 was checked already") == 0));

	/* no pkcheck at all (no polkit on this server): nothing said */
	ok &= check("absent pkcheck set",
	            sesman_usb_set_disk_check(usb, "/nonexistent/pkcheck", rule, fix));
	ok &= check("detach 3",
	            ask(usb, a, "DETACH 3", answer, sizeof(answer)) && (strcmp(answer, "OK") == 0));
	const char* used7[7] = { NULL, "5-1", "5-2", NULL, "5-4" };
	status_with(dir, used7);
	ok &= check("attach 3 again",
	            attach(usb, a, 3, answer, sizeof(answer)) && (strcmp(answer, "OK 3") == 0));
	status_with(dir, used6);
	ok &= check("no pkcheck: silent",
	            ask(usb, a, "DISKCHECK 3", answer, sizeof(answer)) && (strcmp(answer, "OK") == 0));

	close(a);
	close(b);
	serve(usb);
	sesman_usb_free(usb);
	rm_tree(dir);
	return ok;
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

	/* the status file calls ports 1 and 11 free, the kernel still has their last devices */
	char hub[300];
	(void)snprintf(hub, sizeof(hub), "%s/usb2/2-2", dir);
	mkdirs(hub);
	(void)snprintf(hub, sizeof(hub), "%s/usb3/3-1", dir);
	mkdirs(hub);
	(void)snprintf(hub, sizeof(hub), "%s/usb2", dir);
	write_file(hub, "speed", "480\n");
	write_file(hub, "maxchild", "11\n");
	(void)snprintf(hub, sizeof(hub), "%s/usb3", dir);
	write_file(hub, "speed", "10000\n");
	write_file(hub, "maxchild", "11\n");
	ok &= check("port left", shadow_usb_port_left(dir, 1) && shadow_usb_port_left(dir, 11));
	ok &= check("port not left", !shadow_usb_port_left(dir, 0) && !shadow_usb_port_left(dir, 2) &&
	                                 !shadow_usb_port_left(dir, 12) &&
	                                 !shadow_usb_port_left(dir, 22) &&
	                                 !shadow_usb_port_left("/nonexistent", 1));
	ok &= check("port known", shadow_usb_port_known(dir, 0) && shadow_usb_port_known(dir, 21));
	ok &= check("port not known",
	            !shadow_usb_port_known(dir, 22) && !shadow_usb_port_known("/nonexistent", 0));
	/* which device that is: at an empty port only (port 0 is in use) */
	(void)snprintf(hub, sizeof(hub), "%s/usb2/2-2", dir);
	write_file(hub, "idVendor", "0781\n");
	write_file(hub, "idProduct", "5591\n");
	ok &= check("device left", shadow_usb_device_left(dir, 0x0781, 0x5591));
	ok &= check("other product not left", !shadow_usb_device_left(dir, 0x0781, 0x5592));
	ok &= check("other vendor not left", !shadow_usb_device_left(dir, 0x0782, 0x5591));
	ok &= check("no vhci: none left", !shadow_usb_device_left("/nonexistent", 0x0781, 0x5591));
	(void)snprintf(hub, sizeof(hub), "%s/usb2/2-1", dir);
	mkdirs(hub);
	write_file(hub, "idVendor", "0951\n");
	write_file(hub, "idProduct", "1666\n");
	ok &= check("in use is not left", !shadow_usb_device_left(dir, 0x0951, 0x1666));
	rm_tree(hub);
	ok &= check("a port left is passed over", sesman_usb_free_port(dir, 3, NULL, 0) == 2);
	ok &= check("the only port left: none", sesman_usb_free_port(dir, 5, NULL, 0) == -1);
	(void)snprintf(hub, sizeof(hub), "%s/usb2/2-2", dir);
	rm_tree(hub);
	(void)snprintf(hub, sizeof(hub), "%s/usb3/3-1", dir);
	(void)rmdir(hub);
	ok &= check("gone from the kernel: free", (sesman_usb_free_port(dir, 3, NULL, 0) == 1) &&
	                                              (sesman_usb_free_port(dir, 5, NULL, 0) == 11));
	(void)snprintf(hub, sizeof(hub), "%s/usb2", dir);
	rm_tree(hub);
	(void)snprintf(hub, sizeof(hub), "%s/usb3", dir);
	rm_tree(hub);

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
	ok &= disk_checks();
	return ok ? 0 : -1;
}
