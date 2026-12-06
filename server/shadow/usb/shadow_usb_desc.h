/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * USB from clients: a device descriptor as the host sees it through vhci-hcd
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

#ifndef FREERDP_SERVER_SHADOW_USB_DESC_H
#define FREERDP_SERVER_SHADOW_USB_DESC_H

#include <stddef.h>

#include <winpr/wtypes.h>

/* MS-RDPEUSB says only whether a device is high speed (USB_DEVICE_CAPABILITIES.
 * DeviceIsHighSpeed), so a client's USB 3 device is plugged into a high-speed port of vhci-hcd.
 * At SuperSpeed its device descriptor says bcdUSB 3.x and bMaxPacketSize0 9 (2^9 = 512), which
 * the kernel refuses on a high-speed port ("Invalid ep0 maxpacket: 9": only 8, 16, 32 or 64)
 * and the device never enumerates. On a USB 2 port such a device says bcdUSB 2.10 and 64: the
 * answer is changed to that. Its bulk endpoints' 1024 the kernel takes as 512 (a warning), and
 * the transfers go to the client's device whatever the host thinks their packets are.
 * Returns TRUE when it changed the descriptor. */
static inline BOOL shadow_usb_device_descriptor_high_speed(BYTE* d, size_t length)
{
	if (!d || (length < 8) || (d[0] < 8) || (d[1] != 0x01)) /* not a DEVICE descriptor */
		return FALSE;
	const UINT16 bcdUSB = (UINT16)(d[2] | (d[3] << 8));
	if (bcdUSB < 0x0300)
		return FALSE;
	d[2] = 0x10;
	d[3] = 0x02;
	if (d[7] == 9)
		d[7] = 64;
	return TRUE;
}

#endif /* FREERDP_SERVER_SHADOW_USB_DESC_H */
