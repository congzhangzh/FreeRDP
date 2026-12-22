/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: plugs a client's USB device into vhci-hcd for a shadow server
 *
 * Copyright 2026 Cong Zhang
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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* struct ucred */
#endif

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "sesman_usb.h"
#include "../shadow_usb_helper.h"

#define USBIP_SPEED_SUPER 5
#define MOUNT_OTHER_SEAT "org.freedesktop.udisks2.filesystem-mount-other-seat"
#define FIX_MAX 100 /* the fix command, so the longest line fits SHADOW_USB_HELPER_LINE */

typedef struct
{
	int fd; /* -1: a free slot */
	uid_t uid;
	pid_t pid;
	char user[64];
	int ports[SESMAN_USB_PORTS_MAX];
	bool checked[SESMAN_USB_PORTS_MAX]; /* its disk was checked (DISKCHECK, once per attach) */
	size_t portCount;
} UsbConn;

typedef struct
{
	uid_t uid;
	uint64_t at[SESMAN_USB_RATE_MAX]; /* the latest attaches, oldest first, 0: none */
} UsbRate;

struct SesmanUsb
{
	char vhci[256];
	char owners[256]; /* "": no owner records */
	char pkcheck[256];
	char rule[256];        /* "": not known */
	char fix[FIX_MAX + 1]; /* "": not known */
	sesman_usb_check_fn peer;
	sesman_usb_check_fn grant;
	void* custom;
	sesman_usb_log_fn log;
	int listener;
	UsbConn conns[SESMAN_USB_CONNS_MAX];
	UsbRate rates[SESMAN_USB_CONNS_MAX];
	bool noHubTold;
};

static void nolog(const char* fmt, ...)
{
	(void)fmt;
}

static uint64_t now_ms(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000u) + ((uint64_t)ts.tv_nsec / 1000000u);
}

SesmanUsb* sesman_usb_new(const char* vhci, sesman_usb_check_fn peer, sesman_usb_check_fn grant,
                          void* custom, sesman_usb_log_fn log)
{
	SesmanUsb* usb = calloc(1, sizeof(SesmanUsb));
	if (!usb)
		return NULL;
	(void)snprintf(usb->vhci, sizeof(usb->vhci), "%s",
	               vhci ? vhci : "/sys/devices/platform/vhci_hcd.0");
	usb->peer = peer;
	usb->grant = grant;
	usb->custom = custom;
	usb->log = log ? log : nolog;
	(void)snprintf(usb->pkcheck, sizeof(usb->pkcheck), "%s", SESMAN_USB_PKCHECK);
	usb->listener = -1;
	for (size_t x = 0; x < SESMAN_USB_CONNS_MAX; x++)
		usb->conns[x].fd = -1;
	return usb;
}

static bool sysfs_write(const SesmanUsb* usb, const char* file, const char* text, char* why,
                        size_t size)
{
	char path[320];
	(void)snprintf(path, sizeof(path), "%s/%s", usb->vhci, file);
	const int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
	{
		(void)snprintf(why, size, "the server cannot open %s: %s", path, strerror(errno));
		return false;
	}
	const size_t len = strlen(text);
	const ssize_t n = write(fd, text, len);
	const int err = errno;
	close(fd);
	if (n != (ssize_t)len)
	{
		(void)snprintf(why, size, "the server could not write '%s' to %s: %s", text, path,
		               (n < 0) ? strerror(err) : "short write");
		return false;
	}
	return true;
}

/* <owners>/<vhci folder name>.<port>: the system's polkit rule (rdp-kit-server's) lets the uid
 * in it open the device's disks without an administrator's password: a session from a client
 * has no seat, so udisks asks for one ("-other-seat") for every disk, the client's own too */
