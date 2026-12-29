/* Which USB devices a client offers its user: the rules by the descriptors, and on Linux by a small
 * tree of /sys, /proc and /run/udev made here. No USB device of this computer is looked at. */

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/string.h>

#if defined(__linux__)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "libusb_choice.h"

#define CHECK(what)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(what))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #what); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

static USB_KIND kind_of(uint8_t deviceClass, uint8_t cls, uint8_t sub, uint8_t protocol)
{
	/* the second one of two interfaces decides too */
	const struct libusb_interface_descriptor alts[2] = { { .bInterfaceNumber = 0,
		                                                   .bInterfaceClass = 0xff },
		                                                 { .bInterfaceNumber = 1,
		                                                   .bInterfaceClass = cls,
		                                                   .bInterfaceSubClass = sub,
		                                                   .bInterfaceProtocol = protocol } };
	const struct libusb_interface interfaces[2] = { { &alts[0], 1 }, { &alts[1], 1 } };
	const struct libusb_config_descriptor config = { .bNumInterfaces = 2, .interface = interfaces };
	const struct libusb_device_descriptor device = { .bDeviceClass = deviceClass };
	return usb_choice_kind(&device, &config);
}

static int test_kind(void)
{
	CHECK(kind_of(9, 0xff, 0, 0).never);    /* a hub */
	CHECK(kind_of(0, 3, 1, 1).never);       /* a keyboard */
	CHECK(kind_of(0, 3, 1, 2).never);       /* a mouse */
	CHECK(kind_of(0xe0, 0xe0, 1, 1).never); /* Bluetooth */
	CHECK(!kind_of(0, 0xe0, 1, 3).never);   /* a phone's network */
	CHECK(!kind_of(0, 7, 1, 2).never);      /* a printer */
	const USB_KIND stick = kind_of(0, 8, 6, 0x50);
	CHECK(!stick.never && stick.disk && !stick.media);
	const USB_KIND camera = kind_of(0xef, 14, 1, 0);
	CHECK(!camera.never && !camera.disk && camera.media);
	CHECK(kind_of(0, 1, 1, 0).media);
#if defined(__linux__)
	CHECK(!kind_of(0, 3, 0, 0).never); /* a key for signing in, a joystick */
#else
	CHECK(kind_of(0, 3, 0, 0).never);
#endif
	const struct libusb_device_descriptor hub = { .bDeviceClass = 9 };
	CHECK(usb_choice_kind(&hub, nullptr).never);
	/* what it is stands in the configuration, and that can't be read */
	const struct libusb_device_descriptor unknown = { .bDeviceClass = 0 };
	CHECK(usb_choice_kind(&unknown, nullptr).never);
	const struct libusb_device_descriptor vendor = { .bDeviceClass = 0xff };
	CHECK(usb_choice_kind(&vendor, nullptr).never);
	return 0;
}

static int test_names(void)
{
	char text[64] = WINPR_C_ARRAY_INIT;
	const uint8_t ports[] = { 2, 3, 14 };
	CHECK(usb_choice_port_name(text, sizeof(text), 1, ports, 3) && (strcmp(text, "1-2.3.14") == 0));
	CHECK(usb_choice_port_name(text, sizeof(text), 12, ports, 1) && (strcmp(text, "12-2") == 0));
	CHECK(!usb_choice_port_name(text, sizeof(text), 1, ports, 0));
	CHECK(!usb_choice_port_name(text, 6, 1, ports, 3));

	usb_choice_name(text, sizeof(text), "SanDisk", "Ultra", 1, 2);
	CHECK(strcmp(text, "SanDisk Ultra") == 0);
	usb_choice_name(text, sizeof(text), "Yubico", "YubiKey OTP", 1, 2);
	CHECK(strcmp(text, "Yubico YubiKey OTP") == 0);
	usb_choice_name(text, sizeof(text), "Canon", "canon LiDE 300", 1, 2);
	CHECK(strcmp(text, "canon LiDE 300") == 0);
	usb_choice_name(text, sizeof(text), "", "", 0x1a, 0x2bcd);
	CHECK(strcmp(text, "USB 001a:2bcd") == 0);
	return 0;
}

