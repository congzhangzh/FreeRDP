/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * USB/IP wire format, shared by the urbdrc client backend and the shadow server's USB host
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

#include <stdlib.h>
#include <string.h>

#include <winpr/assert.h>

#include "urbdrc_types.h"
#include "usbip.h"

void usbip_put16(BYTE* p, UINT16 v)
{
	WINPR_ASSERT(p);
	p[0] = (BYTE)(v >> 8);
	p[1] = (BYTE)(v & 0xFF);
}

void usbip_put32(BYTE* p, UINT32 v)
{
	WINPR_ASSERT(p);
	p[0] = (BYTE)(v >> 24);
	p[1] = (BYTE)((v >> 16) & 0xFF);
	p[2] = (BYTE)((v >> 8) & 0xFF);
	p[3] = (BYTE)(v & 0xFF);
}

UINT16 usbip_get16(const BYTE* p)
{
	WINPR_ASSERT(p);
	return (UINT16)(((UINT16)p[0] << 8) | p[1]);
}

UINT32 usbip_get32(const BYTE* p)
{
	WINPR_ASSERT(p);
	return ((UINT32)p[0] << 24) | ((UINT32)p[1] << 16) | ((UINT32)p[2] << 8) | (UINT32)p[3];
}

/* ------------------------------------------------------------------------------------------ */
/* the 48-byte command header */

BOOL usbip_header_write(BYTE out[USBIP_HEADER_LENGTH], const USBIP_HEADER* h)
{
	WINPR_ASSERT(out);
	WINPR_ASSERT(h);

	memset(out, 0, USBIP_HEADER_LENGTH);
	usbip_put32(&out[0], h->command);
	usbip_put32(&out[4], h->seqnum);
	usbip_put32(&out[8], h->devid);
	usbip_put32(&out[12], h->direction);
	usbip_put32(&out[16], h->ep);

	switch (h->command)
	{
		case USBIP_CMD_SUBMIT:
			usbip_put32(&out[20], h->transfer_flags);
			usbip_put32(&out[24], h->transfer_buffer_length);
			usbip_put32(&out[28], (UINT32)h->start_frame);
			usbip_put32(&out[32], h->number_of_packets);
			usbip_put32(&out[36], h->interval);
			memcpy(&out[40], h->setup, sizeof(h->setup));
			return TRUE;

		case USBIP_RET_SUBMIT:
			usbip_put32(&out[20], (UINT32)h->status);
			usbip_put32(&out[24], h->actual_length);
			usbip_put32(&out[28], (UINT32)h->start_frame);
			usbip_put32(&out[32], h->number_of_packets);
			usbip_put32(&out[36], (UINT32)h->error_count);
			return TRUE; /* 8 bytes of padding */

		case USBIP_CMD_UNLINK:
			usbip_put32(&out[20], h->unlink_seqnum);
			return TRUE; /* 24 bytes of padding */

		case USBIP_RET_UNLINK:
			usbip_put32(&out[20], (UINT32)h->status);
			return TRUE; /* 24 bytes of padding */

		default:
			return FALSE;
	}
}

BOOL usbip_header_read(const BYTE in[USBIP_HEADER_LENGTH], USBIP_HEADER* h)
{
	WINPR_ASSERT(in);
	WINPR_ASSERT(h);

	memset(h, 0, sizeof(*h));
	h->command = usbip_get32(&in[0]);
	h->seqnum = usbip_get32(&in[4]);
	h->devid = usbip_get32(&in[8]);
	h->direction = usbip_get32(&in[12]);
	h->ep = usbip_get32(&in[16]);

	switch (h->command)
	{
		case USBIP_CMD_SUBMIT:
			h->transfer_flags = usbip_get32(&in[20]);
			h->transfer_buffer_length = usbip_get32(&in[24]);
			h->start_frame = (INT32)usbip_get32(&in[28]);
			h->number_of_packets = usbip_get32(&in[32]);
			h->interval = usbip_get32(&in[36]);
			memcpy(h->setup, &in[40], sizeof(h->setup));
			return TRUE;

		case USBIP_RET_SUBMIT:
			h->status = (INT32)usbip_get32(&in[20]);
			h->actual_length = usbip_get32(&in[24]);
			h->start_frame = (INT32)usbip_get32(&in[28]);
			h->number_of_packets = usbip_get32(&in[32]);
			h->error_count = (INT32)usbip_get32(&in[36]);
			return TRUE;

		case USBIP_CMD_UNLINK:
			h->unlink_seqnum = usbip_get32(&in[20]);
			return TRUE;

		case USBIP_RET_UNLINK:
			h->status = (INT32)usbip_get32(&in[20]);
			return TRUE;

		default:
			return FALSE;
	}
}

