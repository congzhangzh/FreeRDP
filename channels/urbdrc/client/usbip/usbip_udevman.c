/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RemoteFX USB Redirection: the devices of a local USB/IP server (usbipd-win)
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

/*
 * /usb:sys:usbip,id:<vid>:<pid>[#<vid>:<pid>...][,busid:<busid>[#<busid>...]][,port:<n>]
 *
 * Instead of opening a device with libusb (which on Windows needs WinUSB bound to it, Zadig),
 * the device is imported from the USB/IP server on this computer, usbipd-win: it captures the
 * device only while we hold it and gives it back to its own driver afterwards. The server is
 * always 127.0.0.1 (no option for another host: see usbip_udevice.h), port 3240 unless port: says
 * otherwise. Only the devices named by id: or busid: are imported, never every exported one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <winpr/crt.h>
#include <winpr/collections.h>
#include <winpr/synch.h>
#include <winpr/thread.h>

#include <freerdp/addin.h>

#include "urbdrc_types.h"
#include "urbdrc_main.h"

#include "usbip_udevice.h"

#define USBIP_MAX_IDS 32

typedef struct
{
	UINT16 vid;
	UINT16 pid;
} VID_PID_PAIR;

typedef struct
{
	IUDEVMAN iface;

	IUDEVICE* idev; /* iterator device */
	IUDEVICE* head; /* head device in linked list */
	IUDEVICE* tail; /* tail device in linked list */

	UINT32 device_num;
	UINT32 next_device_id;

	UINT16 port;
	VID_PID_PAIR ids[USBIP_MAX_IDS];
	size_t numIds;
	char busids[USBIP_MAX_IDS][USBIP_BUSID_SIZE];
	size_t numBusids;

	HANDLE devman_loading;
	HANDLE wakeup; /* a device went: retract it */
	HANDLE thread;
	BOOL running;
	BOOL sockets;
} UDEVMAN;

static void udevman_rewind(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	udevman->idev = udevman->head;
}

static BOOL udevman_has_next(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	return !(!udevman || !udevman->idev);
}

static IUDEVICE* udevman_get_next(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	IUDEVICE* pdev = udevman->idev;
	udevman->idev = (IUDEVICE*)pdev->get_p_next(pdev);
	return pdev;
}

static IUDEVICE* udevman_get_udevice_by_addr(IUDEVMAN* idevman, BYTE bus_number, BYTE dev_number)
{
	IUDEVICE* dev = nullptr;

	if (!idevman)
		return nullptr;

	idevman->loading_lock(idevman);
	idevman->rewind(idevman);

	while (idevman->has_next(idevman))
	{
		IUDEVICE* pdev = idevman->get_next(idevman);

		if ((pdev->get_bus_number(pdev) == bus_number) &&
		    (pdev->get_dev_number(pdev) == dev_number))
		{
			dev = pdev;
			break;
		}
	}

	idevman->loading_unlock(idevman);
	return dev;
}

static void udevman_append(UDEVMAN* udevman, IUDEVICE* tdev)
{
	IUDEVMAN* idevman = &udevman->iface;
	const UINT32 id = idevman->get_next_device_id(idevman);
	tdev->set_UsbDevice(tdev, id);

	idevman->loading_lock(idevman);
	if (udevman->head == nullptr)
	{
		/* linked list is empty */
		udevman->head = tdev;
		udevman->tail = tdev;
	}
	else
	{
		/* append device to the end of the linked list */
		udevman->tail->set_p_next(udevman->tail, tdev);
		tdev->set_p_prev(tdev, udevman->tail);
		udevman->tail = tdev;
	}
	udevman->device_num += 1;
	idevman->loading_unlock(idevman);
}

