/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: route each RDP connection to the GNOME session of the
 * user it names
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
 *
 * How it works:
 *
 *   client --TCP 3389--> freerdp-shadow-sesman (root) --unix socket--> freerdp-shadow-cli
 *   (or --socket <path>:                                    (the user, in the user's
 *    ssh -L to a Unix                                        systemd manager, sharing
 *    socket, mode 0660)                                      the user's GNOME Shell)
 *
 * The client's first packet, the X.224 Connection Request, names the user in
 * its cookie ("Cookie: mstshash=<user>"). The session manager reads that packet and
 * nothing else: it finds the user's GNOME Shell (or starts a headless one,
 * when allowed), starts the shadow server in the user's own systemd manager
 * if it is not running yet, hands it the packet and then copies the bytes
 * both ways. TLS and the login (PAM, the session's owner only) happen in the
 * shadow server: the session manager never sees a password, and every client works,
 * since nothing is redirected.
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <grp.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "sesman_bind.h"
#include "sesman_brake.h"
#include "sesman_door.h"
#include "sesman_env.h"
#include "sesman_life.h"
#include "sesman_llvmpipe.h"
#include "sesman_peer.h"
#include "sesman_prestart.h"
#include "sesman_process.h"
#include "sesman_relay.h"
#include "sesman_start.h"
#include "sesman_usb.h"
#include "../shadow_usb_helper.h"
#include "sesman_tcp.h"
#if defined(WITH_SESMAN_QUIC)
#include "sesman_key.h"
#include "sesman_quic.h"
#endif
/* a server that waits for a login without a desktop (sesman_door.h) */
#if defined(WITH_SHADOW_SESMAN_UDP) && defined(WITH_SESMAN_QUIC)
#define WITH_SESMAN_DOOR
#include <stdatomic.h>
#include <sys/eventfd.h>
#include "sesman_door_cert.h"
#include "sesman_door_rules.h"
#include "sesman_ticket.h"
#endif

#if defined(WITH_SHADOW_SESMAN_UDP)
#include "sesman_udp.h"
#include "../../../libfreerdp/core/udplistener.h"
/* one control socket per connection that may relay UDP, the most upstream's listener relays */
#define UDP_RELAYS_MAX 256
#define UDP_POLL_MAX UDP_RELAYS_MAX
/* listed only where it works: an installer reads --help to know whether --udp may be given */
#define UDP_USAGE                                                                          \
	"  --udp                    also RDP's UDP on --bind/--port, relayed to each user's\n" \
	"                           shadow server (not with --socket)\n"
#else
#define UDP_POLL_MAX 1
#define UDP_USAGE ""
#endif

#define CR_MAX 1024          /* a Connection Request is far smaller */
#define CR_TIMEOUT_S 10      /* to send it */
#define SHADOW_TIMEOUT_S 120 /* for the shadow server to listen (GNOME may be starting) */
#define DESKTOP_END_MS 5000  /* for a desktop that was logged off to be gone */
#define DESKTOP_LOOK_MS 100
#define COMMAND_MS 2000 /* for systemctl to say how a unit is */
#define GNOME_SESSION "/usr/bin/gnome-session"
#define RUN_DIR "/run/freerdp-sesman" /* ours, root's */
#define AUTOSTART_ROOT RUN_DIR
#define START_SESSION     \
	SESMAN_LLVMPIPE_SHELL \
	"systemctl --user mask --runtime --quiet gnome-software.service; exec " GNOME_SESSION
#define START_SHELL SESMAN_LLVMPIPE_SHELL "exec gnome-shell --headless"
#define USER_MAX 64
#ifndef SESMAN_SHADOW
#define SESMAN_SHADOW "freerdp-shadow-cli"
#endif
/* --quic without a port: the TCP one (--port), where a client's bare /quic goes */
#define SHADOW_UNIT "freerdp-sesman-shadow" /* and the desktop's name: desktop_shadow() */
#define GNOME_UNIT "freerdp-sesman-gnome"
#define PLASMA_UNIT "freerdp-sesman-plasma"
#define SWAY_UNIT "freerdp-sesman-sway"
#define SOUL_UNIT "freerdp-sesman-soul"
/* the one Wayland socket of a Soul desktop: a Soul nested in it for debugging has another */
#define SOUL_SOCKET "wayland-soul"
/* each user's choice of desktop for the sessions started here, one word: gnome, plasma (kde),
 * sway or soul; read as the user, in the user's home */
#define DESKTOP_FILE ".config/freerdp/sesman/desktop"
#define DESKTOP_WORD_MAX 32
#define DESKTOP_READ_MS 2000 /* a file that blocks (a FIFO, a stuck mount) is no choice */

typedef enum
{
	DESKTOP_GNOME,
	DESKTOP_PLASMA,
	DESKTOP_SWAY,
	DESKTOP_SOUL,
	DESKTOP_UNKNOWN
} Desktop;

typedef struct
{
	const char* bind;
	const char* port;
	const char* socketPath;  /* --socket: a Unix socket in place of --bind/--port */
	const char* socketGroup; /* who may connect to it (mode 0660) */
	const char* shadow;
	const char* headlessGroup; /* users of this group get a headless desktop */
	const char* headlessSize;
	Desktop headlessDesktop; /* --headless-desktop: theirs when they chose none */
	char** shadowArgs;       /* after "--" */
	int shadowArgCount;
	bool udp; /* --udp: RDP's UDP on --bind/--port, relayed to each user's shadow server */
	const char* tcpCongestion; /* --tcp-congestion: bbr, cubic or system (the kernel's, default) */
	char freeMemory[40];       /* --free-memory-after: "/free-memory-after:<minutes>", "" without */
	char quic[24];        /* --quic: "/quic:<port>" for each user's shadow server, "" without */
	const char* quicPort; /* --quic's port, nullptr: the TCP one */
	bool quicRelay;       /* --quic with --udp: QUIC through the UDP listener (sesman_udp.h) */
	/* with --quic and --bind: "/quic-address:<its addresses>", so QUIC listens where TCP does */
	char quicAddress[16 + SESMAN_BIND_MAX * (SESMAN_BIND_HOST_MAX + 3)];
	SesmanBindList binds;      /* --bind's addresses (one for any without it) */
	SesmanMissing missing;     /* --missing-address: an address that cannot be bound yet */
	bool usb;                  /* plugs in the clients' USB devices for the shadow servers */
	const char* usbUsers;      /* --usb-users: also these users, besides SESMAN_USB_GROUP's */
	const char* usbVhci;       /* --usb-vhci: vhci-hcd's sysfs folder (tests) */
	const char* usbSocket;     /* --usb-socket: where the shadow servers ask (tests) */
	const char* usbOwners;     /* --usb-owners: each port's owner, for the polkit rule (tests) */
	const char* usbPolkitRule; /* --usb-polkit-rule: the rule that lifts the disk password */
	const char* usbPolkitFix;  /* --usb-polkit-fix: the command that installs it */
	const char* usbPkcheck;    /* --usb-pkcheck: pkcheck's path (tests) */
	const char* prestartFile;  /* --prestart-file: users whose servers claim QUIC before a client */
} Config;

static void logmsg(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "sesman[%d]: ", (int)getpid());
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

/* a FREERDP_SHADOW_* setting of ours that the shadow server does not get */
static void env_dropped(const char* entry, const char* why)
{
	const char* end = strchr(entry, '=');
	const int len = end ? (int)(end - entry) : (int)strlen(entry);
	logmsg("%.*s is not passed on to the shadow server: %s", len, entry, why);
}

/* ---------------------------------------------------------------------- */
/* the Connection Request                                                  */
/* ---------------------------------------------------------------------- */

static bool read_full(int fd, uint8_t* buf, size_t len)
{
	size_t got = 0;
	while (got < len)
	{
		const ssize_t n = read(fd, buf + got, len - got);
		if (n > 0)
			got += (size_t)n;
		else if ((n < 0) && (errno == EINTR))
			continue;
		else
			return false;
	}
	return true;
}

static bool write_full(int fd, const uint8_t* buf, size_t len)
{
	size_t done = 0;
	while (done < len)
	{
		const ssize_t n = write(fd, buf + done, len - done);
		if (n > 0)
			done += (size_t)n;
		else if ((n < 0) && (errno == EINTR))
			continue;
		else
			return false;
	}
	return true;
}

/* TPKT (4 bytes) + X.224 Connection Request: length indicator, code 0xE0,
 * dst-ref, src-ref, class (7 bytes), then the cookie line and the RDP
 * negotiation request. Returns the packet's length, 0 on error. */
static size_t read_connection_request(int fd, uint8_t* buf, size_t size)
{
	if (!read_full(fd, buf, 4))
		return 0;
	if (buf[0] != 3)
	{
		logmsg("not an RDP connection (TPKT version %u)", buf[0]);
		return 0;
	}
	const size_t len = ((size_t)buf[2] << 8) | buf[3];
	if ((len < 11) || (len > size))
	{
		logmsg("bad Connection Request length %zu", len);
		return 0;
	}
	if (!read_full(fd, buf + 4, len - 4))
		return 0;
	if ((buf[5] & 0xF0) != 0xE0)
	{
		logmsg("the first packet is not a Connection Request");
		return 0;
	}
	return len;
}

/* "Cookie: mstshash=<user>\r\n" -> user, without a domain ("DOM\user",
 * "user@dom"); only the characters a local user name has */
static bool cookie_user(const uint8_t* cr, size_t len, char* user, size_t size)
{
	static const char prefix[] = "Cookie: mstshash=";
	const size_t plen = sizeof(prefix) - 1;
	size_t pos = 11;

	if ((len < pos + plen) || (memcmp(cr + pos, prefix, plen) != 0))
		return false;
	pos += plen;

	size_t end = pos;
	while ((end + 1 < len) && !((cr[end] == '\r') && (cr[end + 1] == '\n')))
		end++;
	if (end + 1 >= len)
		return false;

	size_t start = pos;
	for (size_t x = pos; x < end; x++)
	{
		if (cr[x] == '\\')
			start = x + 1;
	}
	size_t stop = end;
	for (size_t x = start; x < end; x++)
	{
		if (cr[x] == '@')
		{
			stop = x;
			break;
		}
	}

	const size_t n = stop - start;
	if ((n == 0) || (n >= size) || (n > USER_MAX))
		return false;
	for (size_t x = 0; x < n; x++)
	{
		const char c = (char)cr[start + x];
		if (!isalnum((unsigned char)c) && (c != '.') && (c != '_') && (c != '-'))
			return false;
		user[x] = c;
	}
	user[n] = '\0';
	return true;
}

/* ---------------------------------------------------------------------- */
/* the user and the user's GNOME                                           */
/* ---------------------------------------------------------------------- */

/* The user named, or the one local user whose name starts with it: some
 * clients cut the cookie short (mstsc keeps 9 characters) */
static bool find_user(const char* name, struct passwd* out, char* buf, size_t size)
{
	struct passwd* found = NULL;
	if ((getpwnam_r(name, out, buf, size, &found) == 0) && found)
		return true;

	const size_t n = strlen(name);
	int matches = 0;
	char match[USER_MAX + 1] = { 0 };
	setpwent();
	for (struct passwd* pw = getpwent(); pw; pw = getpwent())
	{
		if ((pw->pw_uid >= 1000) && (pw->pw_uid < 60000) && (strncmp(pw->pw_name, name, n) == 0))
		{
			matches++;
			snprintf(match, sizeof(match), "%s", pw->pw_name);
		}
	}
	endpwent();
	if (matches != 1)
	{
		if (matches > 1)
			logmsg("'%s' names %d users: refused", name, matches);
		return false;
	}
	return (getpwnam_r(match, out, buf, size, &found) == 0) && found;
}

static bool in_group(const struct passwd* pw, const char* group)
{
	if (!group)
		return false;
	struct group* gr = getgrnam(group);
	if (!gr)
		return false;
	if (pw->pw_gid == gr->gr_gid)
		return true;
	for (char** m = gr->gr_mem; m && *m; m++)
	{
		if (strcmp(*m, pw->pw_name) == 0)
			return true;
	}
	return false;
}

/* Runs a command, waits for it; true when it exited with 0 */
static bool run(char* const argv[])
{
	const pid_t pid = fork();
	if (pid < 0)
		return false;
	if (pid == 0)
	{
		execvp(argv[0], argv);
		_exit(127);
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0)
	{
		if (errno != EINTR)
			return false;
	}
	return WIFEXITED(status) && (WEXITSTATUS(status) == 0);
}

static const char* desktop_word(Desktop desktop)
{
	switch (desktop)
	{
		case DESKTOP_GNOME:
			return "gnome";
		case DESKTOP_PLASMA:
			return "plasma";
		case DESKTOP_SWAY:
			return "sway";
		case DESKTOP_SOUL:
			return "soul";
		default:
			return "?";
	}
}

/* its name in the log, as the users know it */
static const char* desktop_name(Desktop desktop)
{
	switch (desktop)
	{
		case DESKTOP_GNOME:
			return "GNOME";
		case DESKTOP_PLASMA:
			return "KDE Plasma";
		case DESKTOP_SWAY:
			return "sway";
		case DESKTOP_SOUL:
			return "Soul";
		default:
			return "?";
	}
}

/* its compositor's process, as /proc/<pid>/status names it */
static const char* desktop_program(Desktop desktop)
{
	switch (desktop)
	{
		case DESKTOP_GNOME:
			return "gnome-shell";
		case DESKTOP_PLASMA:
			return "kwin_wayland";
		case DESKTOP_SWAY:
			return "sway";
		case DESKTOP_SOUL:
			return "soul-desktop";
		default:
			return "?";
	}
}

/* its shadow server's unit in the user's manager; <this>.sock is its socket. One for each desktop:
 * a user may run several side by side */
static const char* desktop_shadow(Desktop desktop)
{
	switch (desktop)
	{
		case DESKTOP_PLASMA:
			return SHADOW_UNIT "-plasma";
		case DESKTOP_SWAY:
			return SHADOW_UNIT "-sway";
		case DESKTOP_SOUL:
			return SHADOW_UNIT "-soul";
		case DESKTOP_GNOME:
		default:
			return SHADOW_UNIT "-gnome";
	}
}

static void shadow_socket(const struct passwd* pw, Desktop desktop, char* path, size_t size)
{
	(void)snprintf(path, size, "/run/user/%u/%s.sock", (unsigned)pw->pw_uid,
	               desktop_shadow(desktop));
}

static Desktop desktop_parse(const char* word)
{
	if (strcmp(word, "gnome") == 0)
		return DESKTOP_GNOME;
	if ((strcmp(word, "plasma") == 0) || (strcmp(word, "kde") == 0))
		return DESKTOP_PLASMA;
	if (strcmp(word, "sway") == 0)
		return DESKTOP_SWAY;
	if (strcmp(word, "soul") == 0)
		return DESKTOP_SOUL;
	return DESKTOP_UNKNOWN;
}

/* The first word of the user's DESKTOP_FILE, in lower case; false without one. Read as the user:
 * root would follow a link of the user's to a file only root may read. Only a regular file, and
 * within DESKTOP_READ_MS: anything else would hold this connection (and its UDP relay slot). */
static bool desktop_file_word(const struct passwd* pw, char* word, size_t size)
{
	int fds[2];
	if (pipe2(fds, O_CLOEXEC) < 0)
		return false;
	const pid_t pid = fork();
	if (pid < 0)
	{
		close(fds[0]);
		close(fds[1]);
		return false;
	}
	if (pid == 0)
	{
		close(fds[0]);
		if ((setgroups(0, NULL) < 0) || (setresgid(pw->pw_gid, pw->pw_gid, pw->pw_gid) < 0) ||
		    (setresuid(pw->pw_uid, pw->pw_uid, pw->pw_uid) < 0))
			_exit(1);
		char path[PATH_MAX];
		snprintf(path, sizeof(path), "%s/" DESKTOP_FILE, pw->pw_dir);
		const int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		struct stat st;
		if ((fd < 0) || (fstat(fd, &st) < 0) || !S_ISREG(st.st_mode))
			_exit(1);
		char text[DESKTOP_WORD_MAX + 1] = { 0 };
		const ssize_t got = read(fd, text, DESKTOP_WORD_MAX);
		close(fd);
		if (got < 0)
			_exit(1);
		/* the first word */
		size_t start = 0;
		while (text[start] && isspace((unsigned char)text[start]))
			start++;
		size_t end = start;
		while (text[end] && !isspace((unsigned char)text[end]))
			end++;
		const ssize_t put = write(fds[1], &text[start], end - start);
		_exit(put < 0 ? 1 : 0);
	}
	close(fds[1]);
	size_t len = 0;
	bool late = false;
	const time_t end = time(NULL) + (DESKTOP_READ_MS + 999) / 1000;
	while (len + 1 < size)
	{
		struct pollfd p = { .fd = fds[0], .events = POLLIN };
		const int ready = poll(&p, 1, DESKTOP_READ_MS);
		if ((ready < 0) && (errno == EINTR))
			continue;
		if ((ready == 0) || (time(NULL) > end))
		{
			late = true;
			break;
		}
		const ssize_t n = read(fds[0], word + len, size - 1 - len);
		if (n > 0)
			len += (size_t)n;
		else if ((n < 0) && (errno == EINTR))
			continue;
		else
			break;
	}
	close(fds[0]);
	word[len] = '\0';
	if (late)
	{
		(void)kill(pid, SIGKILL);
		logmsg("~%s/" DESKTOP_FILE " could not be read within %d ms: no choice", pw->pw_name,
		       DESKTOP_READ_MS);
		/* not waited for: a reader stuck in a hung mount dies only when the mount answers;
		 * this connection's process ends soon, and init takes the helper */
		(void)waitpid(pid, NULL, WNOHANG);
		return false;
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0)
	{
		if (errno != EINTR)
			return false;
	}
	if (!WIFEXITED(status) || (WEXITSTATUS(status) != 0))
		return false;
	for (size_t x = 0; word[x]; x++)
	{
		/* printable in the log, whatever the file holds */
		const unsigned char c = (unsigned char)word[x];
		word[x] = isprint(c) ? (char)tolower(c) : '?';
	}
	return true;
}

/* The desktop the user chose for the sessions started here, or --headless-desktop. *only: the user
 * named one that runs beside any other (sway, Soul: they take nothing of the user's session), so no
 * other desktop is shared in its place */
static Desktop user_desktop(const Config* cfg, const struct passwd* pw, bool* only)
{
	*only = false;
	char word[DESKTOP_WORD_MAX] = { 0 };
	if (!desktop_file_word(pw, word, sizeof(word)))
		return cfg->headlessDesktop;
	const Desktop desktop = desktop_parse(word);
	if (desktop == DESKTOP_UNKNOWN)
	{
		logmsg("~%s/" DESKTOP_FILE
		       " says \"%s\", which isn't gnome, plasma, sway or soul: starting %s",
		       pw->pw_name, word, desktop_word(cfg->headlessDesktop));
		return cfg->headlessDesktop;
	}
	*only = (desktop == DESKTOP_SWAY) || (desktop == DESKTOP_SOUL);
	return desktop;
}

/* Is the system unit of a headless desktop this session manager started active? */
static bool unit_is_active(const char* prefix, const struct passwd* pw)
{
	char unit[USER_MAX + 32];
	snprintf(unit, sizeof(unit), "%s-%s.service", prefix, pw->pw_name);
	char* argv[] = { "systemctl", "is-active", "--quiet", unit, NULL };
	return run(argv);
}

/* Is the user's GNOME Shell a headless one this session manager started? */
static bool headless_is_ours(const struct passwd* pw)
{
	return unit_is_active(GNOME_UNIT, pw);
}

/* Mutter answers on the user's session bus once GNOME Shell is up */
static bool mutter_ready(const struct passwd* pw, int seconds)
{
	char machine[USER_MAX + 16];
	snprintf(machine, sizeof(machine), "--machine=%s@.host", pw->pw_name);
	char* argv[] = { "busctl",
		             machine,
		             "--user",
		             "--quiet",
		             "--timeout=5",
		             "call",
		             "org.gnome.Mutter.DisplayConfig",
		             "/org/gnome/Mutter/DisplayConfig",
		             "org.gnome.Mutter.DisplayConfig",
		             "GetCurrentState",
		             NULL };
	const time_t end = time(NULL) + seconds;
	do
	{
		if (run(argv))
			return true;
		sleep(1);
	} while (time(NULL) < end);
	return false;
}

/* A desktop of the user's that runs now, and its compositor's process: *desktop, the one the user
 * chose, before the others, or only that one */
static bool running_desktop(const struct passwd* pw, bool only, Desktop* desktop, pid_t* pid)
{
	const Desktop desktops[] = { *desktop, DESKTOP_GNOME, DESKTOP_PLASMA, DESKTOP_SWAY,
		                         DESKTOP_SOUL };
	const size_t count = only ? 1 : sizeof(desktops) / sizeof(desktops[0]);
	for (size_t x = 0; x < count; x++)
	{
		*pid = sesman_process_find(NULL, pw->pw_uid, desktop_program(desktops[x]));
		if (*pid > 0)
		{
			*desktop = desktops[x];
			return true;
		}
	}
	return false;
}

/* Is a unit of a headless desktop started here still there? One that ends is */
static bool desktop_unit_there(const struct passwd* pw)
{
	char gnome[USER_MAX + 32];
	char plasma[USER_MAX + 32];
	char sway[USER_MAX + 32];
	char soul[USER_MAX + 32];
	(void)snprintf(gnome, sizeof(gnome), GNOME_UNIT "-%s.service", pw->pw_name);
	(void)snprintf(plasma, sizeof(plasma), PLASMA_UNIT "-%s.service", pw->pw_name);
	(void)snprintf(sway, sizeof(sway), SWAY_UNIT "-%s.service", pw->pw_name);
	(void)snprintf(soul, sizeof(soul), SOUL_UNIT "-%s.service", pw->pw_name);
	char* argv[] = { "systemctl", "is-active", gnome, plasma, sway, soul, NULL };
	char text[256];
	if (!sesman_process_output(argv, COMMAND_MS, text, sizeof(text)))
		return false;
	/* a line for each */
	for (const char* line = text; line && *line;)
	{
		if (sesman_unit_parse(line) == SESMAN_UNIT_THERE)
			return true;
		line = strchr(line, '\n');
		if (line)
			line++;
	}
	return false;
}

/* The desktop to share, true, or none: one is to be started. The unit of a desktop that was logged
 * off outlives its compositor for a moment, and the next one cannot start before it is gone; that
 * of a desktop another connection starts is there before its compositor. Both are waited for. */
static bool find_desktop(const struct passwd* pw, bool only, Desktop* desktop, pid_t* pid)
{
	const uint64_t end = sesman_brake_now() + DESKTOP_END_MS;
	bool waits = false;
	const char* unit = (*desktop == DESKTOP_SOUL) ? SOUL_UNIT : SWAY_UNIT;
	while (!running_desktop(pw, only, desktop, pid))
	{
		if (!(only ? unit_is_active(unit, pw) : desktop_unit_there(pw)) ||
		    (sesman_brake_now() >= end))
			return false;
		if (!waits)
			logmsg("%s: a desktop of theirs ends or starts: waiting for it", pw->pw_name);
		waits = true;
		(void)usleep(DESKTOP_LOOK_MS * 1000);
	}
	return true;
}

/* GNOME Software stays in the background of a desktop and refreshes and updates what
 * the system has. polkit takes a session with no seat for a remote one, so each of those
 * steps asks for an administrator: a dialog nobody asked for, which also takes the
 * keyboard. It starts in two ways: from the autostart, which a desktop entry of the same
 * name earlier in XDG_CONFIG_DIRS turns off for the sessions started here, and as a unit
 * the GNOME session wants, which START_SESSION masks for this boot of the user's
 * manager. */
static void hide_autostart(void)
{
	static const char* const dirs[] = { AUTOSTART_ROOT, AUTOSTART_ROOT "/xdg",
		                                AUTOSTART_ROOT "/xdg/autostart" };
	for (size_t x = 0; x < sizeof(dirs) / sizeof(dirs[0]); x++)
	{
		if ((mkdir(dirs[x], 0755) < 0) && (errno != EEXIST))
		{
			logmsg("%s: %s", dirs[x], strerror(errno));
			return;
		}
	}

	FILE* file = fopen(AUTOSTART_ROOT "/xdg/autostart/org.gnome.Software.desktop", "w");
	if (!file)
	{
		logmsg("cannot turn off the background of GNOME Software: %s", strerror(errno));
		return;
	}
	fputs("[Desktop Entry]\nType=Application\nName=GNOME Software\nHidden=true\n", file);
	fclose(file);
}

/* A headless GNOME for a user of --headless-group that has no session. It runs as a
 * system unit with a PAM session, as a display manager would start it: logind registers
 * a (wayland) session with no seat, so the user's systemd manager starts and stays as
 * long as it runs, and GNOME Shell comes up with no monitor. gnome-session gives the
 * user a whole desktop: the settings daemons (keyboard layouts, shortcuts, what X11
 * programs read for fonts and scale), the ssh agent, the autostart programs. */
static bool start_headless(const Config* cfg, const struct passwd* pw)
{
	char unit[USER_MAX + 32];
	char uid[32];
	char runtime[64];
	char bus[96];
	char machine[USER_MAX + 16];
	snprintf(unit, sizeof(unit), "--unit=" GNOME_UNIT "-%s", pw->pw_name);
	snprintf(uid, sizeof(uid), "--uid=%u", (unsigned)pw->pw_uid);
	snprintf(runtime, sizeof(runtime), "--setenv=XDG_RUNTIME_DIR=/run/user/%u",
	         (unsigned)pw->pw_uid);
	snprintf(bus, sizeof(bus), "--setenv=DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/%u/bus",
	         (unsigned)pw->pw_uid);
	snprintf(machine, sizeof(machine), "--machine=%s@.host", pw->pw_name);

	/* a system with only the shell still gets a desktop to look at */
	const bool session = access(GNOME_SESSION, X_OK) == 0;

	/* no monitor of its own: the shadow server adds one (RecordVirtual) */
	logmsg("%s has no GNOME session: starting a headless one (%s)", pw->pw_name, cfg->headlessSize);
	char* startShell[] = { "systemd-run",
		                   "--quiet",
		                   "--collect",
		                   unit,
		                   uid,
		                   "--property=PAMName=login",
		                   "--setenv=XDG_SESSION_TYPE=wayland",
		                   "--setenv=XDG_SESSION_CLASS=user",
		                   runtime,
		                   bus,
		                   "--setenv=XDG_CURRENT_DESKTOP=GNOME",
		                   "--setenv=XDG_SESSION_DESKTOP=gnome",
		                   "--setenv=DESKTOP_SESSION=gnome",
		                   "--setenv=XDG_CONFIG_DIRS=" AUTOSTART_ROOT "/xdg:/etc/xdg",
		                   "/bin/sh",
		                   "-c",
		                   session ? START_SESSION : START_SHELL,
		                   NULL };
	char* startPipewire[] = {
		"systemctl",           machine, "--user", "start", "pipewire.socket", "pipewire.service",
		"wireplumber.service", NULL
	};
	hide_autostart();
	if (!run(startShell))
	{
		logmsg("cannot start GNOME Shell for %s", pw->pw_name);
		return false;
	}
	if (!run(startPipewire))
		logmsg("PipeWire did not start for %s: no picture", pw->pw_name);
	if (!mutter_ready(pw, SHADOW_TIMEOUT_S))
	{
		logmsg("GNOME Shell of %s did not come up", pw->pw_name);
		return false;
	}
	logmsg("headless GNOME of %s is up", pw->pw_name);
	return true;
}

static int connect_unix(const char* path);
static pid_t peer_pid(int fd);

/* The Wayland socket of the user's compositor (KWin, sway, Soul): the one in the user's runtime
 * directory that answers. sway and Soul can run beside another desktop: sway takes the first free
 * wayland-<n>, so its process has to be the one behind it; Soul's has a name of its own. A Plasma
 * is alone, and KWin's wrapper makes its socket. */
static bool wayland_socket(const struct passwd* pw, Desktop desktop, char* name, size_t size)
{
	char dir[64];
	snprintf(dir, sizeof(dir), "/run/user/%u", (unsigned)pw->pw_uid);
	DIR* d = opendir(dir);
	if (!d)
		return false;
	bool found = false;
	for (struct dirent* e = readdir(d); e && !found; e = readdir(d))
	{
		if ((strncmp(e->d_name, "wayland-", 8) != 0) || strchr(e->d_name, '.') ||
		    (strlen(e->d_name) >= size))
			continue;
		if ((desktop == DESKTOP_SOUL) && (strcmp(e->d_name, SOUL_SOCKET) != 0))
			continue;
		char path[128];
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		const int fd = connect_unix(path);
		if (fd < 0)
			continue;
		const bool theirs =
		    (desktop != DESKTOP_SWAY) ||
		    sesman_process_is(NULL, peer_pid(fd), pw->pw_uid, desktop_program(desktop));
		close(fd);
		if (!theirs)
			continue;
		strcpy(name, e->d_name);
		found = true;
	}
	closedir(d);
	return found;
}

/* Plasma's classic boot (systemdBoot=false): Plasma's own boot starts KWin as a unit drawing on
 * a seat's devices, and a headless session has no seat. KWin starts Plasma instead and exits
 * with it. The file goes first in the session's XDG_CONFIG_DIRS. */
static bool plasma_config(void)
{
	static const char* const dirs[] = { AUTOSTART_ROOT, AUTOSTART_ROOT "/plasma" };
	for (size_t x = 0; x < sizeof(dirs) / sizeof(dirs[0]); x++)
	{
		if ((mkdir(dirs[x], 0755) < 0) && (errno != EEXIST))
		{
			logmsg("%s: %s", dirs[x], strerror(errno));
			return false;
		}
	}
	FILE* file = fopen(AUTOSTART_ROOT "/plasma/startkderc", "w");
	if (!file)
	{
		logmsg("cannot write Plasma's boot setting: %s", strerror(errno));
		return false;
	}
	fputs("[General]\nsystemdBoot=false\n", file);
	fclose(file);
	return true;
}

/* A headless KDE Plasma, as start_headless() a GNOME: a system unit with a PAM session (a
 * session with no seat), KWin on its virtual backend at --headless-size, Plasma in it. KWin casts
 * only while it composites with OpenGL: KWin 6.8 and newer render in software through
 * /dev/udmabuf, which the user must be able to open, older ones need a DRM render node. */
static bool start_plasma(const Config* cfg, const struct passwd* pw)
{
	char unit[USER_MAX + 32];
	char uid[32];
	char runtime[64];
	char bus[96];
	char machine[USER_MAX + 16];
	char width[16];
	char height[16];
	unsigned w = 0;
	unsigned h = 0;
	if (sscanf(cfg->headlessSize, "%ux%u", &w, &h) != 2)
		return false;
	snprintf(unit, sizeof(unit), "--unit=" PLASMA_UNIT "-%s", pw->pw_name);
	snprintf(uid, sizeof(uid), "--uid=%u", (unsigned)pw->pw_uid);
	snprintf(runtime, sizeof(runtime), "--setenv=XDG_RUNTIME_DIR=/run/user/%u",
	         (unsigned)pw->pw_uid);
	snprintf(bus, sizeof(bus), "--setenv=DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/%u/bus",
	         (unsigned)pw->pw_uid);
	snprintf(machine, sizeof(machine), "--machine=%s@.host", pw->pw_name);
	snprintf(width, sizeof(width), "%u", w);
	snprintf(height, sizeof(height), "%u", h);

	if (!plasma_config())
		return false;
	logmsg("%s has no KDE Plasma session: starting a headless one (%s)", pw->pw_name,
	       cfg->headlessSize);
	char* startPlasma[] = { "systemd-run",
		                    "--quiet",
		                    "--collect",
		                    unit,
		                    uid,
		                    "--property=PAMName=login",
		                    "--setenv=XDG_SESSION_TYPE=wayland",
		                    "--setenv=XDG_SESSION_CLASS=user",
		                    runtime,
		                    bus,
		                    "--setenv=XDG_CURRENT_DESKTOP=KDE",
		                    "--setenv=XDG_SESSION_DESKTOP=KDE",
		                    "--setenv=DESKTOP_SESSION=plasma",
		                    "--setenv=XDG_CONFIG_DIRS=" AUTOSTART_ROOT "/plasma:/etc/xdg",
		                    "kwin_wayland_wrapper",
		                    "--xwayland",
		                    "--virtual",
		                    "--width",
		                    width,
		                    "--height",
		                    height,
		                    "--exit-with-session=startplasma-wayland",
		                    NULL };
	char* startPipewire[] = {
		"systemctl",           machine, "--user", "start", "pipewire.socket", "pipewire.service",
		"wireplumber.service", NULL
	};
	if (!run(startPlasma))
	{
		logmsg("cannot start KDE Plasma for %s", pw->pw_name);
		return false;
	}
	if (!run(startPipewire))
		logmsg("PipeWire did not start for %s: no picture", pw->pw_name);

	char socketName[64];
	const time_t end = time(NULL) + SHADOW_TIMEOUT_S;
	while (!wayland_socket(pw, DESKTOP_PLASMA, socketName, sizeof(socketName)))
	{
		if ((time(NULL) >= end) || !unit_is_active(PLASMA_UNIT, pw))
		{
			logmsg("KDE Plasma of %s did not come up (it needs KWin 6.8 or newer, or a DRM "
			       "render node; see: journalctl -u " PLASMA_UNIT "-%s)",
			       pw->pw_name, pw->pw_name);
			return false;
		}
		sleep(1);
	}
	logmsg("headless KDE Plasma of %s is up (%s)", pw->pw_name, socketName);
	return true;
}

/* A headless wlroots desktop, sway or Soul, as start_plasma() a Plasma: a system unit with a PAM
 * session (a session with no seat), wlroots' headless backend with its pixman renderer (no GPU, no
 * device; the shadow server's capture is in memory anyway) and no input devices but the server's
 * virtual ones. Its output starts at wlroots' default size; the shadow server sizes it to the
 * client's. The user's own sway configuration applies, else the system's. Soul is the user's own
 * program, in ~/.local/bin, and runs as the user. */
static bool start_wlroots(const Config* cfg, const struct passwd* pw, Desktop desktop)
{
	const bool isSoul = (desktop == DESKTOP_SOUL);
	const char* prefix = isSoul ? SOUL_UNIT : SWAY_UNIT;
	const char* name = desktop_name(desktop);
	char program[PATH_MAX] = "sway";
	char current[64];
	char session[64];
	if (isSoul)
		snprintf(program, sizeof(program), "%s/.local/bin/soul", pw->pw_dir);
	snprintf(current, sizeof(current), "--setenv=XDG_CURRENT_DESKTOP=%s",
	         isSoul ? "Soul:wlroots" : "sway");
	snprintf(session, sizeof(session), "--setenv=XDG_SESSION_DESKTOP=%s", desktop_word(desktop));
	char unit[USER_MAX + 32];
	char uid[32];
	char runtime[64];
	char bus[96];
	char machine[USER_MAX + 16];
	snprintf(unit, sizeof(unit), "--unit=%s-%s", prefix, pw->pw_name);
	snprintf(uid, sizeof(uid), "--uid=%u", (unsigned)pw->pw_uid);
	snprintf(runtime, sizeof(runtime), "--setenv=XDG_RUNTIME_DIR=/run/user/%u",
	         (unsigned)pw->pw_uid);
	snprintf(bus, sizeof(bus), "--setenv=DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/%u/bus",
	         (unsigned)pw->pw_uid);
	snprintf(machine, sizeof(machine), "--machine=%s@.host", pw->pw_name);

	logmsg("%s has no %s session: starting a headless one (%s)", pw->pw_name, name,
	       cfg->headlessSize);
	char* startDesktop[] = { "systemd-run",
		                     "--quiet",
		                     "--collect",
		                     unit,
		                     uid,
		                     "--property=PAMName=login",
		                     "--setenv=XDG_SESSION_TYPE=wayland",
		                     "--setenv=XDG_SESSION_CLASS=user",
		                     runtime,
		                     bus,
		                     current,
		                     session,
		                     "--setenv=WLR_BACKENDS=headless",
		                     "--setenv=WLR_RENDERER=pixman",
		                     "--setenv=WLR_LIBINPUT_NO_DEVICES=1",
		                     "--setenv=WLR_HEADLESS_OUTPUTS=1",
		                     program,
		                     isSoul ? "desktop" : NULL,
		                     NULL };
	char* startPipewire[] = {
		"systemctl",           machine, "--user", "start", "pipewire.socket", "pipewire.service",
		"wireplumber.service", NULL
	};
	if (!run(startDesktop))
	{
		logmsg("cannot start %s for %s", name, pw->pw_name);
		return false;
	}
	if (!run(startPipewire))
		logmsg("PipeWire did not start for %s: no sound", pw->pw_name);

	char socketName[64];
	const time_t end = time(NULL) + SHADOW_TIMEOUT_S;
	while (!wayland_socket(pw, desktop, socketName, sizeof(socketName)))
	{
		if ((time(NULL) >= end) || !unit_is_active(prefix, pw))
		{
			logmsg("%s of %s did not come up (it needs %s; see: journalctl -u %s-%s)", name,
			       pw->pw_name, isSoul ? program : "1.12 or newer", prefix, pw->pw_name);
			return false;
		}
		sleep(1);
	}
	logmsg("headless %s of %s is up (%s)", name, pw->pw_name, socketName);
	return true;
}

/* ---------------------------------------------------------------------- */
/* the shadow server                                                       */
/* ---------------------------------------------------------------------- */

static int connect_unix(const char* path)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(addr.sun_path))
		return -1;
	strcpy(addr.sun_path, path);
	const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0)
	{
		close(fd);
		return -1;
	}
	return fd;
}