#if defined(__linux__)
static char root[512];

static BOOL put(const char* path, const char* text)
{
	char full[1024] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(full, sizeof(full) - 1, "%s/%s", root, path);
	char* slash = strrchr(full, '/');
	*slash = '\0';
	if (!winpr_PathFileExists(full) && !winpr_PathMakePath(full, nullptr))
		return FALSE;
	*slash = '/';
	FILE* fp = winpr_fopen(full, "w");
	if (!fp)
		return FALSE;
	const BOOL rc = fputs(text, fp) >= 0;
	return (fclose(fp) == 0) && rc;
}

/* a device of a class, with its link in /sys/class */
static BOOL device(const char* cls, const char* name, const char* where, const char* number)
{
	char path[512] = WINPR_C_ARRAY_INIT;
	char target[512] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path) - 1, "sys/devices/%s/%s/dev", where, name);
	if (!put(path, number))
		return FALSE;
	(void)_snprintf(path, sizeof(path) - 1, "sys/class/%s/.made", cls);
	if (!put(path, ""))
		return FALSE;
	(void)_snprintf(target, sizeof(target) - 1, "../../devices/%s/%s", where, name);
	(void)_snprintf(path, sizeof(path) - 1, "%s/sys/class/%s/%s", root, cls, name);
	return symlink(target, path) == 0;
}

static BOOL is_system(const char* port)
{
	return usb_choice_used_by_system(root, port, TRUE);
}