static bool owner_path(const SesmanUsb* usb, int port, char* path, size_t size)
{
	if (!usb->owners[0])
		return false;
	const char* name = strrchr(usb->vhci, '/');
	name = name ? name + 1 : usb->vhci;
	const int n = snprintf(path, size, "%s/%s.%d", usb->owners, name, port);
	return (n > 0) && ((size_t)n < size);
}

static void owner_forget(const SesmanUsb* usb, int port)
{
	char path[384];
	if (owner_path(usb, port, path, sizeof(path)) && (unlink(path) != 0) && (errno != ENOENT))
		usb->log("USB: cannot remove %s: %s", path, strerror(errno));
}

/* written before the device is plugged in: udisks and the desktop act as soon as it appears */
static void owner_record(const SesmanUsb* usb, int port, uid_t uid)
{
	char path[384];
	char tmp[400];
	if (!owner_path(usb, port, path, sizeof(path)))
		return;
	(void)snprintf(tmp, sizeof(tmp), "%s.new", path);
	const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
	char text[32];
	const int len = snprintf(text, sizeof(text), "%u\n", (unsigned)uid);
	bool ok = (fd >= 0) && (fchmod(fd, 0644) == 0) && (write(fd, text, (size_t)len) == len);
	const int err = errno;
	if (fd >= 0)
		ok = (close(fd) == 0) && ok;
	if (ok && (rename(tmp, path) == 0))
		return;
	usb->log("USB: cannot record port %d's owner in %s (the device's disks will ask for an "
	         "administrator's password): %s",
	         port, path, strerror(ok ? errno : err));
	(void)unlink(tmp);
}

static void unplug(SesmanUsb* usb, UsbConn* c, size_t index)
{
	char text[16];
	char why[300] = "";
	(void)snprintf(text, sizeof(text), "%d", c->ports[index]);
	if (sysfs_write(usb, "detach", text, why, sizeof(why)))
		usb->log("USB: %s (shadow pid %d): vhci port %d unplugged", c->user, (int)c->pid,
		         c->ports[index]);
	else
		usb->log("USB: %s (shadow pid %d): %s", c->user, (int)c->pid, why);
	owner_forget(usb, c->ports[index]);
	c->portCount--;
	c->ports[index] = c->ports[c->portCount];
	c->checked[index] = c->checked[c->portCount];
}

static void conn_close(SesmanUsb* usb, UsbConn* c, bool detach)
{
	while (detach && (c->portCount > 0))
		unplug(usb, c, c->portCount - 1);
	c->portCount = 0;
	if (c->fd >= 0)
		close(c->fd);
	c->fd = -1;
}

bool sesman_usb_set_disk_check(SesmanUsb* usb, const char* pkcheck, const char* rule,
                               const char* fix)
{
	if (!usb)
		return false;
	bool ok = true;
	if (pkcheck && pkcheck[0])
	{
		const int n = snprintf(usb->pkcheck, sizeof(usb->pkcheck), "%s", pkcheck);
		ok = (pkcheck[0] == '/') && (n > 0) && ((size_t)n < sizeof(usb->pkcheck));
		if (!ok) /* an absolute path or none: never one looked up in PATH */
			usb->pkcheck[0] = '\0';
	}
	usb->rule[0] = '\0';
	usb->fix[0] = '\0';
	if (rule && rule[0] && fix && fix[0])
	{
		const int r = snprintf(usb->rule, sizeof(usb->rule), "%s", rule);
		const int f = snprintf(usb->fix, sizeof(usb->fix), "%s", fix);
		if ((r <= 0) || ((size_t)r >= sizeof(usb->rule)) || (f <= 0) ||
		    ((size_t)f >= sizeof(usb->fix)))
		{
			usb->rule[0] = '\0';
			usb->fix[0] = '\0';
			ok = false;
		}
	}
	return ok;
}

