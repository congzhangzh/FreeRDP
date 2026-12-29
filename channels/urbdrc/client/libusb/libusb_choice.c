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
#include <windows.h>
#include <winioctl.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#endif

#include "libusb_choice.h"

#define HID_KEYBOARD 1
#define HID_MOUSE 2
#define WIRELESS_RF 1
#define WIRELESS_BLUETOOTH 1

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
		return kind;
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

BOOL usb_choice_settle_disk(const char* root, const char* port)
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

BOOL usb_choice_settle_disk(WINPR_ATTR_UNUSED const char* root, WINPR_ATTR_UNUSED const char* port)
{
	return TRUE;
}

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

BOOL usb_choice_used_by_driver(uint8_t bus, uint16_t vendorId, uint16_t productId)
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
#else
BOOL usb_choice_used_by_driver(WINPR_ATTR_UNUSED uint8_t bus, WINPR_ATTR_UNUSED uint16_t vendorId,
                               WINPR_ATTR_UNUSED uint16_t productId)
{
	return FALSE;
}
#endif
