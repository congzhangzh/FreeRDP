/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RemoteFX USB Redirection
 *
 * Copyright 2012 Atrust corp.
 * Copyright 2012 Alfred Liu <alfred.liu@atruscorp.com>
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <winpr/crt.h>
#include <winpr/sysinfo.h>
#include <winpr/cmdline.h>
#include <winpr/collections.h>

#include <freerdp/addin.h>

#include "urbdrc_types.h"
#include "urbdrc_main.h"

#include "libusb_udevice.h"
#include "libusb_choice.h"

#include <libusb.h>

#if defined(__linux__)
#include <unistd.h>
#elif defined(_WIN32)
#include <windows.h>
#include <initguid.h>
#include <cfgmgr32.h>
#include <usbiodef.h>
#endif

#if !defined(LIBUSB_HOTPLUG_NO_FLAGS)
#define LIBUSB_HOTPLUG_NO_FLAGS 0
#endif

#define BASIC_STATE_FUNC_DEFINED(_arg, _type)                   \
	static _type udevman_get_##_arg(IUDEVMAN* idevman)          \
	{                                                           \
		UDEVMAN* udevman = (UDEVMAN*)idevman;                   \
		return udevman->_arg;                                   \
	}                                                           \
	static void udevman_set_##_arg(IUDEVMAN* idevman, _type _t) \
	{                                                           \
		UDEVMAN* udevman = (UDEVMAN*)idevman;                   \
		udevman->_arg = _t;                                     \
	}

#define BASIC_STATE_FUNC_REGISTER(_arg, _man)    \
	_man->iface.get_##_arg = udevman_get_##_arg; \
	(_man)->iface.set_##_arg = udevman_set_##_arg

typedef struct
{
	UINT16 vid;
	UINT16 pid;
} VID_PID_PAIR;

typedef enum
{
	TASK_ARRIVED, /* see hotplug_callback */
	TASK_LEFT,
	TASK_LOOK,
	TASK_WATCH, /* the client wants the list, see UrbdrcClientContext */
	TASK_SWITCH
} TASK_KIND;

/* work for work_thread */
typedef struct
{
	TASK_KIND kind;
	uint8_t bus;
	uint8_t addr;
	BOOL wanted; /* arrived: to be shared; switch: on */
	BOOL force;
	VID_PID_PAIR id;
} TASK;

/* "001:004": a device in the client's list */
#define DEVICE_ID_SIZE 8

/* one device as the client was told */
typedef struct
{
	char id[DEVICE_ID_SIZE];
	char key[160];
	char name[256];
	char port[64];
	uint8_t bus;
	uint8_t addr;
	VID_PID_PAIR numbers;
	BOOL listed;
	BOOL named; /* name and key were read */
	BOOL disk;
	BOOL media;
	BOOL shared;
	BOOL allowed;
	BOOL told; /* the log says once why it can't be used */
} LISTED;

/* after a device came: udev gives it to the user a moment later */
#define LOOKS_AFTER_CHANGE 6
#define LOOK_MS 500

typedef struct
{
	IUDEVMAN iface;

	IUDEVICE* idev; /* iterator device */
	IUDEVICE* head; /* head device in linked list */
	IUDEVICE* tail; /* tail device in linked list */

	LPCSTR devices_vid_pid;
	LPCSTR devices_addr;
	wArrayList* hotplug_vid_pids;
	wQueue* tasks; /* TASK, done by work_thread */
	BOOL hotplug_class_filter_set;
	BYTE hotplug_class_filter[256 / 8];
	UINT16 flags;
	UINT32 device_num;
	UINT32 next_device_id;
	UINT32 channel_id;

	HANDLE devman_loading;
	libusb_context* context;
	HANDLE thread;
	BOOL running;

	HANDLE worker;
	HANDLE stop;

	/* work_thread's own */
	BOOL watching;
	LISTED* list;
	size_t listed;
} UDEVMAN;
typedef UDEVMAN* PUDEVMAN;

static BOOL poll_libusb_events(UDEVMAN* udevman);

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
	IUDEVICE* pdev = nullptr;
	pdev = udevman->idev;
	udevman->idev = (IUDEVICE*)((UDEVICE*)udevman->idev)->next;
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

static size_t udevman_register_udevice(IUDEVMAN* idevman, BYTE bus_number, BYTE dev_number,
                                       UINT16 idVendor, UINT16 idProduct, UINT32 flag)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	IUDEVICE* pdev = nullptr;
	IUDEVICE** devArray = nullptr;
	URBDRC_PLUGIN* urbdrc = nullptr;
	size_t num = 0;
	size_t addnum = 0;

	if (!idevman || !idevman->plugin)
		return 0;

	urbdrc = (URBDRC_PLUGIN*)idevman->plugin;
	pdev = udevman_get_udevice_by_addr(idevman, bus_number, dev_number);

	if (pdev != nullptr)
		return 0;

	if (flag & UDEVMAN_FLAG_ADD_BY_ADDR)
	{
		UINT32 id = 0;
		IUDEVICE* tdev = udev_new_by_addr(urbdrc, udevman->context, bus_number, dev_number);

		if (tdev == nullptr)
			return 0;

		/* both under the lock: the server is told of the devices in the order of their numbers */
		idevman->loading_lock(idevman);
		id = idevman->get_next_device_id(idevman);
		tdev->set_UsbDevice(tdev, id);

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
	else if (flag & UDEVMAN_FLAG_ADD_BY_VID_PID)
	{
		addnum = 0;
		/* register all device that match pid vid */
		num = udev_new_by_id(urbdrc, udevman->context, idVendor, idProduct, &devArray);

		if (num == 0)
		{
			WLog_Print(urbdrc->log, WLOG_WARN,
			           "Could not find or redirect any usb devices by id %04x:%04x", idVendor,
			           idProduct);
		}

		for (size_t i = 0; i < num; i++)
		{
			UINT32 id = 0;
			IUDEVICE* tdev = devArray[i];

			if (udevman_get_udevice_by_addr(idevman, tdev->get_bus_number(tdev),
			                                tdev->get_dev_number(tdev)) != nullptr)
			{
				tdev->free(tdev);
				devArray[i] = nullptr;
				continue;
			}

			idevman->loading_lock(idevman);
			id = idevman->get_next_device_id(idevman);
			tdev->set_UsbDevice(tdev, id);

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
			addnum++;
		}

		free((void*)devArray);
		return addnum;
	}
	else
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "udevman_register_udevice: Invalid flag=%08" PRIx32,
		           flag);
		return 0;
	}

	return 1;
}