/* The shadow server of the user, on a unix socket in the user's runtime
 * directory; started in the user's systemd manager when it does not answer */
/* An update leaves the old server running for as long as anyone reaches it: is the program
 * behind this socket gone from disk? Asked as the user: root may lack the capability to read
 * another user's /proc/<pid>/exe, in a container for one. */
static bool server_replaced(int fd, const struct passwd* pw)
{
	struct ucred cred = { 0 };
	socklen_t len = sizeof(cred);
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
		return false;

	const pid_t pid = fork();
	if (pid < 0)
		return false;
	if (pid == 0)
	{
		if ((setgroups(0, NULL) < 0) || (setresgid(pw->pw_gid, pw->pw_gid, pw->pw_gid) < 0) ||
		    (setresuid(pw->pw_uid, pw->pw_uid, pw->pw_uid) < 0))
			_exit(0);

		char link[64];
		char exe[PATH_MAX];
		snprintf(link, sizeof(link), "/proc/%d/exe", (int)cred.pid);
		const ssize_t n = readlink(link, exe, sizeof(exe) - 1);
		if (n <= 0)
			_exit(0);
		exe[n] = '\0';
		_exit(strstr(exe, " (deleted)") ? 1 : 0);
	}

	int status = 0;
	while (waitpid(pid, &status, 0) < 0)
	{
		if (errno != EINTR)
			return false;
	}
	return WIFEXITED(status) && (WEXITSTATUS(status) == 1);
}