void usbip_iso_packet_write(BYTE out[USBIP_ISO_PACKET_LENGTH], const USBIP_ISO_PACKET* p)
{
	WINPR_ASSERT(out);
	WINPR_ASSERT(p);
	usbip_put32(&out[0], p->offset);
	usbip_put32(&out[4], p->length);
	usbip_put32(&out[8], p->actual_length);
	usbip_put32(&out[12], (UINT32)p->status);
}

void usbip_iso_packet_read(const BYTE in[USBIP_ISO_PACKET_LENGTH], USBIP_ISO_PACKET* p)
{
	WINPR_ASSERT(in);
	WINPR_ASSERT(p);
	p->offset = usbip_get32(&in[0]);
	p->length = usbip_get32(&in[4]);
	p->actual_length = usbip_get32(&in[8]);
	p->status = (INT32)usbip_get32(&in[12]);
}

/* ------------------------------------------------------------------------------------------ */
/* the operations */

void usbip_op_header_write(BYTE out[USBIP_OP_HEADER_LENGTH], UINT16 code, UINT32 status)
{
	WINPR_ASSERT(out);
	usbip_put16(&out[0], USBIP_VERSION);
	usbip_put16(&out[2], code);
	usbip_put32(&out[4], status);
}

void usbip_op_header_read(const BYTE in[USBIP_OP_HEADER_LENGTH], UINT16* version, UINT16* code,
                          UINT32* status)
{
	WINPR_ASSERT(in);
	if (version)
		*version = usbip_get16(&in[0]);
	if (code)
		*code = usbip_get16(&in[2]);
	if (status)
		*status = usbip_get32(&in[4]);
}

BOOL usbip_op_import_write(BYTE out[USBIP_OP_HEADER_LENGTH + USBIP_BUSID_SIZE], const char* busid)
{
	WINPR_ASSERT(out);
	WINPR_ASSERT(busid);

	/* the busid keeps a NUL inside its 32 bytes */
	const size_t len = strnlen(busid, USBIP_BUSID_SIZE);
	if ((len == 0) || (len >= USBIP_BUSID_SIZE))
		return FALSE;

	memset(out, 0, USBIP_OP_HEADER_LENGTH + USBIP_BUSID_SIZE);
	usbip_op_header_write(out, USBIP_OP_REQ_IMPORT, USBIP_OP_STATUS_OK);
	memcpy(&out[USBIP_OP_HEADER_LENGTH], busid, len);
	return TRUE;
}

/* a fixed-size, NUL-padded text field: NUL terminated in dst; FALSE if a byte is not printable
 * ASCII (control characters, a byte > 0x7E) */
static BOOL read_text(char* dst, size_t dstSize, const BYTE* src, size_t srcSize)
{
	WINPR_ASSERT(dst);
	WINPR_ASSERT(dstSize > srcSize);

	size_t len = 0;
	while ((len < srcSize) && (src[len] != '\0'))
		len++;
	for (size_t i = 0; i < len; i++)
	{
		if ((src[i] < 0x20) || (src[i] > 0x7E))
			return FALSE;
	}
	memcpy(dst, src, len);
	memset(&dst[len], 0, dstSize - len);
	return TRUE;
}

BOOL usbip_usb_device_read(const BYTE* in, size_t length, USBIP_USB_DEVICE* dev)
{
	WINPR_ASSERT(dev);

	memset(dev, 0, sizeof(*dev));
	if (!in || (length < USBIP_USB_DEVICE_LENGTH))
		return FALSE;

	/* the path is only logged: a strange one is dropped, not the device */
	if (!read_text(dev->path, sizeof(dev->path), in, USBIP_PATH_SIZE))
		memset(dev->path, 0, sizeof(dev->path));

	const BYTE* p = &in[USBIP_PATH_SIZE];
	if (!read_text(dev->busid, sizeof(dev->busid), p, USBIP_BUSID_SIZE) || (dev->busid[0] == '\0'))
		return FALSE;
	p += USBIP_BUSID_SIZE;

	dev->busnum = usbip_get32(&p[0]);
	dev->devnum = usbip_get32(&p[4]);
	dev->speed = usbip_get32(&p[8]);
	dev->idVendor = usbip_get16(&p[12]);
	dev->idProduct = usbip_get16(&p[14]);
	dev->bcdDevice = usbip_get16(&p[16]);
	dev->bDeviceClass = p[18];
	dev->bDeviceSubClass = p[19];
	dev->bDeviceProtocol = p[20];
	dev->bConfigurationValue = p[21];
	dev->bNumConfigurations = p[22];
	dev->bNumInterfaces = p[23];
	return TRUE;
}

