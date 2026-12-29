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

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* syncfs NOLINT(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp) */
#endif

#include <freerdp/config.h>

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/file.h>
#include <winpr/string.h>
#include <winpr/synch.h>

#if defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>
#elif defined(_WIN32)
#include <initguid.h> /* the GUIDs of winioctl.h are defined here */
#include <winsock2.h>
#include <windows.h>
#include <winioctl.h>
#include <cfgmgr32.h>
#include <devpropdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#endif

#include "libusb_choice.h"

#define HID_KEYBOARD 1
#define HID_MOUSE 2
#define WIRELESS_RF 1
#define WIRELESS_BLUETOOTH 1

#define USB_DISK_LOCK_TRIES 10
#define USB_DISK_LOCK_MS 100

static void usb_choice_look(USB_KIND* kind, uint8_t cls, uint8_t subClass, uint8_t protocol)
{
	switch (cls)
	{
		case LIBUSB_CLASS_HUB:
			kind->never = TRUE;
			break;
		case LIBUSB_CLASS_HID:
#if defined(__linux__)
			/* a mouse that does not say so here is seen by usb_choice_used_by_system */
			if ((protocol == HID_KEYBOARD) || (protocol == HID_MOUSE))
				kind->never = TRUE;
#else
			kind->never = TRUE;
#endif
			break;
		case LIBUSB_CLASS_WIRELESS:
			if ((subClass == WIRELESS_RF) && (protocol == WIRELESS_BLUETOOTH))
				kind->never = TRUE;
			break;
		case LIBUSB_CLASS_MASS_STORAGE:
			kind->disk = TRUE;
			break;
		case LIBUSB_CLASS_AUDIO:
		case LIBUSB_CLASS_VIDEO:
			kind->media = TRUE;
			break;
		default:
			break;
	}
}

USB_KIND usb_choice_kind(const struct libusb_device_descriptor* device,
                         const struct libusb_config_descriptor* config)
{
	USB_KIND kind = WINPR_C_ARRAY_INIT;

	WINPR_ASSERT(device);
	usb_choice_look(&kind, device->bDeviceClass, device->bDeviceSubClass, device->bDeviceProtocol);
	if (!config)
	{
		/* most keyboards and mice say what they are only there */
		kind.never = TRUE;
		return kind;
	}
	for (uint8_t i = 0; i < config->bNumInterfaces; i++)
	{
		const struct libusb_interface* interface = &config->interface[i];
		for (int j = 0; j < interface->num_altsetting; j++)
		{
			const struct libusb_interface_descriptor* alt = &interface->altsetting[j];
			usb_choice_look(&kind, alt->bInterfaceClass, alt->bInterfaceSubClass,
			                alt->bInterfaceProtocol);
		}
	}
	return kind;
}

BOOL usb_choice_port_name(char* buffer, size_t size, uint8_t bus, const uint8_t* ports, int count)
{
	WINPR_ASSERT(buffer);
	if (count < 1)
		return FALSE; /* a root hub */
	int at = _snprintf(buffer, size, "%u-%u", bus, ports[0]);
	for (int i = 1; (i < count) && (at > 0) && ((size_t)at < size); i++)
	{
		const int rc = _snprintf(&buffer[at], size - (size_t)at, ".%u", ports[i]);
		at = (rc > 0) ? at + rc : -1;
	}
	return (at > 0) && ((size_t)at < size);
}

void usb_choice_name(char* buffer, size_t size, const char* maker, const char* product,
                     uint16_t vendorId, uint16_t productId)
{
	WINPR_ASSERT(buffer);
	const size_t length = maker ? strlen(maker) : 0;
	if (!product || !product[0])
	{
		if (length > 0)
			(void)_snprintf(buffer, size, "%s %04x:%04x", maker, vendorId, productId);
		else
			(void)_snprintf(buffer, size, "USB %04x:%04x", vendorId, productId);
	}
	else if ((length == 0) || (_strnicmp(maker, product, length) == 0))
		(void)_snprintf(buffer, size, "%s", product);
	else
		(void)_snprintf(buffer, size, "%s %s", maker, product);
	buffer[size - 1] = '\0';
}

#if defined(__linux__)

#define USB_DISK_WATCH_MS 300

static BOOL read_line(const char* path, char* buffer, size_t size)
{
	FILE* fp = winpr_fopen(path, "r");
	if (!fp)
		return FALSE;
	const BOOL rc = fgets(buffer, WINPR_ASSERTING_INT_CAST(int, size), fp) != nullptr;
	(void)fclose(fp);
	if (rc)
		buffer[strcspn(buffer, "\r\n")] = '\0';
	return rc;
}