bool sesman_usb_set_owners(SesmanUsb* usb, const char* dir)
{
	if (!usb)
		return false;
	usb->owners[0] = '\0';
	if (!dir || !dir[0])
		return true;
	const int n = snprintf(usb->owners, sizeof(usb->owners), "%s", dir);
	if ((n <= 0) || ((size_t)n >= sizeof(usb->owners)))
	{
		usb->owners[0] = '\0';
		return false;
	}
	return true;
}

void sesman_usb_free(SesmanUsb* usb)
{
	if (!usb)
		return;
	for (size_t x = 0; x < SESMAN_USB_CONNS_MAX; x++)
		conn_close(usb, &usb->conns[x], true);
	if (usb->listener >= 0)
		close(usb->listener);
	free(usb);
}

void sesman_usb_close_after_fork(SesmanUsb* usb)
{
	if (!usb)
		return;
	for (size_t x = 0; x < SESMAN_USB_CONNS_MAX; x++)
		conn_close(usb, &usb->conns[x], false);
	if (usb->listener >= 0)
		close(usb->listener);
	usb->listener = -1;
}

int sesman_usb_listen(SesmanUsb* usb, const char* path)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (!usb || !path || (strlen(path) >= sizeof(addr.sun_path)))
		return -1;
	strcpy(addr.sun_path, path);
	const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0)
		return -1;
	(void)unlink(path);
	const mode_t old = umask(0);
	const int rc = bind(fd, (struct sockaddr*)&addr, sizeof(addr));
	umask(old);
	if ((rc < 0) || (chmod(path, 0666) < 0) || (listen(fd, 16) < 0))
	{
		close(fd);
		return -1;
	}
	usb->listener = fd;
	return fd;
}

size_t sesman_usb_fds(const SesmanUsb* usb, int* fds, size_t max)
{
	size_t n = 0;
	if (!usb)
		return 0;
	if ((usb->listener >= 0) && (n < max))
		fds[n++] = usb->listener;
	for (size_t x = 0; (x < SESMAN_USB_CONNS_MAX) && (n < max); x++)
	{
		if (usb->conns[x].fd >= 0)
			fds[n++] = usb->conns[x].fd;
	}
	return n;
}

int sesman_usb_free_port(const char* vhci, int speed, const int* taken, size_t count)
{
	char path[320];
	(void)snprintf(path, sizeof(path), "%s/status", vhci);
	FILE* f = fopen(path, "re");
	if (!f)
		return -1;
	const char* want = (speed == USBIP_SPEED_SUPER) ? "ss" : "hs";
	char line[256];
	int port = -1;
	while ((port < 0) && fgets(line, sizeof(line), f))
	{
		char hub[8] = "";
		int p = 0;
		int state = 0;
		/* "hs  0000 004 000 00000000 000000 0-0": 004 is VDEV_ST_NULL, a free port */
		if ((sscanf(line, "%7s %d %d", hub, &p, &state) != 3) || (strcmp(hub, want) != 0) ||
		    (state != 4))
			continue;
		bool used = false;
		for (size_t x = 0; x < count; x++)
			used = used || (taken[x] == p);
		if (!used && !shadow_usb_port_left(vhci, p))
			port = p;
	}
	(void)fclose(f);
	return port;
}

/* every port some connection holds: one a free status line still shows may be on its way */
static size_t taken_ports(const SesmanUsb* usb, int* out, size_t max)
{
	size_t n = 0;
	for (size_t x = 0; x < SESMAN_USB_CONNS_MAX; x++)
	{
		const UsbConn* c = &usb->conns[x];
		for (size_t y = 0; (c->fd >= 0) && (y < c->portCount) && (n < max); y++)
			out[n++] = c->ports[y];
	}
	return n;
}