void usbip_usb_device_write(BYTE out[USBIP_USB_DEVICE_LENGTH], const USBIP_USB_DEVICE* dev)
{
	WINPR_ASSERT(out);
	WINPR_ASSERT(dev);

	memset(out, 0, USBIP_USB_DEVICE_LENGTH);
	memcpy(out, dev->path, strnlen(dev->path, USBIP_PATH_SIZE));
	BYTE* p = &out[USBIP_PATH_SIZE];
	memcpy(p, dev->busid, strnlen(dev->busid, USBIP_BUSID_SIZE - 1));
	p += USBIP_BUSID_SIZE;
	usbip_put32(&p[0], dev->busnum);
	usbip_put32(&p[4], dev->devnum);
	usbip_put32(&p[8], dev->speed);
	usbip_put16(&p[12], dev->idVendor);
	usbip_put16(&p[14], dev->idProduct);
	usbip_put16(&p[16], dev->bcdDevice);
	p[18] = dev->bDeviceClass;
	p[19] = dev->bDeviceSubClass;
	p[20] = dev->bDeviceProtocol;
	p[21] = dev->bConfigurationValue;
	p[22] = dev->bNumConfigurations;
	p[23] = dev->bNumInterfaces;
}

/* ------------------------------------------------------------------------------------------ */
/* status */

INT32 usbip_status_from_usbd(UINT32 usbdStatus, INT32 hResult)
{
	switch (usbdStatus)
	{
		case USBD_STATUS_SUCCESS:
			return (hResult < 0) ? -USBIP_EPROTO : 0;
		case USBD_STATUS_STALL_PID:
			return -USBIP_EPIPE;
		case USBD_STATUS_CANCELED:
			return -USBIP_ECONNRESET;
		default:
			return -USBIP_EPROTO;
	}
}

UINT32 usbip_status_to_usbd(INT32 status)
{
	switch (status)
	{
		case 0:
			return USBD_STATUS_SUCCESS;
		case -USBIP_EPIPE:
			return USBD_STATUS_STALL_PID;
		case -USBIP_ECONNRESET:
		case -USBIP_ENOENT:
			return USBD_STATUS_CANCELED;
		case -USBIP_ETIMEDOUT:
			return USBD_STATUS_TIMEOUT;
		case -USBIP_ENODEV:
		case -USBIP_ESHUTDOWN:
			return USBD_STATUS_DEVICE_GONE;
		case -USBIP_EOVERFLOW:
			return USBD_STATUS_BABBLE_DETECTED;
		case -USBIP_EREMOTEIO:
			return USBD_STATUS_ERROR_SHORT_TRANSFER;
		case -USBIP_EILSEQ:
			return USBD_STATUS_CRC;
		case -USBIP_EPROTO:
			return USBD_STATUS_DEV_NOT_RESPONDING;
		case -USBIP_ECOMM:
			return USBD_STATUS_DATA_OVERRUN;
		case -USBIP_ENOSR:
			return USBD_STATUS_DATA_UNDERRUN;
		case -USBIP_EXDEV:
			return USBD_STATUS_NOT_ACCESSED; /* an iso packet not (fully) transferred */
		case -USBIP_EINVAL:
			return USBD_STATUS_INVALID_PARAMETER;
		case -USBIP_ENOMEM:
			return USBD_STATUS_NO_MEMORY;
		default:
			/* what libusb's backend reports for an I/O error it cannot name */
			return USBD_STATUS_STALL_PID;
	}
}

UINT32 usbip_speed_to_device_speed(UINT32 speed)
{
	switch (speed)
	{
		case USBIP_SPEED_LOW:
			return DEVICE_SPEED_LOW;
		case USBIP_SPEED_FULL:
			return DEVICE_SPEED_FULL;
		case USBIP_SPEED_HIGH:
		case USBIP_SPEED_WIRELESS:
			return DEVICE_SPEED_HIGH;
		case USBIP_SPEED_SUPER:
			return DEVICE_SPEED_SUPER;
		case USBIP_SPEED_SUPER_PLUS:
			return DEVICE_SPEED_SUPER_PLUS;
		default:
			return DEVICE_SPEED_UNKNOWN;
	}
}