static int test_system(void)
{
	/* 1-1 a stick of the user, 1-2 the system's disk, 1-3 swap, 1-4 an encrypted one that is the
	 * system's, 1-5 ZFS, 1-6 btrfs, 1-7 a mouse without the boot protocol, 1-8 a joystick, 1-10
	 * nothing: its name begins like that of 1-1 */
	CHECK(device("block", "sda", "usb1/1-1/1-1:1.0/host0/block", "8:0\n"));
	CHECK(device("block", "sda1", "usb1/1-1/1-1:1.0/host0/block/sda", "8:1\n"));
	CHECK(device("block", "sdb2", "usb1/1-2/1-2:1.0/host1/block/sdb", "8:18\n"));
	CHECK(device("block", "sdc1", "usb1/1-3/1-3:1.0/host2/block/sdc", "8:33\n"));
	CHECK(device("block", "sdd1", "usb1/1-4/1-4:1.0/host3/block/sdd", "8:49\n"));
	CHECK(device("block", "dm-0", "virtual/block", "254:0\n"));
	CHECK(put("sys/devices/usb1/1-4/1-4:1.0/host3/block/sdd/sdd1/holders/dm-0", ""));
	CHECK(device("block", "sde1", "usb1/1-5/1-5:1.0/host4/block/sde", "8:65\n"));
	CHECK(put("run/udev/data/b8:65", "S:disk/by-label/tank\nE:ID_FS_TYPE=zfs_member\n"));
	CHECK(device("block", "sdf1", "usb1/1-6/1-6:1.0/host5/block/sdf", "8:81\n"));
	CHECK(device("input", "event7", "usb1/1-7/1-7:1.0/input/input9", "13:71\n"));
	CHECK(put("run/udev/data/c13:71", "E:ID_INPUT=1\nE:ID_INPUT_MOUSE=1\n"));
	CHECK(device("input", "event8", "usb1/1-8/1-8:1.0/input/input10", "13:72\n"));
	CHECK(put("run/udev/data/c13:72", "E:ID_INPUT=1\nE:ID_INPUT_JOYSTICK=1\n"));
	CHECK(put("proc/swaps", "Filename\tType\tSize\n/dev/zram0 partition 5 0 1\n"
	                        "/dev/sdc1                partition\t33554428\t0\t10\n"));
	CHECK(put("proc/self/mountinfo",
	          "32 2 8:18 / / rw,nodev,noatime shared:1 - ext4 /dev/sdb2 rw\n"
	          "40 32 8:1 / /media/user/MY\\040STICK rw shared:2 - vfat /dev/sda1 rw\n"
	          "41 32 254:0 / /home rw shared:3 - ext4 /dev/mapper/home rw\n"
	          "42 32 0:55 /@ /srv rw shared:4 - btrfs /dev/sdf1 rw,subvol=/@\n"));

	CHECK(!is_system("1-1"));
	CHECK(is_system("1-2"));
	CHECK(is_system("1-3"));
	CHECK(is_system("1-4"));
	CHECK(is_system("1-5"));
	CHECK(is_system("1-6"));
	CHECK(is_system("1-7"));
	CHECK(!is_system("1-8"));
	CHECK(!is_system("1-10"));
	CHECK(!usb_choice_used_by_system(root, "1-2", FALSE)); /* no disk: not looked for */

	/* a network adapter: free while nothing runs over it. One of two is enough */
	CHECK(device("net", "eth1", "usb1/1-11/1-11:1.0/net", "\n"));
	CHECK(device("net", "wwan0", "usb1/1-11/1-11:1.2/net", "\n"));
	CHECK(put("sys/class/net/eth1/operstate", "down\n"));
	CHECK(put("sys/class/net/wwan0/operstate", "down\n"));
	CHECK(!usb_choice_used_by_system(root, "1-11", FALSE));
	CHECK(put("sys/class/net/wwan0/operstate", "up\n"));
	CHECK(usb_choice_used_by_system(root, "1-11", FALSE));
	CHECK(put("sys/class/net/wwan0/operstate", "unknown\n")); /* up, its driver says no more */
	CHECK(usb_choice_used_by_system(root, "1-11", FALSE));
	CHECK(!usb_choice_used_by_system(root, "1-1", FALSE));

	/* a user's place, and one that only begins like it */
	CHECK(put("proc/self/mountinfo", "40 32 8:1 / /mnt rw - vfat /dev/sda1 rw\n"));
	CHECK(!is_system("1-1"));
	CHECK(put("proc/self/mountinfo", "40 32 8:1 / /mntx rw - vfat /dev/sda1 rw\n"));
	CHECK(is_system("1-1"));
	return 0;
}

static int test_disk(void)
{
	/* nothing is written: it may go */
	CHECK(put("proc/self/mountinfo", ""));
	CHECK(put("sys/class/block/sda/stat", " 10 0 80 1 20 0 160 2 0 0 0\n"));
	CHECK(usb_choice_settle_disk(root, "1-1", 0, 0, 1));

	char text[32] = WINPR_C_ARRAY_INIT;
	CHECK(put("sys/bus/usb/devices/1-1/product", "  Cruzer Blade   \n"));
	CHECK(usb_choice_text(root, "1-1", "product", text, sizeof(text)));
	CHECK(strcmp(text, "Cruzer Blade") == 0);
	CHECK(!usb_choice_text(root, "1-1", "serial", text, sizeof(text)) && !text[0]);
	return 0;
}
#endif

int TestUsbChoice(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	int rc = test_kind();
	if (rc == 0)
		rc = test_names();
#if defined(__linux__)
	char* dir = GetKnownSubPath(KNOWN_PATH_TEMP, "TestUsbChoice.XXXXXX");
	if (!dir || !mkdtemp(dir))
		return -1;
	(void)_snprintf(root, sizeof(root) - 1, "%s", dir);
	if (rc == 0)
		rc = test_system();
	if (rc == 0)
		rc = test_disk();
	(void)winpr_RemoveDirectory_RecursiveA(dir);
	free(dir);
#endif
	return rc;
}