BOOL usb_choice_text(const char* root, const char* port, const char* what, char* buffer,
                     size_t size)
{
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(buffer);
	WINPR_ASSERT(size > 0);
	buffer[0] = '\0';
	(void)_snprintf(path, sizeof(path) - 1, "%s/sys/bus/usb/devices/%s/%s", root, port, what);
	if (!read_line(path, buffer, size))
		return FALSE;
	/* some are filled up with blanks */
	size_t length = strlen(buffer);
	while ((length > 0) && isspace((unsigned char)buffer[length - 1]))
		buffer[--length] = '\0';
	const size_t blanks = strspn(buffer, " \t");
	memmove(buffer, &buffer[blanks], length - blanks + 1);
	return buffer[0] != '\0';
}

/* one of the files of /sys/class/<cls> belongs to the device */
static BOOL below_port(const char* root, const char* cls, const char* name, const char* port)
{
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	char real[PATH_MAX] = WINPR_C_ARRAY_INIT;
	char part[80] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path) - 1, "%s/sys/class/%s/%s", root, cls, name);
	(void)_snprintf(part, sizeof(part) - 1, "/%s/", port);
	return realpath(path, real) && strstr(real, part);
}

typedef BOOL (*found_t)(const char* root, const char* name, void* arg);

/* @return TRUE when found() says so for one of the class's devices that are the port's */
static BOOL any_of_port(const char* root, const char* cls, const char* port, found_t found,
                        void* arg)
{
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path) - 1, "%s/sys/class/%s", root, cls);
	DIR* dir = opendir(path);
	if (!dir)
		return FALSE;
	BOOL rc = FALSE;
	const struct dirent* entry = nullptr;
	while (!rc && ((entry = readdir(dir)) != nullptr))
	{
		if ((entry->d_name[0] != '.') && below_port(root, cls, entry->d_name, port))
			rc = found(root, entry->d_name, arg);
	}
	(void)closedir(dir);
	return rc;
}

/* a property udev keeps of a device, type 'b' or 'c' */
static BOOL udev_says(const char* root, const char* cls, const char* name, char type,
                      const char* const* properties, size_t count)
{
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	char line[1024] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path) - 1, "%s/sys/class/%s/%s/dev", root, cls, name);
	if (!read_line(path, line, sizeof(line)))
		return FALSE;
	(void)_snprintf(path, sizeof(path) - 1, "%s/run/udev/data/%c%s", root, type, line);
	FILE* fp = winpr_fopen(path, "r");
	if (!fp)
		return FALSE;
	BOOL rc = FALSE;
	while (!rc && fgets(line, sizeof(line), fp))
	{
		line[strcspn(line, "\r\n")] = '\0';
		for (size_t i = 0; i < count; i++)
			rc = rc || (strcmp(line, properties[i]) == 0);
	}
	(void)fclose(fp);
	return rc;
}

static BOOL input_of_user(const char* root, const char* name, WINPR_ATTR_UNUSED void* arg)
{
	static const char* const properties[] = { "E:ID_INPUT_KEYBOARD=1", "E:ID_INPUT_MOUSE=1",
		                                      "E:ID_INPUT_TOUCHPAD=1", "E:ID_INPUT_TOUCHSCREEN=1" };
	return udev_says(root, "input", name, 'c', properties, ARRAYSIZE(properties));
}

/* A cable is in it, or it can't tell. The session itself may run over it: taken away it would end,
 * come back with the adapter, and take it again */
static BOOL network_up(const char* root, const char* name, WINPR_ATTR_UNUSED void* arg)
{
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	char line[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path) - 1, "%s/sys/class/net/%s/operstate", root, name);
	return !read_line(path, line, sizeof(line)) ||
	       ((strcmp(line, "down") != 0) && (strcmp(line, "notpresent") != 0));
}

/* the octal number of a blank or the like in /proc's paths */
static void plain_path(char* text)
{
	char* to = text;
	for (const char* from = text; *from; to++)
	{
		if ((from[0] == '\\') && (from[1] >= '0') && (from[1] <= '3') && (from[2] >= '0') &&
		    (from[2] <= '7') && (from[3] >= '0') && (from[3] <= '7'))
		{
			*to = (char)(((from[1] - '0') << 6) | ((from[2] - '0') << 3) | (from[3] - '0'));
			from += 4;
		}
		else
			*to = *from++;
	}
	*to = '\0';
}

typedef BOOL (*mounted_t)(const char* where, void* arg);

/* @return TRUE when one of the block device's mounts makes seen() say so. By its number, and by its
 * name for a file system that shows a number of its own (btrfs) */