/* imports one exported device; FALSE when it is here already or failed */
static BOOL udevman_import(UDEVMAN* udevman, const USBIP_USB_DEVICE* exported)
{
	IUDEVMAN* idevman = &udevman->iface;
	URBDRC_PLUGIN* urbdrc = (URBDRC_PLUGIN*)idevman->plugin;

	const BYTE bus = (BYTE)(exported->busnum & 0xFF);
	const BYTE dev = (BYTE)(exported->devnum & 0xFF);
	if (udevman_get_udevice_by_addr(idevman, bus, dev))
	{
		WLog_Print(urbdrc->log, WLOG_DEBUG,
		           "USB/IP %s: bus %" PRIu8 " device %" PRIu8 " is redirected already",
		           exported->busid, bus, dev);
		return FALSE;
	}

	IUDEVICE* tdev = usbip_udev_new(urbdrc, udevman->port, exported->busid, udevman->wakeup);
	if (!tdev)
		return FALSE;

	udevman_append(udevman, tdev);
	return TRUE;
}

static size_t udevman_register_udevice(IUDEVMAN* idevman, BYTE bus_number, BYTE dev_number,
                                       UINT16 idVendor, UINT16 idProduct, UINT32 flag)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	USBIP_USB_DEVICE* list = nullptr;
	size_t count = 0;
	size_t added = 0;

	if (!idevman || !idevman->plugin)
		return 0;

	URBDRC_PLUGIN* urbdrc = (URBDRC_PLUGIN*)idevman->plugin;

	if ((flag & (UDEVMAN_FLAG_ADD_BY_ADDR | UDEVMAN_FLAG_ADD_BY_VID_PID)) == 0)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "udevman_register_udevice: Invalid flag=%08" PRIx32,
		           flag);
		return 0;
	}

	if (!usbip_udev_devlist(urbdrc, udevman->port, &list, &count))
		return 0;

	for (size_t i = 0; i < count; i++)
	{
		const USBIP_USB_DEVICE* exported = &list[i];
		BOOL match = FALSE;
		if (flag & UDEVMAN_FLAG_ADD_BY_ADDR)
			match = ((exported->busnum & 0xFF) == bus_number) &&
			        ((exported->devnum & 0xFF) == dev_number);
		else
			match = (exported->idVendor == idVendor) && (exported->idProduct == idProduct);

		if (match && udevman_import(udevman, exported))
			added++;
	}
	free(list);

	if (added == 0)
	{
		if (flag & UDEVMAN_FLAG_ADD_BY_ADDR)
			WLog_Print(urbdrc->log, WLOG_WARN,
			           "USB/IP: could not import bus %" PRIu8 " device %" PRIu8, bus_number,
			           dev_number);
		else
			WLog_Print(urbdrc->log, WLOG_WARN,
			           "USB/IP: could not import any device by id %04" PRIx16 ":%04" PRIx16
			           " (shared with usbipd bind or a policy rule?)",
			           idVendor, idProduct);
	}
	return added;
}

/* unlinks dev from the list; under loading_lock */
static void udevman_unlink(UDEVMAN* udevman, IUDEVICE* dev)
{
	IUDEVICE* prev = dev->get_p_prev(dev);
	IUDEVICE* next = dev->get_p_next(dev);

	if (prev)
		prev->set_p_next(prev, next);
	else
		udevman->head = next;

	if (next)
		next->set_p_prev(next, prev);
	else
		udevman->tail = prev;

	udevman->device_num--;
}

static BOOL udevman_unregister_udevice(IUDEVMAN* idevman, BYTE bus_number, BYTE dev_number)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	IUDEVICE* dev = udevman_get_udevice_by_addr(idevman, bus_number, dev_number);
	BOOL found = FALSE;

	if (!dev || !idevman)
		return FALSE;

	idevman->loading_lock(idevman);
	idevman->rewind(idevman);
	while (idevman->has_next(idevman))
	{
		if (idevman->get_next(idevman) == dev)
		{
			udevman_unlink(udevman, dev);
			found = TRUE;
			break;
		}
	}
	idevman->loading_unlock(idevman);

	if (!found)
		return FALSE;

	dev->free(dev);
	return TRUE;
}

