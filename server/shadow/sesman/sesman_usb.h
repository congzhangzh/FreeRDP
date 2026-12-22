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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_USB_H
#define FREERDP_SERVER_SHADOW_SESMAN_USB_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "../shadow_usb_helper.h"

/* The requests are in ../shadow_usb_helper.h. Who may ask: a process the session manager started
 * as a user's shadow server (the peer check, at accept); what it may do: plug devices in when its
 * user has the grant now (the grant check, at each ATTACH), on a port this helper chooses, at
 * most SESMAN_USB_RATE_MAX times per SESMAN_USB_RATE_MS per user; unplug only its own ports, all
 * of them when its connection ends. */

#define SESMAN_USB_CONNS_MAX 64
#define SESMAN_USB_PORTS_MAX 32 /* a connection's devices at once */
#define SESMAN_USB_RATE_MAX 8
#define SESMAN_USB_RATE_MS 10000u
#define SESMAN_USB_GROUP SHADOW_USB_GROUP
#define SESMAN_USB_OWNERS "/run/freerdp-sesman/usb-owners"
#define SESMAN_USB_PKCHECK "/usr/bin/pkcheck"
#define SESMAN_USB_PKCHECK_MS 3000 /* the session manager waits this long at most, once per disk \
	                                */

/* Fills why (one line for the user: "alice may not attach devices on this server (group
 * freerdp-usb)") and returns false to refuse. */
typedef bool (*sesman_usb_check_fn)(void* custom, uid_t uid, pid_t pid, char* why, size_t size);
typedef void (*sesman_usb_log_fn)(const char* fmt, ...);

typedef struct SesmanUsb SesmanUsb;

/* vhci: the vhci-hcd sysfs folder (its status, attach and detach files); peer and grant may
 * be nullptr (then nobody passes) */
SesmanUsb* sesman_usb_new(const char* vhci, sesman_usb_check_fn peer, sesman_usb_check_fn grant,
                          void* custom, sesman_usb_log_fn log);
void sesman_usb_free(SesmanUsb* usb);

/* where to record each attached port's owner, for the system's polkit rule (rdp-kit-server's):
 * <dir>/<vhci folder name>.<port> holds the owner's uid. NULL (the default): no records */
bool sesman_usb_set_owners(SesmanUsb* usb, const char* dir);

/* "DISKCHECK <port>", asked by the shadow server after an attach until the answer is not "WAIT":
 * once the device on that port (the connection's own, no other) has a disk, the session manager
 * asks polkit once, as root, whether the shadow's user would need an administrator's password
 * to mount it (pkcheck: udisks' filesystem-mount-other-seat for the shadow's process and that
 * disk, no prompt), and answers "OK" (nothing to say) or "OK <the line for the user>".
 * pkcheck: its path (SESMAN_USB_PKCHECK; never looked up in PATH). rule: the polkit rule that
 * lifts the prompt (rdp-kit-server's), fix: the command that installs it; both set and the
 * rule's file missing → the line names the fix, else a neutral line. NULL rule/fix: neutral. */
bool sesman_usb_set_disk_check(SesmanUsb* usb, const char* pkcheck, const char* rule,
                               const char* fix);

/* Listens on path (a SOCK_SEQPACKET socket, mode 0666: the peer check decides); its fd or -1 */
int sesman_usb_listen(SesmanUsb* usb, const char* path);

/* The fds to poll for POLLIN (the listener first, then the connections); returns how many */
size_t sesman_usb_fds(const SesmanUsb* usb, int* fds, size_t max);

/* Serves a readable fd of sesman_usb_fds(): a new connection, or a request of one */
void sesman_usb_ready(SesmanUsb* usb, int fd);

/* In a forked child: closes every fd of the helper without unplugging anything */
void sesman_usb_close_after_fork(SesmanUsb* usb);

/* "hs" ports for USB/IP speeds up to high, "ss" for super: the first free one (state 004) of
 * <vhci>/status that is not taken and whose last device the kernel let go, -1 for none */
int sesman_usb_free_port(const char* vhci, int speed, const int* taken, size_t count);

#endif /* FREERDP_SERVER_SHADOW_SESMAN_USB_H */