static BOOL any_mount(const char* root, const char* name, mounted_t seen, void* arg)
{
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	char number[32] = WINPR_C_ARRAY_INIT;
	char line[8192] = WINPR_C_ARRAY_INIT;
	char node[300] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path) - 1, "%s/sys/class/block/%s/dev", root, name);
	(void)read_line(path, number, sizeof(number));
	(void)_snprintf(node, sizeof(node) - 1, "/dev/%s", name);
	(void)_snprintf(path, sizeof(path) - 1, "%s/proc/self/mountinfo", root);
	FILE* fp = winpr_fopen(path, "r");
	if (!fp)
		return FALSE;
	BOOL rc = FALSE;
	while (!rc && fgets(line, sizeof(line), fp))
	{
		/* 36 35 98:0 /mnt1 /mnt2 rw,noatime master:1 - ext3 /dev/root rw,errors=continue */
		char device[32] = WINPR_C_ARRAY_INIT;
		char where[4096] = WINPR_C_ARRAY_INIT;
		char source[4096] = WINPR_C_ARRAY_INIT;
		if (sscanf(line, "%*s %*s %31s %*s %4095s", device, where) != 2)
			continue;
		const char* rest = strstr(line, " - ");
		if (rest)
			(void)sscanf(rest, " - %*s %4095s", source);
		if ((strcmp(device, number) != 0) && (strcmp(source, node) != 0))
			continue;
		plain_path(where);
		rc = seen(where, arg);
	}
	(void)fclose(fp);
	return rc;
}

/* a place where a user's disks are mounted; anywhere else it is a part of this system */
static BOOL mounted_for_system(const char* where, WINPR_ATTR_UNUSED void* arg)
{
	static const char* const users[] = { "/media/", "/run/media/", "/mnt/", "/mnt" };
	for (size_t i = 0; i < ARRAYSIZE(users); i++)
	{
		const size_t length = strlen(users[i]);
		if ((users[i][length - 1] == '/') ? (strncmp(where, users[i], length) == 0)
		                                  : (strcmp(where, users[i]) == 0))
			return FALSE;
	}
	return TRUE;
}

static BOOL swapped_on(const char* root, const char* name)
{
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	char line[4096] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path) - 1, "%s/proc/swaps", root);
	FILE* fp = winpr_fopen(path, "r");
	if (!fp)
		return FALSE;
	BOOL rc = FALSE;
	while (!rc && fgets(line, sizeof(line), fp))
	{
		char where[1024] = WINPR_C_ARRAY_INIT;
		if ((sscanf(line, "%1023s", where) == 1) && (strncmp(where, "/dev/", 5) == 0))
			rc = strcmp(&where[5], name) == 0;
	}
	(void)fclose(fp);
	return rc;
}

/* A disk or a part of it. What stands on it (an opened encrypted part, a volume group, a RAID) is
 * looked at too; a ZFS disk does not show its pool here, so it counts as the system's. */
static BOOL disk_of_system(const char* root, const char* name, void* arg)
{
	static const char* const pools[] = { "E:ID_FS_TYPE=zfs_member" };
	const size_t depth = arg ? *(const size_t*)arg : 0;
	if (any_mount(root, name, mounted_for_system, nullptr) || swapped_on(root, name) ||
	    udev_says(root, "block", name, 'b', pools, ARRAYSIZE(pools)))
		return TRUE;
	if (depth >= 8)
		return FALSE;

	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path) - 1, "%s/sys/class/block/%s/holders", root, name);
	DIR* dir = opendir(path);
	if (!dir)
		return FALSE;
	BOOL rc = FALSE;
	size_t next = depth + 1;
	const struct dirent* entry = nullptr;
	while (!rc && ((entry = readdir(dir)) != nullptr))
	{
		if (entry->d_name[0] != '.')
			rc = disk_of_system(root, entry->d_name, &next);
	}
	(void)closedir(dir);
	return rc;
}

BOOL usb_choice_used_by_system(const char* root, const char* port, BOOL disk)
{
	WINPR_ASSERT(root);
	WINPR_ASSERT(port);
	if (any_of_port(root, "input", port, input_of_user, nullptr) ||
	    any_of_port(root, "net", port, network_up, nullptr))
		return TRUE;
	return disk && any_of_port(root, "block", port, disk_of_system, nullptr);
}

static BOOL write_out(const char* where, WINPR_ATTR_UNUSED void* arg)
{
	const int fd = open(where, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd >= 0)
	{
		(void)syncfs(fd);
		(void)close(fd);
	}
	return FALSE;
}

static BOOL write_out_disk(const char* root, const char* name, WINPR_ATTR_UNUSED void* arg)
{
	return any_mount(root, name, write_out, nullptr);
}