/* the process behind a unix socket (the shadow server), 0 when unknown */
static pid_t peer_pid(int fd)
{
	struct ucred cred = { 0 };
	socklen_t len = sizeof(cred);
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
		return 0;
	return cred.pid;
}

/* A shadow server that crashed keeps its listening socket while its core dump is written (see
 * sesman_peer.h): a client handed to it would wait for nothing. Its dump gets DUMP_GRACE_S, then
 * the unit is killed, which ends the dump (SIGKILL is the one signal a dumping process takes): no
 * core of it is kept, and the log says so. True once that process is gone. */
#define DUMP_GRACE_S 10
#define PEER_CHECK_MS 250u

static bool peer_gone_within(pid_t pid, unsigned ms)
{
	for (unsigned x = 0; x < ms / PEER_CHECK_MS; x++)
	{
		if (sesman_peer_state(NULL, pid) == SESMAN_PEER_GONE)
			return true;
		usleep(PEER_CHECK_MS * 1000u);
	}
	return sesman_peer_state(NULL, pid) == SESMAN_PEER_GONE;
}

static bool stop_crashed(const struct passwd* pw, const char* machine, const char* unit, pid_t pid)
{
	logmsg("the shadow server of %s (pid %d) crashed and is writing a core dump: waiting up to "
	       "%d s for it",
	       pw->pw_name, (int)pid, DUMP_GRACE_S);
	if (peer_gone_within(pid, DUMP_GRACE_S * 1000u))
	{
		logmsg("the shadow server of %s (pid %d) is gone, its core dump written", pw->pw_name,
		       (int)pid);
		return true;
	}

	logmsg("the core dump of the shadow server of %s (pid %d, unit %s) took over %d s: killing "
	       "the unit (SIGKILL), so no core of it is kept",
	       pw->pw_name, (int)pid, unit, DUMP_GRACE_S);
	char* killUnit[] = { "systemctl",        (char*)machine, "--user", "kill",
		                 "--signal=SIGKILL", (char*)unit,    NULL };
	if (!run(killUnit))
		logmsg("could not kill the unit %s of %s", unit, pw->pw_name);
	if (peer_gone_within(pid, 5000u))
		return true;
	logmsg("the shadow server of %s (pid %d) is still there after SIGKILL", pw->pw_name, (int)pid);
	return false;
}

static int connect_to_path(void* context)
{
	return connect_unix((const char*)context);
}

typedef struct
{
	const struct passwd* pw;
	const char* program; /* the desktop's compositor */
	pid_t pid;           /* its process, 0: not looked at */
	char* machine;
	const char* unit; /* the shadow server's */
} ShadowWatch;

static bool watch_desktop(void* context)
{
	const ShadowWatch* watch = (const ShadowWatch*)context;
	return (watch->pid <= 0) ||
	       sesman_process_is(NULL, watch->pid, watch->pw->pw_uid, watch->program);
}

static SesmanUnitState watch_unit(void* context)
{
	const ShadowWatch* watch = (const ShadowWatch*)context;
	char* argv[] = { "systemctl", watch->machine, "--user", "is-active", (char*)watch->unit, NULL };
	char text[64];
	if (!sesman_process_output(argv, COMMAND_MS, text, sizeof(text)))
		return SESMAN_UNIT_UNKNOWN;
	return sesman_unit_parse(text);
}

static void watch_stop(void* context)
{
	const ShadowWatch* watch = (const ShadowWatch*)context;
	char* argv[] = { "systemctl", watch->machine,     "--user", "--no-block",
		             "stop",      (char*)watch->unit, NULL };
	char text[64];
	(void)sesman_process_output(argv, COMMAND_MS, text, sizeof(text));
}

/* What a server is told about the desktop it is for, in its environment or, when it waits at the
 * door, on its control socket. 0; -1: cannot be told; SESMAN_START_NO_DESKTOP: it has ended */
static int desktop_facts(const Config* cfg, Desktop desktop, ShadowWatch* watch,
                         SesmanDoorDesktop* facts)
{
	const struct passwd* pw = watch->pw;
	*facts = (SesmanDoorDesktop){ .kind = (desktop == DESKTOP_PLASMA) ? SESMAN_DOOR_PLASMA
		                                  : ((desktop == DESKTOP_SWAY) || (desktop == DESKTOP_SOUL))
		                                      ? SESMAN_DOOR_SWAY /* wlroots, both */
		                                      : SESMAN_DOOR_GNOME };
	/* a headless GNOME of ours has no monitor: the shadow server adds its own,
	 * which also lets the clients draw the cursor */
	if ((desktop == DESKTOP_GNOME) && headless_is_ours(pw))
		snprintf(facts->size, sizeof(facts->size), "%s", cfg->headlessSize);
	/* KDE Plasma, sway: the KWin and wlroots subsystems find the compositor on its Wayland
	 * socket (wlroots finds sway's IPC socket in the same runtime directory). A headless one of
	 * ours follows the clients (its outputs are the server's); one the user started is mirrored,
	 * its outputs as they are (FREERDP_SHADOW_HEADLESS unset) */
	facts->headless = ((desktop == DESKTOP_PLASMA) && unit_is_active(PLASMA_UNIT, pw)) ||
	                  ((desktop == DESKTOP_SWAY) && unit_is_active(SWAY_UNIT, pw)) ||
	                  /* never on a monitor: also one the user started follows the clients */
	                  (desktop == DESKTOP_SOUL);
	if (desktop == DESKTOP_GNOME)
		return 0;

	const uint64_t end = sesman_brake_now() + DESKTOP_END_MS;
	while (!wayland_socket(pw, desktop, facts->wayland, sizeof(facts->wayland)))
	{
		/* it starts, or was logged off */
		if (!watch_desktop(watch))
			return SESMAN_START_NO_DESKTOP;
		if (sesman_brake_now() >= end)
		{
			logmsg("the %s of %s has no Wayland socket", desktop_name(desktop), pw->pw_name);
			return -1;
		}
		(void)usleep(DESKTOP_LOOK_MS * 1000);
	}
	return 0;
}

/* The command that starts a user's shadow server in the user's systemd manager */
typedef struct
{
	char unit[64];
	char ipc[160];
	char virtualMonitor[64];
	char headless[48];
	char wayland[96];
	char usbEnv[160];
	char env[SESMAN_ENV_MAX][SESMAN_ENV_LEN];
	char* argv[32 + 16 + SESMAN_ENV_MAX];
} ShadowCommand;

/* facts NULL: a server that waits at the door, its desktop is told later */
static void shadow_command(const Config* cfg, char* machine, const char* unit, const char* path,
                           const SesmanDoorDesktop* facts, ShadowCommand* command)
{
	char** argv = command->argv;
	const int max = (int)(sizeof(command->argv) / sizeof(command->argv[0]));
	int argc = 0;

	/* its log goes to the journal: WinPR's journald appender when it has one,
	 * else lines on stdout, which a pipe would buffer in blocks (stdbuf) */
	argv[argc++] = "systemd-run";
	argv[argc++] = machine;
	argv[argc++] = "--user";
	argv[argc++] = "--wait"; /* its end is seen, see sesman_start.h */
	argv[argc++] = "--collect";
	(void)snprintf(command->unit, sizeof(command->unit), "--unit=%s", unit);
	argv[argc++] = command->unit;
	argv[argc++] = "--setenv=WLOG_APPENDER=journald";
	/* USB from clients: the shadow server asks us to plug devices in (sesman_usb.h) */
	(void)snprintf(command->usbEnv, sizeof(command->usbEnv),
	               "--setenv=" SHADOW_USB_HELPER_ENV "=%s", cfg->usb ? cfg->usbSocket : "");
	argv[argc++] = command->usbEnv;
	if (facts)
	{
		(void)snprintf(command->virtualMonitor, sizeof(command->virtualMonitor),
		               "--setenv=FREERDP_SHADOW_MUTTER_VIRTUAL=%s", facts->size);
		argv[argc++] = command->virtualMonitor;
		(void)snprintf(command->headless, sizeof(command->headless),
		               "--setenv=FREERDP_SHADOW_HEADLESS=%s", facts->headless ? "1" : "");
		argv[argc++] = command->headless;
		if (facts->wayland[0])
		{
			(void)snprintf(command->wayland, sizeof(command->wayland),
			               "--setenv=WAYLAND_DISPLAY=%s", facts->wayland);
			argv[argc++] = command->wayland;
		}
	}
	/* The encoders' settings of the shadow servers (shadow_server_encoder_defaults()): a
	 * systemd-run unit starts from the user manager's environment, not from ours, so an admin's
	 * Environment= on this service reaches them only this way. */
	const size_t envCount = sesman_shadow_env(environ, command->env, SESMAN_ENV_MAX, env_dropped);
	/* systemd-run's own options, before the command */
	for (size_t x = 0; x < envCount; x++)
		argv[argc++] = command->env[x];
	argv[argc++] = "stdbuf";
	argv[argc++] = "-oL";
	argv[argc++] = "-eL";
	argv[argc++] = (char*)cfg->shadow;
	(void)snprintf(command->ipc, sizeof(command->ipc), "/ipc-socket:%s", path);
	argv[argc++] = command->ipc;
	argv[argc++] = "/sec:tls";
	if (cfg->udp)
		argv[argc++] = "/multitransport";
	if (cfg->quic[0])
		argv[argc++] = (char*)cfg->quic;
	if (cfg->quicAddress[0])
		argv[argc++] = (char*)cfg->quicAddress;
	if (cfg->freeMemory[0])
		argv[argc++] = (char*)cfg->freeMemory;
	if (!facts)
		argv[argc++] = "/sesman-door";
	for (int x = 0; (x < cfg->shadowArgCount) && (argc < max - 1); x++)
		argv[argc++] = cfg->shadowArgs[x];
	argv[argc] = NULL;
}

/* The socket of the user's shadow server, which is started when there is none; pid is the desktop's
 * compositor. -1: no server; SESMAN_START_NO_DESKTOP: that desktop has ended meanwhile */
static int shadow_connect(const Config* cfg, const struct passwd* pw, Desktop desktop, pid_t pid)
{
	char path[128];
	shadow_socket(pw, desktop, path, sizeof(path));
	const char* unit = desktop_shadow(desktop);

	char machine[USER_MAX + 16];
	snprintf(machine, sizeof(machine), "--machine=%s@.host", pw->pw_name);

	ShadowWatch watch = {
		.pw = pw, .program = desktop_program(desktop), .pid = pid, .machine = machine, .unit = unit
	};

	int fd = connect_unix(path);
	if (fd >= 0)
	{
		const pid_t server = peer_pid(fd);
		if (sesman_peer_state(NULL, server) == SESMAN_PEER_DUMPING)
		{
			close(fd);
			if (!stop_crashed(pw, machine, unit, server))
				return -1;
			fd = -1;
		}
	}
	if (fd >= 0)
	{
		if (!server_replaced(fd, pw))
			return fd;

		/* the desktop stays: a client connected to the old server has to reconnect */
		logmsg("the shadow server of %s was replaced on disk: restarting it", pw->pw_name);
		close(fd);
		char* stop[] = { "systemctl", machine, "--user", "stop", (char*)unit, NULL };
		if (!run(stop))
			logmsg("could not stop the old shadow server of %s", pw->pw_name);
	}

	SesmanDoorDesktop facts;
	const int told = desktop_facts(cfg, desktop, &watch, &facts);
	if (told != 0)
		return told;
	ShadowCommand command;
	shadow_command(cfg, machine, unit, path, &facts, &command);

	logmsg("starting the shadow server for %s", pw->pw_name);
	char reason[256];
	SesmanBrake brake;
	(void)mkdir(RUN_DIR, 0755);
	sesman_brake_open(&brake, RUN_DIR, pw->pw_uid);
	const SesmanStartWatch look = {
		.desktop = watch_desktop, .unit = watch_unit, .stop = watch_stop, .context = &watch
	};
	fd = sesman_start_watch(command.argv, connect_to_path, path, &look, SHADOW_TIMEOUT_S, &brake,
	                        reason, sizeof(reason));
	sesman_brake_close(&brake);
	if (fd < 0)
		logmsg("the shadow server of %s did not come up on %s: %s", pw->pw_name, path, reason);
	return fd;
}

/* ---------------------------------------------------------------------- */
/* a connection                                                            */
/* ---------------------------------------------------------------------- */

static uint64_t now_ms(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000u) + ((uint64_t)ts.tv_nsec / 1000000u);
}

/* The shadow server sets these on a client's socket, but behind us it has a unix socket:
 * without them a client that went away with no FIN (a closed laptop) stays connected for
 * good. The same values as FreeRDP's defaults. */