static BOOL udevman_unregister_all_udevices(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;

	if (!idevman)
		return FALSE;

	idevman->loading_lock(idevman);
	while (udevman->head)
	{
		IUDEVICE* dev = udevman->head;
		udevman_unlink(udevman, dev);
		dev->free(dev);
	}
	udevman->idev = nullptr;
	idevman->loading_unlock(idevman);
	return TRUE;
}

static int udevman_is_auto_add(WINPR_ATTR_UNUSED IUDEVMAN* idevman)
{
	return 0; /* never every exported device: only those named */
}

static IUDEVICE* udevman_get_udevice_by_UsbDevice(IUDEVMAN* idevman, UINT32 UsbDevice)
{
	if (!idevman || !idevman->plugin)
		return nullptr;

	/* Mask highest 2 bits, must be ignored */
	UsbDevice = UsbDevice & INTERFACE_ID_MASK;
	URBDRC_PLUGIN* urbdrc = (URBDRC_PLUGIN*)idevman->plugin;
	idevman->loading_lock(idevman);
	idevman->rewind(idevman);

	while (idevman->has_next(idevman))
	{
		IUDEVICE* pdev = idevman->get_next(idevman);
		if (pdev->get_UsbDevice(pdev) == UsbDevice)
		{
			idevman->loading_unlock(idevman);
			return pdev;
		}
	}

	idevman->loading_unlock(idevman);
	WLog_Print(urbdrc->log, WLOG_WARN, "Failed to find a USB device mapped to deviceId=%08" PRIx32,
	           UsbDevice);
	return nullptr;
}

static IUDEVICE* udevman_get_udevice_by_ChannelID(IUDEVMAN* idevman, UINT32 channelID)
{
	if (!idevman || !idevman->plugin)
		return nullptr;

	URBDRC_PLUGIN* urbdrc = (URBDRC_PLUGIN*)idevman->plugin;
	idevman->loading_lock(idevman);
	idevman->rewind(idevman);

	while (idevman->has_next(idevman))
	{
		IUDEVICE* pdev = idevman->get_next(idevman);
		if (pdev->get_channelID(pdev) == channelID)
		{
			idevman->loading_unlock(idevman);
			return pdev;
		}
	}

	idevman->loading_unlock(idevman);
	WLog_Print(urbdrc->log, WLOG_WARN, "Failed to find a USB device mapped to channelID=%08" PRIx32,
	           channelID);
	return nullptr;
}

static void udevman_loading_lock(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	(void)WaitForSingleObject(udevman->devman_loading, INFINITE);
}

static void udevman_loading_unlock(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	(void)ReleaseMutex(udevman->devman_loading);
}

static UINT32 udevman_get_device_num(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	return udevman->device_num;
}

static void udevman_set_device_num(IUDEVMAN* idevman, UINT32 _t)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	udevman->device_num = _t;
}

static UINT32 udevman_get_next_device_id(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	return udevman->next_device_id++;
}

static void udevman_set_next_device_id(IUDEVMAN* idevman, UINT32 _t)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	udevman->next_device_id = _t;
}

static BOOL udevman_initialize(IUDEVMAN* idevman, UINT32 channelId)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;

	if (!udevman)
		return FALSE;

	idevman->loading_lock(idevman);
	idevman->status &= (uint32_t)~URBDRC_DEVICE_CHANNEL_CLOSED;
	idevman->controlChannelId = channelId;
	idevman->loading_unlock(idevman);
	return TRUE;
}

