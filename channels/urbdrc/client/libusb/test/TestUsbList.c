/* The list of USB devices a client offers its user, look after look. libusb and what the system
 * says are pretend ones, so what a Mac or Windows answers is tried on every system, and no USB
 * device of this computer is looked at. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/string.h>

#include <libusb.h>

#define CHECK(what)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(what))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #what); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

/* ---- pretend devices, on a bus no computer has; address and port: the place + 1 ---- */

typedef struct
{
	BOOL here;
	uint16_t vendorId;
	uint8_t cls; /* of its one interface */
	BOOL driver; /* this computer uses it, as a Mac says it */
	BOOL closed; /* this user may not open it */
	BOOL mute;   /* its configuration can't be read */
} PRETEND;

#define BUS 250

static PRETEND pretend[4];
static int opened; /* devices opened */
static int taken;  /* devices given to the server */

static const PRETEND* of(libusb_device* dev)
{
	return (const PRETEND*)dev;
}

static ssize_t pretend_get_device_list(WINPR_ATTR_UNUSED libusb_context* ctx, libusb_device*** list)
{
	ssize_t count = 0;
	*list = (libusb_device**)calloc(ARRAYSIZE(pretend) + 1, sizeof(libusb_device*));
	for (size_t i = 0; *list && (i < ARRAYSIZE(pretend)); i++)
	{
		if (pretend[i].here)
			(*list)[count++] = (libusb_device*)&pretend[i];
	}
	return count;
}

static void pretend_free_device_list(libusb_device** list, WINPR_ATTR_UNUSED int unref)
{
	free((void*)list);
}

static int pretend_get_device_descriptor(libusb_device* dev, struct libusb_device_descriptor* desc)
{
	const struct libusb_device_descriptor now = { .idVendor = of(dev)->vendorId,
		                                          .idProduct = 1,
		                                          .iManufacturer = 1,
		                                          .iProduct = 2,
		                                          .iSerialNumber = 3,
		                                          .bNumConfigurations = 1 };
	*desc = now;
	return LIBUSB_SUCCESS;
}

static uint8_t pretend_get_bus_number(WINPR_ATTR_UNUSED libusb_device* dev)
{
	return BUS;
}

static uint8_t pretend_get_device_address(libusb_device* dev)
{
	return (uint8_t)(of(dev) - pretend + 1);
}

static int pretend_get_port_numbers(libusb_device* dev, uint8_t* ports, WINPR_ATTR_UNUSED int size)
{
	ports[0] = pretend_get_device_address(dev);
	return 1;
}

static struct libusb_interface_descriptor alt;
static const struct libusb_interface part = { &alt, 1 };
static struct libusb_config_descriptor config = { .bNumInterfaces = 1, .interface = &part };

static int pretend_get_active_config_descriptor(libusb_device* dev,
                                                struct libusb_config_descriptor** now)
{
	if (of(dev)->mute)
		return LIBUSB_ERROR_NOT_FOUND;
	alt.bInterfaceClass = of(dev)->cls;
	alt.bInterfaceProtocol = (of(dev)->cls == LIBUSB_CLASS_HID) ? 1 : 0; /* a keyboard */
	*now = &config;
	return LIBUSB_SUCCESS;
}

static void pretend_free_config_descriptor(WINPR_ATTR_UNUSED struct libusb_config_descriptor* now)
{
}

static int pretend_open(libusb_device* dev, libusb_device_handle** handle)
{
	opened++;
	*handle = (libusb_device_handle*)dev;
	return LIBUSB_SUCCESS;
}

static void pretend_close(WINPR_ATTR_UNUSED libusb_device_handle* handle)
{
}

static BOOL usbdk; /* it gives no texts */

static int pretend_get_device_string(WINPR_ATTR_UNUSED libusb_device* dev, unsigned what,
                                     char* text, int size)
{
	text[0] = '\0';
	return usbdk ? LIBUSB_ERROR_NOT_SUPPORTED : _snprintf(text, (size_t)size, "text %u", what + 1);
}

/* the name of every device here; an older libusb gives no texts without an open */
#define SYSTEM_NAME "from the system"
#if LIBUSB_API_VERSION >= 0x0100010C
#define NAME "text 1 text 2"
#else
#define NAME SYSTEM_NAME
#endif