/* adds up the sectors written so far, and what is being written now */
static BOOL count_written(const char* root, const char* name, void* arg)
{
	unsigned long long* sum = arg;
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	char line[1024] = WINPR_C_ARRAY_INIT;
	unsigned long long sectors = 0;
	(void)_snprintf(path, sizeof(path) - 1, "%s/sys/class/block/%s/stat", root, name);
	if (read_line(path, line, sizeof(line)) &&
	    (sscanf(line, "%*u %*u %*u %*u %*u %*u %llu", &sectors) == 1))
		*sum += sectors;
	return FALSE;
}

BOOL usb_choice_settle_disk(const char* root, const char* port, WINPR_ATTR_UNUSED uint16_t vendorId,
                            WINPR_ATTR_UNUSED uint16_t productId, WINPR_ATTR_UNUSED uint8_t socket)
{
	WINPR_ASSERT(root);
	WINPR_ASSERT(port);
	unsigned long long before = 0;
	unsigned long long after = 0;
	(void)any_of_port(root, "block", port, write_out_disk, nullptr);
	(void)any_of_port(root, "block", port, count_written, &before);
	Sleep(USB_DISK_WATCH_MS);
	(void)any_of_port(root, "block", port, write_out_disk, nullptr);
	(void)any_of_port(root, "block", port, count_written, &after);
	return before == after;
}

#else

BOOL usb_choice_text(WINPR_ATTR_UNUSED const char* root, WINPR_ATTR_UNUSED const char* port,
                     WINPR_ATTR_UNUSED const char* what, char* buffer, size_t size)
{
	WINPR_ASSERT(buffer);
	WINPR_ASSERT(size > 0);
	buffer[0] = '\0';
	return FALSE;
}

#if !defined(_WIN32)
BOOL usb_choice_settle_disk(WINPR_ATTR_UNUSED const char* root, WINPR_ATTR_UNUSED const char* port,
                            WINPR_ATTR_UNUSED uint16_t vendorId,
                            WINPR_ATTR_UNUSED uint16_t productId, WINPR_ATTR_UNUSED uint8_t socket)
{
	return TRUE;
}
#endif

#if defined(_WIN32)
/* Not known counts as yes. */
static BOOL windows_on_usb(void)
{
	WCHAR path[MAX_PATH] = WINPR_C_ARRAY_INIT;
	WCHAR volume[] = L"\\\\.\\C:";
	STORAGE_PROPERTY_QUERY query = WINPR_C_ARRAY_INIT;
	union
	{
		STORAGE_DEVICE_DESCRIPTOR head;
		BYTE bytes[1024];
	} answer = WINPR_C_ARRAY_INIT;
	DWORD length = 0;

	if (GetSystemWindowsDirectoryW(path, ARRAYSIZE(path)) == 0)
		return TRUE;
	volume[4] = path[0];
	/* no access to its data is asked for, so any user may */
	HANDLE disk = CreateFileW(volume, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
	                          0, nullptr);
	if (disk == INVALID_HANDLE_VALUE)
		return TRUE;
	query.PropertyId = StorageDeviceProperty;
	query.QueryType = PropertyStandardQuery;
	const BOOL rc = DeviceIoControl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
	                                &answer, sizeof(answer), &length, nullptr);
	(void)CloseHandle(disk);
	return !rc || (length < sizeof(STORAGE_DEVICE_DESCRIPTOR)) ||
	       (answer.head.BusType == BusTypeUsb);
}
#endif

BOOL usb_choice_used_by_system(WINPR_ATTR_UNUSED const char* root,
                               WINPR_ATTR_UNUSED const char* port, BOOL disk)
{
#if defined(_WIN32)
	return disk && windows_on_usb();
#else
	/* the Mac: see usb_choice_used_by_driver */
	WINPR_UNUSED(disk);
	return FALSE;
#endif
}

#endif

#if defined(_WIN32)
/* DEVPKEY_Device_BusReportedDeviceDesc: the text of the device, not of its driver */
static const DEVPROPKEY product_text = {
	{ 0x540b947e, 0x8b40, 0x45bc, { 0xa8, 0xa2, 0x6a, 0x0b, 0x89, 0x4c, 0xbd, 0xa2 } }, 4
};

typedef struct
{
	size_t count;
	BOOL opens; /* each of them */
	DEVINST nodes[16];
	WCHAR product[128];
	WCHAR serial[128]; /* of the last one */
} RECORD;

static BOOL driver_is(DEVINST device, const WCHAR* const* names, size_t count)
{
	WCHAR driver[64] = WINPR_C_ARRAY_INIT;
	ULONG size = sizeof(driver) - sizeof(WCHAR);
	if (CM_Get_DevNode_Registry_PropertyW(device, CM_DRP_SERVICE, nullptr, driver, &size, 0) !=
	    CR_SUCCESS)
		return FALSE;
	for (size_t i = 0; i < count; i++)
	{
		if (_wcsicmp(driver, names[i]) == 0)
			return TRUE;
	}
	return FALSE;
}