static void keep_alive(int fd)
{
	const int on = 1;
	const int idle = 5;
	const int interval = 2;
	const int count = 3;
	const unsigned ackMs = 9000;
	(void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
	(void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
	(void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
	(void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
	(void)setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &ackMs, sizeof(ackMs));
}

/* The user's desktop, started when there is none, and its compositor's process; false: none. A
 * desktop that is logged off still runs for a moment, and a client can be back that soon: the next
 * one is started once it is gone. */
static bool desktop_ready(const Config* cfg, const char* peer, const struct passwd* pw,
                          Desktop* desktop, pid_t* pid)
{
	/* the user's running desktop first, unless they named one that runs beside it */
	bool only = false;
	const Desktop chosen = user_desktop(cfg, pw, &only);
	*pid = 0;
	*desktop = chosen;
	if (find_desktop(pw, only, desktop, pid))
	{
		/* one the user started (a local login) is shared as it is: mirrored */
		if ((*desktop == DESKTOP_PLASMA) && !unit_is_active(PLASMA_UNIT, pw))
			logmsg("%s: %s runs a KDE Plasma of their own: sharing it mirrored, its monitors as "
			       "they are",
			       peer, pw->pw_name);
		else if ((*desktop == DESKTOP_SWAY) && !unit_is_active(SWAY_UNIT, pw))
			logmsg("%s: %s runs a sway of their own: sharing it mirrored, its monitors as they "
			       "are",
			       peer, pw->pw_name);
	}
	else
	{
		if (!in_group(pw, cfg->headlessGroup))
		{
			logmsg("%s: %s has no %s session: refused", peer, pw->pw_name, desktop_name(chosen));
			return false;
		}
		const bool started = (chosen == DESKTOP_PLASMA) ? start_plasma(cfg, pw)
		                     : ((chosen == DESKTOP_SWAY) || (chosen == DESKTOP_SOUL))
		                         ? start_wlroots(cfg, pw, chosen)
		                         : start_headless(cfg, pw);
		if (!started)
			return false;
		*pid = sesman_process_find(NULL, pw->pw_uid, desktop_program(chosen));
	}
	if (*desktop != chosen)
		logmsg("%s: %s chose %s, but runs %s: sharing it", peer, pw->pw_name, desktop_word(chosen),
		       desktop_name(*desktop));
	return true;
}

/* that desktop and its shadow server: the server's socket, or -1 */
static int desktop_connect(const Config* cfg, const char* peer, const struct passwd* pw,
                           Desktop* desktop)
{
	for (int tries = 0; tries < 2; tries++)
	{
		pid_t pid = 0;
		if (!desktop_ready(cfg, peer, pw, desktop, &pid))
			return -1;
		const int shadow = shadow_connect(cfg, pw, *desktop, pid);
		if (shadow != SESMAN_START_NO_DESKTOP)
			return shadow;
		logmsg("%s: the %s of %s has ended meanwhile%s", peer, desktop_name(*desktop), pw->pw_name,
		       (tries == 0) ? ": once more" : "");
	}
	return -1;
}

static void handle(const Config* cfg, int client, const char* peer, int ctl)
{
	const struct timeval tv = { .tv_sec = CR_TIMEOUT_S };
	(void)sesman_tcp_nodelay(client);
	(void)setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	keep_alive(client);
	/* the client's connection sends the picture: its congestion control is set here, as root,
	 * before the privilege drop below (no tcp_allowed_congestion_control entry needed) */
	if (strcmp(cfg->tcpCongestion, "system") != 0)
	{
		char got[16] = { 0 };
		if (sesman_tcp_cc_set(client, cfg->tcpCongestion, got, sizeof(got)))
			logmsg("%s: TCP congestion control %s (asked for %s)", peer, got, cfg->tcpCongestion);
	}

	uint8_t cr[CR_MAX];
	const size_t len = read_connection_request(client, cr, sizeof(cr));
	if (len == 0)
		return;

	char name[USER_MAX + 1];
	if (!cookie_user(cr, len, name, sizeof(name)))
	{
		logmsg("%s: the client named no user (Cookie: mstshash=): refused", peer);
		return;
	}

	struct passwd pw;
	char pwbuf[4096];
	if (!find_user(name, &pw, pwbuf, sizeof(pwbuf)))
	{
		logmsg("%s: no user '%s': refused", peer, name);
		return;
	}

	Desktop desktop = DESKTOP_UNKNOWN;
	const int shadow = desktop_connect(cfg, peer, &pw, &desktop);
	if (shadow < 0)
		return;

	/* --udp: the connection's control socket goes to the shadow server first, before RDP, and
	 * this child keeps no copy: the relay then lasts as long as the shadow server's client */
	if (ctl >= 0)
	{
#if defined(WITH_SHADOW_SESMAN_UDP)
		if (!sesman_udp_send_preamble(shadow, ctl))
			logmsg("%s: could not hand the shadow server its UDP relay: TCP only", peer);
#endif
		close(ctl);
	}

	/* nothing below needs root: copy the bytes as the user */
	if ((setgroups(0, NULL) < 0) || (setresgid(pw.pw_gid, pw.pw_gid, pw.pw_gid) < 0) ||
	    (setresuid(pw.pw_uid, pw.pw_uid, pw.pw_uid) < 0))
	{
		logmsg("cannot drop to %s: %s", pw.pw_name, strerror(errno));
		close(shadow);
		return;
	}

	const struct timeval none = { 0 };
	(void)setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &none, sizeof(none));
	logmsg("%s: %s -> the shadow server of their %s session", peer, pw.pw_name,
	       desktop_name(desktop));
	int life = -1;
	if (sesman_life_is_tcp(client) ? sesman_life_offer(shadow, cr, len, &life)
	                               : write_full(shadow, cr, len))
		sesman_relay_life(client, shadow, peer_pid(shadow), life, pw.pw_uid, logmsg);
	close(shadow);
	logmsg("%s: %s: closed", peer, pw.pw_name);
}

/* ---------------------------------------------------------------------- */
/* the listener                                                            */
/* ---------------------------------------------------------------------- */

/* one TCP listener on address (nullptr: any) and port; on a failure -1, why says why and err is
 * the errno of a failed bind() or listen() (0 for a name that does not resolve) */
static int listen_on(const char* address, const char* port, char* why, size_t whySize, int* err)
{
	struct addrinfo hints = { .ai_family = AF_UNSPEC,
		                      .ai_socktype = SOCK_STREAM,
		                      .ai_flags = AI_PASSIVE };
	struct addrinfo* res = NULL;
	why[0] = '\0';
	*err = 0;
	const int rc = getaddrinfo(address, port, &hints, &res);
	if (rc != 0)
	{
		(void)snprintf(why, whySize, "cannot resolve it: %s", gai_strerror(rc));
		return -1;
	}

	int fd = -1;
	/* prefer IPv6 (it takes IPv4 too) */
	for (int pass = 0; (pass < 2) && (fd < 0); pass++)
	{
		for (struct addrinfo* ai = res; ai && (fd < 0); ai = ai->ai_next)
		{
			if ((pass == 0) != (ai->ai_family == AF_INET6))
				continue;
			fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
			if (fd < 0)
				continue;
			const int on = 1;
			const int off = 0;
			(void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
			if (ai->ai_family == AF_INET6)
				(void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof(off));
			if ((bind(fd, ai->ai_addr, ai->ai_addrlen) < 0) || (listen(fd, 64) < 0))
			{
				*err = errno;
				(void)snprintf(why, whySize, "%s", strerror(errno));
				close(fd);
				fd = -1;
			}
		}
	}
	freeaddrinfo(res);
	return fd;
}

/* --socket: who may connect is decided by the socket's file permissions (root and the group,
 * mode 0660), not by whoever can reach a TCP port; a client still comes in over SSH
 * (ssh -L 13388:<path> user@host: ssh opens the socket as that user). The directory must
 * exist and only root may write to it (the service's RuntimeDirectory=: what is checked here
 * is then what is removed). A socket left by a sesman that is gone (nothing
 * accepts on it) is removed; one that answers, or a path that is no socket, is left alone. */
static int listen_unix(const char* path, const char* group)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(addr.sun_path))
	{
		logmsg("--socket %s: longer than %zu bytes", path, sizeof(addr.sun_path) - 1);
		return -1;
	}
	memcpy(addr.sun_path, path, strlen(path) + 1);

	gid_t gid = (gid_t)-1;
	if (group)
	{
		struct group gr;
		struct group* found = NULL;
		char buf[4096];
		if ((getgrnam_r(group, &gr, buf, sizeof(buf), &found) != 0) || !found)
		{
			logmsg("--socket-group %s: no such group", group);
			return -1;
		}
		gid = gr.gr_gid;
	}

	const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
	{
		logmsg("socket: %s", strerror(errno));
		return -1;
	}

	struct stat st;
	if (lstat(path, &st) == 0)
	{
		if (!S_ISSOCK(st.st_mode))
		{
			logmsg("--socket %s: exists and is not a socket: left alone", path);
			close(fd);
			return -1;
		}
		const int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		const int answered =
		    (probe >= 0) ? connect(probe, (const struct sockaddr*)&addr, sizeof(addr)) : -1;
		const int err = errno;
		if (probe >= 0)
			close(probe);
		if (answered == 0)
		{
			logmsg("--socket %s: another server answers on it", path);
			close(fd);
			return -1;
		}
		if ((probe < 0) || (err != ECONNREFUSED))
		{
			logmsg("--socket %s: cannot tell whether a server answers: %s", path, strerror(err));
			close(fd);
			return -1;
		}
		if (unlink(path) < 0)
		{
			logmsg("--socket %s: cannot remove the old socket: %s", path, strerror(errno));
			close(fd);
			return -1;
		}
		logmsg("--socket %s: removed the socket of a server that is gone", path);
	}

	/* never wider than 0660, not even between bind() and chown() */
	const mode_t old = umask(0117);
	const int rc = bind(fd, (const struct sockaddr*)&addr, sizeof(addr));
	umask(old);
	if (rc < 0)
	{
		logmsg("cannot listen on %s: %s", path, strerror(errno));
		close(fd);
		return -1;
	}
	if ((chown(path, (uid_t)-1, gid) < 0) || (chmod(path, 0660) < 0) || (listen(fd, 64) < 0))
	{
		logmsg("cannot listen on %s: %s", path, strerror(errno));
		(void)unlink(path);
		close(fd);
		return -1;
	}
	return fd;
}

/* a clean stop removes the socket: only the listening process, never a connection's child */
#if defined(WITH_SHADOW_SESMAN_UDP)
/* ---------------------------------------------------------------------- */
/* --udp: the relays, in the parent (root), which owns the UDP port       */
/* ---------------------------------------------------------------------- */

/* A connection's control socket: the parent's end of the socket pair it made before the fork.
 * Only that connection's shadow server can write to it (sesman_udp.h), but it runs as the
 * user: an offer is checked (sesman_udp_read_offer), at most one relay per connection, and a
 * malformed message closes the control socket. */
typedef struct
{
	int fd; /* -1: free */
	bool relayed;
	uint8_t hash[SESMAN_UDP_HASH_LEN];
	char peer[NI_MAXHOST + NI_MAXSERV + 2];
} UdpSlot;

static UdpSlot g_udpSlots[UDP_RELAYS_MAX];
static bool g_quicRelay; /* --quic with --udp: a shadow server may claim QUIC (rc 2) */

#if defined(WITH_SESMAN_DOOR)
/* The server at the door (sesman_door.h), in the parent; the functions are further down. At most
 * one, the server of the user who served QUIC last; when others can be meant, only QUIC's clients
 * with a ticket for that user get to it (door_tell). Its child holds it (door_child), and with it
 * the user's systemd manager: nothing is switched on for good, and all of it ends with this session
 * manager. */
typedef struct
{
	SesmanDoor door;      /* whose server waits, and the start of its desktop */
	UdpSlot* slot;        /* its control socket, NULL: no server waits */
	pid_t stuck;          /* a child that did not end in time (a home that does not answer) */
	pid_t holder;         /* the child that holds it, or only looks whether there may be one */
	int hold;             /* to that child, -1: none */
	uint64_t begun;       /* when that child was started */
	bool claimed;         /* its server serves QUIC */
	bool over;            /* its control socket was closed */
	bool asked;           /* its server wants the desktop */
	int64_t askedBy;      /* the user that came from, named by the kernel */
	pid_t starter;        /* the child that starts the desktop */
	bool opened;          /* a desktop was started for it */
	unsigned failed;      /* servers in a row that did not serve */
	uint64_t next;        /* the next look */
	uint64_t desktopEnds; /* until then a desktop that is still there may be about to end */
	int64_t heir;         /* who logged in meanwhile and gets QUIC when it is gone, -1: none */
	uint64_t heirUntil;   /* it stays when it is not gone by then */
	bool swap;            /* a ticket named that one, no login: a server is to wait for them */
	int64_t before;       /* for whom it waited until a ticket came, -1: nobody */
	SesmanDoorSwaps swaps;
	SesmanDoorWhy why;
	int64_t user;  /* who served QUIC last, at the last look */
	bool expected; /* when the server that serves QUIC ends, another one comes by itself */
	int ended;     /* an eventfd: a server that served QUIC has ended */
} SesmanDoorKeeper;

static SesmanDoorKeeper g_door = { .door = { .user = -1 },
	                               .hold = -1,
	                               .heir = -1,
	                               .before = -1,
	                               .why = SESMAN_DOOR_NOBODY,
	                               .user = -1,
	                               .ended = -1 };

/* For whom the clients' first packets are kept, and with waits: handed to the server that has the
 * port. Everybody only once a look found that nobody else can be meant. */
static void door_tell(freerdp_udp_listener* udp, bool waits)
{
	freerdp_udp_listener_set_other_user(udp, (g_door.why == SESMAN_DOOR_OPEN) ? -1 : g_door.user,
	                                    waits);
}

#define DOOR_LEAVE_MS 5000u /* for the server at the door to go, when nobody is connected to it */
#define DOOR_SWAP_MS 2000u  /* the same, while a client waits for the answer */

/* whether the server that has QUIC waits at the door, and makes room for uid after a login */
static bool door_yields(int64_t uid)
{
	return g_door.slot && g_door.claimed && !g_door.asked && sesman_door_yields(&g_door.door, uid);
}

/* uid logged in at their own server, over TCP */
static void door_leave(const UdpSlot* slot, int64_t uid)
{
	if (!door_yields(uid) || !sesman_door_leave(g_door.slot->fd))
		return;
	logmsg("%s: logged in and has no QUIC: %s is asked to go", slot->peer, g_door.slot->peer);
	g_door.heir = uid;
	g_door.heirUntil = now_ms() + DOOR_LEAVE_MS;
}

/* The UDP listener's thread and this one: the user a server waits for, when it can make room for
 * another one's client (-1: none), and that other user, once a ticket came (-1: none). */
static _Atomic int64_t g_doorWaits = -1;
static _Atomic int64_t g_doorWanted = -1;

/* a client showed a ticket for uid, its first packet is kept: a server for them takes the place of
 * the one that waits, when nobody is connected to that. No login yet: only so many times */
static void door_want(freerdp_udp_listener* udp, int64_t uid)
{
	SesmanDoorKeeper* d = &g_door;
	if ((d->heir < 0) && door_yields(uid))
	{
		if (!sesman_door_swap(&d->swaps, now_ms()))
			logmsg("QUIC: a client's ticket is for another user, but servers came and went too "
			       "often: %s stays",
			       d->slot->peer);
		else if (sesman_door_leave(d->slot->fd))
		{
			logmsg("QUIC: a client's ticket is for another user: %s is asked to go", d->slot->peer);
			/* until it is gone, it gets nobody but its own user's clients */
			d->heir = uid;
			d->heirUntil = now_ms() + DOOR_SWAP_MS;
			d->swap = true;
			return;
		}
	}
	/* nothing came of it: the client is told so at once */
	if (!d->swap)
		door_tell(udp, d->slot && d->claimed);
}

/* it is gone: whose server claims QUIC now, -1: nobody's. Once. */
static int64_t door_heir(freerdp_udp_listener* udp)
{
	if ((g_door.heir < 0) || g_door.slot || (now_ms() >= g_door.heirUntil) ||
	    freerdp_udp_listener_has_other(udp))
		return -1;
	const int64_t heir = g_door.heir;
	g_door.heir = -1;
	return heir;
}
#endif

static UdpSlot* udp_free_slot(void)
{
	for (size_t x = 0; x < UDP_RELAYS_MAX; x++)
		if (g_udpSlots[x].fd < 0)
			return &g_udpSlots[x];
	return NULL;
}

static void udp_slot_close(freerdp_udp_listener* udp, UdpSlot* slot)
{
	if (slot->relayed)
		(void)freerdp_udp_listener_remove_relay(udp, slot->hash);
	close(slot->fd);
	slot->fd = -1;
	slot->relayed = false;
}

/* a child: the parent's ends of the other connections' control sockets are not its own */
static void udp_slots_close_in_child(void)
{
	for (size_t x = 0; x < UDP_RELAYS_MAX; x++)
		if (g_udpSlots[x].fd >= 0)
			close(g_udpSlots[x].fd);
#if defined(WITH_SESMAN_DOOR)
	/* its other end tells the child that holds a server that this session manager is gone */
	if (g_door.hold >= 0)
		close(g_door.hold);
#endif
}

#if defined(WITH_SESMAN_QUIC)
/* a pre-started server is there within a round of the pre-start and its own start */
#define QUIC_RESET_WAIT_MS 15000u
static const char* g_prestartFile;

/* whether the server of the user who served QUIC last comes back by itself: then it tells the last
 * one's clients, and they come back over QUIC (sesman_quic_reset_wait) */
static void quic_reset_wait_update(void)
{
	uint32_t wait = 0;
	const int64_t last = sesman_key_last();
	SesmanPrestartUsers users;
	if ((last >= 0) && g_prestartFile && g_prestartFile[0] &&
	    sesman_prestart_read(g_prestartFile, &users))
	{
		for (size_t x = 0; x < users.count; x++)
		{
			struct passwd pw;
			char buffer[4096];
			if (find_user(users.name[x], &pw, buffer, sizeof(buffer)) &&
			    ((int64_t)pw.pw_uid == last))
				wait = QUIC_RESET_WAIT_MS;
		}
	}
#if defined(WITH_SESMAN_DOOR)
	if (g_door.expected)
		wait = QUIC_RESET_WAIT_MS;
#endif
	sesman_quic_reset_wait(wait);
}
#endif

#if defined(WITH_SESMAN_DOOR)
/* The tickets of sesman_ticket.h, on the UDP listener's threads; the file is this process's own
 * thread's: ticket_tick(), which g_ticketWake wakes. */
static _Atomic int64_t g_quicUser = -1; /* whose server has QUIC, or had it last */
static int g_ticketWake = -1;
static uint64_t g_ticketNext;
#define TICKET_SAVE_MS                                                        \
	1000u /* between two writes: a user's server may ask as often as it likes \
	       */

static void ticket_changed(void)
{
	const uint64_t one = 1;
	const ssize_t rc = write(g_ticketWake, &one, sizeof(one));
	(void)rc; /* it can only be full: then it is readable already */
}

static INT64 ticket_who(void* custom, const BYTE* ticket, BOOL* comes)
{
	(void)custom;
	const int64_t uid = sesman_ticket_use(ticket, (uint64_t)time(NULL));
	if (uid < 0)
		return -1;
	const int64_t waits = atomic_load(&g_doorWaits);
	*comes = (waits >= 0) && (waits != uid);
	if (*comes)
		atomic_store(&g_doorWanted, uid);
	ticket_changed(); /* wakes door_tick() too */
	return uid;
}

static BOOL ticket_make(void* custom, BYTE* ticket)
{
	(void)custom;
	const int64_t uid = atomic_load(&g_quicUser);
	if ((uid < 0) || !sesman_ticket_new((uid_t)uid, ticket, (uint64_t)time(NULL)))
		return FALSE;
	ticket_changed();
	return TRUE;
}

static bool g_ticketDue; /* something is to be written */

/* the ms poll() may sleep before ticket_tick() has work, -1: none */
static int ticket_timeout(void)
{
	const uint64_t now = now_ms();
	return !g_ticketDue ? -1 : (g_ticketNext > now) ? (int)(g_ticketNext - now) : 0;
}

static void ticket_tick(void)
{
	uint64_t count = 0;
	if ((g_ticketWake >= 0) &&
	    (read(g_ticketWake, &count, sizeof(count)) == (ssize_t)sizeof(count)))
		g_ticketDue = true;
	if (!g_ticketDue || (now_ms() < g_ticketNext))
		return;
	g_ticketDue = false;
	g_ticketNext = now_ms() + TICKET_SAVE_MS;
	sesman_ticket_save();
}

static void ticket_init(freerdp_udp_listener* udp)
{
	g_ticketWake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (g_ticketWake < 0)
	{
		logmsg("QUIC: eventfd: %s: no tickets", strerror(errno));
		return;
	}
	sesman_ticket_init((uint64_t)time(NULL));
	freerdp_udp_listener_set_other_tickets(udp, ticket_who, ticket_make, NULL);
}
#endif

/* yes to a QUIC claim, with the key of the user it came from when there is one */
static bool udp_answer_claim(int ctl, int64_t uid)
{
#if defined(WITH_SESMAN_QUIC)
	uint8_t key[SESMAN_UDP_KEY_LEN];
	if ((uid >= 0) && sesman_key_for_user((uid_t)uid, key))
	{
		const bool sent = sesman_udp_answer_key(ctl, key);
		explicit_bzero(key, sizeof(key));
		return sent;
	}
#else
	(void)uid;
#endif
	return sesman_udp_answer(ctl, true);
}

static void udp_slot_ready(freerdp_udp_listener* udp, UdpSlot* slot)
{
	uint8_t hash[SESMAN_UDP_HASH_LEN];
	int fd = -1;
	int64_t uid = -1;
	const int rc = sesman_udp_read_offer(slot->fd, hash, &fd, &uid);
	if (rc == 2)
	{
		/* a QUIC claim: the first shadow server's while its end is open */
		bool relayed = false;
#if defined(WITH_SESMAN_DOOR)
		/* the one at the door may claim it for a TCP client that came before its own socket */
		const bool door = g_door.slot && ((g_door.slot == slot) || (g_door.door.user == uid));
		if (!freerdp_udp_listener_has_other(udp))
		{
			door_tell(udp, door);
			atomic_store(&g_quicUser, uid);
		}
#endif
		if (!g_quicRelay)
			logmsg("%s: claims QUIC, which this session manager does not relay: refused",
			       slot->peer);
		else if (freerdp_udp_listener_set_other(udp, fd))
		{
			/* The shadow server dropped every connection of its last relay before this claim
			 * (shadow_sesman_udp_claim_quic), and from here on it alone answers for connections
			 * nobody knows: the listener asks quic_relay_answer() no more. Whoever lets connections
			 * live on over a restart of this session manager must first take the answers for
			 * unknown connections away, here and there. */
			relayed = true;
			fd = -1; /* the listener's now */
			logmsg("%s: its shadow server serves QUIC on this session manager's UDP ports",
			       slot->peer);
		}
		else
			logmsg("%s: claims QUIC, which another user's shadow server serves: refused",
			       slot->peer);
		if (fd >= 0)
			close(fd);
		if (!relayed)
#if defined(WITH_SESMAN_DOOR)
			(void)(door_yields(uid) ? sesman_udp_answer_tell(slot->fd)
			                        : sesman_udp_answer(slot->fd, false));
#else
			(void)sesman_udp_answer(slot->fd, false);
#endif
		else if (!udp_answer_claim(slot->fd, uid))
			logmsg("%s: could not answer its QUIC claim", slot->peer);
#if defined(WITH_SESMAN_QUIC)
		if (relayed)
		{
			sesman_key_set_last(uid);
			quic_reset_wait_update();
		}
#endif
#if defined(WITH_SESMAN_DOOR)
		if (relayed && door)
		{
			g_door.claimed = true;
			g_door.before = -1;
		}
		else if (relayed)
		{
			/* whether one comes after this one ends */
			g_door.failed = 0;
			g_door.next = 0;
		}
#endif
		return;
	}
	if (rc == 3)
	{
#if defined(WITH_SESMAN_DOOR)
		if (g_door.slot == slot)
		{
			g_door.asked = true;
			g_door.askedBy = uid;
			return;
		}
#endif
		logmsg("%s: asks for a desktop, but does not wait at the door: refused", slot->peer);
		(void)sesman_door_answer(slot->fd, NULL);
		return;
	}
	if (rc == 4)
	{
#if defined(WITH_SESMAN_DOOR)
		door_leave(slot, uid);
#endif
		return;
	}
	if (rc == 1)
	{
		bool relayed = false;
		if (slot->relayed)
			logmsg("%s: a second UDP offer on one connection: refused", slot->peer);
		else if (freerdp_udp_listener_add_relay(udp, hash, fd))
		{
			relayed = true;
			fd = -1; /* the relay's now */
			slot->relayed = true;
			memcpy(slot->hash, hash, sizeof(hash));
			logmsg("%s: relaying its UDP", slot->peer);
		}
		else
			logmsg("%s: UDP relay refused (its cookie is taken, or %d relays are in use): TCP only",
			       slot->peer, UDP_RELAYS_MAX);
		if (fd >= 0)
			close(fd);
		if (!sesman_udp_answer(slot->fd, relayed) && relayed)
			logmsg("%s: could not answer its UDP offer", slot->peer);
		return;
	}
	if (rc < 0)
		logmsg("%s: a malformed UDP offer: its control socket is closed", slot->peer);
	udp_slot_close(udp, slot);
#if defined(WITH_SESMAN_DOOR)
	if (g_door.slot == slot)
		g_door.over = true;
#endif
}
#endif

#if defined(WITH_SHADOW_SESMAN_UDP)
/* --prestart-file: a listed user's shadow server claims QUIC before any client comes
 * (sesman_prestart.h). One try at a time, every PRESTART_ROUND_MS while no server serves QUIC:
 * after a boot, a server that ended, an install that restarted it. */
#define PRESTART_ROUND_MS 10000u
#define PRESTART_WAIT_MS 15000u
/* a try that did not end with QUIC served waits longer each time, up to this */
#define PRESTART_BACKOFF_MAX_MS 300000u

static uint64_t g_prestartNext;
static pid_t g_prestartPid;      /* the try's child; 0: none */
static unsigned g_prestartTries; /* tries since a server last served QUIC */

/* until the shadow server closes a control-only connection: it claimed QUIC, or (older) refused the
 * preamble */
static void wait_closed(int shadow)
{
	const uint64_t end = now_ms() + PRESTART_WAIT_MS;
	while (now_ms() < end)
	{
		struct pollfd p = { .fd = shadow, .events = POLLIN };
		const int rc = poll(&p, 1, 1000);
		if ((rc < 0) && (errno != EINTR))
			break;
		if ((rc > 0) && p.revents)
		{
			char buf[64];
			if (read(shadow, buf, sizeof(buf)) <= 0)
				break;
		}
	}
}

/* the child: the user's shadow server, reached (or started) as for a client, gets the
 * control-only preamble; it claims QUIC on the control socket and closes the connection */
static void prestart_child(const Config* cfg, const struct passwd* pw, Desktop desktop, pid_t pid,
                           int ctl)
{
	/* of several, the one a client would get; read here, the file may take a while */
	bool only = false;
	Desktop chosen = user_desktop(cfg, pw, &only);
	pid_t compositor = 0;
	if (running_desktop(pw, only, &chosen, &compositor))
	{
		desktop = chosen;
		pid = compositor;
	}
	else if (only)
	{
		/* a login starts it; QUIC is not given to another desktop meanwhile */
		close(ctl);
		return;
	}
	const int shadow = shadow_connect(cfg, pw, desktop, pid);
	if (shadow < 0)
	{
		logmsg("pre-start %s: its shadow server did not answer", pw->pw_name);
		close(ctl);
		return;
	}
	const bool sent = sesman_udp_send_control_preamble(shadow, ctl);
	close(ctl);
	if (!sent)
		logmsg("pre-start %s: could not hand its shadow server the control socket", pw->pw_name);
	else
		wait_closed(shadow);
	close(shadow);
}

/* the parent: whether a listed user's server is to be pre-started now (*pw, *desktop, *pid) */
static bool prestart_due(const Config* cfg, freerdp_udp_listener* udp, struct passwd* pw,
                         char* pwbuf, size_t size, Desktop* desktop, pid_t* pid)
{
	if (!g_quicRelay || !udp)
		return false;
#if defined(WITH_SESMAN_DOOR)
	/* the server at the door made room for them: listed or not */
	const int64_t heir = door_heir(udp);
	struct passwd* found = NULL;
	if ((heir >= 0) && (getpwuid_r((uid_t)heir, pw, pwbuf, size, &found) == 0) && found &&
	    running_desktop(pw, false, desktop, pid))
		return true;
#endif
	if (!cfg->prestartFile || !cfg->prestartFile[0])
		return false;
	const uint64_t now = now_ms();
	if (now < g_prestartNext)
		return false;
	g_prestartNext = now + PRESTART_ROUND_MS;
	/* children are reaped by the kernel (SIGCHLD ignored): one that ended is gone */
	if ((g_prestartPid > 0) && (kill(g_prestartPid, 0) == 0))
		return false;
	g_prestartPid = 0;
	if (freerdp_udp_listener_has_other(udp))
	{
		g_prestartTries = 0;
		return false;
	}

	static bool unreadable;
	SesmanPrestartUsers users;
	if (!sesman_prestart_read(cfg->prestartFile, &users))
	{
		if (!unreadable)
			logmsg("pre-start: %s cannot be read (%s): no server is pre-started", cfg->prestartFile,
			       strerror(errno));
		unreadable = true;
		return false;
	}
	unreadable = false;
	for (size_t x = 0; x < users.count; x++)
	{
		if (find_user(users.name[x], pw, pwbuf, size) && running_desktop(pw, false, desktop, pid))
		{
			if (users.skipped > 0)
				logmsg("pre-start: %zu lines of %s are no user name", users.skipped,
				       cfg->prestartFile);
			/* 10 s, then 20, 40, ... 5 min while tries do not end with QUIC served */
			uint64_t wait = PRESTART_ROUND_MS;
			for (unsigned k = 0; (k < g_prestartTries) && (wait < PRESTART_BACKOFF_MAX_MS); k++)
				wait *= 2;
			if (wait > PRESTART_BACKOFF_MAX_MS)
				wait = PRESTART_BACKOFF_MAX_MS;
			g_prestartNext = now + wait;
			g_prestartTries++;
			return true;
		}
	}
	return false;
}

/* the ms poll() may sleep before prestart_due() has work, -1: never */
static int prestart_timeout(const Config* cfg)
{
	if (!g_quicRelay || !cfg->prestartFile || !cfg->prestartFile[0])
		return -1;
	const uint64_t now = now_ms();
	return (g_prestartNext > now) ? (int)(g_prestartNext - now) : 0;
}
#endif

#if defined(WITH_SESMAN_QUIC)
/* the key that lets a user's next shadow server tell the last one's clients at once that it is
 * gone (sesman_key.h), in systemd's StateDirectory= */
static void quic_key_init(void)
{
	char dir[PATH_MAX] = { 0 };
	const char* state = getenv("STATE_DIRECTORY"); /* maybe a list: the first */
	if (state)
		(void)snprintf(dir, sizeof(dir), "%.*s", (int)strcspn(state, ":"), state);
	switch (sesman_key_init(dir[0] ? dir : NULL))
	{
		case SESMAN_KEY_READ:
			break;
		case SESMAN_KEY_CREATED:
			logmsg("QUIC: a new key for its resets in %s", dir);
			break;
		case SESMAN_KEY_REPLACED:
			logmsg("QUIC: the key for its resets in %s was damaged or open to others: a new one",
			       dir);
			break;
		case SESMAN_KEY_UNSAVED:
			logmsg("QUIC: the key for its resets is not kept (%s): after a restart of this session "
			       "manager, clients wait for their own timeout",
			       dir[0] ? "its directory cannot be used" : "no StateDirectory=");
			break;
		case SESMAN_KEY_NONE:
		default:
			logmsg("QUIC: no key for its resets: clients of a shadow server that is gone wait for "
			       "their own timeout");
			break;
	}
}

/* --quic with --udp: no shadow server serves QUIC yet (FreeRDP_UdpOtherAnswerFn) */
static size_t quic_relay_answer(void* custom, const struct sockaddr* from, const BYTE* data,
                                size_t length, BYTE* out, size_t size)
{
	(void)custom;
	const size_t refusal = sesman_quic_answer(data, length, out, size);
	return (refusal > 0) ? refusal : sesman_quic_reset(from, now_ms(), data, length, out, size);
}
#endif

static const char* g_socketPath = NULL;
static pid_t g_listenerPid = 0;

static void on_stop(int sig)
{
	if (g_socketPath && (getpid() == g_listenerPid))
		(void)unlink(g_socketPath);
	signal(sig, SIG_DFL);
	raise(sig);
}

/* ---------------------------------------------------------------------- */
/* the listeners: one per --bind address, and the ones still waiting       */
/* ---------------------------------------------------------------------- */

#define WHY_MAX 160

typedef struct
{
	size_t count;
	int fd[SESMAN_BIND_MAX];            /* TCP; -1: not listening (yet) */
	bool udpOpen[SESMAN_BIND_MAX];      /* --udp: its UDP ports all opened */
	char why[SESMAN_BIND_MAX][WHY_MAX]; /* why it waits; "" once it listens */
	int err[SESMAN_BIND_MAX];           /* and its errno (EADDRNOTAVAIL: not here yet) */
#if defined(WITH_SHADOW_SESMAN_UDP)
	freerdp_udp_listener* udp;
	/* the TCP port's, and --quic's port if another */
	UINT16 udpPort[2];
	size_t udpPorts;
	bool udpPortOpen[SESMAN_BIND_MAX][2];
#endif
} Listeners;

/* binds what is missing of address x: its TCP listener, then its UDP; true when both are there */
static bool listeners_bind(const Config* cfg, Listeners* ls, size_t x)
{
	const SesmanBind* b = &cfg->binds.entries[x];
	const char* host = b->host[0] ? b->host : NULL;
	if (ls->fd[x] < 0)
	{
		ls->fd[x] = listen_on(host, cfg->port, ls->why[x], sizeof(ls->why[x]), &ls->err[x]);
		if (ls->fd[x] < 0)
			return false;
	}
#if defined(WITH_SHADOW_SESMAN_UDP)
	if (ls->udp && !ls->udpOpen[x])
	{
		for (size_t p = 0; p < ls->udpPorts; p++)
		{
			if (ls->udpPortOpen[x][p])
				continue;
			if (!freerdp_udp_listener_open(ls->udp, host, ls->udpPort[p]))
			{
				(void)snprintf(ls->why[x], sizeof(ls->why[x]),
				               "TCP listens, UDP %u cannot be opened yet",
				               (unsigned)ls->udpPort[p]);
				ls->err[x] = 0;
				return false;
			}
			ls->udpPortOpen[x][p] = true;
		}
		ls->udpOpen[x] = true;
	}
#endif
	ls->why[x][0] = '\0';
	return true;
}

static bool listeners_waiting(const Listeners* ls)
{
	for (size_t x = 0; x < ls->count; x++)
		if (ls->why[x][0])
			return true;
	return false;
}

/* "waiting for the address to appear" for an address not on this computer (yet), the reason for
 * anything else (a name that does not resolve, the port taken) */
static void listeners_log_wait(const Config* cfg, const Listeners* ls, size_t x)
{
	if (ls->err[x] == EADDRNOTAVAIL)
		logmsg("%s:%s: waiting for the address to appear; trying again every %d s",
		       cfg->binds.entries[x].shown, cfg->port, SESMAN_BIND_RETRY_S);
	else
		logmsg("%s:%s: cannot listen yet (%s); trying again every %d s",
		       cfg->binds.entries[x].shown, cfg->port, ls->why[x], SESMAN_BIND_RETRY_S);
}

/* "<a>:<port> and <b>:<port>": the addresses that listen (TCP), or with udp those with UDP */
static void listeners_join(const Config* cfg, const Listeners* ls, bool udp, char* out, size_t size)
{
	out[0] = '\0';
	size_t used = 0;
	for (size_t x = 0; x < ls->count; x++)
	{
		if (udp ? !ls->udpOpen[x] : (ls->fd[x] < 0))
			continue;
		const int rc = snprintf(out + used, size - used, "%s%s:%s", used ? " and " : "",
		                        cfg->binds.entries[x].shown, cfg->port);
		if ((rc < 0) || ((size_t)rc >= size - used))
			return;
		used += (size_t)rc;
	}
}

/* the start: one line for the addresses that listen, as with one --bind (a kit test reads it),
 * one for UDP, one for each that waits */
static void listeners_log_start(const Config* cfg, const Listeners* ls)
{
	char joined[SESMAN_BIND_MAX * (SESMAN_BIND_HOST_MAX + 16)];
	listeners_join(cfg, ls, false, joined, sizeof(joined));
	if (joined[0])
		logmsg("listening on %s%s%s%s%s", joined, cfg->headlessGroup ? ", headless " : "",
		       cfg->headlessGroup ? desktop_name(cfg->headlessDesktop) : "",
		       cfg->headlessGroup ? " for group " : "",
		       cfg->headlessGroup ? cfg->headlessGroup : "");
	else
		logmsg("no address to listen on yet; trying again every %d s", SESMAN_BIND_RETRY_S);
#if defined(WITH_SHADOW_SESMAN_UDP)
	if (ls->udp)
	{
		listeners_join(cfg, ls, true, joined, sizeof(joined));
		if (joined[0])
			logmsg("UDP on %s, relayed to each user's shadow server", joined);
	}
#endif
	for (size_t x = 0; x < ls->count; x++)
		if (ls->why[x][0])
			listeners_log_wait(cfg, ls, x);
}

/* the addresses still waiting, tried again: a line when one listens, and when the reason another
 * waits for changes */
static void listeners_retry(const Config* cfg, Listeners* ls)
{
	for (size_t x = 0; x < ls->count; x++)
	{
		if (!ls->why[x][0])
			continue;
		char before[WHY_MAX];
		memcpy(before, ls->why[x], sizeof(before));
		if (listeners_bind(cfg, ls, x))
		{
#if defined(WITH_SHADOW_SESMAN_UDP)
			const bool udp = ls->udp != NULL;
#else
			const bool udp = false;
#endif
			logmsg("listening on %s:%s now%s", cfg->binds.entries[x].shown, cfg->port,
			       udp ? " (TCP and UDP)" : "");
		}
		else if (strcmp(before, ls->why[x]) != 0)
			listeners_log_wait(cfg, ls, x);
	}
}

/* a child: none of the listeners is its own */
static void listeners_close(Listeners* ls)
{
	for (size_t x = 0; x < ls->count; x++)
	{
		if (ls->fd[x] >= 0)
			close(ls->fd[x]);
		ls->fd[x] = -1;
	}
}

static SesmanUsb* g_usb;

#if defined(WITH_SESMAN_DOOR)
/* ---------------------------------------------------------------------- */
/* --quic with --udp: a server at the door                                 */
/* ---------------------------------------------------------------------- */

/* After a boot or a logout no server serves QUIC, and only a TCP connection started a desktop. Now
 * the session manager starts the server of the user who served QUIC last without a desktop: it
 * checks a login, asks for the desktop, and goes on as that desktop's server (sesman_door.h). */
#define DOOR_END_MS 10000u    /* for the last desktop and its server to be gone */
#define DOOR_SOON_MS 250u     /* until the next look meanwhile */
#define DOOR_START_S 60       /* for the server to listen */
#define DOOR_CLAIM_MS 100000u /* from the look to its QUIC claim */
#define DOOR_LIVED_MS 60000u  /* a server that waited this long is no failed start */

/* a child, as the user: whether the certificate can be read */
static bool door_certificate(const struct passwd* pw)
{
	const pid_t pid = fork();
	if (pid < 0)
		return false;
	if (pid == 0)
	{
		if ((initgroups(pw->pw_name, pw->pw_gid) < 0) ||
		    (setresgid(pw->pw_gid, pw->pw_gid, pw->pw_gid) < 0) ||
		    (setresuid(pw->pw_uid, pw->pw_uid, pw->pw_uid) < 0))
			_exit(1);
		_exit(sesman_door_cert_usable(pw->pw_dir) ? 0 : 1);
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0)
	{
		if (errno != EINTR)
			return false;
	}
	return WIFEXITED(status) && (WEXITSTATUS(status) == 0);
}

/* a child: whether somebody else than pw can be meant by a client that comes over QUIC */
static bool door_others(const Config* cfg, const struct passwd* pw)
{
	const struct group* gr = cfg->headlessGroup ? getgrnam(cfg->headlessGroup) : NULL;
	if (!gr)
		return true;
	const gid_t gid = gr->gr_gid;
	for (char** m = gr->gr_mem; m && *m; m++)
	{
		if (strcmp(*m, pw->pw_name) != 0)
			return true;
	}
	bool others = false;
	setpwent();
	for (const struct passwd* other = getpwent(); other && !others; other = getpwent())
	{
		if (other->pw_uid != pw->pw_uid)
			others = (other->pw_gid == gid) || sesman_door_cert_possible(other->pw_dir);
	}
	endpwent();
	return others;
}

/* a child: may a server wait for pw, as far as it does not depend on what runs now? */
static SesmanDoorWhy door_why(const Config* cfg, const struct passwd* pw)
{
	const SesmanDoorFacts facts = { .quic = true,
		                            .last = (int64_t)pw->pw_uid,
		                            .member = in_group(pw, cfg->headlessGroup),
		                            .others = door_others(cfg, pw),
		                            .certificate = door_certificate(pw) };
	return sesman_door_why(&facts);
}

static bool door_say(int hold, SesmanDoorWhy why)
{
	const uint8_t word = (uint8_t)why;
	return send(hold, &word, sizeof(word), MSG_NOSIGNAL) == (ssize_t)sizeof(word);
}

/* The child that holds a server at the door: says whether there may be one, starts it, gives it the
 * control socket, and stays as long as it waits. ctl -1: only says it. */
static void door_child(const Config* cfg, const struct passwd* pw, int ctl, int hold)
{
	SesmanDoorWhy why = door_why(cfg, pw);
	if (!door_say(hold, why) || (ctl < 0) || !sesman_door_is_open(why))
		return;

	/* no desktop yet: this server waits under the name of the one that will be started */
	bool only = false;
	const Desktop desktop = user_desktop(cfg, pw, &only);
	const char* unit = desktop_shadow(desktop);
	char path[128];
	char machine[USER_MAX + 16];
	shadow_socket(pw, desktop, path, sizeof(path));
	(void)snprintf(machine, sizeof(machine), "--machine=%s@.host", pw->pw_name);

	/* the last desktop's server is about to go */
	const uint64_t gone = now_ms() + DOOR_END_MS;
	for (int fd = connect_unix(path); fd >= 0; fd = connect_unix(path))
	{
		close(fd);
		if (now_ms() >= gone)
		{
			logmsg("QUIC: another server of %s runs: none waits for a login", pw->pw_name);
			return;
		}
		(void)usleep(DOOR_SOON_MS * 1000u);
	}

	ShadowCommand command;
	shadow_command(cfg, machine, unit, path, NULL, &command);
	logmsg("QUIC: starting a server for %s that waits for a login, without a desktop", pw->pw_name);
	char reason[256];
	SesmanStart start;
	SesmanBrake brake;
	(void)mkdir(RUN_DIR, 0755);
	sesman_brake_open(&brake, RUN_DIR, pw->pw_uid);
	const int server = sesman_start_hold(command.argv, connect_to_path, path, DOOR_START_S, &brake,
	                                     &start, reason, sizeof(reason));
	sesman_brake_close(&brake);
	if (server < 0)
	{
		logmsg("QUIC: no server waits for a login of %s: %s", pw->pw_name, reason);
		return;
	}
	const bool sent = sesman_udp_send_door_preamble(server, ctl);
	close(ctl);
	if (sent)
		wait_closed(server);
	close(server);

	bool stop = !sent;
	uint64_t look = now_ms() + SESMAN_DOOR_LOOK_MS;
	while (!stop && (sesman_start_state(&start, 0) == SESMAN_START_RUNS))
	{
		const uint64_t now = now_ms();
		if (now >= look)
		{
			look = now + SESMAN_DOOR_LOOK_MS;
			const SesmanDoorWhy was = why;
			why = door_why(cfg, pw);
			if (why != was)
				(void)door_say(hold, why);
			if (!sesman_door_is_open(why))
			{
				stop = true;
				break;
			}
		}
		/* without its pipe, systemd-run's end is seen a little later */
		struct pollfd p[2] = { { .fd = hold, .events = POLLIN },
			                   { .fd = start.out, .events = POLLIN } };
		const uint64_t left = look - now;
		(void)poll(p, (start.out >= 0) ? 2 : 1,
		           ((start.out >= 0) || (left < 1000u)) ? (int)left : 1000);
		if (p[0].revents)
		{
			/* a word: its desktop is there, and with it all that this child was for; no more than
			 * an end: the session manager is gone */
			uint8_t word = 0;
			stop = recv(hold, &word, sizeof(word), 0) <= 0;
			break;
		}
	}
	if (stop && (sesman_start_state(&start, 0) == SESMAN_START_RUNS))
	{
		/* at once, not when systemd ends the user's manager */
		char* argv[] = { "systemctl", machine, "--user", "stop", (char*)unit, NULL };
		if (!run(argv))
			logmsg("could not stop the server of %s that waits for a login", pw->pw_name);
	}
	sesman_start_free(&start);
}

static int g_doorCtl = -1; /* door_desktop_child()'s only */

/* SIGALRM: the desktop takes too long; only what a signal handler may call */
static void door_desktop_late(int sig)
{
	static const char words[] = "sesman: QUIC: the desktop did not start in time\n";
	(void)sig;
	(void)sesman_door_answer(g_doorCtl, NULL);
	const ssize_t rc = write(STDERR_FILENO, words, sizeof(words) - 1);
	(void)rc;
	_exit(1);
}

/* The child that starts the desktop for a client that logged in at the door: the same way as for
 * one that comes over TCP, then the answer. It keeps its time itself: the parent, root, never
 * sends a signal to a process number that may be somebody else's by then. */
static void door_desktop_child(const Config* cfg, const struct passwd* pw, int ctl)
{
	g_doorCtl = ctl;
	(void)signal(SIGALRM, door_desktop_late);
	(void)alarm(SESMAN_DOOR_START_MS / 1000u);

	SesmanDoorDesktop facts;
	bool there = false;
	const SesmanDoorWhy why = door_why(cfg, pw);
	if (!sesman_door_is_open(why))
		logmsg("QUIC: %s logged in, but no desktop is started: %s", pw->pw_name,
		       sesman_door_why_text(why));
	for (int tries = 0; sesman_door_is_open(why) && !there && (tries < 2); tries++)
	{
		Desktop desktop = DESKTOP_UNKNOWN;
		pid_t pid = 0;
		if (!desktop_ready(cfg, "QUIC", pw, &desktop, &pid))
			break;
		ShadowWatch watch = { .pw = pw, .program = desktop_program(desktop), .pid = pid };
		const int told = desktop_facts(cfg, desktop, &watch, &facts);
		there = told == 0;
		if (told != SESMAN_START_NO_DESKTOP)
			break;
	}
	(void)alarm(0); /* one answer */
	if (there && !sesman_door_answer(ctl, &facts))
	{
		logmsg("QUIC: the server of %s cannot be told about the desktop", pw->pw_name);
		there = false;
	}
	if (!there)
		(void)sesman_door_answer(ctl, NULL);
}

/* what a child of the parent's does first */
static void door_in_child(Listeners* ls, freerdp_udp_listener* udp)
{
	listeners_close(ls);
	sesman_usb_close_after_fork(g_usb);
	udp_slots_close_in_child();
	freerdp_udp_listener_close_after_fork(udp);
	signal(SIGCHLD, SIG_DFL);
}

/* on the UDP listener's thread */
static void door_other_ended(void* custom)
{
	const uint64_t one = 1;
	const int fd = *(const int*)custom;
	const ssize_t rc = write(fd, &one, sizeof(one));
	(void)rc; /* it can only be full: then it is readable already */
}

static void door_init(freerdp_udp_listener* udp)
{
	g_door.ended = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (g_door.ended < 0)
		logmsg("QUIC: eventfd: %s: a server for the next login comes later", strerror(errno));
	else
		freerdp_udp_listener_set_other_ended(udp, door_other_ended, &g_door.ended);
}

/* whether a server can wait, once none serves QUIC and no desktop runs */
static void door_decided(freerdp_udp_listener* udp, SesmanDoorWhy why)
{
	SesmanDoorKeeper* d = &g_door;
	if (d->why != why)
		logmsg("QUIC: %s%s",
		       sesman_door_is_open(why) ? "after a restart or a logout: "
		                                : "no server waits for a login: ",
		       sesman_door_why_text(why));
	d->why = why;
	/* a client's first packet waits for the next server only when that comes at once */
	const bool expected =
	    sesman_door_is_open(why) && (d->failed == 0) && ((d->heir < 0) || d->swap);
	if (expected != d->expected)
	{
		d->expected = expected;
		quic_reset_wait_update();
	}
	door_tell(udp, d->slot && d->claimed);
	freerdp_udp_listener_keep_other(udp, expected);
}

/* the child that holds a server, or looks, has something to say or has ended */
static void door_hold_read(freerdp_udp_listener* udp)
{
	SesmanDoorKeeper* d = &g_door;
	while (d->hold >= 0)
	{
		uint8_t word = 0;
		const ssize_t rc = recv(d->hold, &word, sizeof(word), MSG_DONTWAIT);
		if (rc > 0)
			door_decided(udp, (SesmanDoorWhy)word);
		else if ((rc < 0) && (errno == EINTR))
			continue;
		else if ((rc < 0) && (errno == EAGAIN))
			break;
		else
		{
			close(d->hold);
			d->hold = -1;
			d->holder = 0;
			/* 0: a server came or ended meanwhile, looked at now */
			if (!d->slot && (d->next != 0))
				d->next = now_ms() + SESMAN_DOOR_LOOK_MS;
		}
	}
}

/* the server at the door closed its control socket: it has its desktop, or it is gone */
static void door_over(freerdp_udp_listener* udp)
{
	SesmanDoorKeeper* d = &g_door;
	const uint64_t now = now_ms();
	door_hold_read(udp); /* it may have said why */
	if (d->hold >= 0)
	{
		/* the desktop keeps the user's manager up from here on */
		const uint8_t word = 0;
		(void)send(d->hold, &word, sizeof(word), MSG_DONTWAIT | MSG_NOSIGNAL);
		close(d->hold);
	}
	d->hold = -1;
	d->holder = 0;

	const bool good =
	    d->claimed && (d->opened || (d->heir >= 0) || (now - d->begun >= DOOR_LIVED_MS));
	if (!sesman_door_is_open(d->why))
	{
		d->failed = 0;
		d->next = now + SESMAN_DOOR_LOOK_MS;
	}
	else
	{
		d->failed = good ? 0 : (d->failed + 1);
		d->next = good ? now : (now + sesman_door_wait(d->why, d->failed));
	}
	if (d->heir >= 0)
	{
		d->next = now;
		if (d->swap)
		{
			/* theirs is the next server that waits */
			d->before = d->door.user;
			d->user = d->heir;
			sesman_key_set_last(d->heir);
			quic_reset_wait_update();
		}
	}
	else if (!sesman_door_is_open(d->why) && (d->before >= 0))
	{
		logmsg("QUIC: no server can wait for the user of that ticket: the one before comes back");
		d->user = d->before;
		sesman_key_set_last(d->before);
		quic_reset_wait_update();
		d->before = -1;
		d->next = now;
	}
	d->slot = NULL;
	d->door = (SesmanDoor){ .user = -1 };
	d->starter = 0;
	d->over = d->asked = d->claimed = d->opened = false;
	door_decided(udp, d->why);
}

/* the child that starts a desktop has answered: children are reaped by the kernel (SIGCHLD
 * ignored), one that ended is gone */
static bool door_starter_gone(const SesmanDoorKeeper* d)
{
	return (d->starter <= 0) || (kill(d->starter, 0) != 0);
}

/* a client logged in at the door */
static void door_asked(const Config* cfg, freerdp_udp_listener* udp, Listeners* ls)
{
	SesmanDoorKeeper* d = &g_door;
	d->asked = false;
	if (d->door.starting && door_starter_gone(d))
		d->door.starting = false;
	if (!sesman_door_start(&d->door, d->askedBy, now_ms()))
	{
		if (!d->door.starting)
		{
			logmsg("%s: asks for a desktop that is not its user's: refused", d->slot->peer);
			(void)sesman_door_answer(d->slot->fd, NULL);
		}
		return; /* else the one that starts is answered */
	}

	struct passwd pw;
	char buffer[4096];
	struct passwd* found = NULL;
	pid_t pid = -1;
	if ((getpwuid_r((uid_t)d->door.user, &pw, buffer, sizeof(buffer), &found) == 0) && found)
	{
		logmsg("QUIC: %s logged in: their desktop is started when none runs", pw.pw_name);
		const int ctl = fcntl(d->slot->fd, F_DUPFD_CLOEXEC, 0);
		pid = (ctl >= 0) ? fork() : -1;
		if (pid == 0)
		{
			door_in_child(ls, udp);
			door_desktop_child(cfg, &pw, ctl);
			_exit(0);
		}
		if (ctl >= 0)
			close(ctl);
	}
	if (pid < 0)
	{
		logmsg("QUIC: no desktop is started for a login: %s", strerror(errno));
		(void)sesman_door_answer(d->slot->fd, NULL);
		d->door.starting = false;
		return;
	}
	d->starter = pid;
	d->opened = true;
}

/* a server that waits (serve), or only the look whether one may */
static void door_begin(const Config* cfg, freerdp_udp_listener* udp, Listeners* ls,
                       const struct passwd* pw, bool serve)
{
	SesmanDoorKeeper* d = &g_door;
	int hold[2] = { -1, -1 };
	int ctl[2] = { -1, -1 };
	UdpSlot* slot = serve ? udp_free_slot() : NULL;
	d->next = now_ms() + SESMAN_DOOR_RETRY_MS;
	d->user = (int64_t)pw->pw_uid;
	if ((serve && !slot) || (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, hold) != 0))
		return;
	if (serve)
	{
		if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ctl) != 0)
		{
			close(hold[0]);
			close(hold[1]);
			return;
		}
		(void)sesman_udp_name_senders(ctl[0]); /* else no key, and no desktop */
	}
	const pid_t pid = fork();
	if (pid == 0)
	{
		door_in_child(ls, udp);
		close(hold[0]);
		if (ctl[0] >= 0)
			close(ctl[0]);
		door_child(cfg, pw, ctl[1], hold[1]);
		_exit(0);
	}
	close(hold[1]);
	if (ctl[1] >= 0)
		close(ctl[1]);
	if (pid < 0)
	{
		logmsg("fork: %s", strerror(errno));
		close(hold[0]);
		if (ctl[0] >= 0)
			close(ctl[0]);
		return;
	}
	d->holder = pid;
	d->hold = hold[0];
	d->begun = now_ms();
	if (!serve)
		return;
	d->slot = slot;
	d->door = (SesmanDoor){ .user = (int64_t)pw->pw_uid };
	slot->fd = ctl[0];
	slot->relayed = false;
	(void)snprintf(slot->peer, sizeof(slot->peer), "the server of %s that waits for a login",
	               pw->pw_name);
}