static bool rate_ok(SesmanUsb* usb, uid_t uid)
{
	const uint64_t now = now_ms();
	UsbRate* r = NULL;
	UsbRate* oldest = &usb->rates[0];
	for (size_t x = 0; x < SESMAN_USB_CONNS_MAX; x++)
	{
		UsbRate* e = &usb->rates[x];
		if ((e->at[SESMAN_USB_RATE_MAX - 1] != 0) && (e->uid == uid))
			r = e;
		if (e->at[SESMAN_USB_RATE_MAX - 1] < oldest->at[SESMAN_USB_RATE_MAX - 1])
			oldest = e;
	}
	if (!r)
	{
		r = oldest;
		memset(r, 0, sizeof(*r));
		r->uid = uid;
	}
	if ((r->at[0] != 0) && (now - r->at[0] < SESMAN_USB_RATE_MS))
		return false;
	memmove(&r->at[0], &r->at[1], sizeof(r->at[0]) * (SESMAN_USB_RATE_MAX - 1));
	r->at[SESMAN_USB_RATE_MAX - 1] = now ? now : 1;
	return true;
}

static void attach(SesmanUsb* usb, UsbConn* c, const char* line, int sock, char* answer,
                   size_t size)
{
	int speed = 0;
	unsigned long devid = 0;
	char ids[16] = "";
	char why[300] = "";
	if ((sock < 0) || (sscanf(line, "ATTACH %d %lu %15s", &speed, &devid, ids) != 3) ||
	    (speed < 1) || (speed > USBIP_SPEED_SUPER) || (devid > UINT32_MAX))
	{
		(void)snprintf(answer, size, "NO the request is malformed");
		return;
	}
	if (!usb->grant || !usb->grant(usb->custom, c->uid, c->pid, why, sizeof(why)))
	{
		(void)snprintf(answer, size, "NO %s", why[0] ? why : "no grant");
		usb->log("USB: %s (shadow pid %d) refused %s: %s", c->user, (int)c->pid, ids,
		         why[0] ? why : "no grant");
		return;
	}
	if (c->portCount >= SESMAN_USB_PORTS_MAX)
	{
		(void)snprintf(answer, size, "NO this session has %d devices plugged in already",
		               SESMAN_USB_PORTS_MAX);
		return;
	}
	if (!rate_ok(usb, c->uid))
	{
		(void)snprintf(answer, size, "NO more than %d devices in %u s: wait a little",
		               SESMAN_USB_RATE_MAX, SESMAN_USB_RATE_MS / 1000u);
		usb->log("USB: %s (shadow pid %d) refused %s: rate limit", c->user, (int)c->pid, ids);
		return;
	}
	int taken[SESMAN_USB_CONNS_MAX * SESMAN_USB_PORTS_MAX];
	const size_t count = taken_ports(usb, taken, sizeof(taken) / sizeof(taken[0]));
	const int port = sesman_usb_free_port(usb->vhci, speed, taken, count);
	if (port < 0)
	{
		(void)snprintf(answer, size, "NO no free vhci port (is vhci-hcd loaded?)");
		usb->log("USB: %s (shadow pid %d) refused %s: no free port on %s", c->user, (int)c->pid,
		         ids, usb->vhci);
		return;
	}
	if (!usb->noHubTold && !shadow_usb_port_known(usb->vhci, port))
	{
		usb->noHubTold = true;
		usb->log("USB: no root hub found for port %d of %s: whether the kernel still has an old "
		         "device there can't be checked",
		         port, usb->vhci);
	}
	/* "<port> <sockfd> <devid> <speed>": the fd number is ours; vhci-hcd takes its own
	 * reference to the socket, ours is closed by the caller */
	char text[64];
	(void)snprintf(text, sizeof(text), "%d %d %lu %d", port, sock, devid, speed);
	owner_record(usb, port, c->uid);
	if (!sysfs_write(usb, "attach", text, why, sizeof(why)))
	{
		owner_forget(usb, port);
		(void)snprintf(answer, size, "NO %s", why);
		usb->log("USB: %s (shadow pid %d) %s: %s", c->user, (int)c->pid, ids, why);
		return;
	}
	c->checked[c->portCount] = false;
	c->ports[c->portCount++] = port;
	(void)snprintf(answer, size, "OK %d", port);
	usb->log("USB: %s (shadow pid %d) attached %s on vhci port %d", c->user, (int)c->pid, ids,
	         port);
}