/* The drivers libusb can use, on the device or on a part of it */
static BOOL driver_opens(DEVINST device)
{
	static const WCHAR* const open[] = { L"WinUSB", L"libusbK", L"libusb0" };
	static const WCHAR* const parts[] = { L"usbccgp", L"dg_ssudbus" };
	if (driver_is(device, open, ARRAYSIZE(open)))
		return TRUE;
	if (!driver_is(device, parts, ARRAYSIZE(parts)))
		return FALSE;
	DEVINST part = 0;
	for (CONFIGRET rc = CM_Get_Child(&part, device, 0); rc == CR_SUCCESS;
	     rc = CM_Get_Sibling(&part, part, 0))
	{
		if (driver_is(part, open, ARRAYSIZE(open)))
			return TRUE;
	}
	return FALSE;
}

/* ids: all USB devices that are plugged in, "USB\\VID_0781&PID_5567\\<serial number>"; a part of
 * one has "&MI_00" before the second one. port 0: any */
static RECORD look_up(const WCHAR* ids, uint16_t vendorId, uint16_t productId, uint8_t port)
{
	RECORD record = { .opens = TRUE };
	WCHAR begin[32] = WINPR_C_ARRAY_INIT;
	(void)_snwprintf(begin, ARRAYSIZE(begin) - 1, L"USB\\VID_%04X&PID_%04X\\", vendorId, productId);
	const size_t length = wcslen(begin);
	for (const WCHAR* id = ids; *id; id += wcslen(id) + 1)
	{
		DEVINST device = 0;
		DWORD address = 0;
		if ((_wcsnicmp(id, begin, length) != 0) ||
		    (CM_Locate_DevNodeW(&device, (DEVINSTID_W)(ULONG_PTR)id, CM_LOCATE_DEVNODE_NORMAL) !=
		     CR_SUCCESS))
			continue;
		ULONG size = sizeof(address);
		if ((port != 0) && ((CM_Get_DevNode_Registry_PropertyW(device, CM_DRP_ADDRESS, nullptr,
		                                                       &address, &size, 0) != CR_SUCCESS) ||
		                    (address != port)))
			continue;
		if (record.count < ARRAYSIZE(record.nodes))
			record.nodes[record.count] = device;
		record.count++;
		record.opens = driver_opens(device) && record.opens;

		DEVPROPTYPE type = 0;
		WCHAR text[ARRAYSIZE(record.product)] = WINPR_C_ARRAY_INIT;
		size = sizeof(text) - sizeof(WCHAR);
		if ((CM_Get_DevNode_PropertyW(device, &product_text, &type, (PBYTE)text, &size, 0) ==
		     CR_SUCCESS) &&
		    (type == DEVPROP_TYPE_STRING))
			memcpy(record.product, text, sizeof(text));
		/* "6&2a5e3b1&0&3": Windows' own number for a device that has none */
		const WCHAR* serial = &id[length];
		memset(record.serial, 0, sizeof(record.serial));
		if (serial[0] && (serial[1] != L'&') && (wcslen(serial) < ARRAYSIZE(record.serial)))
			memcpy(record.serial, serial, wcslen(serial) * sizeof(WCHAR));
	}
	return record;
}

/* count 0: Windows has no such device */
static RECORD record_of(uint16_t vendorId, uint16_t productId, uint8_t port)
{
	RECORD record = WINPR_C_ARRAY_INIT;
	const ULONG flags = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
	ULONG size = 0;
	if (CM_Get_Device_ID_List_SizeW(&size, L"USB", flags) != CR_SUCCESS)
		return record;
	WCHAR* ids = calloc((size_t)size + 2, sizeof(WCHAR));
	if (!ids)
		return record;
	if (CM_Get_Device_ID_ListW(L"USB", ids, size, flags) == CR_SUCCESS)
	{
		record = look_up(ids, vendorId, productId, port);
		if (record.count == 0)
			record = look_up(ids, vendorId, productId, 0);
	}
	free(ids);
	return record;
}

typedef BOOL (*node_t)(DEVINST node, void* arg);

/* @return TRUE when found() says so for the node or one below it */
static BOOL any_node(DEVINST node, node_t found, void* arg, size_t depth)
{
	if (found(node, arg))
		return TRUE;
	if (depth >= 8)
		return FALSE;
	DEVINST child = 0;
	for (CONFIGRET rc = CM_Get_Child(&child, node, 0); rc == CR_SUCCESS;
	     rc = CM_Get_Sibling(&child, child, 0))
	{
		if (any_node(child, found, arg, depth + 1))
			return TRUE;
	}
	return FALSE;
}