/* the child that looks or starts a server takes too long */
static bool door_is_late(const SesmanDoorKeeper* d, uint64_t now)
{
	return (d->slot ? !d->claimed : (d->hold >= 0)) && (now - d->begun >= DOOR_CLAIM_MS);
}

/* the parent, after each poll() */
static void door_tick(const Config* cfg, freerdp_udp_listener* udp, Listeners* ls)
{
	SesmanDoorKeeper* d = &g_door;
	if (!g_quicRelay || !udp)
		return;

	uint64_t count = 0;
	if ((d->ended >= 0) && (read(d->ended, &count, sizeof(count)) == (ssize_t)sizeof(count)))
	{
		d->desktopEnds = now_ms() + DOOR_END_MS;
		if (d->failed == 0)
			d->next = 0;
	}
	door_hold_read(udp);
	const int64_t wanted = atomic_exchange(&g_doorWanted, -1);
	if (wanted >= 0)
		door_want(udp, wanted);
	if ((d->heir >= 0) && (now_ms() >= d->heirUntil))
	{
		d->heir = -1; /* the server stayed */
		if (d->swap && d->slot)
			door_tell(udp, d->claimed); /* the client that waits is told so */
	}
	if (d->heir < 0)
		d->swap = false;
	if (d->over)
		door_over(udp);
	const uint64_t now = now_ms();
	if (d->slot)
	{
		if (d->claimed && (d->failed > 0) && (now - d->begun >= DOOR_LIVED_MS))
		{
			/* a logout may have ended the first one: this one is good, and so is the next */
			d->failed = 0;
			door_decided(udp, d->why);
		}
		if (d->asked)
			door_asked(cfg, udp, ls);
		if (sesman_door_late(&d->door, now))
		{
			/* it has answered, or its own alarm is about to end it: then looked at once more */
			if (door_starter_gone(d))
				d->door.starting = false;
			else
				d->door.started = now;
		}
	}
	if (door_is_late(d, now))
	{
		/* the child stops its server when it finds this end closed */
		logmsg("QUIC: no server waits for a login after %u s: given up", DOOR_CLAIM_MS / 1000u);
		d->stuck = d->holder;
		if (d->hold >= 0)
			close(d->hold);
		d->hold = -1;
		if (d->slot)
			udp_slot_close(udp, d->slot);
		door_over(udp);
		return;
	}
	if (d->slot || (d->hold >= 0) || (now < d->next))
		return;
	if (d->heir >= 0)
	{
		/* prestart_due() is about to have their server claim QUIC */
		d->next = now + DOOR_SOON_MS;
		return;
	}
	if ((d->stuck > 0) && (kill(d->stuck, 0) == 0))
	{
		d->next = now + SESMAN_DOOR_LOOK_MS;
		return;
	}
	d->stuck = 0;

	const int64_t last = sesman_key_last();
	struct passwd pw;
	char buffer[4096];
	struct passwd* found = NULL;
	if ((last < 0) || (getpwuid_r((uid_t)last, &pw, buffer, sizeof(buffer), &found) != 0) || !found)
	{
		d->next = now + SESMAN_DOOR_LOOK_MS;
		door_decided(udp, SESMAN_DOOR_NOBODY);
		return;
	}
	const bool served = freerdp_udp_listener_has_other(udp);
	/* a listed user's desktop that runs goes first (--prestart-file) */
	if (!served && (g_prestartPid > 0) && (kill(g_prestartPid, 0) == 0))
	{
		d->next = now + DOOR_SOON_MS;
		return;
	}
	Desktop desktop = DESKTOP_UNKNOWN;
	pid_t pid = 0;
	if (!served && running_desktop(&pw, false, &desktop, &pid))
	{
		if (now < d->desktopEnds)
			d->next = now + DOOR_SOON_MS;
		else
		{
			/* nobody says when it ends */
			d->next = now + SESMAN_DOOR_RETRY_MS;
			door_decided(udp, SESMAN_DOOR_DESKTOP);
		}
		return;
	}
	door_begin(cfg, udp, ls, &pw, !served);
}

