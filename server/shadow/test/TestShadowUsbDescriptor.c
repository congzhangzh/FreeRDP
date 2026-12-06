#include <stdio.h>
#include <string.h>

#include "../usb/shadow_usb_desc.h"

static int check(const char* what, BOOL ok)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok ? 1 : 0;
}

int TestShadowUsbDescriptor(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int ok = 1;

	/* a USB 3 stick at SuperSpeed (0781:5591): bcdUSB 3.00, bMaxPacketSize0 9 */
	BYTE super[18] = { 18, 1, 0x00, 0x03, 0, 0, 0, 9, 0x81, 0x07, 0x91, 0x55, 0, 1, 1, 2, 3, 1 };
	ok &= check("changed", shadow_usb_device_descriptor_high_speed(super, sizeof(super)));
	ok &= check("bcdUSB 2.10", (super[2] == 0x10) && (super[3] == 0x02));
	ok &= check("ep0 64", super[7] == 64);
	ok &= check("ids kept", (super[8] == 0x81) && (super[9] == 0x07) && (super[10] == 0x91));

	/* the kernel's first read: 8 bytes */
	BYTE first[8] = { 18, 1, 0x20, 0x03, 0, 0, 0, 9 };
	ok &= check("8 bytes", shadow_usb_device_descriptor_high_speed(first, sizeof(first)) &&
	                           (first[7] == 64) && (first[3] == 0x02));

	/* a USB 2 device: untouched */
	BYTE usb2[18] = { 18, 1, 0x00, 0x02, 0, 0, 0, 64, 0x81, 0x07, 0x91, 0x55, 0, 1, 1, 2, 3, 1 };
	BYTE copy[18];
	memcpy(copy, usb2, sizeof(copy));
	ok &= check("usb2", !shadow_usb_device_descriptor_high_speed(usb2, sizeof(usb2)) &&
	                        (memcmp(copy, usb2, sizeof(copy)) == 0));

	/* not a device descriptor (a configuration's first 9 bytes), too short */
	BYTE config[9] = { 9, 2, 32, 0, 1, 1, 0, 0x80, 50 };
	ok &= check("config", !shadow_usb_device_descriptor_high_speed(config, sizeof(config)));
	ok &= check("short", !shadow_usb_device_descriptor_high_speed(super, 7));
	ok &= check("null", !shadow_usb_device_descriptor_high_speed(nullptr, 18));
	return ok ? 0 : -1;
}
