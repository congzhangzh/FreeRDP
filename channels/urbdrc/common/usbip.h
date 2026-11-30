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

#ifndef FREERDP_CHANNEL_URBDRC_COMMON_USBIP_H
#define FREERDP_CHANNEL_URBDRC_COMMON_USBIP_H

/*
 * The USB/IP protocol of Linux's drivers/usb/usbip (Documentation/usb/usbip_protocol.rst),
 * version 1.1.1: every field big-endian.
 *
 *  - The operations (OP_*): an 8-byte header {version, code, status}; a device is described by
 *    the 312-byte struct usbip_usb_device. OP_REQ_DEVLIST lists the exported devices,
 *    OP_REQ_IMPORT <busid> takes one, and the TCP connection then carries only that device.
 *  - The commands on an imported device: a 48-byte header (20 bytes common, 28 per command),
 *    then the data: CMD_SUBMIT carries the OUT data, RET_SUBMIT the IN data, and both carry the
 *    16-byte isochronous packet descriptors after it.
 *
 * Plain byte arrays only: no sockets, no stream, no log, so a unit test needs nothing else.
 */

#include <winpr/wtypes.h>
#include <freerdp/api.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define USBIP_VERSION 0x0111
#define USBIP_DEFAULT_PORT 3240

/* operations */
#define USBIP_OP_REQ_DEVLIST 0x8005
#define USBIP_OP_REP_DEVLIST 0x0005
#define USBIP_OP_REQ_IMPORT 0x8003
#define USBIP_OP_REP_IMPORT 0x0003
#define USBIP_OP_HEADER_LENGTH 8
#define USBIP_OP_STATUS_OK 0

#define USBIP_PATH_SIZE 256
#define USBIP_BUSID_SIZE 32
#define USBIP_USB_DEVICE_LENGTH 312  /* struct usbip_usb_device */
#define USBIP_USB_INTERFACE_LENGTH 4 /* struct usbip_usb_interface, after a DEVLIST device */

/* commands */
#define USBIP_CMD_SUBMIT 0x0001
#define USBIP_CMD_UNLINK 0x0002
#define USBIP_RET_SUBMIT 0x0003
#define USBIP_RET_UNLINK 0x0004
#define USBIP_DIR_OUT 0
#define USBIP_DIR_IN 1
#define USBIP_HEADER_LENGTH 48
#define USBIP_ISO_PACKET_LENGTH 16
#define USBIP_MAX_ISO_PACKETS 1024 /* Linux's USBIP_MAX_ISO_PACKETS */

/* number_of_packets of a transfer that is not isochronous; a receiver takes 0 and
 * 0xFFFFFFFF alike (older Linux sends 0) */
#define USBIP_NON_ISO_PACKETS 0
#define USBIP_IS_ISO_PACKETS(n) (((n) != 0) && ((n) != 0xFFFFFFFFu))

/* transfer_flags: Linux's URB_* (include/linux/usb.h) */
#define USBIP_URB_SHORT_NOT_OK 0x0001
#define USBIP_URB_ISO_ASAP 0x0002
#define USBIP_URB_ZERO_PACKET 0x0040
#define USBIP_URB_DIR_IN 0x0200

/* speed: Linux's enum usb_device_speed */
#define USBIP_SPEED_UNKNOWN 0
#define USBIP_SPEED_LOW 1
#define USBIP_SPEED_FULL 2
#define USBIP_SPEED_HIGH 3
#define USBIP_SPEED_WIRELESS 4
#define USBIP_SPEED_SUPER 5
#define USBIP_SPEED_SUPER_PLUS 6

/* the status of a RET_SUBMIT / RET_UNLINK is a negative errno of Linux, whatever the host's
 * own errno numbers are (they differ on Windows) */