/* after door_tick(): for the UDP listener's thread */
static void door_publish(void)
{
	const SesmanDoorKeeper* d = &g_door;
	/* expected: the client's packet is kept for the next server */
	const bool room = d->slot && d->claimed && !d->asked && !d->door.starting && (d->heir < 0) &&
	                  d->expected && (d->why == SESMAN_DOOR_OPEN_TICKET);
	atomic_store(&g_doorWaits, room ? d->door.user : -1);
}

/* the ms poll() may sleep before door_tick() has work, -1: none */
static int door_timeout(freerdp_udp_listener* udp)
{
	const SesmanDoorKeeper* d = &g_door;
	if (!g_quicRelay || !udp)
		return -1;
	uint64_t at = d->next;
	if (d->slot && d->door.starting)
		at = d->door.started + SESMAN_DOOR_START_MS;
	else if (d->slot ? !d->claimed : (d->hold >= 0))
		at = d->begun + DOOR_CLAIM_MS;
	else if (d->slot && (d->heir >= 0))
		at = d->heirUntil;
	else if (d->slot && (d->failed > 0))
		at = d->begun + DOOR_LIVED_MS;
	else if (d->slot)
		return -1;
	const uint64_t now = now_ms();
	return (at > now) ? (int)(at - now) : 0;
}
#endif

#if defined(WITH_SESMAN_QUIC)
/* ---------------------------------------------------------------------- */
/* --quic: the port's answer until a user's shadow server holds it         */
/* ---------------------------------------------------------------------- */

/* Before a TCP connection has started a user's shadow server nothing listens on the QUIC port,
 * and where no ICMP comes back a client that tries QUIC first waits for its own timeout (20 s
 * over a mesh VPN) before TCP. Meanwhile the session manager holds the port, on the addresses
 * the shadow servers take (the same choice: --bind's, or IPv4 any), and refuses each QUIC
 * attempt at once (sesman_quic.h). It lets the port go before it hands a connection on (the
 * shadow server it may start takes the port), and takes it back once no connection is open and
 * nobody holds it: a shadow server that runs on keeps it (EADDRINUSE, tried again later). */
#define QUIC_DOOR_RETRY_MS 2000u
#define QUIC_DOOR_CONNS \
	1024 /* connections followed; one more is not, its shadow may find the port held */
#define QUIC_DOOR_BURST 64 /* datagrams answered per wake-up */

typedef struct
{
	bool on;                     /* --quic in a build that can answer */
	char port[8];                /* the QUIC port */
	size_t count;                /* sockets held */
	int fd[SESMAN_BIND_MAX];     /* -1: none */
	pid_t conn[QUIC_DOOR_CONNS]; /* connections' processes since the port was let go; 0: none */
	uint64_t nextTry;
	bool held; /* the last try found it held (a shadow server has it) */
} QuicDoor;

static QuicDoor g_quicDoor;

static void quic_door_close(QuicDoor* d)
{
	for (size_t x = 0; x < SESMAN_BIND_MAX; x++)
	{
		if (d->fd[x] >= 0)
			close(d->fd[x]);
		d->fd[x] = -1;
	}
	d->count = 0;
}