/* ---- DISKCHECK: would its user need an administrator's password for the device's disk? ---- */

static bool name_ok(const char* name)
{
	if (!name[0] || (name[0] == '.'))
		return false;
	for (const char* s = name; *s; s++)
	{
		if (!isalnum((unsigned char)*s) && (*s != '_') && (*s != '-') && (*s != '.') && (*s != ':'))
			return false;
	}
	return true;
}

/* a real folder (sysfs is full of symbolic links back up the tree: never followed) */
static bool is_dir(const char* parent, const struct dirent* e)
{
	if (e->d_type == DT_DIR)
		return true;
	if (e->d_type != DT_UNKNOWN)
		return false;
	char path[1024];
	struct stat st;
	const int n = snprintf(path, sizeof(path), "%s/%s", parent, e->d_name);
	return (n > 0) && ((size_t)n < sizeof(path)) && (lstat(path, &st) == 0) && S_ISDIR(st.st_mode);
}

/* the first (sdb1 before sdb10) of dir's folders that hold a file called want; "" for none */
static void first_holding(const char* dir, const char* want, char* out, size_t size)
{
	out[0] = '\0';
	DIR* d = opendir(dir);
	if (!d)
		return;
	for (struct dirent* e = readdir(d); e; e = readdir(d))
	{
		char path[1024];
		struct stat st;
		const int n = snprintf(path, sizeof(path), "%s/%s/%s", dir, e->d_name, want);
		if (!name_ok(e->d_name) || !is_dir(dir, e) || (n <= 0) || ((size_t)n >= sizeof(path)) ||
		    (lstat(path, &st) != 0) || !S_ISREG(st.st_mode) || (strlen(e->d_name) >= size))
			continue;
		const size_t len = strlen(e->d_name);
		if (!out[0] || (len < strlen(out)) ||
		    ((len == strlen(out)) && (strcmp(e->d_name, out) < 0)))
			(void)snprintf(out, size, "%s", e->d_name);
	}
	(void)closedir(d);
}

/* below a USB device's folder: its disk's first partition (/dev/sdb1), else the disk */
static bool find_disk(const char* dir, int depth, char* dev, size_t size)
{
	if (depth > 12)
		return false;
	DIR* d = opendir(dir);
	if (!d)
		return false;
	bool found = false;
	for (struct dirent* e = readdir(d); e && !found; e = readdir(d))
	{
		char sub[1024];
		const int n = snprintf(sub, sizeof(sub), "%s/%s", dir, e->d_name);
		if (!name_ok(e->d_name) || (n <= 0) || ((size_t)n >= sizeof(sub)) || !is_dir(dir, e))
			continue;
		if (strcmp(e->d_name, "block") != 0)
		{
			found = find_disk(sub, depth + 1, dev, size);
			continue;
		}
		char disk[64];
		char part[64];
		first_holding(sub, "dev", disk, sizeof(disk));
		if (!disk[0])
			continue;
		char path[1100];
		(void)snprintf(path, sizeof(path), "%s/%s", sub, disk);
		first_holding(path, "partition", part, sizeof(part));
		const int m = snprintf(dev, size, "/dev/%s", part[0] ? part : disk);
		found = (m > 0) && ((size_t)m < size);
	}
	(void)closedir(d);
	return found;
}

/* the disk of the device in use on a port: the status line names its bus id (5-1), the device's
 * folder is <vhci>/usb<bus>/<bus id> */