#define USBIP_ENOENT 2
#define USBIP_ENOMEM 12
#define USBIP_EXDEV 18
#define USBIP_ENODEV 19
#define USBIP_EINVAL 22
#define USBIP_EPIPE 32
#define USBIP_ENOSR 63
#define USBIP_ECOMM 70
#define USBIP_EPROTO 71
#define USBIP_EOVERFLOW 75
#define USBIP_EILSEQ 84
#define USBIP_ECONNRESET 104
#define USBIP_ESHUTDOWN 108
#define USBIP_ETIMEDOUT 110
#define USBIP_EINPROGRESS 115
#define USBIP_EREMOTEIO 121

	/** One 48-byte command header, every field of every command; usbip_header_write writes
	 *  the ones of h->command and zeroes the rest. */
	typedef struct
	{
		/* usbip_header_basic */
		UINT32 command;
		UINT32 seqnum;
		UINT32 devid;
		UINT32 direction;
		UINT32 ep;
		/* CMD_SUBMIT */
		UINT32 transfer_flags;
		UINT32 transfer_buffer_length;
		UINT32 interval;
		BYTE setup[8];
		/* CMD_SUBMIT and RET_SUBMIT */
		INT32 start_frame;
		UINT32 number_of_packets;
		/* RET_SUBMIT and RET_UNLINK */
		INT32 status;
		/* RET_SUBMIT */
		UINT32 actual_length;
		INT32 error_count;
		/* CMD_UNLINK */
		UINT32 unlink_seqnum;
	} USBIP_HEADER;

	/** struct usbip_iso_packet_descriptor */
	typedef struct
	{
		UINT32 offset;
		UINT32 length;
		UINT32 actual_length;
		INT32 status;
	} USBIP_ISO_PACKET;

	/** struct usbip_usb_device, as DEVLIST and IMPORT describe a device */
	typedef struct
	{
		char path[USBIP_PATH_SIZE + 1];   /* NUL terminated here */
		char busid[USBIP_BUSID_SIZE + 1]; /* NUL terminated here */
		UINT32 busnum;
		UINT32 devnum;
		UINT32 speed;
		UINT16 idVendor;
		UINT16 idProduct;
		UINT16 bcdDevice;
		BYTE bDeviceClass;
		BYTE bDeviceSubClass;
		BYTE bDeviceProtocol;
		BYTE bConfigurationValue;
		BYTE bNumConfigurations;
		BYTE bNumInterfaces;
	} USBIP_USB_DEVICE;

	/* big-endian, byte by byte: no alignment, no host order */
	FREERDP_LOCAL void usbip_put16(BYTE* p, UINT16 v);
	FREERDP_LOCAL void usbip_put32(BYTE* p, UINT32 v);
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT16 usbip_get16(const BYTE* p);
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32 usbip_get32(const BYTE* p);

	/** The 48 bytes of h; FALSE for a command it does not know */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL usbip_header_write(BYTE out[USBIP_HEADER_LENGTH],
	                                                           const USBIP_HEADER* h);

	/** The fields of the 48 bytes; FALSE for a command it does not know */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL usbip_header_read(const BYTE in[USBIP_HEADER_LENGTH],
	                                                          USBIP_HEADER* h);

	FREERDP_LOCAL void usbip_iso_packet_write(BYTE out[USBIP_ISO_PACKET_LENGTH],
	                                          const USBIP_ISO_PACKET* p);
	FREERDP_LOCAL void usbip_iso_packet_read(const BYTE in[USBIP_ISO_PACKET_LENGTH],
	                                         USBIP_ISO_PACKET* p);

	/** OP_REQ_* / OP_REP_* common header: version, code, status */
	FREERDP_LOCAL void usbip_op_header_write(BYTE out[USBIP_OP_HEADER_LENGTH], UINT16 code,
	                                         UINT32 status);
	FREERDP_LOCAL void usbip_op_header_read(const BYTE in[USBIP_OP_HEADER_LENGTH], UINT16* version,
	                                        UINT16* code, UINT32* status);

	/** OP_REQ_IMPORT: the op header and the busid, NUL padded (40 bytes); FALSE if the busid
	 *  does not fit */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL
	usbip_op_import_write(BYTE out[USBIP_OP_HEADER_LENGTH + USBIP_BUSID_SIZE], const char* busid);

	/** struct usbip_usb_device from length bytes (at least USBIP_USB_DEVICE_LENGTH). FALSE when
	 *  too short, or when the busid is empty or not printable ASCII (it names the device on the
	 *  command line and in the log) */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL usbip_usb_device_read(const BYTE* in, size_t length,
	                                                              USBIP_USB_DEVICE* dev);

	/** The other way (tests, a server) */
	FREERDP_LOCAL void usbip_usb_device_write(BYTE out[USBIP_USB_DEVICE_LENGTH],
	                                          const USBIP_USB_DEVICE* dev);

	/** A TS_URB's USBD_STATUS (and the HRESULT of its completion) as a USB/IP status, for a
	 *  RET_SUBMIT: success, a stall, a cancel; anything else is a protocol error */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL INT32 usbip_status_from_usbd(UINT32 usbdStatus,
	                                                                INT32 hResult);

	/** A RET_SUBMIT's status (or an iso packet's) as a USBD_STATUS ([MS-RDPEUSB] 2.2.9.1.2) */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32 usbip_status_to_usbd(INT32 status);

	/** usb_device_speed as urbdrc's enum device_speed (urbdrc_types.h) */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL UINT32 usbip_speed_to_device_speed(UINT32 speed);

	/* ---------------------------------------------------------------------------------------- */
	/* USB descriptors, for a backend that reads them over the wire (no libusb to parse them) */