static int pretend_get_string_descriptor_ascii(WINPR_ATTR_UNUSED libusb_device_handle* handle,
                                               uint8_t index, unsigned char* text, int size)
{
	return _snprintf((char*)text, (size_t)size, "text %u", index);
}

#define libusb_get_device_list pretend_get_device_list
#define libusb_free_device_list pretend_free_device_list
#define libusb_get_device_descriptor pretend_get_device_descriptor
#define libusb_get_bus_number pretend_get_bus_number
#define libusb_get_device_address pretend_get_device_address
#define libusb_get_port_numbers pretend_get_port_numbers
#define libusb_get_active_config_descriptor pretend_get_active_config_descriptor
#define libusb_free_config_descriptor pretend_free_config_descriptor
#define libusb_open pretend_open
#define libusb_close pretend_close
#define libusb_get_device_string pretend_get_device_string
#define libusb_get_string_descriptor_ascii pretend_get_string_descriptor_ascii

/* ---- what the system says ---- */

#define usb_choice_used_by_system pretend_used_by_system
#define usb_choice_used_by_driver pretend_used_by_driver
#define usb_choice_text pretend_text
#define usb_choice_record pretend_record
#define usb_choice_may_open pretend_may_open
#define usb_choice_settle_disk pretend_settle_disk

#include "../libusb_udevman.c"

BOOL usb_choice_used_by_system(WINPR_ATTR_UNUSED const char* root,
                               WINPR_ATTR_UNUSED const char* port, WINPR_ATTR_UNUSED BOOL disk)
{
	return FALSE;
}

BOOL usb_choice_used_by_driver(uint8_t bus, uint16_t vendorId, WINPR_ATTR_UNUSED uint16_t productId,
                               uint8_t socket)
{
	for (size_t i = 0; i < ARRAYSIZE(pretend); i++)
	{
		if (pretend[i].here && (bus == BUS) && (pretend[i].vendorId == vendorId) &&
		    (socket == i + 1))
			return pretend[i].driver;
	}
	return TRUE;
}

BOOL usb_choice_text(WINPR_ATTR_UNUSED const char* root, WINPR_ATTR_UNUSED const char* port,
                     WINPR_ATTR_UNUSED const char* what, char* buffer,
                     WINPR_ATTR_UNUSED size_t size)
{
	buffer[0] = '\0';
	return FALSE;
}

void usb_choice_record(WINPR_ATTR_UNUSED uint16_t vendorId, WINPR_ATTR_UNUSED uint16_t productId,
                       WINPR_ATTR_UNUSED uint8_t port, char* product,
                       WINPR_ATTR_UNUSED char* serial, size_t size)
{
	(void)_snprintf(product, size, "%s", SYSTEM_NAME);
}

BOOL usb_choice_may_open(WINPR_ATTR_UNUSED uint8_t bus, uint8_t addr,
                         WINPR_ATTR_UNUSED uint16_t vendorId, WINPR_ATTR_UNUSED uint16_t productId,
                         WINPR_ATTR_UNUSED uint8_t port)
{
	return !pretend[addr - 1].closed;
}

static size_t written_out; /* how often a disk was */
static BOOL still_written;

BOOL usb_choice_settle_disk(WINPR_ATTR_UNUSED const char* root, WINPR_ATTR_UNUSED const char* port,
                            uint16_t vendorId, WINPR_ATTR_UNUSED uint16_t productId, uint8_t socket)
{
	if ((socket > 0) && (socket <= ARRAYSIZE(pretend)) && pretend[socket - 1].here &&
	    (pretend[socket - 1].vendorId == vendorId) && (taken == 0))
		written_out++;
	return !still_written;
}

/* ---- the rest of the channel ---- */

BOOL add_device(WINPR_ATTR_UNUSED IUDEVMAN* idevman, WINPR_ATTR_UNUSED UINT32 flags,
                WINPR_ATTR_UNUSED BYTE busnum, WINPR_ATTR_UNUSED BYTE devnum,
                WINPR_ATTR_UNUSED UINT16 idVendor, WINPR_ATTR_UNUSED UINT16 idProduct)
{
	taken++;
	return FALSE;
}

BOOL del_device(WINPR_ATTR_UNUSED IUDEVMAN* idevman, WINPR_ATTR_UNUSED UINT32 flags,
                WINPR_ATTR_UNUSED BYTE busnum, WINPR_ATTR_UNUSED BYTE devnum,
                WINPR_ATTR_UNUSED UINT16 idVendor, WINPR_ATTR_UNUSED UINT16 idProduct)
{
	return FALSE;
}