/* a connection's process still runs: its shadow server may be starting */
static bool quic_door_busy(QuicDoor* d)
{
	bool busy = false;
	for (size_t x = 0; x < QUIC_DOOR_CONNS; x++)
	{
		if (d->conn[x] <= 0)
			continue;
		/* children are reaped by the kernel (SIGCHLD ignored): one that ended is gone */
		if ((kill(d->conn[x], 0) == 0) || (errno == EPERM))
			busy = true;
		else
			d->conn[x] = 0;
	}
	return busy;
}

static void quic_door_follow(QuicDoor* d, pid_t pid)
{
	for (size_t x = 0; x < QUIC_DOOR_CONNS; x++)
	{
		if (d->conn[x] <= 0)
		{
			d->conn[x] = pid;
			return;
		}
	}
}

/* binds one address as the shadow server's QUIC listener does (quic_listener_new): an address
 * given chooses the family, none is IPv4 any; returns the socket, -1 (errno EADDRINUSE: held) */
static int quic_door_bind(const char* host, const char* port)
{
	struct addrinfo hints = { .ai_family = AF_UNSPEC,
		                      .ai_socktype = SOCK_DGRAM,
		                      .ai_protocol = IPPROTO_UDP,
		                      .ai_flags = AI_PASSIVE };
	struct addrinfo* res = NULL;
	if ((getaddrinfo(host, port, &hints, &res) != 0) || !res)
	{
		errno = EADDRNOTAVAIL;
		return -1;
	}
	const struct addrinfo* ai = res;
	if (!host)
	{
		for (const struct addrinfo* it = res; it; it = it->ai_next)
		{
			if (it->ai_family == AF_INET)
			{
				ai = it;
				break;
			}
		}
	}
	/* no SO_REUSEADDR: a shadow server's socket and this one never share the port */
	int fd = socket(ai->ai_family, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_UDP);
	int err = errno;
	if ((fd >= 0) && (bind(fd, ai->ai_addr, ai->ai_addrlen) < 0))
	{
		err = errno;
		close(fd);
		fd = -1;
	}
	freeaddrinfo(res);
	errno = err;
	return fd;
}

static void quic_door_open(QuicDoor* d, const Config* cfg)
{
	size_t held = 0;
	for (size_t x = 0; x < cfg->binds.count; x++)
	{
		if (d->fd[x] >= 0)
			continue;
		const char* host = cfg->binds.entries[x].host[0] ? cfg->binds.entries[x].host : NULL;
		d->fd[x] = quic_door_bind(host, d->port);
		if (d->fd[x] >= 0)
			d->count++;
		else if (errno == EADDRINUSE)
			held++;
	}
	if (d->count && (d->held || (d->nextTry == 0)))
		logmsg("QUIC: answering on UDP %s until a user's shadow server takes it: a client "
		       "that tries QUIC goes to TCP at once",
		       d->port);
	d->held = (d->count == 0) && (held > 0);
}

/* lets the port go: a connection is handed on, its shadow server may take the port */
static void quic_door_let_go(QuicDoor* d)
{
	if (!d->on)
		return;
	quic_door_close(d);
	d->held = true; /* logs when taken back */
	d->nextTry = now_ms() + QUIC_DOOR_RETRY_MS;
}

/* takes the port back when it is free and no connection's shadow server may be starting */
static void quic_door_tick(QuicDoor* d, const Config* cfg)
{
	if (!d->on || (d->count == cfg->binds.count) || (now_ms() < d->nextTry))
		return;
	if (!quic_door_busy(d))
		quic_door_open(d, cfg);
	d->nextTry = now_ms() + QUIC_DOOR_RETRY_MS;
}

/* the ms poll() may sleep before quic_door_tick() has work, -1: none */
static int quic_door_timeout(const QuicDoor* d, const Config* cfg)
{
	if (!d->on || (d->count == cfg->binds.count))
		return -1;
	const uint64_t now = now_ms();
	return (now >= d->nextTry) ? 0 : (int)(d->nextTry - now);
}

static void quic_door_read(int fd)
{
	for (int x = 0; x < QUIC_DOOR_BURST; x++)
	{
		uint8_t in[1500];
		uint8_t out[SESMAN_QUIC_ANSWER_MAX];
		struct sockaddr_storage from;
		socklen_t fromLen = sizeof(from);
		const ssize_t n =
		    recvfrom(fd, in, sizeof(in), MSG_TRUNC, (struct sockaddr*)&from, &fromLen);
		if (n < 0)
			return; /* EAGAIN: all read; ICMP errors for earlier answers are of no interest */
		/* a datagram larger than the buffer is no Initial of ours to answer (MSG_TRUNC: its size)
		 */
		if ((size_t)n > sizeof(in))
			continue;
		const size_t len = sesman_quic_answer(in, (size_t)n, out, sizeof(out));
		if (len > 0)
			(void)sendto(fd, out, len, MSG_DONTWAIT, (const struct sockaddr*)&from, fromLen);
	}
}
#endif

/* ---------------------------------------------------------------------- */
/* USB from clients (sesman_usb.h)                                         */
/* ---------------------------------------------------------------------- */

/* Only a shadow server we started asks: the installed program, in the unit we start in the
 * user's manager. Read as root: /proc/<pid>/exe of another user. */
static bool usb_peer(void* custom, uid_t uid, pid_t pid, char* why, size_t size)
{
	const Config* cfg = custom;
	char link[64];
	char exe[PATH_MAX];
	(void)snprintf(link, sizeof(link), "/proc/%d/exe", (int)pid);
	const ssize_t n = readlink(link, exe, sizeof(exe) - 1);
	if (n <= 0)
	{
		(void)snprintf(why, size, "pid %d: its program cannot be read", (int)pid);
		return false;
	}
	exe[n] = '\0';
	char* deleted = strstr(exe, " (deleted)"); /* an update replaced it on disk */
	if (deleted)
		*deleted = '\0';
	char want[PATH_MAX];
	if (!realpath(cfg->shadow, want) || (strcmp(exe, want) != 0))
	{
		(void)snprintf(why, size, "pid %d is %s, not the shadow server %s", (int)pid, exe,
		               cfg->shadow);
		return false;
	}

	char path[64];
	(void)snprintf(path, sizeof(path), "/proc/%d/cgroup", (int)pid);
	FILE* f = fopen(path, "re");
	char line[512] = "";
	if (f)
	{
		/* the unified hierarchy's line, "0::/user.slice/.../user@<uid>.service/.../<unit>" */
		while (fgets(line, sizeof(line), f) && (strncmp(line, "0::", 3) != 0))
			line[0] = '\0';
		(void)fclose(f);
	}
	line[strcspn(line, "\n")] = '\0';
	char manager[64];
	(void)snprintf(manager, sizeof(manager), "/user@%u.service/", (unsigned)uid);
	const char* last = strrchr(line, '/');
	for (int x = 0; last && strstr(line, manager) && (x < DESKTOP_UNKNOWN); x++)
	{
		char unit[64];
		(void)snprintf(unit, sizeof(unit), "/%s.service", desktop_shadow((Desktop)x));
		if (strcmp(last, unit) == 0)
			return true;
	}
	(void)snprintf(why, size, "pid %d is not in a unit %s-* of uid %u (%s)", (int)pid, SHADOW_UNIT,
	               (unsigned)uid, line);
	return false;
}

static bool name_in_list(const char* list, const char* name)
{
	const size_t len = strlen(name);
	for (const char* p = list; p && *p;)
	{
		const size_t n = strcspn(p, ", ");
		if ((n == len) && (strncmp(p, name, n) == 0))
			return true;
		p += n;
		p += strspn(p, ", ");
	}
	return false;
}

/* The group database NOW, not the groups of any process: a user added to the group is served at
 * the next device, with no sign-out */
static bool usb_grant(void* custom, uid_t uid, pid_t pid, char* why, size_t size)
{
	const Config* cfg = custom;
	(void)pid;
	struct passwd pw;
	struct passwd* found = NULL;
	char buf[4096];
	if ((getpwuid_r(uid, &pw, buf, sizeof(buf), &found) != 0) || !found)
	{
		(void)snprintf(why, size, "uid %u has no account", (unsigned)uid);
		return false;
	}
	if (name_in_list(cfg->usbUsers, pw.pw_name))
		return true;
	const struct group* gr = getgrnam(SESMAN_USB_GROUP);
	if (gr)
	{
		gid_t groups[256];
		int n = 256;
		if (getgrouplist(pw.pw_name, pw.pw_gid, groups, &n) >= 0)
		{
			for (int x = 0; x < n; x++)
			{
				if (groups[x] == gr->gr_gid)
					return true;
			}
		}
	}
	(void)snprintf(why, size, "%s may not attach devices on this server (group %s)", pw.pw_name,
	               SESMAN_USB_GROUP);
	return false;
}

static void usb_start(Config* cfg)
{
	if (!cfg->usb)
		return;
	g_usb = sesman_usb_new(cfg->usbVhci, usb_peer, usb_grant, cfg, logmsg);
	if (g_usb)
	{
		/* each port's owner (root's folder, readable by all): rdp-kit-server's polkit rule lets
		 * that user open the device's disks without an administrator's password */
		if (cfg->usbOwners[0])
		{
			(void)mkdir(cfg->usbOwners, 0755);
			if (!sesman_usb_set_owners(g_usb, cfg->usbOwners))
				logmsg("USB from clients: --usb-owners '%s' is too long", cfg->usbOwners);
		}
		/* asked once per device, when its disk shows: would its user need a password? */
		if (!sesman_usb_set_disk_check(g_usb, cfg->usbPkcheck, cfg->usbPolkitRule,
		                               cfg->usbPolkitFix))
			logmsg("USB from clients: --usb-pkcheck must be an absolute path and "
			       "--usb-polkit-rule / --usb-polkit-fix short (the fix at most 100 "
			       "characters): a disk that asks for a password gets the neutral line");
		/* the socket's folder: root's, readable by all (the socket itself is 0666) */
		char dir[256];
		(void)snprintf(dir, sizeof(dir), "%s", cfg->usbSocket);
		char* slash = strrchr(dir, '/');
		if (slash && (slash != dir))
		{
			*slash = '\0';
			(void)mkdir(dir, 0755);
		}
		if (sesman_usb_listen(g_usb, cfg->usbSocket) >= 0)
		{
			logmsg("USB from clients: shadow servers ask on %s (users of group %s%s%s)",
			       cfg->usbSocket, SESMAN_USB_GROUP, cfg->usbUsers ? ", and " : "",
			       cfg->usbUsers ? cfg->usbUsers : "");
			return;
		}
		logmsg("USB from clients: cannot listen on %s: %s", cfg->usbSocket, strerror(errno));
		sesman_usb_free(g_usb);
		g_usb = NULL;
	}
	cfg->usb = false;
}

static void usage(const char* self)
{
	fprintf(
	    stderr,
	    "usage: %s [options] [-- <shadow server options>]\n"
	    "  --port <port>            listen here (3389)\n"
	    "  --bind <address>[,...]   listen on these addresses only (at most 5; IPv6 in\n"
	    "                           brackets: --bind 127.0.0.1,[::1],192.0.2.2)\n"
	    "  --missing-address <what> an address not there yet (an interface that comes up\n"
	    "                           later): retry (start on the others, try it again every\n"
	    "                           5 s; the default) or error (do not start)\n"
	    "  --socket <path>          listen on this Unix socket instead (mode 0660; not with\n"
	    "                           --bind or --port)\n"
	    "  --socket-group <group>   who may connect (without: its own group, root as a service)\n"
	    "  --shadow <path>          the shadow server (" SESMAN_SHADOW ")\n"
	    "  --headless-group <group> its users get a headless desktop when they have none\n"
	    "  --headless-desktop <word> that desktop, unless a user chose another in\n"
	    "                           ~/" DESKTOP_FILE ": gnome (the default),\n"
	    "                           plasma (kde; KWin 6.8 or newer), sway (1.12 or newer) or\n"
	    "                           soul (~/.local/bin/soul)\n"
	    "  --headless-size <WxH>    that desktop's monitor (1920x1080)\n"
	    "  --tcp-congestion <cc>    the clients' TCP congestion control: bbr, cubic or system\n"
	    "                           (the kernel's, the default); one without its module: the\n"
	    "                           kernel's, and the log says which\n"
	    "  --free-memory-after <minutes> each user's shadow server gives the memory of its\n"
	    "                           picture back once nobody was connected for so long; the\n"
	    "                           desktop goes on (GNOME only so far; 0, the default: never)\n"
	    "  --quic[=<port>]          each user's shadow server also serves RDP over QUIC on\n"
	    "                           this UDP port (the TCP one: one port for TCP, RDP's UDP\n"
	    "                           and QUIC), on --bind's addresses (not with --socket).\n"
	    "                           With --udp the session manager relays it.\n"
	    "                           A TCP connection starts that server, so a client's first\n"
	    "                           one is TCP: until a server serves QUIC, the session\n"
	    "                           manager refuses QUIC, the client goes to TCP at once. One\n"
	    "                           user at a time: the first one's server serves it, the\n"
	    "                           others stay on TCP\n"
	    "  --prestart-file <path>   with --quic and --udp: the users (one per line) whose\n"
	    "                           shadow servers the session manager starts while they have\n"
	    "                           a desktop running and no server serves QUIC, so that a\n"
	    "                           client's first connection is QUIC too (" SESMAN_PRESTART_FILE
	    ";\n"
	    "                           missing or empty: none). Read again every 10 s\n"
	    "  --usb-users <user>[,...] may also plug in USB devices from their clients (besides\n"
	    "                           the group " SESMAN_USB_GROUP ", read at each device)\n"
	    "  --usb-polkit-rule <path> the polkit rule that lets a client's own USB disks open\n"
	    "                           without an administrator's password, and\n"
	    "  --usb-polkit-fix <cmd>   the command that installs it: when polkit says a disk\n"
	    "                           would ask for the password and the rule's file is missing,\n"
	    "                           the client is told this command (else a neutral line)\n"
	    "  --no-usb                 no USB from clients through the session manager\n"
	    "%s",
	    self, UDP_USAGE);
}

#define SESMAN_MINUTES_MAX (7 * 24 * 60)

/* Whole minutes, 0 to a week; -1: something else */
static long sesman_minutes(const char* text)
{
	if ((text[0] < '0') || (text[0] > '9'))
		return -1;
	char* end = NULL;
	const long minutes = strtol(text, &end, 10);
	return ((*end == '\0') && (minutes <= SESMAN_MINUTES_MAX)) ? minutes : -1;
}