/* A network adapter that is not surely down, as network_up on Linux. arg: the table of all, or
 * nullptr when Windows gave none */
static BOOL node_network_up(DEVINST node, void* arg)
{
	static const WCHAR net[] = L"{4d36e972-e325-11ce-bfc1-08002be10318}"; /* GUID_DEVCLASS_NET */
	const MIB_IF_TABLE2* table = arg;
	WCHAR text[64] = WINPR_C_ARRAY_INIT;
	ULONG size = sizeof(text) - sizeof(WCHAR);
	if ((CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_CLASSGUID, nullptr, text, &size, 0) !=
	     CR_SUCCESS) ||
	    (_wcsicmp(text, net) != 0))
		return FALSE;

	HKEY key = nullptr;
	if (!table || (CM_Open_DevNode_Key(node, KEY_QUERY_VALUE, 0, RegDisposition_OpenExisting, &key,
	                                   CM_REGISTRY_SOFTWARE) != CR_SUCCESS))
		return TRUE;
	DWORD type = 0;
	DWORD length = sizeof(text) - sizeof(WCHAR);
	memset(text, 0, sizeof(text));
	const LSTATUS rc =
	    RegQueryValueExW(key, L"NetCfgInstanceId", nullptr, &type, (BYTE*)text, &length);
	(void)RegCloseKey(key);
	if ((rc != ERROR_SUCCESS) || (type != REG_SZ))
		return TRUE;

	for (ULONG i = 0; i < table->NumEntries; i++)
	{
		const GUID* id = &table->Table[i].InterfaceGuid;
		WCHAR name[ARRAYSIZE(text)] = WINPR_C_ARRAY_INIT;
		(void)_snwprintf(
		    name, ARRAYSIZE(name) - 1, L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
		    (unsigned long)id->Data1, id->Data2, id->Data3, id->Data4[0], id->Data4[1],
		    id->Data4[2], id->Data4[3], id->Data4[4], id->Data4[5], id->Data4[6], id->Data4[7]);
		if (_wcsicmp(name, text) == 0)
			return (table->Table[i].OperStatus != IfOperStatusDown) &&
			       (table->Table[i].OperStatus != IfOperStatusNotPresent);
	}
	return TRUE;
}

typedef struct
{
	size_t count;
	DWORD numbers[32];
	BOOL unknown; /* there is one more, but not which */
} DISKS;

static BOOL disk_number(HANDLE file, DWORD* number)
{
	STORAGE_DEVICE_NUMBER answer = WINPR_C_ARRAY_INIT;
	DWORD length = 0;
	if (!DeviceIoControl(file, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &answer, sizeof(answer),
	                     &length, nullptr) ||
	    (answer.DeviceType != FILE_DEVICE_DISK))
		return FALSE;
	*number = answer.DeviceNumber;
	return TRUE;
}

/* No access to the data is asked for, so any user may */
static HANDLE open_to_ask(const WCHAR* path)
{
	return CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
	                   nullptr);
}