static bool port_disk(const SesmanUsb* usb, int port, char* dev, size_t size)
{
	char path[320];
	(void)snprintf(path, sizeof(path), "%s/status", usb->vhci);
	FILE* f = fopen(path, "re");
	if (!f)
		return false;
	char line[256];
	char busid[32] = "";
	while (!busid[0] && fgets(line, sizeof(line), f))
	{
		char hub[8] = "";
		char id[32] = "";
		int p = 0;
		int state = 0;
		/* "hs  0001 006 003 00050002 000007 5-1": 006 is VDEV_ST_USED */
		if ((sscanf(line, "%7s %d %d %*s %*s %*s %31s", hub, &p, &state, id) == 4) && (p == port) &&
		    (state == 6))
			(void)snprintf(busid, sizeof(busid), "%s", id);
	}
	(void)fclose(f);
	const int bus = atoi(busid);
	if ((bus <= 0) || (strspn(busid, "0123456789.-") != strlen(busid)) || !strchr(busid, '-'))
		return false;
	char folder[400];
	(void)snprintf(folder, sizeof(folder), "%s/usb%d/%s", usb->vhci, bus, busid);
	return find_disk(folder, 0, dev, size);
}

/* "pid,start-time,uid": pkcheck's --process form a recycled pid cannot fool */
static bool process_subject(pid_t pid, uid_t uid, char* out, size_t size)
{
	char path[64];
	(void)snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
	FILE* f = fopen(path, "re");
	if (!f)
		return false;
	char buf[1024];
	const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	(void)fclose(f);
	buf[n] = '\0';
	char* rest = strrchr(buf, ')'); /* the name may hold anything, ')' too */
	if (!rest)
		return false;
	char* save = NULL;
	char* field = strtok_r(rest + 1, " ", &save); /* field 3, the state */
	for (int x = 3; field && (x < 22); x++)
		field = strtok_r(NULL, " ", &save);
	if (!field || (strspn(field, "0123456789") != strlen(field)))
		return false;
	const int m = snprintf(out, size, "%d,%s,%u", (int)pid, field, (unsigned)uid);
	return (m > 0) && ((size_t)m < size);
}

/* pkcheck's exit status (0 yes, 2 only with a password, 1 no), 126 when it could not run, 254
 * when killed after SESMAN_USB_PKCHECK_MS, 255 otherwise. The session manager ignores SIGCHLD
 * (the kernel reaps its children, statuses and all), so a child with the default SIGCHLD runs
 * pkcheck, waits for it and sends its status through a pipe. */
static int run_pkcheck(const SesmanUsb* usb, const char* subject, const char* dev)
{
	int fds[2];
	if (pipe2(fds, O_CLOEXEC) != 0)
		return 255;
	const pid_t pid = fork();
	if (pid < 0)
	{
		close(fds[0]);
		close(fds[1]);
		return 255;
	}
	if (pid == 0)
	{
		close(fds[0]);
		(void)signal(SIGCHLD, SIG_DFL);
		unsigned char code = 255;
		const pid_t p = fork();
		if (p == 0)
		{
			const int null = open("/dev/null", O_RDWR);
			if (null >= 0)
			{
				(void)dup2(null, 0);
				(void)dup2(null, 1);
				(void)dup2(null, 2);
			}
			char* const argv[] = {
				(char*)usb->pkcheck, "--action-id", MOUNT_OTHER_SEAT, "--process", (char*)subject,
				"--detail",          "device",      (char*)dev,       NULL
			};
			char* const envp[] = { "PATH=/usr/bin:/bin", "LC_ALL=C", NULL };
			execve(usb->pkcheck, argv, envp);
			_exit(126);
		}
		if (p > 0)
		{
			const uint64_t until = now_ms() + SESMAN_USB_PKCHECK_MS;
			int status = 0;
			for (;;)
			{
				const pid_t r = waitpid(p, &status, WNOHANG);
				if (r == p)
				{
					code = WIFEXITED(status) ? (unsigned char)WEXITSTATUS(status) : 255;
					break;
				}
				if ((r < 0) && (errno != EINTR))
					break;
				if (now_ms() >= until)
				{
					(void)kill(p, SIGKILL);
					(void)waitpid(p, NULL, 0);
					code = 254;
					break;
				}
				(void)usleep(5000);
			}
		}
		(void)write(fds[1], &code, 1);
		_exit(0);
	}
	close(fds[1]);
	unsigned char code = 255;
	struct pollfd pfd = { .fd = fds[0], .events = POLLIN };
	int rc = 0;
	do
		rc = poll(&pfd, 1, SESMAN_USB_PKCHECK_MS + 1000);
	while ((rc < 0) && (errno == EINTR));
	if ((rc != 1) || (read(fds[0], &code, 1) != 1))
		code = 255;
	close(fds[0]);
	/* gone already (its status is ours to take only when SIGCHLD is not ignored: tests) */
	while ((waitpid(pid, NULL, 0) < 0) && (errno == EINTR))
		;
	return code;
}

