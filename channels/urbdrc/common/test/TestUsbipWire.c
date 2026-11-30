/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The USB/IP wire helpers (channels/urbdrc/common/usbip.c)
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

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>

#include "urbdrc_types.h"
#include "usbip.h"

#define CHECK(cond)                                                                 \
	do                                                                              \
	{                                                                               \
		if (!(cond))                                                                \
		{                                                                           \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			return -1;                                                              \
		}                                                                           \
	} while (0)

static int test_byte_order(void)
{
	BYTE b[4] = WINPR_C_ARRAY_INIT;
	usbip_put32(b, 0x01020304);
	CHECK((b[0] == 1) && (b[1] == 2) && (b[2] == 3) && (b[3] == 4));
	CHECK(usbip_get32(b) == 0x01020304);
	usbip_put16(b, 0xABCD);
	CHECK((b[0] == 0xAB) && (b[1] == 0xCD));
	CHECK(usbip_get16(b) == 0xABCD);
	return 0;
}

/* the RET_SUBMIT shadow_usb.c built by hand before: command, seqnum, status at 20, actual at 24 */
static int test_ret_submit_layout(void)
{
	BYTE out[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	BYTE expect[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	const USBIP_HEADER h = {
		.command = USBIP_RET_SUBMIT, .seqnum = 0x11223344, .status = -32, .actual_length = 18
	};
	CHECK(usbip_header_write(out, &h));

	usbip_put32(&expect[0], USBIP_RET_SUBMIT);
	usbip_put32(&expect[4], 0x11223344);
	usbip_put32(&expect[20], (UINT32)-32);
	usbip_put32(&expect[24], 18);
	CHECK(memcmp(out, expect, sizeof(out)) == 0);
	CHECK((out[20] == 0xFF) && (out[23] == 0xE0)); /* -EPIPE, big-endian */
	return 0;
}

static int test_header_round_trip(void)
{
	BYTE raw[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	USBIP_HEADER back = WINPR_C_ARRAY_INIT;

	const USBIP_HEADER submit = { .command = USBIP_CMD_SUBMIT,
		                          .seqnum = 7,
		                          .devid = (1u << 16) | 2u,
		                          .direction = USBIP_DIR_IN,
		                          .ep = 1,
		                          .transfer_flags = USBIP_URB_DIR_IN,
		                          .transfer_buffer_length = 64,
		                          .start_frame = -1,
		                          .number_of_packets = 3,
		                          .interval = 8,
		                          .setup = { 0x80, 6, 0, 1, 0, 0, 18, 0 } };
	CHECK(usbip_header_write(raw, &submit));
	CHECK(usbip_get32(&raw[0]) == USBIP_CMD_SUBMIT);
	CHECK(usbip_get32(&raw[8]) == 0x00010002);
	CHECK(usbip_get32(&raw[24]) == 64);
	CHECK(usbip_get32(&raw[32]) == 3);
	CHECK((raw[40] == 0x80) && (raw[41] == 6) && (raw[46] == 18));
	CHECK(usbip_header_read(raw, &back));
	CHECK(memcmp(&back, &submit, sizeof(back)) == 0);

	const USBIP_HEADER ret = { .command = USBIP_RET_SUBMIT,
		                       .seqnum = 7,
		                       .status = -104,
		                       .actual_length = 12,
		                       .start_frame = 100,
		                       .number_of_packets = 3,
		                       .error_count = 1 };
	CHECK(usbip_header_write(raw, &ret));
	CHECK(usbip_header_read(raw, &back));
	CHECK(memcmp(&back, &ret, sizeof(back)) == 0);
	for (size_t i = 40; i < sizeof(raw); i++)
		CHECK(raw[i] == 0); /* padding */

	const USBIP_HEADER unlink = {
		.command = USBIP_CMD_UNLINK, .seqnum = 9, .devid = 5, .unlink_seqnum = 7
	};
	CHECK(usbip_header_write(raw, &unlink));
	CHECK(usbip_get32(&raw[20]) == 7);
	CHECK(usbip_header_read(raw, &back));
	CHECK(memcmp(&back, &unlink, sizeof(back)) == 0);

	const USBIP_HEADER retUnlink = { .command = USBIP_RET_UNLINK, .seqnum = 9, .status = -104 };
	CHECK(usbip_header_write(raw, &retUnlink));
	CHECK(usbip_header_read(raw, &back));
	CHECK(memcmp(&back, &retUnlink, sizeof(back)) == 0);

	/* an unknown command is refused both ways */
	const USBIP_HEADER bad = { .command = 0x42 };
	CHECK(!usbip_header_write(raw, &bad));
	usbip_put32(&raw[0], 0x42);
	CHECK(!usbip_header_read(raw, &back));
	return 0;
}

static int test_iso_packet(void)
{
	BYTE raw[USBIP_ISO_PACKET_LENGTH] = WINPR_C_ARRAY_INIT;
	const USBIP_ISO_PACKET p = {
		.offset = 192, .length = 192, .actual_length = 100, .status = -18
	};
	USBIP_ISO_PACKET back = WINPR_C_ARRAY_INIT;
	usbip_iso_packet_write(raw, &p);
	CHECK(usbip_get32(&raw[0]) == 192);
	usbip_iso_packet_read(raw, &back);
	CHECK(memcmp(&p, &back, sizeof(p)) == 0);
	return 0;
}

static int test_op(void)
{
	BYTE header[USBIP_OP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	usbip_op_header_write(header, USBIP_OP_REQ_DEVLIST, 0);
	const BYTE expect[] = { 0x01, 0x11, 0x80, 0x05, 0, 0, 0, 0 };
	CHECK(memcmp(header, expect, sizeof(expect)) == 0);

	UINT16 version = 0;
	UINT16 code = 0;
	UINT32 status = 1;
	usbip_op_header_read(header, &version, &code, &status);
	CHECK((version == USBIP_VERSION) && (code == USBIP_OP_REQ_DEVLIST) && (status == 0));

	BYTE import[USBIP_OP_HEADER_LENGTH + USBIP_BUSID_SIZE] = WINPR_C_ARRAY_INIT;
	CHECK(usbip_op_import_write(import, "1-1"));
	CHECK(usbip_get16(&import[2]) == USBIP_OP_REQ_IMPORT);
	CHECK(memcmp(&import[8], "1-1", 4) == 0); /* with its NUL */
	CHECK(!usbip_op_import_write(import, ""));
	CHECK(!usbip_op_import_write(import, "0123456789012345678901234567890123")); /* 34 chars */
	CHECK(!usbip_op_import_write(import, "0123456789012345678901234567890"
	                                     "1")); /* 32 chars: no room for the NUL */
	return 0;
}

/* struct usbip_usb_device as kit-web/test/usb-host/usbip-device.py sends it */
static void python_device(BYTE out[USBIP_USB_DEVICE_LENGTH])
{
	memset(out, 0, USBIP_USB_DEVICE_LENGTH);
	const char path[] = "/sys/devices/kit/usbip-device/1-1";
	memcpy(out, path, sizeof(path) - 1);
	memcpy(&out[256], "1-1", 3);
	BYTE* p = &out[288];
	usbip_put32(&p[0], 1);
	usbip_put32(&p[4], 2);
	usbip_put32(&p[8], USBIP_SPEED_HIGH);
	usbip_put16(&p[12], 0x1D6B);
	usbip_put16(&p[14], 0x0104);
	usbip_put16(&p[16], 0x0100);
	p[18] = 0;
	p[19] = 0;
	p[20] = 0;
	p[21] = 1;
	p[22] = 1;
	p[23] = 1;
}

static int test_usb_device(void)
{
	BYTE raw[USBIP_USB_DEVICE_LENGTH] = WINPR_C_ARRAY_INIT;
	USBIP_USB_DEVICE dev = WINPR_C_ARRAY_INIT;

	python_device(raw);
	CHECK(usbip_usb_device_read(raw, sizeof(raw), &dev));
	CHECK(strcmp(dev.busid, "1-1") == 0);
	CHECK(strcmp(dev.path, "/sys/devices/kit/usbip-device/1-1") == 0);
	CHECK((dev.busnum == 1) && (dev.devnum == 2) && (dev.speed == USBIP_SPEED_HIGH));
	CHECK((dev.idVendor == 0x1D6B) && (dev.idProduct == 0x0104) && (dev.bcdDevice == 0x0100));
	CHECK((dev.bConfigurationValue == 1) && (dev.bNumConfigurations == 1) &&
	      (dev.bNumInterfaces == 1));

	BYTE again[USBIP_USB_DEVICE_LENGTH] = WINPR_C_ARRAY_INIT;
	usbip_usb_device_write(again, &dev);
	CHECK(memcmp(raw, again, sizeof(raw)) == 0);

	/* too short, no busid, a busid with a control character, a busid without NUL */
	CHECK(!usbip_usb_device_read(raw, sizeof(raw) - 1, &dev));
	CHECK(!usbip_usb_device_read(nullptr, sizeof(raw), &dev));
	raw[256] = 0;
	CHECK(!usbip_usb_device_read(raw, sizeof(raw), &dev));
	raw[256] = '1';
	raw[257] = '\n';
	CHECK(!usbip_usb_device_read(raw, sizeof(raw), &dev));
	memset(&raw[256], 'a', USBIP_BUSID_SIZE);
	CHECK(usbip_usb_device_read(raw, sizeof(raw), &dev)); /* 32 chars, terminated here */
	CHECK(strlen(dev.busid) == USBIP_BUSID_SIZE);

	/* a strange path is dropped, the device stays */
	python_device(raw);
	raw[3] = 0x01;
	CHECK(usbip_usb_device_read(raw, sizeof(raw), &dev));
	CHECK(dev.path[0] == '\0');
	return 0;
}

static int test_status(void)
{
	CHECK(usbip_status_from_usbd(USBD_STATUS_SUCCESS, 0) == 0);
	CHECK(usbip_status_from_usbd(USBD_STATUS_SUCCESS, -1) == -USBIP_EPROTO);
	CHECK(usbip_status_from_usbd(USBD_STATUS_STALL_PID, 0) == -USBIP_EPIPE);
	CHECK(usbip_status_from_usbd(USBD_STATUS_CANCELED, 0) == -USBIP_ECONNRESET);
	CHECK(usbip_status_from_usbd(USBD_STATUS_TIMEOUT, 0) == -USBIP_EPROTO);

	CHECK(usbip_status_to_usbd(0) == USBD_STATUS_SUCCESS);
	CHECK(usbip_status_to_usbd(-USBIP_EPIPE) == USBD_STATUS_STALL_PID);
	CHECK(usbip_status_to_usbd(-USBIP_ECONNRESET) == USBD_STATUS_CANCELED);
	CHECK(usbip_status_to_usbd(-USBIP_ENOENT) == USBD_STATUS_CANCELED);
	CHECK(usbip_status_to_usbd(-USBIP_ENODEV) == USBD_STATUS_DEVICE_GONE);
	CHECK(usbip_status_to_usbd(-USBIP_ESHUTDOWN) == USBD_STATUS_DEVICE_GONE);
	CHECK(usbip_status_to_usbd(-USBIP_ETIMEDOUT) == USBD_STATUS_TIMEOUT);
	CHECK(usbip_status_to_usbd(-USBIP_EOVERFLOW) == USBD_STATUS_BABBLE_DETECTED);
	CHECK(usbip_status_to_usbd(-12345) == USBD_STATUS_STALL_PID);

	/* the round trip of what the shadow server sends and the client reads */
	CHECK(usbip_status_to_usbd(usbip_status_from_usbd(USBD_STATUS_STALL_PID, 0)) ==
	      USBD_STATUS_STALL_PID);
	CHECK(usbip_status_to_usbd(usbip_status_from_usbd(USBD_STATUS_CANCELED, 0)) ==
	      USBD_STATUS_CANCELED);

	CHECK(usbip_speed_to_device_speed(USBIP_SPEED_HIGH) == DEVICE_SPEED_HIGH);
	CHECK(usbip_speed_to_device_speed(USBIP_SPEED_SUPER_PLUS) == DEVICE_SPEED_SUPER_PLUS);
	CHECK(usbip_speed_to_device_speed(99) == DEVICE_SPEED_UNKNOWN);
	return 0;
}

/* usbip-device.py's configuration: one HID interface, its HID descriptor, interrupt IN 0x81 */
static const BYTE hid_config[] = {
	9, 2,    34,   0, 1, 1, 0,    0x80, 50, /* configuration, wTotalLength 34 */
	9, 4,    0,    0, 1, 3, 0,    0,    0,  /* interface 0 alt 0, HID, 1 endpoint */
	9, 0x21, 0x11, 1, 0, 1, 0x22, 21,   0,  /* HID */
	7, 5,    0x81, 3, 8, 0, 7               /* endpoint 0x81 interrupt, 8 bytes, bInterval 7 */
};

static int test_config(void)
{
	USBIP_CONFIG_DESC c = WINPR_C_ARRAY_INIT;
	CHECK(sizeof(hid_config) == 34);
	CHECK(usbip_config_parse(hid_config, sizeof(hid_config), &c));
	CHECK((c.wTotalLength == 34) && (c.bNumInterfaces == 1) && (c.bConfigurationValue == 1));
	CHECK(c.numAltsettings == 1);
	const USBIP_ALTSETTING_DESC* alt = usbip_config_find_altsetting(&c, 0, 0);
	CHECK(alt && (alt->bInterfaceClass == 3) && (alt->bNumEndpoints == 1));
	CHECK(alt->endpoints[0].bEndpointAddress == 0x81);
	CHECK(alt->endpoints[0].bmAttributes == 3);
	CHECK(alt->endpoints[0].wMaxPacketSize == 8);
	CHECK(alt->endpoints[0].bInterval == 7);
	CHECK(!usbip_config_find_altsetting(&c, 0, 1));
	CHECK(usbip_config_count_altsettings(&c, 0) == 1);
	CHECK(usbip_config_count_altsettings(&c, 1) == 0);
	usbip_config_free(&c);
	CHECK(c.altsettings == nullptr);

	/* read short of wTotalLength: only the descriptors that are there, whole */
	CHECK(usbip_config_parse(hid_config, 27, &c));
	CHECK((c.numAltsettings == 1) && (c.altsettings[0].bNumEndpoints == 0));
	usbip_config_free(&c);

	/* a descriptor running past the end */
	CHECK(!usbip_config_parse(hid_config, 30, &c));

	BYTE bad[sizeof(hid_config)];
	memcpy(bad, hid_config, sizeof(bad));
	bad[9] = 0; /* bLength 0 would loop forever */
	CHECK(!usbip_config_parse(bad, sizeof(bad), &c));

	memcpy(bad, hid_config, sizeof(bad));
	bad[9] = 3; /* an interface descriptor too short for its type */
	bad[10] = 4;
	CHECK(!usbip_config_parse(bad, sizeof(bad), &c));

	memcpy(bad, hid_config, sizeof(bad));
	bad[1] = 1; /* not a configuration */
	CHECK(!usbip_config_parse(bad, sizeof(bad), &c));
	CHECK(!usbip_config_parse(hid_config, 8, &c));
	CHECK(!usbip_config_parse(nullptr, 34, &c));
	return 0;
}

int TestUsbipWire(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	if (test_byte_order() != 0)
		return -1;
	if (test_ret_submit_layout() != 0)
		return -1;
	if (test_header_round_trip() != 0)
		return -1;
	if (test_iso_packet() != 0)
		return -1;
	if (test_op() != 0)
		return -1;
	if (test_usb_device() != 0)
		return -1;
	if (test_status() != 0)
		return -1;
	if (test_config() != 0)
		return -1;
	return 0;
}