static BOOL udevman_unregister_udevice(IUDEVMAN* idevman, BYTE bus_number, BYTE dev_number)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	UDEVICE* pdev = nullptr;
	UDEVICE* dev = (UDEVICE*)udevman_get_udevice_by_addr(idevman, bus_number, dev_number);

	if (!dev || !idevman)
		return FALSE;

	idevman->loading_lock(idevman);
	idevman->rewind(idevman);

	while (idevman->has_next(idevman))
	{
		pdev = (UDEVICE*)idevman->get_next(idevman);

		if (pdev == dev) /* device exists */
		{
			/* set previous device to point to next device */
			if (dev->prev != nullptr)
			{
				/* unregistered device is not the head */
				pdev = dev->prev;
				pdev->next = dev->next;
			}
			else
			{
				/* unregistered device is the head, update head */
				udevman->head = (IUDEVICE*)dev->next;
			}

			/* set next device to point to previous device */

			if (dev->next != nullptr)
			{
				/* unregistered device is not the tail */
				pdev = (UDEVICE*)dev->next;
				pdev->prev = dev->prev;
			}
			else
			{
				/* unregistered device is the tail, update tail */
				udevman->tail = (IUDEVICE*)dev->prev;
			}

			udevman->device_num--;
			break;
		}
	}

	idevman->loading_unlock(idevman);

	if (dev)
	{
		dev->iface.free(&dev->iface);
		return TRUE; /* unregistration successful */
	}

	/* if we reach this point, the device wasn't found */
	return FALSE;
}

static BOOL udevman_unregister_all_udevices(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;

	if (!idevman)
		return FALSE;

	if (!udevman->head)
		return TRUE;

	idevman->loading_lock(idevman);
	idevman->rewind(idevman);

	while (idevman->has_next(idevman))
	{
		UDEVICE* dev = (UDEVICE*)idevman->get_next(idevman);

		if (!dev)
			continue;

		/* set previous device to point to next device */
		if (dev->prev != nullptr)
		{
			/* unregistered device is not the head */
			UDEVICE* pdev = dev->prev;
			pdev->next = dev->next;
		}
		else
		{
			/* unregistered device is the head, update head */
			udevman->head = (IUDEVICE*)dev->next;
		}

		/* set next device to point to previous device */

		if (dev->next != nullptr)
		{
			/* unregistered device is not the tail */
			UDEVICE* pdev = (UDEVICE*)dev->next;
			pdev->prev = dev->prev;
		}
		else
		{
			/* unregistered device is the tail, update tail */
			udevman->tail = (IUDEVICE*)dev->prev;
		}

		dev->iface.free(&dev->iface);
		udevman->device_num--;
	}

	idevman->loading_unlock(idevman);

	return TRUE;
}

static int udevman_is_auto_add(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	return (udevman->flags & UDEVMAN_FLAG_ADD_BY_AUTO) ? 1 : 0;
}

static IUDEVICE* udevman_get_udevice_by_UsbDevice(IUDEVMAN* idevman, UINT32 UsbDevice)
{
	UDEVICE* pdev = nullptr;
	URBDRC_PLUGIN* urbdrc = nullptr;

	if (!idevman || !idevman->plugin)
		return nullptr;

	/* Mask highest 2 bits, must be ignored */
	UsbDevice = UsbDevice & INTERFACE_ID_MASK;
	urbdrc = (URBDRC_PLUGIN*)idevman->plugin;
	idevman->loading_lock(idevman);
	idevman->rewind(idevman);

	while (idevman->has_next(idevman))
	{
		pdev = (UDEVICE*)idevman->get_next(idevman);

		if (pdev->UsbDevice == UsbDevice)
		{
			idevman->loading_unlock(idevman);
			return (IUDEVICE*)pdev;
		}
	}

	idevman->loading_unlock(idevman);
	WLog_Print(urbdrc->log, WLOG_WARN, "Failed to find a USB device mapped to deviceId=%08" PRIx32,
	           UsbDevice);
	return nullptr;
}

