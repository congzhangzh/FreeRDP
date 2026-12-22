/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A client's USB devices plugged into this host (Linux: vhci-hcd over USB/IP)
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

#ifndef FREERDP_SERVER_SHADOW_USB_H
#define FREERDP_SERVER_SHADOW_USB_H

#include <freerdp/server/shadow.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/*
	 * A client shares a USB device (MS-RDPEUSB, its /usb:id:<vid>:<pid>); this host plugs it into
	 * Linux's virtual USB host controller, vhci-hcd, over USB/IP, and Linux's own drivers take it.
	 *
	 * Off unless the host's admin turns it on, and then only for the devices listed:
	 *   FREERDP_SHADOW_USB        on | off (default off)
	 *   FREERDP_SHADOW_USB_ALLOW  <vid>:<pid>[,<vid>:<pid>...] (hex); no wildcard, no "all":
	 *                             an empty list receives nothing
	 *   FREERDP_SHADOW_USB_VHCI   the vhci-hcd device, default /sys/devices/platform/vhci_hcd.0
	 * The admin also loads vhci-hcd and lets the server's user write its attach and detach files
	 * (a udev rule and a group: the README). A view-only client (mayInteract FALSE) gets no USB
	 * channel at all; hubs are never received.
	 *
	 * A device is plugged in for one session at a time (shadow_usb_hold.h): while another session
	 * of this server has one with the same vid:pid, a new session's waits, for a minute at most.
	 */

	/** The client's USB state, from its channels' post connect */
	WINPR_ATTR_NODISCARD BOOL shadow_usb_client_init(rdpShadowClient* client);

	/** Opens the client's USB control channel when it may share devices; once, when its
	 *  dynamic channels are ready */
	void shadow_usb_client_open(rdpShadowClient* client);

	/** The client goes: its devices are unplugged from this host */
	void shadow_usb_client_uninit(rdpShadowClient* client);

	/** The policy, alone (tests): is vid:pid in the admin's list? */
	WINPR_ATTR_NODISCARD BOOL shadow_usb_allowed(const char* allow, UINT16 vid, UINT16 pid);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_USB_H */