size_t udev_new_by_id(WINPR_ATTR_UNUSED URBDRC_PLUGIN* urbdrc,
                      WINPR_ATTR_UNUSED libusb_context* ctx, WINPR_ATTR_UNUSED UINT16 idVendor,
                      WINPR_ATTR_UNUSED UINT16 idProduct, WINPR_ATTR_UNUSED IUDEVICE*** devArray)
{
	return 0;
}

IUDEVICE* udev_new_by_addr(WINPR_ATTR_UNUSED URBDRC_PLUGIN* urbdrc,
                           WINPR_ATTR_UNUSED libusb_context* context,
                           WINPR_ATTR_UNUSED BYTE bus_number, WINPR_ATTR_UNUSED BYTE dev_number)
{
	return nullptr;
}

BOOL udev_is_written(WINPR_ATTR_UNUSED const UDEVICE* udev)
{
	return FALSE;
}

const char* usb_interface_class_to_string(WINPR_ATTR_UNUSED uint8_t c_class)
{
	return "";
}

/* ---- the tests ---- */

static URBDRC_PLUGIN plugin;
static UDEVMAN manager;
static char offered[1024]; /* "id name|" of every device the client was told of, "-" for a "|" when
                            * the user may not open it */

static void note_devices(WINPR_ATTR_UNUSED UrbdrcClientContext* context,
                         const UrbdrcDevice* devices, size_t count)
{
	offered[0] = '\0';
	for (size_t i = 0; i < count; i++)
	{
		(void)winpr_str_append(devices[i].id, offered, sizeof(offered), nullptr);
		(void)winpr_str_append(devices[i].name, offered, sizeof(offered), " ");
		(void)winpr_str_append(devices[i].allowed ? "|" : "-", offered, sizeof(offered), nullptr);
	}
}

/* One look, as work_thread does it. @return the client was told exactly this */
static BOOL look_gives(const char* expected)
{
	(void)look_at_devices(&manager);
	tell_devices(&manager);
	if (strcmp(offered, expected) == 0)
		return TRUE;
	(void)fprintf(stderr, "offered \"%s\", expected \"%s\"\n", offered, expected);
	return FALSE;
}

static UINT press_with(size_t place, BOOL force)
{
	const TASK task = { .kind = TASK_SWITCH,
		                .bus = BUS,
		                .addr = (uint8_t)(place + 1),
		                .wanted = TRUE,
		                .force = force };
	return switch_listed(&manager, &task);
}

static UINT press(size_t place)
{
	return press_with(place, FALSE);
}

static BOOL unplug_all(void)
{
	memset(pretend, 0, sizeof(pretend));
	opened = 0;
	taken = 0;
	return look_gives("");
}

/* The Mac: what macOS uses, its startup disk too, is never offered, whichever look it is */
static int test_used_by_driver(void)
{
	const PRETEND startup = {
		.here = TRUE, .vendorId = 0x1111, .cls = LIBUSB_CLASS_MASS_STORAGE, .driver = TRUE
	};
	const PRETEND box = { .here = TRUE, .vendorId = 0x2222, .cls = LIBUSB_CLASS_VENDOR_SPEC };
	CHECK(unplug_all());
	pretend[0] = startup;
	for (int i = 0; i < 4; i++)
		CHECK(look_gives(""));
	CHECK(press(0) == ERROR_NOT_FOUND);

	/* another one is plugged in: only that one comes */
	pretend[1] = box;
	for (int i = 0; i < 4; i++)
		CHECK(look_gives("250:002 " NAME "|"));
	CHECK(press(0) == ERROR_NOT_FOUND);

	/* a driver takes one that was offered, and lets it go again */
	pretend[1].driver = TRUE;
	CHECK(look_gives("") && look_gives(""));
	CHECK(press(1) == ERROR_NOT_FOUND);
	CHECK(taken == 0);
	pretend[1].driver = FALSE;
	CHECK(look_gives("250:002 " NAME "|"));
	(void)press(1);
	CHECK(taken == 1);
	return 0;
}