/* adds the node's disk, when it is one */
static BOOL node_disk(DEVINST node, void* arg)
{
	DISKS* disks = arg;
	WCHAR id[MAX_DEVICE_ID_LEN + 1] = WINPR_C_ARRAY_INIT;
	WCHAR path[1024] = WINPR_C_ARRAY_INIT;
	GUID guid = GUID_DEVINTERFACE_DISK;
	if ((CM_Get_Device_IDW(node, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) ||
	    (CM_Get_Device_Interface_ListW(&guid, id, path, ARRAYSIZE(path) - 1,
	                                   CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS))
	{
		disks->unknown = TRUE;
		return FALSE;
	}
	if (!path[0])
		return FALSE;
	DWORD number = 0;
	HANDLE disk = open_to_ask(path);
	if ((disk != INVALID_HANDLE_VALUE) && disk_number(disk, &number) &&
	    (disks->count < ARRAYSIZE(disks->numbers)))
		disks->numbers[disks->count++] = number;
	else
		disks->unknown = TRUE;
	if (disk != INVALID_HANDLE_VALUE)
		(void)CloseHandle(disk);
	return FALSE;
}

/* A volume can lie on several disks */
static BOOL volume_on_disk(const WCHAR* volume, DWORD number)
{
	union
	{
		VOLUME_DISK_EXTENTS head;
		BYTE bytes[sizeof(VOLUME_DISK_EXTENTS) + 31 * sizeof(DISK_EXTENT)];
	} answer = WINPR_C_ARRAY_INIT;
	DWORD length = 0;
	DWORD own = 0;
	HANDLE file = open_to_ask(volume);
	if (file == INVALID_HANDLE_VALUE)
		return FALSE;
	BOOL rc = disk_number(file, &own) && (own == number);
	if (!rc && DeviceIoControl(file, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, &answer,
	                           sizeof(answer), &length, nullptr))
	{
		for (DWORD i = 0; i < answer.head.NumberOfDiskExtents; i++)
			rc = rc || (answer.head.Extents[i].DiskNumber == number);
	}
	(void)CloseHandle(file);
	return rc;
}

/* Windows locks a volume once nobody has a file of it open, and writes everything out before.
 * Taken off then, it is whole. Explorer or a virus scanner can be on it for a moment.
 * @return FALSE when a program still uses it, or this user may not lock it (a fixed disk) */
static BOOL write_out_volume(const WCHAR* volume)
{
	HANDLE file =
	    CreateFileW(volume, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
	                nullptr, OPEN_EXISTING, 0, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return GetLastError() == ERROR_NOT_READY; /* no card in the reader */
	/* also for a user who takes it although it is in use */
	(void)FlushFileBuffers(file);
	BOOL rc = FALSE;
	for (int tries = 0; !rc && (tries < USB_DISK_LOCK_TRIES); tries++)
	{
		DWORD length = 0;
		if (tries > 0)
			Sleep(USB_DISK_LOCK_MS);
		rc = DeviceIoControl(file, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &length, nullptr);
		if (rc)
			(void)DeviceIoControl(file, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &length,
			                      nullptr);
		else if (GetLastError() == ERROR_NOT_READY)
			rc = TRUE;
	}
	(void)CloseHandle(file); /* and unlocks it */
	return rc;
}

/* A disk without any volume can still be in use (a part of a storage pool): FALSE */
static BOOL write_out_disk(DWORD number)
{
	WCHAR volume[MAX_PATH] = WINPR_C_ARRAY_INIT;
	HANDLE find = FindFirstVolumeW(volume, ARRAYSIZE(volume));
	if (find == INVALID_HANDLE_VALUE)
		return FALSE;
	BOOL any = FALSE;
	BOOL rc = TRUE;
	do
	{
		/* "\\?\Volume{...}\": with the last stroke it is its first folder */
		const size_t length = wcslen(volume);
		if ((length > 0) && (volume[length - 1] == L'\\'))
			volume[length - 1] = L'\0';
		if (volume_on_disk(volume, number))
		{
			any = TRUE;
			rc = write_out_volume(volume) && rc;
		}
	} while (FindNextVolumeW(find, volume, ARRAYSIZE(volume)));
	const BOOL all = GetLastError() == ERROR_NO_MORE_FILES;
	(void)FindVolumeClose(find);
	return any && all && rc;
}

BOOL usb_choice_settle_disk(WINPR_ATTR_UNUSED const char* root, WINPR_ATTR_UNUSED const char* port,
                            uint16_t vendorId, uint16_t productId, uint8_t socket)
{
	DISKS disks = WINPR_C_ARRAY_INIT;
	const RECORD record = record_of(vendorId, productId, socket);
	if ((record.count == 0) || (record.count > ARRAYSIZE(record.nodes)))
		return FALSE;
	/* of two alike nobody can always tell which it is: both, it does no harm */
	for (size_t i = 0; i < record.count; i++)
		(void)any_node(record.nodes[i], node_disk, &disks, 0);
	BOOL rc = !disks.unknown;
	/* none: Windows itself does not use it (it has the WinUSB driver) */
	for (size_t i = 0; i < disks.count; i++)
		rc = write_out_disk(disks.numbers[i]) && rc;
	return rc;
}
#endif

#if defined(__APPLE__)
static BOOL number_of(io_registry_entry_t entry, CFStringRef what, SInt64* number)
{
	CFTypeRef value = IORegistryEntryCreateCFProperty(entry, what, kCFAllocatorDefault, 0);
	if (!value)
		return FALSE;
	const BOOL rc = (CFGetTypeID(value) == CFNumberGetTypeID()) &&
	                CFNumberGetValue((CFNumberRef)value, kCFNumberSInt64Type, number);
	CFRelease(value);
	return rc;
}

/* Whoever uses an interface stands below it in the registry (libusb_kernel_driver_active looks at
 * the same, but wants the device open) */
static BOOL interface_used(io_registry_entry_t device)
{
	io_iterator_t parts = IO_OBJECT_NULL;
	if (IORegistryEntryGetChildIterator(device, kIOServicePlane, &parts) != KERN_SUCCESS)
		return TRUE;
	BOOL any = FALSE;
	BOOL used = FALSE;
	io_registry_entry_t part = IO_OBJECT_NULL;
	while ((part = IOIteratorNext(parts)) != IO_OBJECT_NULL)
	{
		if (IOObjectConformsTo(part, "IOUSBHostInterface"))
		{
			io_registry_entry_t user = IO_OBJECT_NULL;
			any = TRUE;
			if (IORegistryEntryGetChildEntry(part, kIOServicePlane, &user) == KERN_SUCCESS)
			{
				used = TRUE;
				IOObjectRelease(user);
			}
		}
		IOObjectRelease(part);
	}
	IOObjectRelease(parts);
	return used || !any;
}

BOOL usb_choice_used_by_driver(uint8_t bus, uint16_t vendorId, uint16_t productId,
                               WINPR_ATTR_UNUSED uint8_t socket)
{
	io_iterator_t devices = IO_OBJECT_NULL;
	/* this takes over the matching dictionary; MACH_PORT_NULL is the default port */
	if (IOServiceGetMatchingServices(MACH_PORT_NULL, IOServiceMatching("IOUSBHostDevice"),
	                                 &devices) != KERN_SUCCESS)
		return TRUE;
	BOOL any = FALSE;
	BOOL used = FALSE;
	io_service_t device = IO_OBJECT_NULL;
	while ((device = IOIteratorNext(devices)) != IO_OBJECT_NULL)
	{
		SInt64 vendor = 0;
		SInt64 product = 0;
		SInt64 location = 0;
		/* libusb's bus is the first byte of the place. Of two alike on it one in use is enough */
		if (number_of(device, CFSTR("idVendor"), &vendor) && (vendor == vendorId) &&
		    number_of(device, CFSTR("idProduct"), &product) && (product == productId) &&
		    number_of(device, CFSTR("locationID"), &location) && (((location >> 24) & 0xff) == bus))
		{
			any = TRUE;
			used = interface_used(device) || used;
		}
		IOObjectRelease(device);
	}
	IOObjectRelease(devices);
	return used || !any;
}
#elif defined(_WIN32)
BOOL usb_choice_used_by_driver(WINPR_ATTR_UNUSED uint8_t bus, uint16_t vendorId, uint16_t productId,
                               uint8_t socket)
{
	const RECORD record = record_of(vendorId, productId, socket);
	if ((record.count == 0) || (record.count > ARRAYSIZE(record.nodes)))
		return TRUE;
	MIB_IF_TABLE2* table = nullptr;
	if (GetIfTable2(&table) != NO_ERROR)
		table = nullptr;
	/* of two alike one in use is enough */
	BOOL rc = FALSE;
	for (size_t i = 0; !rc && (i < record.count); i++)
		rc = any_node(record.nodes[i], node_network_up, table, 0);
	if (table)
		FreeMibTable(table);
	return rc;
}
#else
BOOL usb_choice_used_by_driver(WINPR_ATTR_UNUSED uint8_t bus, WINPR_ATTR_UNUSED uint16_t vendorId,
                               WINPR_ATTR_UNUSED uint16_t productId,
                               WINPR_ATTR_UNUSED uint8_t socket)
{
	return FALSE;
}
#endif

#if defined(_WIN32)
void usb_choice_record(uint16_t vendorId, uint16_t productId, uint8_t port, char* product,
                       char* serial, size_t size)
{
	const RECORD record = record_of(vendorId, productId, port);
	/* several alike have one product text, but each its own number */
	if ((record.count > 0) && !product[0])
		(void)ConvertWCharToUtf8(record.product, product, size);
	if ((record.count == 1) && !serial[0])
		(void)ConvertWCharToUtf8(record.serial, serial, size);
}
#else
void usb_choice_record(WINPR_ATTR_UNUSED uint16_t vendorId, WINPR_ATTR_UNUSED uint16_t productId,
                       WINPR_ATTR_UNUSED uint8_t port, WINPR_ATTR_UNUSED char* product,
                       WINPR_ATTR_UNUSED char* serial, WINPR_ATTR_UNUSED size_t size)
{
}
#endif

BOOL usb_choice_may_open(WINPR_ATTR_UNUSED uint8_t bus, WINPR_ATTR_UNUSED uint8_t addr,
                         WINPR_ATTR_UNUSED uint16_t vendorId, WINPR_ATTR_UNUSED uint16_t productId,
                         WINPR_ATTR_UNUSED uint8_t port)
{
#if defined(__linux__)
	char path[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path) - 1, "/dev/bus/usb/%03u/%03u", bus, addr);
	return access(path, R_OK | W_OK) == 0;
#elif defined(_WIN32)
	const RECORD record = record_of(vendorId, productId, port);
	return (record.count > 0) && record.opens;
#else
	/* the Mac: any program may open what no driver has */
	return TRUE;
#endif
}