int main(int argc, char** argv)
{
	Config cfg = { .port = "3389",
		           .shadow = SESMAN_SHADOW,
		           .headlessSize = "1920x1080",
		           .tcpCongestion = "system",
		           .usb = true,
		           .usbSocket = SHADOW_USB_HELPER_SOCKET,
		           .usbOwners = SESMAN_USB_OWNERS,
		           .usbPkcheck = SESMAN_USB_PKCHECK,
		           .prestartFile = SESMAN_PRESTART_FILE };
	static const struct option options[] = { { "port", required_argument, NULL, 'p' },
		                                     { "bind", required_argument, NULL, 'b' },
		                                     { "socket", required_argument, NULL, 'u' },
		                                     { "socket-group", required_argument, NULL, 'G' },
		                                     { "shadow", required_argument, NULL, 's' },
		                                     { "headless-group", required_argument, NULL, 'g' },
		                                     { "headless-size", required_argument, NULL, 'z' },
		                                     { "headless-desktop", required_argument, NULL, 'D' },
		                                     { "udp", no_argument, NULL, 'U' },
		                                     { "tcp-congestion", required_argument, NULL, 'C' },
		                                     { "free-memory-after", required_argument, NULL, 'I' },
		                                     { "quic", optional_argument, NULL, 'Q' },
		                                     { "missing-address", required_argument, NULL, 'M' },
		                                     { "usb-users", required_argument, NULL, 'S' },
		                                     { "usb-vhci", required_argument, NULL, 'V' },
		                                     { "usb-socket", required_argument, NULL, 'K' },
		                                     { "usb-owners", required_argument, NULL, 'O' },
		                                     { "usb-polkit-rule", required_argument, NULL, 'R' },
		                                     { "usb-polkit-fix", required_argument, NULL, 'F' },
		                                     { "usb-pkcheck", required_argument, NULL, 'P' },
		                                     { "no-usb", no_argument, NULL, 'N' },
		                                     { "prestart-file", required_argument, NULL, 'T' },
		                                     { "help", no_argument, NULL, 'h' },
		                                     { NULL, 0, NULL, 0 } };
	bool tcpAsked = false;
	for (int c; (c = getopt_long(argc, argv, "p:b:s:g:z:h", options, NULL)) != -1;)
	{
		switch (c)
		{
			case 'p':
				cfg.port = optarg;
				tcpAsked = true;
				break;
			case 'b':
				cfg.bind = optarg;
				tcpAsked = true;
				break;
			case 'u':
				cfg.socketPath = optarg;
				break;
			case 'G':
				cfg.socketGroup = optarg;
				break;
			case 's':
				cfg.shadow = optarg;
				break;
			case 'g':
				cfg.headlessGroup = optarg;
				break;
			case 'z':
				cfg.headlessSize = optarg;
				break;
			case 'D':
				cfg.headlessDesktop = desktop_parse(optarg);
				if (cfg.headlessDesktop == DESKTOP_UNKNOWN)
				{
					logmsg("--headless-desktop '%s': gnome, plasma (kde), sway or soul", optarg);
					return 2;
				}
				break;
			case 'S':
				cfg.usbUsers = optarg;
				break;
			case 'V':
				cfg.usbVhci = optarg;
				break;
			case 'K':
				cfg.usbSocket = optarg;
				break;
			case 'O':
				cfg.usbOwners = optarg;
				break;
			case 'R':
				cfg.usbPolkitRule = optarg;
				break;
			case 'F':
				cfg.usbPolkitFix = optarg;
				break;
			case 'T':
				cfg.prestartFile = optarg;
				break;
			case 'P':
				cfg.usbPkcheck = optarg;
				break;
			case 'N':
				cfg.usb = false;
				break;
			case 'C':
				if (!sesman_tcp_cc_valid(optarg))
				{
					logmsg("bad --tcp-congestion '%s': bbr, cubic or system", optarg);
					return 2;
				}
				cfg.tcpCongestion = optarg;
				break;
			case 'I':
			{
				const long minutes = sesman_minutes(optarg);
				if (minutes < 0)
				{
					logmsg("bad --free-memory-after '%s': whole minutes, up to a week (%d)", optarg,
					       SESMAN_MINUTES_MAX);
					return 2;
				}
				cfg.freeMemory[0] = '\0';
				if (minutes > 0)
					(void)snprintf(cfg.freeMemory, sizeof(cfg.freeMemory), "/free-memory-after:%ld",
					               minutes);
				break;
			}
			case 'U':
				cfg.udp = true;
				break;
			case 'Q':
			{
				/* checked below, once --port is known */
				cfg.quicPort = optarg;
				cfg.quic[0] = 'Q';
				break;
			}
			case 'M':
				if (!sesman_missing_parse(optarg, &cfg.missing))
				{
					logmsg("bad --missing-address '%s': retry or error", optarg);
					return 2;
				}
				break;
			default:
				usage(argv[0]);
				return (c == 'h') ? 0 : 2;
		}
	}
	cfg.shadowArgs = argv + optind;
	cfg.shadowArgCount = argc - optind;

	char bindWhy[SESMAN_BIND_HOST_MAX + 128];
	if (!sesman_bind_parse(cfg.bind, &cfg.binds, bindWhy, sizeof(bindWhy)))
	{
		logmsg("%s", bindWhy);
		return 2;
	}

	unsigned w = 0;
	unsigned h = 0;
	if ((sscanf(cfg.headlessSize, "%ux%u", &w, &h) != 2) || (w < 320) || (h < 200) || (w > 8192) ||
	    (h > 8192))
	{
		logmsg("bad --headless-size '%s'", cfg.headlessSize);
		return 2;
	}
	if (cfg.socketPath && tcpAsked)
	{
		logmsg("--socket and --bind/--port exclude each other: give one of them");
		return 2;
	}
	if (cfg.socketGroup && !cfg.socketPath)
	{
		logmsg("--socket-group needs --socket");
		return 2;
	}
	if (cfg.socketPath && (cfg.socketPath[0] != '/'))
	{
		logmsg("--socket %s: give an absolute path", cfg.socketPath);
		return 2;
	}
	if (cfg.quic[0] && !cfg.socketPath)
	{
		const char* value = cfg.quicPort ? cfg.quicPort : cfg.port;
		char* end = NULL;
		errno = 0;
		const long port = strtol(value, &end, 10);
		if ((errno != 0) || (end == value) || (*end != '\0') || (port < 1) || (port > 65535))
		{
			logmsg("bad --quic '%s': a UDP port, 1-65535", value);
			return 2;
		}
		cfg.quicPort = value;
#if defined(WITH_SHADOW_SESMAN_UDP)
		/* with --udp this listener owns the UDP port: QUIC comes through it */
		cfg.quicRelay = cfg.udp;
#endif
		if (cfg.quicRelay)
			snprintf(cfg.quic, sizeof(cfg.quic), "/quic:sesman");
		else
			snprintf(cfg.quic, sizeof(cfg.quic), "/quic:%ld", port);
	}
	if (cfg.quic[0] && cfg.socketPath)
	{
		logmsg("--quic needs --bind/--port: QUIC listens where TCP does, a Unix socket has no "
		       "address");
		return 2;
	}
	if (cfg.quic[0] && cfg.bind && !cfg.quicRelay)
	{
		/* the shadow server takes "[<IPv6>]" as --bind does (shadow_bind_address_host) */
		size_t used = (size_t)snprintf(cfg.quicAddress, sizeof(cfg.quicAddress), "/quic-address:");
		for (size_t x = 0; x < cfg.binds.count; x++)
		{
			const int n = snprintf(cfg.quicAddress + used, sizeof(cfg.quicAddress) - used, "%s%s",
			                       x ? "," : "", cfg.binds.entries[x].shown);
			if ((n < 0) || ((size_t)n >= sizeof(cfg.quicAddress) - used))
			{
				logmsg("--quic: --bind's addresses are too long to pass on");
				return 2;
			}
			used += (size_t)n;
		}
	}
	if (cfg.udp && cfg.socketPath)
	{
		logmsg("--udp needs --bind/--port: a Unix socket has no address for UDP");
		return 2;
	}
#if !defined(WITH_SHADOW_SESMAN_UDP)
	if (cfg.udp)
	{
		logmsg(
		    "--udp: this build has no UDP relay (it needs WITH_RDPEUDP_SERVER and a static build)");
		return 2;
	}
#endif
	if (geteuid() != 0)
		logmsg("not root: only the own user's session can be reached");

	/* the listeners: the Unix socket, or one per --bind address (any without it); an address that
	 * cannot be bound yet waits (--missing-address=retry) and is tried again in the loop */
	Listeners ls = { .count = cfg.socketPath ? 1 : cfg.binds.count };
	for (size_t x = 0; x < SESMAN_BIND_MAX; x++)
		ls.fd[x] = -1;
#if defined(WITH_SHADOW_SESMAN_UDP)
	freerdp_udp_listener* udp = NULL;
	for (size_t x = 0; x < UDP_RELAYS_MAX; x++)
		g_udpSlots[x].fd = -1;
	g_quicRelay = cfg.quicRelay;
	if (cfg.udp)
	{
		char* end = NULL;
		const long port = strtol(cfg.port, &end, 10);
		udp = freerdp_udp_listener_new();
		/* its own thread; a child closes its copy (freerdp_udp_listener_close_after_fork) */
		if (!udp || !end || (*end != '\0') || (port < 1) || (port > 65535) ||
		    !freerdp_udp_listener_start(udp))
		{
			logmsg("cannot listen for UDP on port %s", cfg.port);
			return 1;
		}
		ls.udpPort[ls.udpPorts++] = (UINT16)port;
		if (cfg.quicRelay)
		{
			const long quicPort = strtol(cfg.quicPort, NULL, 10);
			if (quicPort != port) /* --quic's own port */
				ls.udpPort[ls.udpPorts++] = (UINT16)quicPort;
#if defined(WITH_SESMAN_QUIC)
			/* until a shadow server serves QUIC, a client is refused at once (sesman_quic.h) */
			if (sesman_quic_init())
				freerdp_udp_listener_set_other_answer(udp, quic_relay_answer, NULL);
			else
				logmsg("QUIC: no crypto for an answer: before a first TCP connection, a client "
				       "that tries QUIC waits for its own timeout");
			quic_key_init();
			g_prestartFile = cfg.prestartFile;
			quic_reset_wait_update();
#if defined(WITH_SESMAN_DOOR)
			ticket_init(udp);
			door_init(udp);
#endif
#endif
		}
		ls.udp = udp;
	}
#endif
	if (cfg.socketPath)
	{
		ls.fd[0] = listen_unix(cfg.socketPath, cfg.socketGroup);
		if (ls.fd[0] < 0)
			return 1;
	}
	else
	{
		size_t waiting = 0;
		for (size_t x = 0; x < ls.count; x++)
			if (!listeners_bind(&cfg, &ls, x))
				waiting++;
		if (waiting && (cfg.missing == SESMAN_MISSING_ERROR))
		{
			for (size_t x = 0; x < ls.count; x++)
				if (ls.why[x][0])
					logmsg("cannot listen on %s:%s: %s (--missing-address=error)",
					       cfg.binds.entries[x].shown, cfg.port, ls.why[x]);
			return 1;
		}
	}
	signal(SIGCHLD, SIG_IGN); /* children are reaped by the kernel */
	signal(SIGPIPE, SIG_IGN);
	if (cfg.socketPath)
	{
		g_socketPath = cfg.socketPath;
		g_listenerPid = getpid();
		signal(SIGTERM, on_stop);
		signal(SIGINT, on_stop);
		signal(SIGHUP, on_stop);
		/* the group it got: --socket-group, or the process's own */
		struct stat st = { 0 };
		const struct group* gr = (stat(cfg.socketPath, &st) == 0) ? getgrgid(st.st_gid) : NULL;
		char gid[32];
		snprintf(gid, sizeof(gid), "%u", (unsigned)st.st_gid);
		logmsg("listening on %s (group %s, mode 0660)%s%s%s%s", cfg.socketPath,
		       gr ? gr->gr_name : gid, cfg.headlessGroup ? ", headless " : "",
		       cfg.headlessGroup ? desktop_name(cfg.headlessDesktop) : "",
		       cfg.headlessGroup ? " for group " : "", cfg.headlessGroup ? cfg.headlessGroup : "");
	}
	else
		listeners_log_start(&cfg, &ls);
	if (cfg.quicRelay)
		logmsg("QUIC: on UDP %s, relayed to the first user's shadow server that serves it (after "
		       "a first TCP connection starts it)",
		       cfg.quicPort);
	else if (cfg.quic[0])
		logmsg("QUIC: each user's shadow server also listens on UDP %s on %s (after a first TCP "
		       "connection starts it)",
		       cfg.quic + 6, cfg.quicAddress[0] ? cfg.quicAddress + 14 : "every address");
#if defined(WITH_SESMAN_QUIC)
	for (size_t x = 0; x < SESMAN_BIND_MAX; x++)
		g_quicDoor.fd[x] = -1;
	if (cfg.quic[0] && !cfg.socketPath && !cfg.quicRelay)
	{
		if (sesman_quic_init())
		{
			g_quicDoor.on = true;
			snprintf(g_quicDoor.port, sizeof(g_quicDoor.port), "%s", cfg.quic + 6);
			quic_door_open(&g_quicDoor, &cfg);
			g_quicDoor.nextTry = now_ms() + QUIC_DOOR_RETRY_MS;
		}
		else
			logmsg("QUIC: no crypto for an answer: before a first TCP connection, a client that "
			       "tries QUIC waits for its own timeout");
	}
#endif

	usb_start(&cfg);
	uint64_t nextTry = now_ms() + SESMAN_BIND_RETRY_S * 1000u;
	for (;;)
	{
		/* the listeners, and with --udp the connections' control sockets */
		struct pollfd
		    fds[SESMAN_BIND_MAX + UDP_POLL_MAX + SESMAN_BIND_MAX + SESMAN_USB_CONNS_MAX + 1 + 3];
		size_t slotOf[SESMAN_BIND_MAX + UDP_POLL_MAX + SESMAN_BIND_MAX + SESMAN_USB_CONNS_MAX + 1];
		nfds_t n = 0;
		for (size_t x = 0; x < ls.count; x++)
		{
			if (ls.fd[x] < 0)
				continue;
			slotOf[n] = x;
			fds[n++] = (struct pollfd){ .fd = ls.fd[x], .events = POLLIN };
		}
		const nfds_t listening = n;
#if defined(WITH_SHADOW_SESMAN_UDP)
		for (size_t x = 0; x < UDP_RELAYS_MAX; x++)
		{
			if (g_udpSlots[x].fd < 0)
				continue;
			slotOf[n] = x;
			fds[n++] = (struct pollfd){ .fd = g_udpSlots[x].fd, .events = POLLIN };
		}
#endif
		const nfds_t relays = n;
		(void)relays;
#if defined(WITH_SESMAN_QUIC)
		for (size_t x = 0; x < SESMAN_BIND_MAX; x++)
		{
			if (g_quicDoor.fd[x] < 0)
				continue;
			slotOf[n] = x;
			fds[n++] = (struct pollfd){ .fd = g_quicDoor.fd[x], .events = POLLIN };
		}
#endif
		const nfds_t doors = n;
		{
			int usbFds[SESMAN_USB_CONNS_MAX + 1];
			const size_t count = sesman_usb_fds(g_usb, usbFds, SESMAN_USB_CONNS_MAX + 1);
			for (size_t x = 0; x < count; x++)
			{
				slotOf[n] = x;
				fds[n++] = (struct pollfd){ .fd = usbFds[x], .events = POLLIN };
			}
		}
		const nfds_t usbEnd = n;
#if defined(WITH_SESMAN_DOOR)
		if (g_ticketWake >= 0) /* read in ticket_tick() */
			fds[n++] = (struct pollfd){ .fd = g_ticketWake, .events = POLLIN };
		/* both are read in door_tick() */
		if (g_door.ended >= 0)
			fds[n++] = (struct pollfd){ .fd = g_door.ended, .events = POLLIN };
		if (g_door.hold >= 0)
			fds[n++] = (struct pollfd){ .fd = g_door.hold, .events = POLLIN };
#endif
		const bool waits = listeners_waiting(&ls);
		const uint64_t now = now_ms();
		int timeout = !waits ? -1 : (now >= nextTry) ? 0 : (int)(nextTry - now);
#if defined(WITH_SESMAN_QUIC)
		const int doorTimeout = quic_door_timeout(&g_quicDoor, &cfg);
		if ((doorTimeout >= 0) && ((timeout < 0) || (doorTimeout < timeout)))
			timeout = doorTimeout;
#endif
#if defined(WITH_SHADOW_SESMAN_UDP)
		const int prestartTimeout = prestart_timeout(&cfg);
		if ((prestartTimeout >= 0) && ((timeout < 0) || (prestartTimeout < timeout)))
			timeout = prestartTimeout;
#endif
#if defined(WITH_SESMAN_DOOR)
		const int ticketTimeout = ticket_timeout();
		if ((ticketTimeout >= 0) && ((timeout < 0) || (ticketTimeout < timeout)))
			timeout = ticketTimeout;
		const int waitingTimeout = door_timeout(udp);
		if ((waitingTimeout >= 0) && ((timeout < 0) || (waitingTimeout < timeout)))
			timeout = waitingTimeout;
#endif
		if (poll(fds, n, timeout) < 0)
		{
			if (errno != EINTR)
				logmsg("poll: %s", strerror(errno));
			continue;
		}
		if (waits && (now_ms() >= nextTry))
		{
			listeners_retry(&cfg, &ls);
			nextTry = now_ms() + SESMAN_BIND_RETRY_S * 1000u;
		}
#if defined(WITH_SHADOW_SESMAN_UDP)
		for (nfds_t x = listening; x < relays; x++)
			if (fds[x].revents)
				udp_slot_ready(udp, &g_udpSlots[slotOf[x]]);
#endif
		for (nfds_t x = doors; x < usbEnd; x++)
			if (fds[x].revents)
				sesman_usb_ready(g_usb, fds[x].fd);
#if defined(WITH_SESMAN_QUIC)
		for (nfds_t x = relays; x < doors; x++)
			if (fds[x].revents & POLLIN)
				quic_door_read(fds[x].fd);
		quic_door_tick(&g_quicDoor, &cfg);
#endif
#if defined(WITH_SHADOW_SESMAN_UDP)
		{
			struct passwd ppw;
			char ppwbuf[4096];
			Desktop pdesktop = DESKTOP_GNOME;
			pid_t pcompositor = 0;
			UdpSlot* pslot = NULL;
			int pctl[2] = { -1, -1 };
			if (prestart_due(&cfg, udp, &ppw, ppwbuf, sizeof(ppwbuf), &pdesktop, &pcompositor) &&
			    ((pslot = udp_free_slot()) != NULL) &&
			    (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pctl) == 0))
			{
				logmsg("pre-start %s: %s runs, no server serves QUIC: starting its shadow server",
				       ppw.pw_name, desktop_name(pdesktop));
				(void)sesman_udp_name_senders(pctl[0]); /* else no key: no resets */
				const pid_t pid = fork();
				if (pid == 0)
				{
					listeners_close(&ls);
					sesman_usb_close_after_fork(g_usb);
					udp_slots_close_in_child();
					freerdp_udp_listener_close_after_fork(udp);
					close(pctl[0]);
					signal(SIGCHLD, SIG_DFL);
					prestart_child(&cfg, &ppw, pdesktop, pcompositor, pctl[1]);
					_exit(0);
				}
				close(pctl[1]);
				if (pid > 0)
				{
					g_prestartPid = pid;
					pslot->fd = pctl[0];
					pslot->relayed = false;
					snprintf(pslot->peer, sizeof(pslot->peer), "pre-start %s", ppw.pw_name);
				}
				else
				{
					logmsg("fork: %s", strerror(errno));
					close(pctl[0]);
				}
			}
		}
#endif
#if defined(WITH_SESMAN_DOOR)
		ticket_tick();
		door_tick(&cfg, udp, &ls);
		door_publish();
#endif
		for (nfds_t k = 0; k < listening; k++)
		{
			if (!(fds[k].revents & POLLIN))
				continue;
			const int listener = fds[k].fd;

			struct sockaddr_storage addr;
			socklen_t alen = sizeof(addr);
			const int client = accept4(listener, (struct sockaddr*)&addr, &alen, SOCK_CLOEXEC);
			if (client < 0)
			{
				if (errno == EINTR)
					continue;
				logmsg("accept: %s", strerror(errno));
				continue;
			}

			char peer[NI_MAXHOST + NI_MAXSERV + 2];
			if (cfg.socketPath)
			{
				/* a Unix socket's peer has no address: name the process (often ssh) */
				struct ucred cred = { 0 };
				socklen_t clen = sizeof(cred);
				if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0)
					snprintf(peer, sizeof(peer), "unix uid %u pid %d", (unsigned)cred.uid,
					         (int)cred.pid);
				else
					snprintf(peer, sizeof(peer), "unix");
			}
			else
			{
				char host[NI_MAXHOST] = "?";
				char serv[NI_MAXSERV] = "?";
				(void)getnameinfo((struct sockaddr*)&addr, alen, host, sizeof(host), serv,
				                  sizeof(serv), NI_NUMERICHOST | NI_NUMERICSERV);
				snprintf(peer, sizeof(peer), "%s:%s", host, serv);
			}

			/* --udp: the connection's control socket, made before the fork, so that only this
			 * connection's child (and the shadow server it hands it to) has the other end */
			int ctl[2] = { -1, -1 };
#if defined(WITH_SHADOW_SESMAN_UDP)
			UdpSlot* slot = udp ? udp_free_slot() : NULL;
			if (udp && !slot)
				logmsg("%s: %d connections can relay UDP already: this one stays on TCP", peer,
				       UDP_RELAYS_MAX);
			if (slot && (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ctl) != 0))
			{
				logmsg("%s: no control socket for UDP (%s): TCP only", peer, strerror(errno));
				ctl[0] = ctl[1] = -1;
				slot = NULL;
			}
			if (slot)
				(void)sesman_udp_name_senders(ctl[0]); /* else no key: no resets */
#endif

#if defined(WITH_SESMAN_QUIC)
			/* before the fork: the child (and the shadow server it may start) must not find the
			 * port held */
			quic_door_let_go(&g_quicDoor);
#endif
			const pid_t pid = fork();
			if (pid == 0)
			{
				listeners_close(&ls);
				sesman_usb_close_after_fork(g_usb);
#if defined(WITH_SHADOW_SESMAN_UDP)
				/* none of the parent's UDP is the child's: the shared UDP socket (it runs as the
				 * user soon) and the other connections' control sockets */
				udp_slots_close_in_child();
				if (udp)
					freerdp_udp_listener_close_after_fork(udp);
				if (ctl[0] >= 0)
					close(ctl[0]);
#endif
				signal(SIGCHLD, SIG_DFL); /* run() waits for its own children */
				handle(&cfg, client, peer, ctl[1]);
				close(client);
				_exit(0);
			}
			if (pid < 0)
				logmsg("fork: %s", strerror(errno));
#if defined(WITH_SESMAN_QUIC)
			if (pid > 0)
				quic_door_follow(&g_quicDoor, pid);
#endif
			if (ctl[1] >= 0)
				close(ctl[1]);
#if defined(WITH_SHADOW_SESMAN_UDP)
			if (slot && (pid > 0))
			{
				slot->fd = ctl[0];
				slot->relayed = false;
				snprintf(slot->peer, sizeof(slot->peer), "%s", peer);
			}
			else if (ctl[0] >= 0)
				close(ctl[0]);
#endif
			close(client);
		}
	}
}
