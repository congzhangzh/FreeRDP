/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RemoteFX USB Redirection: which USB devices a client offers its user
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

#ifndef FREERDP_CHANNEL_URBDRC_CLIENT_LIBUSB_CHOICE_H
#define FREERDP_CHANNEL_URBDRC_CLIENT_LIBUSB_CHOICE_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>

#include <libusb.h>

/* What a client's user can choose during a session (UrbdrcClientContext). A device this computer
 * itself is used with is never among it: a hub, a keyboard, a mouse, a Bluetooth adapter (a
 * keyboard may hang on it), a network adapter that is up (the session may run over it) and a disk
 * the system runs from. */

typedef struct
{
	BOOL never; /* not offered */
	BOOL disk;
	BOOL media; /* a camera or a sound device */
} USB_KIND;

/* By the descriptors alone. config nullptr: it can't be read, so nobody can tell that this is no
 * keyboard, and it is not offered */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL USB_KIND usb_choice_kind(const struct libusb_device_descriptor* device,
                                       const struct libusb_config_descriptor* config);

/* "1-2.3": the device as Linux names it, from its bus and ports */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL usb_choice_port_name(char* buffer, size_t size, uint8_t bus,
                                        const uint8_t* ports, int count);

/* What the system says of the device. Linux: /sys, /proc and /run/udev below root ("" outside of
 * a test); Windows: a disk is the system's when Windows runs from any USB disk. */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL usb_choice_used_by_system(const char* root, const char* port, BOOL disk);

/* The Mac: a driver or a program of this computer has a part of the device, as with every disk that
 * is mounted, the startup disk too. Windows: it is a network adapter that is up. socket: the port
 * of its hub it is in. Read from the system's registry, the device is not opened; not known counts
 * as yes. Linux: FALSE, usb_choice_used_by_system says it. */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL usb_choice_used_by_driver(uint8_t bus, uint16_t vendorId, uint16_t productId,
                                             uint8_t socket);

/* Before a disk goes: what is mounted of it is written out (Linux: found by port; Windows: by its
 * numbers and socket).
 * @return FALSE while something still writes to it. Windows: also while a program has a file of it
 * open, and when it can't be said */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL usb_choice_settle_disk(const char* root, const char* port, uint16_t vendorId,
                                          uint16_t productId, uint8_t socket);

/* Linux: a text of the device in /sys (manufacturer, product, serial), without opening it.
 * It is empty when there is none */
FREERDP_LOCAL BOOL usb_choice_text(const char* root, const char* port, const char* what,
                                   char* buffer, size_t size);

/* Windows' own record of a device: its product text, and the serial number where the text is surely
 * this one's, each only where the caller has none yet. The device is not opened. Elsewhere it
 * changes nothing */
FREERDP_LOCAL void usb_choice_record(uint16_t vendorId, uint16_t productId, uint8_t port,
                                     char* product, char* serial, size_t size);

/* This user may open the device, as far as the system says it without a try. Linux: the rights of
 * its node; Windows: it has a driver that lets a program have it (UsbDk needs none) */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL usb_choice_may_open(uint8_t bus, uint8_t addr, uint16_t vendorId,
                                       uint16_t productId, uint8_t port);

/* "Maker Product" without saying the maker twice, else its numbers */
FREERDP_LOCAL void usb_choice_name(char* buffer, size_t size, const char* maker,
                                   const char* product, uint16_t vendorId, uint16_t productId);

#endif /* FREERDP_CHANNEL_URBDRC_CLIENT_LIBUSB_CHOICE_H */
