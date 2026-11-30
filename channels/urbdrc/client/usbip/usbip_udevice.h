/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RemoteFX USB Redirection: a device of a local USB/IP server (usbipd-win)
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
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

#ifndef FREERDP_CHANNEL_URBDRC_CLIENT_USBIP_UDEVICE_H
#define FREERDP_CHANNEL_URBDRC_CLIENT_USBIP_UDEVICE_H

#include <winpr/wtypes.h>

#include "urbdrc_types.h"
#include "urbdrc_main.h"
#include "usbip.h"

/*
 * The host is always 127.0.0.1, never an address from the command line: a USB/IP server hands
 * a shared device to whoever connects (usbipd-win does not filter clients), so this backend
 * only ever talks to the server on this computer. There is deliberately no option for another
 * host.
 */
#define USBIP_UDEV_HOST "127.0.0.1"

/** The exported devices, OP_REQ_DEVLIST on a connection of its own. *devices is freed by the
 *  caller (free()); returns FALSE when the server cannot be reached or answers nonsense. */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL usbip_udev_devlist(URBDRC_PLUGIN* urbdrc, UINT16 port,
                                      USBIP_USB_DEVICE** devices, size_t* count);

/** Imports busid (OP_REQ_IMPORT on a new connection), starts its receiver thread and reads its
 *  descriptors. wakeup is set when the device goes (the server closed the connection), so the
 *  device manager retracts it from another thread. */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL IUDEVICE* usbip_udev_new(URBDRC_PLUGIN* urbdrc, UINT16 port, const char* busid,
                                       HANDLE wakeup);

/** TRUE once the server closed the device's connection (the receiver thread ended) */
WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL usbip_udev_is_gone(IUDEVICE* idev);

/** The server's name of the device, e.g. "1-1" */
WINPR_ATTR_NODISCARD FREERDP_LOCAL const char* usbip_udev_busid(IUDEVICE* idev);

/** WSAStartup / WSACleanup on Windows, nothing elsewhere */
WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL usbip_udev_sockets_init(void);
FREERDP_LOCAL void usbip_udev_sockets_cleanup(void);

#endif /* FREERDP_CHANNEL_URBDRC_CLIENT_USBIP_UDEVICE_H */