#define USBIP_MAX_ENDPOINTS 32
#define USBIP_MAX_ALTSETTINGS 128

	typedef struct
	{
		BYTE bEndpointAddress;
		BYTE bmAttributes;
		UINT16 wMaxPacketSize;
		BYTE bInterval;
	} USBIP_ENDPOINT_DESC;

	typedef struct
	{
		BYTE bInterfaceNumber;
		BYTE bAlternateSetting;
		BYTE bInterfaceClass;
		BYTE bInterfaceSubClass;
		BYTE bInterfaceProtocol;
		BYTE bNumEndpoints; /* those parsed, at most USBIP_MAX_ENDPOINTS */
		USBIP_ENDPOINT_DESC endpoints[USBIP_MAX_ENDPOINTS];
	} USBIP_ALTSETTING_DESC;

	/** A configuration descriptor with everything after it, parsed */
	typedef struct
	{
		UINT16 wTotalLength;
		BYTE bNumInterfaces; /* the descriptor's own */
		BYTE bConfigurationValue;
		BYTE bmAttributes;
		size_t numAltsettings;
		USBIP_ALTSETTING_DESC* altsettings; /* numAltsettings, in descriptor order */
	} USBIP_CONFIG_DESC;

	/** Parses a full configuration descriptor (wTotalLength bytes). Bounds checked: a
	 *  descriptor running past the end, a bLength < 2 or too short for its type fails; unknown
	 *  descriptors (class specific, IADs) are skipped. Free with usbip_config_free. */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL usbip_config_parse(const BYTE* data, size_t length,
	                                                           USBIP_CONFIG_DESC* config);
	FREERDP_LOCAL void usbip_config_free(USBIP_CONFIG_DESC* config);

	WINPR_ATTR_NODISCARD FREERDP_LOCAL const USBIP_ALTSETTING_DESC*
	usbip_config_find_altsetting(const USBIP_CONFIG_DESC* config, BYTE bInterfaceNumber,
	                             BYTE bAlternateSetting);

	/** How many altsettings interface bInterfaceNumber has */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL size_t
	usbip_config_count_altsettings(const USBIP_CONFIG_DESC* config, BYTE bInterfaceNumber);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CHANNEL_URBDRC_COMMON_USBIP_H */