/* ------------------------------------------------------------------------------------------ */
/* configuration descriptors */

#define USB_DT_CONFIG 0x02
#define USB_DT_INTERFACE 0x04
#define USB_DT_ENDPOINT 0x05

void usbip_config_free(USBIP_CONFIG_DESC* config)
{
	if (!config)
		return;
	free(config->altsettings);
	memset(config, 0, sizeof(*config));
}

BOOL usbip_config_parse(const BYTE* data, size_t length, USBIP_CONFIG_DESC* config)
{
	WINPR_ASSERT(config);
	memset(config, 0, sizeof(*config));

	if (!data || (length < 9) || (data[0] < 9) || (data[1] != USB_DT_CONFIG))
		return FALSE;

	config->wTotalLength = (UINT16)(data[2] | (data[3] << 8));
	config->bNumInterfaces = data[4];
	config->bConfigurationValue = data[5];
	config->bmAttributes = data[7];
	if (config->wTotalLength < data[0])
		return FALSE;

	/* only what the descriptor claims, never more than was read */
	const size_t total = (config->wTotalLength < length) ? config->wTotalLength : length;

	/* count the interface descriptors first: one allocation */
	size_t count = 0;
	for (size_t at = data[0]; at < total;)
	{
		if ((total - at < 2) || (data[at] < 2) || (data[at] > total - at))
			return FALSE;
		if (data[at + 1] == USB_DT_INTERFACE)
			count++;
		at += data[at];
	}
	if (count > USBIP_MAX_ALTSETTINGS)
		return FALSE;

	if (count > 0)
	{
		config->altsettings = calloc(count, sizeof(USBIP_ALTSETTING_DESC));
		if (!config->altsettings)
			return FALSE;
	}

	USBIP_ALTSETTING_DESC* current = nullptr;
	for (size_t at = data[0]; at < total; at += data[at])
	{
		const BYTE* d = &data[at];
		const BYTE len = d[0];
		switch (d[1])
		{
			case USB_DT_INTERFACE:
				if (len < 9)
					goto fail;
				WINPR_ASSERT(config->numAltsettings < count);
				current = &config->altsettings[config->numAltsettings++];
				current->bInterfaceNumber = d[2];
				current->bAlternateSetting = d[3];
				current->bInterfaceClass = d[5];
				current->bInterfaceSubClass = d[6];
				current->bInterfaceProtocol = d[7];
				break;

			case USB_DT_ENDPOINT:
				if (len < 7)
					goto fail;
				/* an endpoint before any interface belongs to none: skipped */
				if (current && (current->bNumEndpoints < USBIP_MAX_ENDPOINTS))
				{
					USBIP_ENDPOINT_DESC* ep = &current->endpoints[current->bNumEndpoints++];
					ep->bEndpointAddress = d[2];
					ep->bmAttributes = d[3];
					ep->wMaxPacketSize = (UINT16)(d[4] | (d[5] << 8));
					ep->bInterval = d[6];
				}
				break;

			default:
				break; /* class specific, IAD, ...: not needed for pipes */
		}
	}
	return TRUE;

fail:
	usbip_config_free(config);
	return FALSE;
}

const USBIP_ALTSETTING_DESC* usbip_config_find_altsetting(const USBIP_CONFIG_DESC* config,
                                                          BYTE bInterfaceNumber,
                                                          BYTE bAlternateSetting)
{
	if (!config)
		return nullptr;
	for (size_t i = 0; i < config->numAltsettings; i++)
	{
		const USBIP_ALTSETTING_DESC* alt = &config->altsettings[i];
		if ((alt->bInterfaceNumber == bInterfaceNumber) &&
		    (alt->bAlternateSetting == bAlternateSetting))
			return alt;
	}
	return nullptr;
}

size_t usbip_config_count_altsettings(const USBIP_CONFIG_DESC* config, BYTE bInterfaceNumber)
{
	size_t n = 0;
	if (!config)
		return 0;
	for (size_t i = 0; i < config->numAltsettings; i++)
	{
		if (config->altsettings[i].bInterfaceNumber == bInterfaceNumber)
			n++;
	}
	return n;
}