static void disk_check(SesmanUsb* usb, UsbConn* c, const char* line, char* answer, size_t size)
{
	int port = -1;
	if (sscanf(line, "DISKCHECK %d", &port) != 1)
	{
		(void)snprintf(answer, size, "NO the request is malformed");
		return;
	}
	size_t x = 0;
	while ((x < c->portCount) && (c->ports[x] != port))
		x++;
	if (x == c->portCount)
	{
		(void)snprintf(answer, size, "NO port %d is not this session's", port);
		usb->log("USB: %s (shadow pid %d) asked about port %d, not its own: refused", c->user,
		         (int)c->pid, port);
		return;
	}
	if (c->checked[x])
	{
		(void)snprintf(answer, size, "NO port %d was checked already", port);
		return;
	}
	char dev[96];
	if (!port_disk(usb, port, dev, sizeof(dev)))
	{
		(void)snprintf(answer, size, "WAIT");
		return;
	}
	c->checked[x] = true; /* once per attach, whatever comes next */
	char subject[96];
	const int code = !usb->pkcheck[0] ? 126
	                 : process_subject(c->pid, c->uid, subject, sizeof(subject))
	                     ? run_pkcheck(usb, subject, dev)
	                     : 255;
	if (code == 0)
	{
		(void)snprintf(answer, size, "OK");
		usb->log("USB: %s's disk %s (port %d) opens without an administrator's password", c->user,
		         dev, port);
		return;
	}
	if (code != 2)
	{
		/* no udisks (its action unknown), no pkcheck, no polkit: nothing true to tell */
		(void)snprintf(answer, size, "OK");
		usb->log("USB: %s's disk %s (port %d): %s %d, no notice", c->user, dev, port,
		         usb->pkcheck[0] ? usb->pkcheck : "pkcheck", code);
		return;
	}
	struct stat st;
	const bool ruleMissing =
	    usb->rule[0] && usb->fix[0] && (stat(usb->rule, &st) != 0) && (errno == ENOENT);
	if (ruleMissing)
		(void)snprintf(answer, size,
		               "OK opening this disk will ask for an administrator's password on this "
		               "server; the server's admin can remove the prompt with: %s",
		               usb->fix);
	else
		(void)snprintf(answer, size,
		               "OK this server's security policy still asks for an administrator's "
		               "password to open USB disks; the disk works after the password is given");
	usb->log("USB: %s's disk %s (port %d) asks for an administrator's password (%s)", c->user, dev,
	         port, ruleMissing ? "the polkit rule is missing" : "polkit's answer");
}

static void detach(SesmanUsb* usb, UsbConn* c, const char* line, char* answer, size_t size)
{
	int port = -1;
	if (sscanf(line, "DETACH %d", &port) != 1)
	{
		(void)snprintf(answer, size, "NO the request is malformed");
		return;
	}
	for (size_t x = 0; x < c->portCount; x++)
	{
		if (c->ports[x] == port)
		{
			unplug(usb, c, x);
			(void)snprintf(answer, size, "OK");
			return;
		}
	}
	(void)snprintf(answer, size, "NO port %d is not this session's", port);
	usb->log("USB: %s (shadow pid %d) asked to unplug port %d, not its own: refused", c->user,
	         (int)c->pid, port);
}

