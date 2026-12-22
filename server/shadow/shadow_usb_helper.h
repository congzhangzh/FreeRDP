/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * USB from clients through the session manager: the requests a shadow server sends it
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

#ifndef FREERDP_SERVER_SHADOW_USB_HELPER_H
#define FREERDP_SERVER_SHADOW_USB_HELPER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Plugging a device into vhci-hcd takes write access to its attach file, and the socket named
 * there is looked up by its fd number in the WRITING process. A shadow server started by the
 * session manager does not write it: it hands the socket to the session manager (root), which
 * checks the user's grant (the group database, now) and writes attach with its own copy.
 *
 * One SOCK_SEQPACKET connection per client session, one line per message, answered at once:
 *   "ATTACH <usbip speed> <devid> <vid>:<pid>" + the socket (SCM_RIGHTS) -> "OK <port>" | "NO
 * <why>" "DETACH <port>"  -> "OK" | "NO <why>"     (only a port this connection attached) "PING" ->
 * "OK <user> may attach devices" | "NO <why>" The connection's end detaches every port it still
 * holds. Plain C: the session manager uses it. */

/* where the session manager listens, and the variable that names it to a shadow server */
#define SHADOW_USB_HELPER_SOCKET "/run/freerdp-sesman/usb.sock"
#define SHADOW_USB_HELPER_ENV "FREERDP_SHADOW_USB_HELPER"
#define SHADOW_USB_HELPER_LINE 256
/* who may plug devices in: its members, read from the group database at each device */
#define SHADOW_USB_GROUP "freerdp-usb"

/* True while the kernel still has the device that was plugged into this port of vhci (vhci-hcd's
 * sysfs folder), though its status file calls the port free: a reset by the device's driver can
 * hold it there for seconds. Plug nothing in there: if the same stick came back into the port,
 * the reset would go on with it, and the old disk with its old mount would live on. */
bool shadow_usb_port_left(const char* vhci, int port);

/* False when no root hub in vhci's folder covers this port (another kernel, another layout):
 * shadow_usb_port_left() can't know then and answers "gone". Worth a line in the log, once. */
bool shadow_usb_port_known(const char* vhci, int port);

/* True while such a device is still there at a port without a connection: plugged in again now, the
 * same disk would be there twice for a moment, with the same file system ID */
bool shadow_usb_device_left(const char* vhci, uint16_t vid, uint16_t pid);

/* A connection to the helper at path: the fd, -1 on failure (errno set) */
int shadow_usb_helper_connect(const char* path);

/* Sends one request line, with fd (or -1 for none), and reads the answer line into answer.
 * True when the answer starts with "OK"; answer holds it either way ("" on a broken connection). */
bool shadow_usb_helper_request(int conn, const char* line, int fd, char* answer, size_t size);

/* One message: its line (NUL ended) and the fd it carried (-1 without one). False when the peer
 * is gone or the message is malformed. Used by both ends. */
bool shadow_usb_helper_recv(int conn, char* line, size_t size, int* fd);

/* One message with an optional fd */
bool shadow_usb_helper_send(int conn, const char* line, int fd);

#endif /* FREERDP_SERVER_SHADOW_USB_HELPER_H */