/* the devices named on the command line, once the listener is there (as libusb's backend does) */
static UINT udevman_listener_created_callback(IUDEVMAN* iudevman)
{
	UDEVMAN* udevman = (UDEVMAN*)iudevman;
	WINPR_ASSERT(udevman);
	URBDRC_PLUGIN* urbdrc = (URBDRC_PLUGIN*)iudevman->plugin;
	WINPR_ASSERT(urbdrc);

	for (size_t i = 0; i < udevman->numIds; i++)
		(void)add_device(iudevman, DEVICE_ADD_FLAG_VENDOR | DEVICE_ADD_FLAG_PRODUCT, 0, 0,
		                 udevman->ids[i].vid, udevman->ids[i].pid);

	if (udevman->numBusids > 0)
	{
		/* a busid is the server's name: its bus and device numbers name it here */
		USBIP_USB_DEVICE* list = nullptr;
		size_t count = 0;
		if (!usbip_udev_devlist(urbdrc, udevman->port, &list, &count))
			return CHANNEL_RC_OK; /* logged; the session goes on without the devices */

		for (size_t b = 0; b < udevman->numBusids; b++)
		{
			BOOL found = FALSE;
			for (size_t i = 0; i < count; i++)
			{
				if (strcmp(list[i].busid, udevman->busids[b]) != 0)
					continue;
				found = TRUE;
				(void)add_device(iudevman, DEVICE_ADD_FLAG_BUS | DEVICE_ADD_FLAG_DEV,
				                 (BYTE)(list[i].busnum & 0xFF), (BYTE)(list[i].devnum & 0xFF), 0,
				                 0);
				break;
			}
			if (!found)
				WLog_Print(urbdrc->log, WLOG_WARN,
				           "USB/IP: busid %s is not exported (usbipd bind --busid %s)",
				           udevman->busids[b], udevman->busids[b]);
		}
		free(list);
	}

	return CHANNEL_RC_OK;
}

/* Devices whose connection the server closed: retracted here, not in their receiver thread
 * (freeing a device joins it). del_device closes the device's channel, as a libusb hotplug
 * removal does, and unregisters it. */
static DWORD WINAPI udevman_thread(LPVOID arg)
{
	UDEVMAN* udevman = arg;
	WINPR_ASSERT(udevman);
	IUDEVMAN* idevman = &udevman->iface;

	while (udevman->running)
	{
		(void)WaitForSingleObject(udevman->wakeup, INFINITE);
		(void)ResetEvent(udevman->wakeup); /* manual reset: WinPR has no auto-reset events */
		if (!udevman->running)
			break;

		for (;;)
		{
			BOOL found = FALSE;
			BYTE bus = 0;
			BYTE dev = 0;

			idevman->loading_lock(idevman);
			idevman->rewind(idevman);
			while (idevman->has_next(idevman))
			{
				IUDEVICE* pdev = idevman->get_next(idevman);
				if (usbip_udev_is_gone(pdev))
				{
					bus = pdev->get_bus_number(pdev);
					dev = pdev->get_dev_number(pdev);
					found = TRUE;
					break;
				}
			}
			idevman->loading_unlock(idevman);

			if (!found)
				break;

			WLog_INFO(TAG, "USB/IP: retracting bus %" PRIu8 " device %" PRIu8, bus, dev);
			(void)del_device(idevman, DEVICE_ADD_FLAG_BUS | DEVICE_ADD_FLAG_DEV, bus, dev, 0, 0);

			/* still listed (no listener, or its channel was closed already): unregister it */
			if (udevman_get_udevice_by_addr(idevman, bus, dev) &&
			    !idevman->unregister_udevice(idevman, bus, dev))
			{
				WLog_WARN(TAG, "USB/IP: bus %" PRIu8 " device %" PRIu8 " not unregistered", bus,
				          dev);
				break;
			}
		}
	}

	return 0;
}

static void udevman_free(UDEVMAN* udevman)
{
	if (!udevman)
		return;

	/* the retraction thread first: no del_device while the plugin goes */
	udevman->running = FALSE;
	if (udevman->thread)
	{
		(void)SetEvent(udevman->wakeup);
		(void)WaitForSingleObject(udevman->thread, INFINITE);
		(void)CloseHandle(udevman->thread);
	}

	if (udevman->devman_loading)
		(void)udevman_unregister_all_udevices(&udevman->iface);

	if (udevman->wakeup)
		(void)CloseHandle(udevman->wakeup);
	if (udevman->devman_loading)
		(void)CloseHandle(udevman->devman_loading);
	if (udevman->sockets)
		usbip_udev_sockets_cleanup();
	free(udevman);
}