static void accept_one(SesmanUsb* usb)
{
	/* non-blocking: a shadow server that sends and never reads stalls nobody but itself */
	const int fd = accept4(usb->listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
	if (fd < 0)
		return;
	struct ucred cred = { 0 };
	socklen_t len = sizeof(cred);
	char why[300] = "";
	UsbConn* slot = NULL;
	for (size_t x = 0; (x < SESMAN_USB_CONNS_MAX) && !slot; x++)
		slot = (usb->conns[x].fd < 0) ? &usb->conns[x] : NULL;
	if ((getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0) || !slot)
	{
		close(fd);
		return;
	}
	if (!usb->peer || !usb->peer(usb->custom, cred.uid, cred.pid, why, sizeof(why)))
	{
		char answer[SHADOW_USB_HELPER_LINE];
		(void)snprintf(answer, sizeof(answer), "NO %s", why[0] ? why : "not a shadow server");
		(void)shadow_usb_helper_send(fd, answer, -1);
		usb->log("USB: uid %u pid %d refused: %s", (unsigned)cred.uid, (int)cred.pid,
		         why[0] ? why : "not a shadow server");
		close(fd);
		return;
	}
	memset(slot, 0, sizeof(*slot));
	slot->fd = fd;
	slot->uid = cred.uid;
	slot->pid = cred.pid;
	struct passwd pw;
	struct passwd* found = NULL;
	char buf[4096];
	if ((getpwuid_r(cred.uid, &pw, buf, sizeof(buf), &found) == 0) && found)
		(void)snprintf(slot->user, sizeof(slot->user), "%s", pw.pw_name);
	else
		(void)snprintf(slot->user, sizeof(slot->user), "uid %u", (unsigned)cred.uid);
}

void sesman_usb_ready(SesmanUsb* usb, int fd)
{
	if (!usb || (fd < 0))
		return;
	if (fd == usb->listener)
	{
		accept_one(usb);
		return;
	}
	UsbConn* c = NULL;
	for (size_t x = 0; (x < SESMAN_USB_CONNS_MAX) && !c; x++)
		c = (usb->conns[x].fd == fd) ? &usb->conns[x] : NULL;
	if (!c)
		return;

	char line[SHADOW_USB_HELPER_LINE];
	int sock = -1;
	if (!shadow_usb_helper_recv(fd, line, sizeof(line), &sock))
	{
		/* the session ended (or the shadow server did): its devices go with it */
		conn_close(usb, c, true);
		return;
	}
	char answer[SHADOW_USB_HELPER_LINE];
	char why[300] = "";
	if (strncmp(line, "ATTACH ", 7) == 0)
		attach(usb, c, line, sock, answer, sizeof(answer));
	else if (strncmp(line, "DETACH ", 7) == 0)
		detach(usb, c, line, answer, sizeof(answer));
	else if (strncmp(line, "DISKCHECK ", 10) == 0)
		disk_check(usb, c, line, answer, sizeof(answer));
	else if (strcmp(line, "PING") == 0)
	{
		if (usb->grant && usb->grant(usb->custom, c->uid, c->pid, why, sizeof(why)))
			(void)snprintf(answer, sizeof(answer), "OK %s may attach devices", c->user);
		else
			(void)snprintf(answer, sizeof(answer), "NO %s", why[0] ? why : "no grant");
	}
	else
		(void)snprintf(answer, sizeof(answer), "NO unknown request");
	if (sock >= 0)
		close(sock);
	if (!shadow_usb_helper_send(fd, answer, -1))
		conn_close(usb, c, true);
}