/* The list never opens a device, whatever is plugged in, may be opened or not, or has no texts */
static int test_no_open(void)
{
	const PRETEND stick = { .here = TRUE, .vendorId = 0x1111, .cls = LIBUSB_CLASS_MASS_STORAGE };
	const PRETEND box = {
		.here = TRUE, .vendorId = 0x2222, .cls = LIBUSB_CLASS_VENDOR_SPEC, .closed = TRUE
	};
	for (int i = 0; i < 2; i++)
	{
		usbdk = i == 1;
		manager.usbdk = usbdk;
		CHECK(unplug_all());
		pretend[0] = stick;
		CHECK(look_gives(usbdk ? "250:001 " SYSTEM_NAME "|" : "250:001 " NAME "|"));
		pretend[2] = box;
		for (int j = 0; j < 4; j++)
			CHECK(look_gives(usbdk ? "250:001 " SYSTEM_NAME "|250:003 " SYSTEM_NAME "|"
			                       : "250:001 " NAME "|250:003 " NAME "-"));
		if (!usbdk)
			CHECK(press(2) == ERROR_ACCESS_DENIED);
		CHECK((opened == 0) && (taken == 0));
		(void)press(0);
		CHECK((opened == 0) && (taken == 1));
	}
	usbdk = FALSE;
	manager.usbdk = FALSE;

	/* the rights come a moment after the device */
	pretend[2].closed = FALSE;
	CHECK(look_gives("250:001 " SYSTEM_NAME "|250:003 " SYSTEM_NAME "|"));
	CHECK(opened == 0);
	return 0;
}

/* A device whose configuration can't be read may be a keyboard: not offered while that is so */
static int test_no_configuration(void)
{
	const PRETEND keyboard = {
		.here = TRUE, .vendorId = 0x1111, .cls = LIBUSB_CLASS_HID, .mute = TRUE
	};
	const PRETEND box = {
		.here = TRUE, .vendorId = 0x2222, .cls = LIBUSB_CLASS_VENDOR_SPEC, .mute = TRUE
	};
	CHECK(unplug_all());
	pretend[0] = keyboard;
	pretend[1] = box;
	for (int i = 0; i < 3; i++)
		CHECK(look_gives(""));
	CHECK((press(0) == ERROR_NOT_FOUND) && (press(1) == ERROR_NOT_FOUND) && (taken == 0));

	pretend[0].mute = FALSE;
	pretend[1].mute = FALSE;
	CHECK(look_gives("250:002 " NAME "|"));
	pretend[1].mute = TRUE;
	CHECK(look_gives(""));
	CHECK(opened == 0);
	return 0;
}

/* A disk is written out before it is taken; while something writes to it, only a second press takes
 * it, and it is written out then, too */
static int test_disk_written_out(void)
{
	const PRETEND stick = { .here = TRUE, .vendorId = 0x1111, .cls = LIBUSB_CLASS_MASS_STORAGE };
	const PRETEND box = { .here = TRUE, .vendorId = 0x2222, .cls = LIBUSB_CLASS_VENDOR_SPEC };
	CHECK(unplug_all());
	pretend[0] = box;
	pretend[1] = stick;
	written_out = 0;
	still_written = TRUE;
	CHECK(press(1) == ERROR_BUSY);
	CHECK((written_out == 1) && (taken == 0));
	(void)press_with(1, TRUE);
	CHECK((written_out == 2) && (taken == 1));

	taken = 0;
	still_written = FALSE;
	(void)press(1);
	CHECK((written_out == 3) && (taken == 1));

	/* no disk */
	taken = 0;
	(void)press(0);
	CHECK((written_out == 3) && (taken == 1));
	return 0;
}

int TestUsbList(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	plugin.log = WLog_Get("TestUsbList");
	plugin.context.Devices = note_devices;
	manager.iface.plugin = (IWTSPlugin*)&plugin;
	udevman_load_interface(&manager);
	manager.devman_loading = CreateMutexA(nullptr, FALSE, nullptr);
	manager.hotplug_vid_pids = ArrayList_New(TRUE);
	int rc = (manager.devman_loading && manager.hotplug_vid_pids) ? 0 : -1;
	if (rc == 0)
		rc = test_used_by_driver();
	if (rc == 0)
		rc = test_no_open();
	if (rc == 0)
		rc = test_no_configuration();
	if (rc == 0)
		rc = test_disk_written_out();
	free(manager.list);
	ArrayList_Free(manager.hotplug_vid_pids);
	if (manager.devman_loading)
		(void)CloseHandle(manager.devman_loading);
	return rc;
}