static IUDEVICE* udevman_get_udevice_by_ChannelID(IUDEVMAN* idevman, UINT32 channelID)
{
	UDEVICE* pdev = nullptr;
	URBDRC_PLUGIN* urbdrc = nullptr;

	if (!idevman || !idevman->plugin)
		return nullptr;

	/* Mask highest 2 bits, must be ignored */
	urbdrc = (URBDRC_PLUGIN*)idevman->plugin;
	idevman->loading_lock(idevman);
	idevman->rewind(idevman);

	while (idevman->has_next(idevman))
	{
		pdev = (UDEVICE*)idevman->get_next(idevman);

		if (pdev->channelID == channelID)
		{
			idevman->loading_unlock(idevman);
			return (IUDEVICE*)pdev;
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

BASIC_STATE_FUNC_DEFINED(device_num, UINT32)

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

static void udevman_free(UDEVMAN* udevman)
{
	if (!udevman)
		return;

	/* first who adds and removes devices */
	if (udevman->worker)
	{
		(void)SetEvent(udevman->stop);
		/* never cut short: it may be a user's file that is written out */
		if (WaitForSingleObject(udevman->worker, 1000) == WAIT_TIMEOUT)
		{
			WLog_INFO(TAG, "USB: this computer still writes to a disk, the end waits for it");
			(void)WaitForSingleObject(udevman->worker, INFINITE);
		}
		(void)CloseHandle(udevman->worker);
	}
	if (udevman->stop)
		(void)CloseHandle(udevman->stop);

	/* unregister all devices before tearing down the libusb handling.
	 */
	udevman_unregister_all_udevices(&udevman->iface);

	udevman->running = FALSE;
	if (udevman->thread)
	{
		libusb_interrupt_event_handler(udevman->context);
		(void)WaitForSingleObject(udevman->thread, INFINITE);
		(void)CloseHandle(udevman->thread);
	}

	if (udevman->devman_loading)
		(void)CloseHandle(udevman->devman_loading);

	if (udevman->context)
		libusb_exit(udevman->context);

	ArrayList_Free(udevman->hotplug_vid_pids);
	Queue_Free(udevman->tasks);
	free(udevman->list);
	free(udevman);
}

static void idevman_free(IUDEVMAN* idevman)
{
	UDEVMAN* udevman = (UDEVMAN*)idevman;
	udevman_free(udevman);
}

static BOOL filter_by_class(const UDEVMAN* udevman, uint8_t bDeviceClass, uint8_t bDeviceSubClass)
{
	WINPR_ASSERT(udevman);

	/* user supplied list of classes (/usb:auto,filter:...) replaces the default */
	if (udevman->hotplug_class_filter_set)
		return (udevman->hotplug_class_filter[bDeviceClass / 8] & (1u << (bDeviceClass % 8))) != 0;

	switch (bDeviceClass)
	{
		case LIBUSB_CLASS_AUDIO:
		case LIBUSB_CLASS_HID:
		case LIBUSB_CLASS_MASS_STORAGE:
		case LIBUSB_CLASS_HUB:
		case LIBUSB_CLASS_SMART_CARD:
			return TRUE;
		default:
			break;
	}

	switch (bDeviceSubClass)
	{
		default:
			break;
	}

	return FALSE;
}

static BOOL append(char* dst, size_t length, const char* src)
{
	return winpr_str_append(src, dst, length, nullptr);
}

static BOOL device_is_filtered(const UDEVMAN* udevman, struct libusb_device* dev,
                               const struct libusb_device_descriptor* desc,
                               libusb_hotplug_event event)
{
	char buffer[8192] = WINPR_C_ARRAY_INIT;
	char* what = nullptr;
	BOOL filtered = FALSE;
	append(buffer, sizeof(buffer), usb_interface_class_to_string(desc->bDeviceClass));
	if (filter_by_class(udevman, desc->bDeviceClass, desc->bDeviceSubClass))
		filtered = TRUE;

	switch (desc->bDeviceClass)
	{
		case LIBUSB_CLASS_PER_INTERFACE:
		{
			struct libusb_config_descriptor* config = nullptr;
			int rc = libusb_get_active_config_descriptor(dev, &config);
			if (rc == LIBUSB_SUCCESS)
			{
				for (uint8_t x = 0; x < config->bNumInterfaces; x++)
				{
					const struct libusb_interface* ifc = &config->interface[x];
					for (int y = 0; y < ifc->num_altsetting; y++)
					{
						const struct libusb_interface_descriptor* const alt = &ifc->altsetting[y];
						if (filter_by_class(udevman, alt->bInterfaceClass, alt->bInterfaceSubClass))
							filtered = TRUE;

						append(buffer, sizeof(buffer), "|");
						append(buffer, sizeof(buffer),
						       usb_interface_class_to_string(alt->bInterfaceClass));
					}
				}
			}
			libusb_free_config_descriptor(config);
		}
		break;
		default:
			break;
	}

	if (filtered)
		what = "Filtered";
	else
	{
		switch (event)
		{
			case LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT:
				what = "Hotplug remove";
				break;
			case LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED:
				what = "Hotplug add";
				break;
			default:
				what = "Hotplug unknown";
				break;
		}
	}

	WLog_DBG(TAG, "%s device VID=0x%04X,PID=0x%04X class %s", what, desc->idVendor, desc->idProduct,
	         buffer);
	return filtered;
}

static BOOL udevman_vid_pid_pair_equals(const void* objA, const void* objB)
{
	const VID_PID_PAIR* a = objA;
	const VID_PID_PAIR* b = objB;

	return (a->vid == b->vid) && (a->pid == b->pid);
}

static BOOL add_task(UDEVMAN* udevman, TASK task)
{
	WINPR_ASSERT(udevman);
	TASK* item = calloc(1, sizeof(TASK));
	if (!item)
		return FALSE;
	*item = task;
	if (Queue_Enqueue(udevman->tasks, item))
		return TRUE;
	free(item);
	return FALSE;
}

/* Runs inside libusb's event handling, where nobody else can handle events. So it only notes what
 * happened: adding or removing a device takes loading_lock, and who holds that may wait for
 * libusb's events (udev_free). work_thread does the work. */
static int LIBUSB_CALL hotplug_callback(struct libusb_context* ctx, struct libusb_device* dev,
                                        libusb_hotplug_event event, void* user_data)
{
	struct libusb_device_descriptor desc;
	UDEVMAN* udevman = (UDEVMAN*)user_data;
	int rc = libusb_get_device_descriptor(dev, &desc);

	WINPR_UNUSED(ctx);

	if (rc != LIBUSB_SUCCESS)
		return rc;

	TASK task = WINPR_C_ARRAY_INIT;
	task.kind = (event == LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT) ? TASK_LEFT : TASK_ARRIVED;
	task.bus = libusb_get_bus_number(dev);
	task.addr = libusb_get_device_address(dev);
	task.id.vid = desc.idVendor;
	task.id.pid = desc.idProduct;
	if (event == LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED)
		task.wanted = ArrayList_Contains(udevman->hotplug_vid_pids, &task.id) ||
		              (udevman->iface.isAutoAdd(&udevman->iface) &&
		               !device_is_filtered(udevman, dev, &desc, event));

	(void)add_task(udevman, task);
	return 0;
}

/* ---- the client's list ---- */

static BOOL is_shared(UDEVMAN* udevman, uint8_t bus, uint8_t addr)
{
	return udevman_get_udevice_by_addr(&udevman->iface, bus, addr) != nullptr;
}

static const LISTED* find_listed(const UDEVMAN* udevman, uint8_t bus, uint8_t addr, VID_PID_PAIR id)
{
	for (size_t i = 0; i < udevman->listed; i++)
	{
		const LISTED* old = &udevman->list[i];
		if ((old->bus == bus) && (old->addr == addr) &&
		    udevman_vid_pid_pair_equals(&old->numbers, &id))
			return old;
	}
	return nullptr;
}

static void read_texts(libusb_device_handle* handle, const struct libusb_device_descriptor* desc,
                       char* maker, char* product, char* serial, int size)
{
	const struct
	{
		uint8_t index;
		char* text;
	} texts[] = { { desc->iManufacturer, maker },
		          { desc->iProduct, product },
		          { desc->iSerialNumber, serial } };
	for (size_t i = 0; i < ARRAYSIZE(texts); i++)
	{
		if ((texts[i].index != 0) && !texts[i].text[0] &&
		    (libusb_get_string_descriptor_ascii(handle, texts[i].index,
		                                        (unsigned char*)texts[i].text, size) < 0))
			texts[i].text[0] = '\0';
	}
}

/* The texts of a shared device: it is open already, a second time is refused on Windows */
static void ask_shared(UDEVMAN* udevman, const LISTED* entry,
                       const struct libusb_device_descriptor* desc, char* maker, char* product,
                       char* serial, int size)
{
	udevman->iface.loading_lock(&udevman->iface);
	const UDEVICE* dev =
	    (UDEVICE*)udevman_get_udevice_by_addr(&udevman->iface, entry->bus, entry->addr);
	if (dev && dev->libusb_handle)
		read_texts(dev->libusb_handle, desc, maker, product, serial, size);
	udevman->iface.loading_unlock(&udevman->iface);
}

/* Opens the device for a moment, where the system does not give its texts and rights otherwise.
 * @return FALSE when a driver of this computer uses it (the Mac) */
static BOOL ask_device(struct libusb_device* dev, const struct libusb_device_descriptor* desc,
                       const struct libusb_config_descriptor* config, LISTED* entry, char* maker,
                       char* product, char* serial, int size)
{
	libusb_device_handle* handle = nullptr;
	const int rc = libusb_open(dev, &handle);
	entry->allowed = rc == LIBUSB_SUCCESS;
	if (rc != LIBUSB_SUCCESS)
		return TRUE;

	BOOL ours = TRUE;
#if defined(__APPLE__)
	for (uint8_t i = 0; config && (i < config->bNumInterfaces); i++)
	{
		const struct libusb_interface* interface = &config->interface[i];
		if ((interface->num_altsetting > 0) &&
		    (libusb_kernel_driver_active(handle, interface->altsetting[0].bInterfaceNumber) == 1))
			ours = FALSE;
	}
#else
	WINPR_UNUSED(config);
#endif
	if (ours)
		read_texts(handle, desc, maker, product, serial, size);
	libusb_close(handle);
	return ours;
}

/* The node of the device as this user may use it; -1: there is none, ask the device itself */
static int may_open(uint8_t bus, uint8_t addr)
{
#if defined(__linux__)
	char path[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path), "/dev/bus/usb/%03u/%03u", bus, addr);
	if (access(path, F_OK) == 0)
		return (access(path, R_OK | W_OK) == 0) ? 1 : 0;
#else
	WINPR_UNUSED(bus);
	WINPR_UNUSED(addr);
#endif
	return -1;
}

static BOOL look_at_device(UDEVMAN* udevman, struct libusb_device* dev, LISTED* entry)
{
	struct libusb_device_descriptor desc = WINPR_C_ARRAY_INIT;
	if (libusb_get_device_descriptor(dev, &desc) != LIBUSB_SUCCESS)
		return FALSE;

	entry->bus = libusb_get_bus_number(dev);
	entry->addr = libusb_get_device_address(dev);
	entry->numbers.vid = desc.idVendor;
	entry->numbers.pid = desc.idProduct;
	(void)_snprintf(entry->id, sizeof(entry->id), "%03u:%03u", entry->bus, entry->addr);
	entry->shared = is_shared(udevman, entry->bus, entry->addr);

	uint8_t ports[8] = WINPR_C_ARRAY_INIT;
	const int count = libusb_get_port_numbers(dev, ports, sizeof(ports));
	if (!usb_choice_port_name(entry->port, sizeof(entry->port), entry->bus, ports, count))
		return FALSE; /* a root hub */

	const LISTED* old = find_listed(udevman, entry->bus, entry->addr, entry->numbers);
	if (old && old->shared && entry->shared)
	{
		*entry = *old;
		return TRUE;
	}

	struct libusb_config_descriptor* config = nullptr;
	if (libusb_get_active_config_descriptor(dev, &config) != LIBUSB_SUCCESS)
		config = nullptr;
	const USB_KIND kind = usb_choice_kind(&desc, config);
	entry->disk = kind.disk;
	entry->media = kind.media;
	/* one the user named themselves is shown all the same */
	entry->listed =
	    entry->shared || (!kind.never && !usb_choice_used_by_system("", entry->port, kind.disk));

	if (entry->listed)
	{
		const int node = may_open(entry->bus, entry->addr);
		entry->told = old && old->told;
		if (old && old->named)
		{
			memcpy(entry->name, old->name, sizeof(entry->name));
			memcpy(entry->key, old->key, sizeof(entry->key));
			entry->named = TRUE;
			entry->allowed = (node < 0) ? old->allowed : (node == 1);
		}
		if (!entry->named || ((node < 0) && !entry->allowed && !entry->shared))
		{
			char maker[128] = WINPR_C_ARRAY_INIT;
			char product[128] = WINPR_C_ARRAY_INIT;
			char serial[128] = WINPR_C_ARRAY_INIT;
			const BOOL texts =
			    usb_choice_text("", entry->port, "product", product, sizeof(product));
			(void)usb_choice_text("", entry->port, "manufacturer", maker, sizeof(maker));
			(void)usb_choice_text("", entry->port, "serial", serial, sizeof(serial));
			entry->allowed = node == 1;
			if (entry->shared)
			{
				if (!texts)
					ask_shared(udevman, entry, &desc, maker, product, serial, sizeof(maker));
			}
			else if ((node < 0) || ((node == 1) && !texts))
				entry->listed =
				    ask_device(dev, &desc, config, entry, maker, product, serial, sizeof(maker));
			usb_choice_name(entry->name, sizeof(entry->name), maker, product, desc.idVendor,
			                desc.idProduct);
			/* without a number of its own it is known by the socket it is in */
			if (serial[0])
				(void)_snprintf(entry->key, sizeof(entry->key), "%04x:%04x %s", desc.idVendor,
				                desc.idProduct, serial);
			else
				(void)_snprintf(entry->key, sizeof(entry->key), "%04x:%04x @%s", desc.idVendor,
				                desc.idProduct, entry->port);
			entry->named = entry->allowed || entry->shared || (node >= 0);
		}
		if (entry->shared)
			entry->allowed = TRUE;
	}
	if (config)
		libusb_free_config_descriptor(config);

	if (entry->listed && !entry->allowed && !entry->told)
	{
		const URBDRC_PLUGIN* urbdrc = (URBDRC_PLUGIN*)udevman->iface.plugin;
		WLog_Print(urbdrc->log, WLOG_INFO,
#if defined(_WIN32)
		           "USB device \"%s\" (%04x:%04x) can't be opened: it needs the UsbDk or WinUSB "
		           "driver",
#else
		           "USB device \"%s\" (%04x:%04x): no permission to open it. A udev rule for it, "
		           "or "
		           "the group of its file in /dev/bus/usb, gives it",
#endif
		           entry->name, desc.idVendor, desc.idProduct);
		entry->told = TRUE;
	}
	return TRUE;
}

/* Reads what is there now. @return TRUE when it differs from what the client knows */
static BOOL look_at_devices(UDEVMAN* udevman)
{
	libusb_device** devices = nullptr;
	const ssize_t total = libusb_get_device_list(udevman->context, &devices);
	if (total < 0)
		return FALSE;

	LISTED* list = calloc((size_t)total + 1, sizeof(LISTED));
	size_t count = 0;
	for (ssize_t i = 0; list && (i < total); i++)
	{
		if (look_at_device(udevman, devices[i], &list[count]))
			count++;
		else
			memset(&list[count], 0, sizeof(LISTED));
	}
	libusb_free_device_list(devices, 1);
	if (!list)
		return FALSE;

	/* makers who give all their sticks one number: the socket tells them apart */
	for (size_t i = 0; i < count; i++)
	{
		for (size_t j = i + 1; list[i].listed && (j < count); j++)
		{
			if (list[j].listed && (strcmp(list[i].key, list[j].key) == 0))
				(void)winpr_str_append(list[j].port, list[j].key, sizeof(list[j].key), " @");
		}
	}

	BOOL same = count == udevman->listed;
	for (size_t i = 0; same && (i < count); i++)
	{
		const LISTED* a = &list[i];
		const LISTED* b = find_listed(udevman, a->bus, a->addr, a->numbers);
		same =
		    b && (a->listed == b->listed) && (a->shared == b->shared) && (a->allowed == b->allowed);
	}
	free(udevman->list);
	udevman->list = list;
	udevman->listed = count;
	return !same;
}

static void tell_devices(const UDEVMAN* udevman)
{
	URBDRC_PLUGIN* urbdrc = (URBDRC_PLUGIN*)udevman->iface.plugin;
	UrbdrcDevice* devices = calloc(udevman->listed + 1, sizeof(UrbdrcDevice));
	size_t count = 0;
	if (!devices)
		return;
	for (size_t i = 0; i < udevman->listed; i++)
	{
		const LISTED* entry = &udevman->list[i];
		if (!entry->listed)
			continue;
		UrbdrcDevice* device = &devices[count++];
		device->id = entry->id;
		device->key = entry->key;
		device->name = entry->name;
		device->shared = entry->shared;
		device->allowed = entry->allowed;
		device->media = entry->media;
		device->disk = entry->disk;
	}
	IFCALL(urbdrc->context.Devices, &urbdrc->context, devices, count);
	free(devices);
}

static BOOL is_written(UDEVMAN* udevman, uint8_t bus, uint8_t addr)
{
	udevman->iface.loading_lock(&udevman->iface);
	const UDEVICE* dev = (UDEVICE*)udevman_get_udevice_by_addr(&udevman->iface, bus, addr);
	const BOOL rc = dev && udev_is_written(dev);
	udevman->iface.loading_unlock(&udevman->iface);
	return rc;
}

static UINT switch_listed(UDEVMAN* udevman, const TASK* task)
{
	(void)look_at_devices(udevman);
	const LISTED* entry = nullptr;
	for (size_t i = 0; i < udevman->listed; i++)
	{
		if (udevman->list[i].listed && (udevman->list[i].bus == task->bus) &&
		    (udevman->list[i].addr == task->addr))
			entry = &udevman->list[i];
	}
	if (!entry)
		return task->wanted ? ERROR_NOT_FOUND : CHANNEL_RC_OK;
	if (!task->wanted)
	{
		/* also not again when it is plugged in the next time */
		(void)ArrayList_Remove(udevman->hotplug_vid_pids, &entry->numbers);
	}
	if (entry->shared == task->wanted)
		return CHANNEL_RC_OK;
	if (!entry->allowed)
		return ERROR_ACCESS_DENIED;

	const UINT32 flags = DEVICE_ADD_FLAG_BUS | DEVICE_ADD_FLAG_DEV | DEVICE_ADD_FLAG_REGISTER;
	if (!task->wanted)
	{
		if (entry->disk && !task->force && is_written(udevman, task->bus, task->addr))
			return ERROR_BUSY;
		(void)del_device(&udevman->iface, flags, task->bus, task->addr, 0, 0);
		return CHANNEL_RC_OK;
	}
	if (entry->disk && !usb_choice_settle_disk("", entry->port) && !task->force)
		return ERROR_BUSY;
	(void)add_device(&udevman->iface, flags, task->bus, task->addr, 0, 0);
	return is_shared(udevman, task->bus, task->addr) ? CHANNEL_RC_OK : ERROR_OPEN_FAILED;
}

/* ---- where libusb does not tell what is plugged in (Windows) ---- */

static UINT64 usb_devices_now(void)
{
#if defined(_WIN32)
	UINT64 all = 0;
	for (int tries = 0; tries < 3; tries++)
	{
		ULONG size = 0;
		GUID guid = GUID_DEVINTERFACE_USB_DEVICE;
		if (CM_Get_Device_Interface_List_SizeW(&size, &guid, nullptr,
		                                       CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
			break;
		WCHAR* list = calloc((size_t)size + 1, sizeof(WCHAR));
		if (!list)
			break;
		const CONFIGRET rc = CM_Get_Device_Interface_ListW(&guid, nullptr, list, size,
		                                                   CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
		for (ULONG i = 0; (rc == CR_SUCCESS) && (i < size); i++)
			all = (all ^ list[i]) * 1099511628211ULL;
		free(list);
		if (rc != CR_BUFFER_SMALL) /* one more came in between */
			break;
	}
	return all;
#else
	/* nothing to go by: a look every 2 s */
	return GetTickCount64() / 2000;
#endif
}

/* The shared devices that are gone leave the server. */
static void drop_missing(UDEVMAN* udevman)
{
	libusb_device** devices = nullptr;
	const ssize_t total = libusb_get_device_list(udevman->context, &devices);
	if (total < 0)
		return;
	for (BOOL again = TRUE; again;)
	{
		again = FALSE;
		BYTE bus = 0;
		BYTE addr = 0;
		IUDEVMAN* idevman = &udevman->iface;
		idevman->loading_lock(idevman);
		idevman->rewind(idevman);
		while (!again && idevman->has_next(idevman))
		{
			IUDEVICE* dev = idevman->get_next(idevman);
			bus = dev->get_bus_number(dev);
			addr = dev->get_dev_number(dev);
			again = TRUE;
			for (ssize_t i = 0; again && (i < total); i++)
			{
				/* another device in the same socket can have the same address */
				struct libusb_device_descriptor desc = WINPR_C_ARRAY_INIT;
				again = (libusb_get_bus_number(devices[i]) != bus) ||
				        (libusb_get_device_address(devices[i]) != addr) ||
				        (libusb_get_device_descriptor(devices[i], &desc) != LIBUSB_SUCCESS) ||
				        (desc.idVendor != dev->query_device_descriptor(dev, ID_VENDOR)) ||
				        (desc.idProduct != dev->query_device_descriptor(dev, ID_PRODUCT));
			}
		}
		idevman->loading_unlock(idevman);
		if (again)
			(void)del_device(idevman, DEVICE_ADD_FLAG_BUS | DEVICE_ADD_FLAG_DEV, bus, addr, 0, 0);
	}
	libusb_free_device_list(devices, 1);
}

/* ---- */

static BOOL do_task(UDEVMAN* udevman, const TASK* task)
{
	URBDRC_PLUGIN* urbdrc = (URBDRC_PLUGIN*)udevman->iface.plugin;
	switch (task->kind)
	{
		case TASK_LEFT:
			(void)del_device(&udevman->iface, DEVICE_ADD_FLAG_ALL, task->bus, task->addr,
			                 task->id.vid, task->id.pid);
			return TRUE;
		case TASK_ARRIVED:
			if (task->wanted)
				(void)add_device(&udevman->iface, DEVICE_ADD_FLAG_ALL, task->bus, task->addr,
				                 task->id.vid, task->id.pid);
			return TRUE;
		case TASK_LOOK:
			return TRUE;
		case TASK_WATCH:
			udevman->watching = TRUE;
			(void)look_at_devices(udevman);
			tell_devices(udevman);
			return FALSE;
		case TASK_SWITCH:
		{
			char id[DEVICE_ID_SIZE] = WINPR_C_ARRAY_INIT;
			(void)_snprintf(id, sizeof(id), "%03u:%03u", task->bus, task->addr);
			const UINT rc = switch_listed(udevman, task);
			if (look_at_devices(udevman) || (rc == CHANNEL_RC_OK))
				tell_devices(udevman);
			IFCALL(urbdrc->context.Switched, &urbdrc->context, id, task->wanted, rc);
			return FALSE;
		}
		default:
			return FALSE;
	}
}

/* Adds and removes devices, away from libusb's events: opening one, resetting it or writing out
 * its file systems can take seconds, and the other devices' transfers go on meanwhile. */
static DWORD WINAPI work_thread(LPVOID lpThreadParameter)
{
	UDEVMAN* udevman = (UDEVMAN*)lpThreadParameter;
	WINPR_ASSERT(udevman);
	const BOOL hasHotplug = libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG) != 0;
	const HANDLE handles[] = { udevman->stop, Queue_Event(udevman->tasks) };
	UINT64 seen = hasHotplug ? 0 : usb_devices_now();
	unsigned looks = 0;
	BOOL again = FALSE;

	while (WaitForMultipleObjects(ARRAYSIZE(handles), handles, FALSE,
	                              (hasHotplug && (looks == 0)) ? INFINITE : LOOK_MS) !=
	       WAIT_OBJECT_0)
	{
		BOOL changed = FALSE;
		TASK* task = nullptr;
		while ((WaitForSingleObject(udevman->stop, 0) != WAIT_OBJECT_0) &&
		       ((task = Queue_Dequeue(udevman->tasks)) != nullptr))
		{
			changed = do_task(udevman, task) || changed;
			free(task);
		}
		if (!hasHotplug)
		{
			const UINT64 now = usb_devices_now();
			if (now != seen)
			{
				seen = now;
				changed = TRUE;
			}
		}
		if (changed)
			looks = LOOKS_AFTER_CHANGE;
		else if (looks == 0)
			continue;
		else
			looks--;
		if (!hasHotplug)
			drop_missing(udevman);
		if (!udevman->watching)
			continue;
		/* told once more at the look after it: a device the server gave back is told apart from
		 * one whose connection ends, which is gone before that */
		const BOOL differs = look_at_devices(udevman);
		if (differs || again)
			tell_devices(udevman);
		again = differs || changed;
	}

	ExitThread(0);
	return 0;
}

static UINT udevman_watch(IUDEVMAN* idevman)
{
#if !defined(__linux__)
	/* Not yet: the list opens each device for its name, which takes it from this computer for a
	 * moment, and does not know for sure which ones the system itself uses */
	WINPR_UNUSED(idevman);
	return ERROR_NOT_SUPPORTED;
#else
	TASK task = WINPR_C_ARRAY_INIT;
	task.kind = TASK_WATCH;
	return add_task((UDEVMAN*)idevman, task) ? CHANNEL_RC_OK : CHANNEL_RC_NO_MEMORY;
#endif
}

static void udevman_device_closed(IUDEVMAN* idevman)
{
	TASK task = WINPR_C_ARRAY_INIT;
	task.kind = TASK_LOOK;
	(void)add_task((UDEVMAN*)idevman, task);
}

static UINT udevman_switch_device(IUDEVMAN* idevman, const char* id, BOOL on, BOOL force)
{
	unsigned bus = 0;
	unsigned addr = 0;
	TASK task = WINPR_C_ARRAY_INIT;
	if ((sscanf(id, "%3u:%3u", &bus, &addr) != 2) || (bus > UINT8_MAX) || (addr > UINT8_MAX))
		return ERROR_INVALID_PARAMETER;
	task.kind = TASK_SWITCH;
	task.bus = (uint8_t)bus;
	task.addr = (uint8_t)addr;
	task.wanted = on;
	task.force = force;
	return add_task((UDEVMAN*)idevman, task) ? CHANNEL_RC_OK : CHANNEL_RC_NO_MEMORY;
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

static BOOL udevman_parse_device_id_addr(const char** str, UINT16* id1, UINT16* id2, UINT16 max,
                                         char split_sign, char delimiter)
{
	char* mid = nullptr;
	char* end = nullptr;
	unsigned long rc = 0;

	rc = strtoul(*str, &mid, 16);

	if ((mid == *str) || (*mid != split_sign) || (rc > max))
		return FALSE;

	*id1 = (UINT16)rc;
	rc = strtoul(++mid, &end, 16);

	if ((end == mid) || (rc > max))
		return FALSE;

	*id2 = (UINT16)rc;

	*str += end - *str;
	if (*end == '\0')
		return TRUE;
	if (*end == delimiter)
	{
		(*str)++;
		return TRUE;
	}

	return FALSE;
}

static UINT urbdrc_udevman_register_devices(UDEVMAN* udevman, const char* devices, BOOL add_by_addr)
{
	const char* pos = devices;

	while (*pos != '\0')
	{
		UINT16 id1 = 0;
		UINT16 id2 = 0;
		if (!udevman_parse_device_id_addr(&pos, &id1, &id2, (add_by_addr) ? UINT8_MAX : UINT16_MAX,
		                                  ':', '#'))
		{
			WLog_ERR(TAG, "Invalid device argument: \"%s\"", devices);
			return CHANNEL_RC_INITIALIZATION_ERROR;
		}

		if (add_by_addr)
		{
			if (!add_device(&udevman->iface, DEVICE_ADD_FLAG_BUS | DEVICE_ADD_FLAG_DEV, (UINT8)id1,
			                (UINT8)id2, 0, 0))
				return CHANNEL_RC_INITIALIZATION_ERROR;
		}
		else
		{
			VID_PID_PAIR* idpair = calloc(1, sizeof(VID_PID_PAIR));
			if (!idpair)
				return CHANNEL_RC_NO_MEMORY;
			idpair->vid = id1;
			idpair->pid = id2;
			if (!ArrayList_Append(udevman->hotplug_vid_pids, idpair))
			{
				free(idpair);
				return CHANNEL_RC_NO_MEMORY;
			}

			// NOLINTNEXTLINE(clang-analyzer-unix.Malloc): ArrayList_Append owns idpair
			(void)add_device(&udevman->iface, DEVICE_ADD_FLAG_VENDOR | DEVICE_ADD_FLAG_PRODUCT, 0,
			                 0, id1, id2);
		}
	}

	// NOLINTNEXTLINE(clang-analyzer-unix.Malloc): ArrayList_Append owns idpair
	return CHANNEL_RC_OK;
}

static BOOL urbdrc_udevman_parse_class_filter(UDEVMAN* udevman, const char* list)
{
	WINPR_ASSERT(udevman);
	WINPR_ASSERT(list);

	memset(udevman->hotplug_class_filter, 0, sizeof(udevman->hotplug_class_filter));
	udevman->hotplug_class_filter_set = TRUE;

	/* filter:none = every device class plugged in later is redirected */
	if (_stricmp(list, "none") == 0)
		return TRUE;

	const char* pos = list;
	while (*pos != '\0')
	{
		char* end = nullptr;
		errno = 0;
		const unsigned long cls = strtoul(pos, &end, 16);
		if ((errno != 0) || (end == pos) || (cls > UINT8_MAX) || ((*end != '\0') && (*end != '#')))
		{
			WLog_ERR(TAG, "Invalid USB class filter: \"%s\"", list);
			return FALSE;
		}
		udevman->hotplug_class_filter[cls / 8] |= (BYTE)(1u << (cls % 8));
		pos = (*end == '#') ? end + 1 : end;
	}

	return TRUE;
}

static UINT urbdrc_udevman_parse_addin_args(UDEVMAN* udevman, const ADDIN_ARGV* args)
{
	LPCSTR devices = nullptr;

	for (int x = 0; x < args->argc; x++)
	{
		const char* arg = args->argv[x];
		if (strcmp(arg, "dbg") == 0)
		{
			if (!WLog_SetLogLevel(WLog_Get(TAG), WLOG_TRACE))
				return ERROR_INTERNAL_ERROR;
		}
		else if (_strnicmp(arg, "device:", 7) == 0)
		{
			/* Redirect all local devices */
			const char* val = &arg[7];
			const size_t len = strlen(val);
			if (strcmp(val, "*") == 0)
			{
				udevman->flags |= UDEVMAN_FLAG_ADD_BY_AUTO;
			}
			else if (_strnicmp(arg, "USBInstanceID:", 14) == 0)
			{
				// TODO: Usb instance ID
			}
			else if ((val[0] == '{') && (val[len - 1] == '}'))
			{
				// TODO: Usb device class
			}
		}
		else if (_strnicmp(arg, "dev:", 4) == 0)
		{
			devices = &arg[4];
		}
		else if (_strnicmp(arg, "id", 2) == 0)
		{
			const char* p = strchr(arg, ':');
			if (p)
				udevman->devices_vid_pid = p + 1;
			else
				udevman->flags = UDEVMAN_FLAG_ADD_BY_VID_PID;
		}
		else if (_strnicmp(arg, "addr", 4) == 0)
		{
			const char* p = strchr(arg, ':');
			if (p)
				udevman->devices_addr = p + 1;
			else
				udevman->flags = UDEVMAN_FLAG_ADD_BY_ADDR;
		}
		else if (strcmp(arg, "auto") == 0)
		{
			udevman->flags |= UDEVMAN_FLAG_ADD_BY_AUTO;
		}
		else if (_strnicmp(arg, "filter:", 7) == 0)
		{
			/* USB base classes (hex, '#' separated) that auto hotplug keeps local */
			if (!urbdrc_udevman_parse_class_filter(udevman, &arg[7]))
				return ERROR_INVALID_PARAMETER;
		}
		else
		{
			const size_t len = strlen(arg);
			if ((arg[0] == '{') && (arg[len - 1] == '}'))
			{
				// TODO: Check for  {Device Setup Class GUID}:
			}
		}
	}
	if (devices)
	{
		if (udevman->flags & UDEVMAN_FLAG_ADD_BY_VID_PID)
			udevman->devices_vid_pid = devices;
		else if (udevman->flags & UDEVMAN_FLAG_ADD_BY_ADDR)
			udevman->devices_addr = devices;
	}

	return CHANNEL_RC_OK;
}

static UINT udevman_listener_created_callback(IUDEVMAN* iudevman)
{
	UDEVMAN* udevman = (UDEVMAN*)iudevman;
	WINPR_ASSERT(udevman);

	if (udevman->devices_vid_pid)
		return urbdrc_udevman_register_devices(udevman, udevman->devices_vid_pid, FALSE);

	if (udevman->devices_addr)
		return urbdrc_udevman_register_devices(udevman, udevman->devices_addr, TRUE);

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
	BASIC_STATE_FUNC_REGISTER(device_num, udevman);
	BASIC_STATE_FUNC_REGISTER(next_device_id, udevman);

	/* control semaphore or mutex lock */
	udevman->iface.loading_lock = udevman_loading_lock;
	udevman->iface.loading_unlock = udevman_loading_unlock;
	udevman->iface.initialize = udevman_initialize;
	udevman->iface.listener_created_callback = udevman_listener_created_callback;
	udevman->iface.watch = udevman_watch;
	udevman->iface.switch_device = udevman_switch_device;
	udevman->iface.device_closed = udevman_device_closed;
}

static BOOL poll_libusb_events(UDEVMAN* udevman)
{
	int rc = LIBUSB_SUCCESS;
	/* events and libusb_interrupt_event_handler end the wait at once */
	struct timeval tv = { 0, 100000 };
	if (libusb_try_lock_events(udevman->context) == 0)
	{
		if (libusb_event_handling_ok(udevman->context))
		{
			rc = libusb_handle_events_locked(udevman->context, &tv);
			if (rc != LIBUSB_SUCCESS)
				WLog_WARN(TAG, "libusb_handle_events_locked %d", rc);
		}
		libusb_unlock_events(udevman->context);
	}
	else
	{
		libusb_lock_event_waiters(udevman->context);
		if (libusb_event_handler_active(udevman->context))
		{
			rc = libusb_wait_for_event(udevman->context, &tv);
			if (rc < LIBUSB_SUCCESS)
				WLog_WARN(TAG, "libusb_wait_for_event %d", rc);
		}
		libusb_unlock_event_waiters(udevman->context);
	}

	return rc > 0;
}

static DWORD WINAPI poll_thread(LPVOID lpThreadParameter)
{
	libusb_hotplug_callback_handle handle = 0;
	UDEVMAN* udevman = (UDEVMAN*)lpThreadParameter;
	BOOL hasHotplug = libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG);

	if (hasHotplug)
	{
		int rc = libusb_hotplug_register_callback(
		    udevman->context,
		    LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED | LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT,
		    LIBUSB_HOTPLUG_NO_FLAGS, LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY,
		    LIBUSB_HOTPLUG_MATCH_ANY, hotplug_callback, udevman, &handle);

		if (rc != LIBUSB_SUCCESS)
		{
			WLog_WARN(TAG,
			          "Failed to register hotplug handler (%s). USB devices plugged in later "
			          "will not be detected.",
			          libusb_strerror(rc));
		}
	}
	else
		WLog_DBG(TAG, "Platform does not support libusb hotplug: a device plugged in later is only "
		              "seen in the client's list.");

	while (udevman->running)
	{
		poll_libusb_events(udevman);
	}

	if (hasHotplug)
		libusb_hotplug_deregister_callback(udevman->context, handle);

	/* Process remaining usb events */
	while (poll_libusb_events(udevman))
		;

	ExitThread(0);
	return 0;
}

FREERDP_ENTRY_POINT(UINT VCAPITYPE libusb_freerdp_urbdrc_client_subsystem_entry(
    PFREERDP_URBDRC_SERVICE_ENTRY_POINTS pEntryPoints))
{
	wObject* obj = nullptr;
	UINT status = 0;
	const ADDIN_ARGV* args = pEntryPoints->args;
	UDEVMAN* udevman = (PUDEVMAN)calloc(1, sizeof(UDEVMAN));

	if (!udevman)
		goto fail;

	udevman->hotplug_vid_pids = ArrayList_New(TRUE);
	if (!udevman->hotplug_vid_pids)
		goto fail;
	obj = ArrayList_Object(udevman->hotplug_vid_pids);
	obj->fnObjectFree = free;
	obj->fnObjectEquals = udevman_vid_pid_pair_equals;

	udevman->tasks = Queue_New(TRUE, -1, -1);
	if (!udevman->tasks)
		goto fail;
	obj = Queue_Object(udevman->tasks);
	obj->fnObjectFree = free;

	udevman->next_device_id = BASE_USBDEVICE_NUM;
	udevman->iface.plugin = pEntryPoints->plugin;

	{
		const int res = libusb_init(&udevman->context);
		if (res != LIBUSB_SUCCESS)
			goto fail;
	}

#ifdef _WIN32
#if LIBUSB_API_VERSION >= 0x01000106
	/* Prefer usbDK backend on windows. Not supported on other platforms. */
	const int rc = libusb_set_option(udevman->context, LIBUSB_OPTION_USE_USBDK);
	switch (rc)
	{
		case LIBUSB_SUCCESS:
			break;
		case LIBUSB_ERROR_NOT_FOUND:
		case LIBUSB_ERROR_NOT_SUPPORTED:
			/* nobody asked for USB: most computers have no UsbDk */
			WLog_Print(WLog_Get(TAG),
			           ((URBDRC_PLUGIN*)udevman->iface.plugin)->choose ? WLOG_DEBUG : WLOG_WARN,
			           "LIBUSB_OPTION_USE_USBDK %s [%d]", libusb_strerror(rc), rc);
			break;
		default:
			WLog_ERR(TAG, "LIBUSB_OPTION_USE_USBDK %s [%d]", libusb_strerror(rc), rc);
			goto fail;
	}
#endif
#endif

	udevman->flags = UDEVMAN_FLAG_ADD_BY_VID_PID;
	/* without a name: a second client on this computer has its own */
	udevman->devman_loading = CreateMutexA(nullptr, FALSE, nullptr);

	if (!udevman->devman_loading)
		goto fail;

	udevman->stop = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (!udevman->stop)
		goto fail;

	/* load usb device service management */
	udevman_load_interface(udevman);
	status = urbdrc_udevman_parse_addin_args(udevman, args);

	if (status != CHANNEL_RC_OK)
		goto fail;

	udevman->running = TRUE;
	udevman->thread = CreateThread(nullptr, 0, poll_thread, udevman, 0, nullptr);

	if (!udevman->thread)
		goto fail;

	udevman->worker = CreateThread(nullptr, 0, work_thread, udevman, 0, nullptr);
	if (!udevman->worker)
		goto fail;

	if (!pEntryPoints->pRegisterUDEVMAN(pEntryPoints->plugin, (IUDEVMAN*)udevman))
		goto fail;

	WLog_DBG(TAG, "UDEVMAN device registered.");
	return 0;
fail:
	udevman_free(udevman);
	return ERROR_INTERNAL_ERROR;
}