static void idevman_free(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	udevman_free(udevman);
}

/* <vid>:<pid>[#<vid>:<pid>...], hex */
static BOOL udevman_parse_ids(UDEVMAN* udevman, const char* list)
{
	const char* pos = list;
	while (*pos != '\0')
	{
		char* mid = nullptr;
		char* end = nullptr;
		errno = 0;
		const unsigned long vid = strtoul(pos, &mid, 16);
		if ((errno != 0) || (mid == pos) || (*mid != ':') || (vid > UINT16_MAX))
			return FALSE;
		const char* p = mid + 1;
		const unsigned long pid = strtoul(p, &end, 16);
		if ((errno != 0) || (end == p) || (pid > UINT16_MAX) || ((*end != '\0') && (*end != '#')))
			return FALSE;
		if (udevman->numIds >= USBIP_MAX_IDS)
			return FALSE;
		udevman->ids[udevman->numIds].vid = (UINT16)vid;
		udevman->ids[udevman->numIds].pid = (UINT16)pid;
		udevman->numIds++;
		pos = (*end == '#') ? end + 1 : end;
	}
	return udevman->numIds > 0;
}

/* <busid>[#<busid>...]: usbipd's names, e.g. 1-1 or 3-12 */
static BOOL udevman_parse_busids(UDEVMAN* udevman, const char* list)
{
	const char* pos = list;
	while (*pos != '\0')
	{
		size_t len = 0;
		while ((pos[len] != '\0') && (pos[len] != '#'))
		{
			const char c = pos[len];
			if (!(((c >= '0') && (c <= '9')) || ((c >= 'a') && (c <= 'z')) ||
			      ((c >= 'A') && (c <= 'Z')) || (c == '-') || (c == '.') || (c == ':') ||
			      (c == '_')))
				return FALSE;
			len++;
		}
		if ((len == 0) || (len >= USBIP_BUSID_SIZE) || (udevman->numBusids >= USBIP_MAX_IDS))
			return FALSE;
		memcpy(udevman->busids[udevman->numBusids], pos, len);
		udevman->busids[udevman->numBusids][len] = '\0';
		udevman->numBusids++;
		pos += len;
		if (*pos == '#')
			pos++;
	}
	return udevman->numBusids > 0;
}

static UINT urbdrc_udevman_parse_addin_args(UDEVMAN* udevman, const ADDIN_ARGV* args)
{
	for (int x = 0; x < args->argc; x++)
	{
		const char* arg = args->argv[x];
		if (strcmp(arg, "dbg") == 0)
		{
			if (!WLog_SetLogLevel(WLog_Get(TAG), WLOG_TRACE))
				return ERROR_INTERNAL_ERROR;
		}
		else if (_strnicmp(arg, "id:", 3) == 0)
		{
			if (!udevman_parse_ids(udevman, &arg[3]))
			{
				WLog_ERR(TAG, "Invalid device argument: \"%s\"", arg);
				return ERROR_INVALID_PARAMETER;
			}
		}
		else if (_strnicmp(arg, "busid:", 6) == 0)
		{
			if (!udevman_parse_busids(udevman, &arg[6]))
			{
				WLog_ERR(TAG, "Invalid busid argument: \"%s\"", arg);
				return ERROR_INVALID_PARAMETER;
			}
		}
		else if (_strnicmp(arg, "port:", 5) == 0)
		{
			char* end = nullptr;
			errno = 0;
			const unsigned long port = strtoul(&arg[5], &end, 10);
			if ((errno != 0) || (end == &arg[5]) || (*end != '\0') || (port == 0) ||
			    (port > UINT16_MAX))
			{
				WLog_ERR(TAG, "Invalid port argument: \"%s\"", arg);
				return ERROR_INVALID_PARAMETER;
			}
			udevman->port = (UINT16)port;
		}
		else if ((strcmp(arg, "auto") == 0) || (_strnicmp(arg, "addr", 4) == 0) ||
		         (_strnicmp(arg, "dev:", 4) == 0) || (_strnicmp(arg, "device:", 7) == 0) ||
		         (_strnicmp(arg, "filter:", 7) == 0))
		{
			WLog_WARN(TAG, "usbip: \"%s\" is not supported, name devices with id: or busid:", arg);
		}
		/* anything else (the channel's own sys:, dbg...) is not ours */
	}

	if ((udevman->numIds == 0) && (udevman->numBusids == 0))
		WLog_WARN(TAG, "usbip: no device named (id:<vid>:<pid> or busid:<busid>), nothing to "
		               "import");
	return CHANNEL_RC_OK;
}

static void udevman_load_interface(UDEVMAN* udevman)
{
	/* standard */
	udevman->iface.free = idevman_free;
	/* manage devices */
	udevman->iface.rewind = udevman_rewind;
	udevman->iface.get_next = udevman_get_next;
	udevman->iface.has_next = udevman_has_next;
	udevman->iface.register_udevice = udevman_register_udevice;
	udevman->iface.unregister_udevice = udevman_unregister_udevice;
	udevman->iface.get_udevice_by_UsbDevice = udevman_get_udevice_by_UsbDevice;
	udevman->iface.get_udevice_by_ChannelID = udevman_get_udevice_by_ChannelID;
	/* Extension */
	udevman->iface.isAutoAdd = udevman_is_auto_add;
	/* Basic state */
	udevman->iface.get_device_num = udevman_get_device_num;
	udevman->iface.set_device_num = udevman_set_device_num;
	udevman->iface.get_next_device_id = udevman_get_next_device_id;
	udevman->iface.set_next_device_id = udevman_set_next_device_id;

	/* control semaphore or mutex lock */
	udevman->iface.loading_lock = udevman_loading_lock;
	udevman->iface.loading_unlock = udevman_loading_unlock;
	udevman->iface.initialize = udevman_initialize;
	udevman->iface.listener_created_callback = udevman_listener_created_callback;
}

FREERDP_ENTRY_POINT(UINT VCAPITYPE usbip_freerdp_urbdrc_client_subsystem_entry(
    PFREERDP_URBDRC_SERVICE_ENTRY_POINTS pEntryPoints))
{
	UINT status = ERROR_INTERNAL_ERROR;
	const ADDIN_ARGV* args = pEntryPoints->args;
	UDEVMAN* udevman = (UDEVMAN*)calloc(1, sizeof(UDEVMAN));

	if (!udevman)
		return CHANNEL_RC_NO_MEMORY;

	udevman->next_device_id = BASE_USBDEVICE_NUM;
	udevman->iface.plugin = pEntryPoints->plugin;
	udevman->port = USBIP_DEFAULT_PORT;

	udevman->sockets = usbip_udev_sockets_init();
	if (!udevman->sockets)
	{
		WLog_ERR(TAG, "usbip: WSAStartup failed");
		goto fail;
	}

	/* not named: two clients in one process must not share it */
	udevman->devman_loading = CreateMutexA(nullptr, FALSE, nullptr);
	udevman->wakeup = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (!udevman->devman_loading || !udevman->wakeup)
		goto fail;

	/* load usb device service management */
	udevman_load_interface(udevman);
	status = urbdrc_udevman_parse_addin_args(udevman, args);
	if (status != CHANNEL_RC_OK)
		goto fail;
	status = ERROR_INTERNAL_ERROR;

	udevman->running = TRUE;
	udevman->thread = CreateThread(nullptr, 0, udevman_thread, udevman, 0, nullptr);
	if (!udevman->thread)
		goto fail;

	if (!pEntryPoints->pRegisterUDEVMAN(pEntryPoints->plugin, (IUDEVMAN*)udevman))
		goto fail;

	WLog_DBG(TAG, "UDEVMAN usbip registered (USB/IP server %s:%" PRIu16 ").", USBIP_UDEV_HOST,
	         udevman->port);
	return CHANNEL_RC_OK;

fail:
	udevman_free(udevman);
	return status;
}
