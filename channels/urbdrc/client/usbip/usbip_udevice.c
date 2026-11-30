/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RemoteFX USB Redirection: a device of a local USB/IP server (usbipd-win)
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
 * The USB/IP *client* side (what Linux's vhci-hcd does), for one imported device:
 *
 *  - one TCP connection to 127.0.0.1 per device, OP_REQ_IMPORT on it, then USBIP_CMD_SUBMIT /
 *    USBIP_CMD_UNLINK out and USBIP_RET_SUBMIT / USBIP_RET_UNLINK in;
 *  - every request waits in `pending` under its seqnum; one receiver thread reads the answers
 *    and is the only one that takes a request out of the list (a sync request is freed by its
 *    waiter after the receiver marked it done, everything else by the receiver), so a pointer
 *    from the list stays valid while the receiver reads its data without the lock;
 *  - sync operations (control transfers: descriptors, device text, select configuration and
 *    interface, ...) wait on an event with the timeout urbdrc gives; on a timeout the request is
 *    abandoned (the receiver drops its answer) and unlinked;
 *  - bulk, interrupt and isochronous transfers complete through urbdrc's callback, as libusb's
 *    func_bulk_transfer_cb and func_iso_callback do;
 *  - the server closing the connection completes every pending request with
 *    USBD_STATUS_DEVICE_GONE and wakes the device manager, which retracts the device (the
 *    receiver thread cannot: freeing a device joins that thread).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <winpr/assert.h>
#include <winpr/cast.h>
#include <winpr/collections.h>
#include <winpr/string.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include "usbip_udevice.h"
#include "msusb.h"

#if defined(MSG_NOSIGNAL)
#define USBIP_SEND_FLAGS MSG_NOSIGNAL /* a closed connection is an error, not a SIGPIPE */
#else
#define USBIP_SEND_FLAGS 0
#endif

#define USBIP_SHUT_BOTH 2 /* SD_BOTH on Windows, SHUT_RDWR elsewhere */

#define USBIP_OP_TIMEOUT_MS 5000    /* DEVLIST / IMPORT answers */
#define USBIP_SEND_TIMEOUT_MS 10000 /* a server that stops reading: the device is gone */
#define USBIP_DESCRIPTOR_TIMEOUT 1000
#define USBIP_MAX_TRANSFER (16u * 1024u * 1024u) /* one transfer, either way */
#define USBIP_MAX_DEVLIST 256
#define USBIP_MAX_CONFIGS 8

#define USB_REQ_GET_STATUS 0x00
#define USB_REQ_CLEAR_FEATURE 0x01
#define USB_REQ_SET_FEATURE 0x03
#define USB_REQ_GET_DESCRIPTOR 0x06
#define USB_REQ_SET_CONFIGURATION 0x09
#define USB_REQ_SET_INTERFACE 0x0B
#define USB_DT_DEVICE 0x01
#define USB_DT_CONFIG 0x02
#define USB_DT_STRING 0x03
#define USB_ENDPOINT_HALT 0x00
#define USB_PORT_FEAT_RESET 0x04
#define USB_CLASS_PER_INTERFACE 0x00
#define USB_CLASS_COMM 0x02

#define BASIC_STATE_FUNC_DEFINED(_arg, _type)             \
	WINPR_ATTR_NODISCARD                                  \
	static _type udev_get_##_arg(IUDEVICE* idev)          \
	{                                                     \
		UDEVICE* pdev = (UDEVICE*)idev;                   \
		return pdev->_arg;                                \
	}                                                     \
	static void udev_set_##_arg(IUDEVICE* idev, _type _t) \
	{                                                     \
		UDEVICE* pdev = (UDEVICE*)idev;                   \
		pdev->_arg = _t;                                  \
	}

#define BASIC_POINT_FUNC_DEFINED(_arg, _type)               \
	WINPR_ATTR_NODISCARD                                    \
	static _type udev_get_p_##_arg(IUDEVICE* idev)          \
	{                                                       \
		UDEVICE* pdev = (UDEVICE*)idev;                     \
		return pdev->_arg;                                  \
	}                                                       \
	static void udev_set_p_##_arg(IUDEVICE* idev, _type _t) \
	{                                                       \
		UDEVICE* pdev = (UDEVICE*)idev;                     \
		pdev->_arg = _t;                                    \
	}

#define BASIC_STATE_FUNC_REGISTER(_arg, _dev) \
	_dev->iface.get_##_arg = udev_get_##_arg; \
	(_dev)->iface.set_##_arg = udev_set_##_arg

typedef enum
{
	USBIP_REQ_SYNC,
	USBIP_REQ_BULK, /* bulk or interrupt */
	USBIP_REQ_ISO
} USBIP_REQ_KIND;

typedef struct
{
	UINT32 seqnum;
	UINT32 unlinkSeqnum; /* the CMD_UNLINK's, 0 while none was sent */
	UINT32 requestId;    /* urbdrc's RequestId (31 bits), what CANCEL_REQUEST names */
	USBIP_REQ_KIND kind;
	BYTE endpoint; /* the address, with its direction bit */
	BOOL in;
	UINT32 length; /* the buffer the request asked for */

	/* USBIP_REQ_SYNC */
	HANDLE event;
	BOOL done;
	BOOL abandoned; /* the waiter timed out: the receiver frees it */
	BYTE* buffer;   /* the waiter's IN buffer; nullptr once abandoned */
	INT32 status;
	UINT32 actual;

	/* USBIP_REQ_BULK, USBIP_REQ_ISO */
	GENERIC_CHANNEL_CALLBACK* callback;
	t_isoch_transfer_cb cb;
	UINT32 MessageId;
	BOOL noAck;
	int transferDir;
	UINT32 StartFrame;
	UINT32 ErrorCount;
	UINT32 numberOfPackets;
} USBIP_REQUEST;

typedef struct
{
	BYTE bLength;
	BYTE bDescriptorType;
	UINT16 bcdUSB;
	BYTE bDeviceClass;
	BYTE bDeviceSubClass;
	BYTE bDeviceProtocol;
	BYTE bMaxPacketSize0;
	UINT16 idVendor;
	UINT16 idProduct;
	UINT16 bcdDevice;
	BYTE iManufacturer;
	BYTE iProduct;
	BYTE iSerialNumber;
	BYTE bNumConfigurations;
} USBIP_DEVICE_DESC;

typedef struct
{
	IUDEVICE iface;

	void* udev;
	void* prev;
	void* next;

	UINT32 UsbDevice;     /* An unique interface ID */
	UINT32 ReqCompletion; /* An unique interface ID */
	IWTSVirtualChannelManager* channelManager;
	UINT32 channelID;
	GENERIC_CHANNEL_CALLBACK* channelCallback;
	UINT16 status;
	BYTE bus_number;
	BYTE dev_number;
	char path[17];
	UINT8 port_number;
	int isCompositeDevice;
	MSUSB_CONFIG_DESCRIPTOR* MsConfig;

	URBDRC_PLUGIN* urbdrc;

	/* USB/IP */
	USBIP_USB_DEVICE info; /* OP_REP_IMPORT's */
	UINT32 devid;
	SOCKET sock;
	HANDLE thread;
	HANDLE wakeup;             /* the device manager's: set when the device goes */
	CRITICAL_SECTION lock;     /* pending, nextSeqnum, gone, closing */
	CRITICAL_SECTION sendLock; /* one command (header, data, iso descriptors) at a time */
	BOOL locksInitialized;
	wArrayList* pending; /* USBIP_REQUEST* */
	UINT32 nextSeqnum;
	BOOL gone;
	BOOL closing;

	/* descriptors, read once at import */
	USBIP_DEVICE_DESC devDescriptor;
	USBIP_CONFIG_DESC configs[USBIP_MAX_CONFIGS];
	size_t numConfigs;
	const USBIP_CONFIG_DESC* active; /* the selected configuration, nullptr when unconfigured */
} UDEVICE;

static void request_free(USBIP_REQUEST* req)
{
	if (!req)
		return;
	if (req->event)
		(void)CloseHandle(req->event);
	free(req);
}

/* ------------------------------------------------------------------------------------------ */
/* sockets */

BOOL usbip_udev_sockets_init(void)
{
	WSADATA wsaData = WINPR_C_ARRAY_INIT;
	return WSAStartup(MAKEWORD(2, 2), &wsaData) == 0;
}

void usbip_udev_sockets_cleanup(void)
{
	(void)WSACleanup();
}

static BOOL sock_interrupted(void)
{
#if defined(_WIN32)
	return FALSE;
#else
	return errno == EINTR;
#endif
}

WINPR_ATTR_NODISCARD
static BOOL sock_send_all(SOCKET s, const BYTE* data, size_t length)
{
	while (length > 0)
	{
		const int chunk = (length > INT32_MAX) ? INT32_MAX : (int)length;
		const int n = _send(s, (const char*)data, chunk, USBIP_SEND_FLAGS);
		if (n <= 0)
		{
			if ((n < 0) && sock_interrupted())
				continue;
			return FALSE;
		}
		data += n;
		length -= (size_t)n;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL sock_recv_all(SOCKET s, BYTE* data, size_t length)
{
	while (length > 0)
	{
		const int chunk = (length > INT32_MAX) ? INT32_MAX : (int)length;
		const int n = _recv(s, (char*)data, chunk, 0);
		if (n <= 0)
		{
			if ((n < 0) && sock_interrupted())
				continue;
			return FALSE; /* closed, reset or timed out */
		}
		data += n;
		length -= (size_t)n;
	}
	return TRUE;
}

/* reads and drops length bytes */
WINPR_ATTR_NODISCARD
static BOOL sock_skip(SOCKET s, size_t length)
{
	BYTE scratch[512];
	while (length > 0)
	{
		const size_t chunk = (length > sizeof(scratch)) ? sizeof(scratch) : length;
		if (!sock_recv_all(s, scratch, chunk))
			return FALSE;
		length -= chunk;
	}
	return TRUE;
}

static void sock_set_timeouts(SOCKET s, UINT32 recvMs, UINT32 sendMs)
{
#if defined(_WIN32)
	const DWORD rtv = recvMs;
	const DWORD stv = sendMs;
#else
	const struct timeval rtv = { .tv_sec = (time_t)(recvMs / 1000),
		                         .tv_usec = (suseconds_t)((recvMs % 1000) * 1000) };
	const struct timeval stv = { .tv_sec = (time_t)(sendMs / 1000),
		                         .tv_usec = (suseconds_t)((sendMs % 1000) * 1000) };
#endif
	if ((_setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&rtv, sizeof(rtv)) != 0) ||
	    (_setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&stv, sizeof(stv)) != 0))
		WLog_DBG(TAG, "USB/IP: socket timeouts not set [%d]", WSAGetLastError());
}

/* A TCP connection to the USB/IP server on this computer: 127.0.0.1 only (see
 * USBIP_UDEV_HOST), with TCP_NODELAY (every URB is a small message that waits for its answer) */
WINPR_ATTR_NODISCARD
static SOCKET usbip_connect(URBDRC_PLUGIN* urbdrc, UINT16 port)
{
	WINPR_ASSERT(urbdrc);

	SOCKET s = _socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP: socket() failed [%d]", WSAGetLastError());
		return INVALID_SOCKET;
	}

	struct sockaddr_in addr = WINPR_C_ARRAY_INIT;
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

	if (_connect(s, (const struct sockaddr*)&addr, sizeof(addr)) != 0)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR,
		           "USB/IP: no server on %s:%" PRIu16 " [%d] (is usbipd running?)", USBIP_UDEV_HOST,
		           port, WSAGetLastError());
		(void)closesocket(s);
		return INVALID_SOCKET;
	}

	int one = 1;
	if (_setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one)) != 0)
		WLog_Print(urbdrc->log, WLOG_DEBUG, "USB/IP: TCP_NODELAY not set [%d]", WSAGetLastError());
	sock_set_timeouts(s, USBIP_OP_TIMEOUT_MS, USBIP_OP_TIMEOUT_MS);
	return s;
}

/* an OP_REP_* header: the code asked for, status 0 */
WINPR_ATTR_NODISCARD
static BOOL usbip_op_reply(URBDRC_PLUGIN* urbdrc, SOCKET s, UINT16 expected, const char* what)
{
	BYTE header[USBIP_OP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	if (!sock_recv_all(s, header, sizeof(header)))
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP %s: no answer", what);
		return FALSE;
	}

	UINT16 version = 0;
	UINT16 code = 0;
	UINT32 status = 0;
	usbip_op_header_read(header, &version, &code, &status);
	if (code != expected)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP %s: answer 0x%04" PRIx16 ", not 0x%04" PRIx16,
		           what, code, expected);
		return FALSE;
	}
	if (version != USBIP_VERSION)
		WLog_Print(urbdrc->log, WLOG_DEBUG, "USB/IP %s: server version 0x%04" PRIx16, what,
		           version);
	if (status != USBIP_OP_STATUS_OK)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP %s: refused (status %" PRIu32 ")", what,
		           status);
		return FALSE;
	}
	return TRUE;
}

BOOL usbip_udev_devlist(URBDRC_PLUGIN* urbdrc, UINT16 port, USBIP_USB_DEVICE** devices,
                        size_t* count)
{
	WINPR_ASSERT(urbdrc);
	WINPR_ASSERT(devices);
	WINPR_ASSERT(count);

	*devices = nullptr;
	*count = 0;

	SOCKET s = usbip_connect(urbdrc, port);
	if (s == INVALID_SOCKET)
		return FALSE;

	BOOL rc = FALSE;
	USBIP_USB_DEVICE* list = nullptr;
	size_t valid = 0;
	BYTE request[USBIP_OP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	usbip_op_header_write(request, USBIP_OP_REQ_DEVLIST, USBIP_OP_STATUS_OK);
	if (!sock_send_all(s, request, sizeof(request)) ||
	    !usbip_op_reply(urbdrc, s, USBIP_OP_REP_DEVLIST, "OP_REQ_DEVLIST"))
		goto out;

	BYTE nbuf[4] = WINPR_C_ARRAY_INIT;
	if (!sock_recv_all(s, nbuf, sizeof(nbuf)))
		goto out;
	const UINT32 n = usbip_get32(nbuf);
	if (n > USBIP_MAX_DEVLIST)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR,
		           "USB/IP OP_REP_DEVLIST: %" PRIu32 " devices, at most %d", n, USBIP_MAX_DEVLIST);
		goto out;
	}
	if (n > 0)
	{
		list = calloc(n, sizeof(USBIP_USB_DEVICE));
		if (!list)
			goto out;
	}

	for (UINT32 i = 0; i < n; i++)
	{
		BYTE raw[USBIP_USB_DEVICE_LENGTH] = WINPR_C_ARRAY_INIT;
		if (!sock_recv_all(s, raw, sizeof(raw)))
			goto out;
		USBIP_USB_DEVICE* dev = &list[valid];
		const BOOL ok = usbip_usb_device_read(raw, sizeof(raw), dev);
		/* each device is followed by its interfaces (class, subclass, protocol, padding) */
		if (!sock_skip(s, (size_t)dev->bNumInterfaces * USBIP_USB_INTERFACE_LENGTH))
			goto out;
		if (ok)
			valid++;
		else
			WLog_Print(urbdrc->log, WLOG_WARN,
			           "USB/IP OP_REP_DEVLIST: a device without a valid "
			           "busid, skipped");
	}

	*devices = list;
	*count = valid;
	list = nullptr;
	rc = TRUE;

out:
	free(list);
	(void)closesocket(s);
	return rc;
}

/* OP_REQ_IMPORT on a new connection: pdev->sock carries the device from now on */
WINPR_ATTR_NODISCARD
static BOOL usbip_import(UDEVICE* pdev, UINT16 port, const char* busid)
{
	URBDRC_PLUGIN* urbdrc = pdev->urbdrc;
	BYTE request[USBIP_OP_HEADER_LENGTH + USBIP_BUSID_SIZE] = WINPR_C_ARRAY_INIT;
	if (!usbip_op_import_write(request, busid))
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP: invalid busid \"%s\"", busid);
		return FALSE;
	}

	pdev->sock = usbip_connect(urbdrc, port);
	if (pdev->sock == INVALID_SOCKET)
		return FALSE;

	if (!sock_send_all(pdev->sock, request, sizeof(request)) ||
	    !usbip_op_reply(urbdrc, pdev->sock, USBIP_OP_REP_IMPORT, "OP_REQ_IMPORT"))
	{
		WLog_Print(urbdrc->log, WLOG_ERROR,
		           "USB/IP: device %s was not imported (not shared, or attached elsewhere?)",
		           busid);
		return FALSE;
	}

	BYTE raw[USBIP_USB_DEVICE_LENGTH] = WINPR_C_ARRAY_INIT;
	if (!sock_recv_all(pdev->sock, raw, sizeof(raw)) ||
	    !usbip_usb_device_read(raw, sizeof(raw), &pdev->info))
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP OP_REP_IMPORT %s: no valid device", busid);
		return FALSE;
	}
	if (strcmp(pdev->info.busid, busid) != 0)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP OP_REP_IMPORT: asked for %s, got %s", busid,
		           pdev->info.busid);
		return FALSE;
	}

	pdev->devid = (pdev->info.busnum << 16) | (pdev->info.devnum & 0xFFFF);
	/* the receiver waits as long as it takes; a send that cannot go out means the device is gone */
	sock_set_timeouts(pdev->sock, 0, USBIP_SEND_TIMEOUT_MS);
	return TRUE;
}

/* the connection goes down: the receiver ends and completes everything still pending */
static void usbip_break(UDEVICE* pdev)
{
	if (pdev->sock != INVALID_SOCKET)
		(void)_shutdown(pdev->sock, USBIP_SHUT_BOTH);
}

/* ------------------------------------------------------------------------------------------ */
/* requests */

/* under pdev->lock */
static UINT32 next_seqnum(UDEVICE* pdev)
{
	pdev->nextSeqnum++;
	if (pdev->nextSeqnum == 0)
		pdev->nextSeqnum = 1;
	return pdev->nextSeqnum;
}

/* under pdev->lock */
WINPR_ATTR_NODISCARD
static USBIP_REQUEST* find_request(UDEVICE* pdev, UINT32 seqnum, BOOL unlink, size_t* index)
{
	const size_t count = ArrayList_Count(pdev->pending);
	for (size_t i = 0; i < count; i++)
	{
		USBIP_REQUEST* req = ArrayList_GetItem(pdev->pending, i);
		if (req && ((unlink ? req->unlinkSeqnum : req->seqnum) == seqnum))
		{
			if (index)
				*index = i;
			return req;
		}
	}
	return nullptr;
}

/* Queues req and sends its CMD_SUBMIT (h without seqnum, devid), the OUT data and the iso
 * descriptors. TRUE: req is pending and the receiver completes it, also when the send failed
 * (that breaks the connection). FALSE: the device is gone or out of memory, req was not queued */
WINPR_ATTR_NODISCARD
static BOOL usbip_submit(UDEVICE* pdev, USBIP_REQUEST* req, USBIP_HEADER* h, const BYTE* outData,
                         UINT32 outLength, const BYTE* iso, size_t isoLength)
{
	EnterCriticalSection(&pdev->lock);
	if (pdev->gone || pdev->closing)
	{
		LeaveCriticalSection(&pdev->lock);
		return FALSE;
	}
	req->seqnum = next_seqnum(pdev);
	if (!ArrayList_Append(pdev->pending, req))
	{
		LeaveCriticalSection(&pdev->lock);
		return FALSE;
	}
	LeaveCriticalSection(&pdev->lock);

	h->command = USBIP_CMD_SUBMIT;
	h->seqnum = req->seqnum;
	h->devid = pdev->devid;

	BYTE header[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	BOOL ok = usbip_header_write(header, h);

	EnterCriticalSection(&pdev->sendLock);
	ok = ok && sock_send_all(pdev->sock, header, sizeof(header));
	if (ok && outData && (outLength > 0))
		ok = sock_send_all(pdev->sock, outData, outLength);
	if (ok && iso && (isoLength > 0))
		ok = sock_send_all(pdev->sock, iso, isoLength);
	LeaveCriticalSection(&pdev->sendLock);

	if (!ok)
	{
		WLog_Print(pdev->urbdrc->log, WLOG_ERROR, "USB/IP %s: CMD_SUBMIT failed, device gone",
		           pdev->info.busid);
		usbip_break(pdev);
	}
	return TRUE;
}

static void usbip_send_unlink(UDEVICE* pdev, UINT32 unlinkSeqnum, UINT32 victim)
{
	BYTE header[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	const USBIP_HEADER h = { .command = USBIP_CMD_UNLINK,
		                     .seqnum = unlinkSeqnum,
		                     .devid = pdev->devid,
		                     .unlink_seqnum = victim };
	if (!usbip_header_write(header, &h))
		return;

	EnterCriticalSection(&pdev->sendLock);
	const BOOL ok = sock_send_all(pdev->sock, header, sizeof(header));
	LeaveCriticalSection(&pdev->sendLock);
	if (!ok)
		usbip_break(pdev);
}

/* A sync transfer: waits for its RET_SUBMIT up to timeout ms (0: no limit). Returns the USB/IP
 * status (a negative errno of Linux: -USBIP_ETIMEDOUT, -USBIP_ENODEV when the device is gone) */
WINPR_ATTR_NODISCARD
static INT32 usbip_sync_transfer(UDEVICE* pdev, BYTE endpoint, BOOL in, const BYTE setup[8],
                                 BYTE* buffer, UINT32 length, UINT32 timeout, UINT32* actual)
{
	WINPR_ASSERT(pdev);
	WINPR_ASSERT(actual);
	*actual = 0;

	if (length > USBIP_MAX_TRANSFER)
		return -USBIP_EINVAL;

	USBIP_REQUEST* req = calloc(1, sizeof(USBIP_REQUEST));
	if (!req)
		return -USBIP_ENOMEM;
	req->kind = USBIP_REQ_SYNC;
	req->endpoint = endpoint;
	req->in = in;
	req->length = length;
	req->buffer = in ? buffer : nullptr;
	req->event = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (!req->event)
	{
		request_free(req);
		return -USBIP_ENOMEM;
	}

	USBIP_HEADER h = WINPR_C_ARRAY_INIT;
	h.direction = in ? USBIP_DIR_IN : USBIP_DIR_OUT;
	h.ep = endpoint & 0x0F;
	h.transfer_flags = in ? USBIP_URB_DIR_IN : 0;
	h.transfer_buffer_length = length;
	h.number_of_packets = USBIP_NON_ISO_PACKETS;
	if (setup)
		memcpy(h.setup, setup, sizeof(h.setup));

	if (!usbip_submit(pdev, req, &h, in ? nullptr : buffer, in ? 0 : length, nullptr, 0))
	{
		request_free(req);
		return -USBIP_ENODEV;
	}

	(void)WaitForSingleObject(req->event, (timeout > 0) ? timeout : INFINITE);

	EnterCriticalSection(&pdev->lock);
	if (req->done)
	{
		/* the receiver took it out of the list */
		LeaveCriticalSection(&pdev->lock);
		const INT32 status = req->status;
		*actual = req->actual;
		request_free(req);
		return status;
	}

	/* timed out: from now on the receiver drops the answer and frees req */
	req->abandoned = TRUE;
	req->buffer = nullptr;
	const UINT32 victim = req->seqnum;
	req->unlinkSeqnum = next_seqnum(pdev);
	const UINT32 unlinkSeqnum = req->unlinkSeqnum;
	LeaveCriticalSection(&pdev->lock);

	WLog_Print(pdev->urbdrc->log, WLOG_DEBUG, "USB/IP %s: seqnum %" PRIu32 " timed out, unlinked",
	           pdev->info.busid, victim);
	usbip_send_unlink(pdev, unlinkSeqnum, victim);
	return -USBIP_ETIMEDOUT;
}

WINPR_ATTR_NODISCARD
static INT32 usbip_control(UDEVICE* pdev, BYTE bmRequestType, BYTE bRequest, UINT16 wValue,
                           UINT16 wIndex, BYTE* buffer, UINT16 wLength, UINT32 timeout,
                           UINT32* actual)
{
	const BYTE setup[8] = { bmRequestType,          bRequest,
		                    (BYTE)(wValue & 0xFF),  (BYTE)(wValue >> 8),
		                    (BYTE)(wIndex & 0xFF),  (BYTE)(wIndex >> 8),
		                    (BYTE)(wLength & 0xFF), (BYTE)(wLength >> 8) };
	return usbip_sync_transfer(pdev, 0, (bmRequestType & 0x80) != 0, setup, buffer, wLength,
	                           timeout, actual);
}

/* ------------------------------------------------------------------------------------------ */
/* completions (the receiver thread) */

/* the RDPEUSB status of a finished bulk or interrupt transfer: a transfer we cancelled completes
 * with a non error status, as libusb's func_bulk_transfer_cb reports LIBUSB_TRANSFER_CANCELLED */
static UINT32 bulk_status(const USBIP_REQUEST* req, INT32 status)
{
	if ((req->unlinkSeqnum != 0) && ((status == -USBIP_ECONNRESET) || (status == -USBIP_ENOENT)))
		return USBD_STATUS_SUCCESS;
	return usbip_status_to_usbd(status);
}

/* calls urbdrc's callback for a bulk or interrupt transfer; out holds 36 bytes of room for the
 * completion header and then the IN data; the callback owns out */
static void complete_bulk(UDEVICE* pdev, USBIP_REQUEST* req, wStream* out, UINT32 usbd,
                          UINT32 actual)
{
	const UINT32 InterfaceId =
	    ((STREAM_ID_PROXY << 30) | pdev->iface.get_ReqCompletion(&pdev->iface));
	req->cb(&pdev->iface, req->callback, out, InterfaceId, req->noAck, req->MessageId,
	        req->requestId, 0, usbd, req->StartFrame, req->ErrorCount, actual, req->transferDir);
}

/* calls urbdrc's callback for an isochronous transfer: out has room for the completion header
 * (48 bytes with TS_URB_ISOCH_TRANSFER_RESULT), the packets (12 bytes each) and the data. A
 * NoAck transfer gets no completion (libusb's func_iso_callback) */
static void complete_iso(UDEVICE* pdev, USBIP_REQUEST* req, wStream* out, UINT32 usbd,
                         UINT32 errorCount, UINT32 actual)
{
	if (req->noAck)
	{
		Stream_Free(out, TRUE);
		return;
	}
	const UINT32 InterfaceId =
	    ((STREAM_ID_PROXY << 30) | pdev->iface.get_ReqCompletion(&pdev->iface));
	req->cb(&pdev->iface, req->callback, out, InterfaceId, req->noAck, req->MessageId,
	        req->requestId, req->numberOfPackets, usbd, req->StartFrame, errorCount, actual,
	        req->transferDir);
}

/* a request that will never get a RET_SUBMIT (unlinked, or the device is gone): out of the list
 * already. Frees req, except a sync one with a waiter, which is woken */
static void complete_without_data(UDEVICE* pdev, USBIP_REQUEST* req, INT32 status)
{
	switch (req->kind)
	{
		case USBIP_REQ_SYNC:
			EnterCriticalSection(&pdev->lock);
			if (req->abandoned)
			{
				LeaveCriticalSection(&pdev->lock);
				request_free(req);
				return;
			}
			req->status = status;
			req->actual = 0;
			req->done = TRUE;
			(void)SetEvent(req->event);
			LeaveCriticalSection(&pdev->lock);
			return;

		case USBIP_REQ_BULK:
		{
			wStream* out = Stream_New(nullptr, 36);
			if (out)
				complete_bulk(pdev, req, out, bulk_status(req, status), 0);
			break;
		}

		case USBIP_REQ_ISO:
		default:
		{
			const size_t size = 48ull + 12ull * req->numberOfPackets;
			wStream* out = Stream_New(nullptr, size);
			if (out)
			{
				memset(Stream_Buffer(out), 0, size);
				complete_iso(pdev, req, out, usbip_status_to_usbd(status), 0, 0);
			}
			break;
		}
	}
	request_free(req);
}

/* RET_SUBMIT of a sync request: data (dataLength bytes, IN) into the waiter's buffer */
static void complete_sync(UDEVICE* pdev, USBIP_REQUEST* req, size_t index, const USBIP_HEADER* h,
                          const BYTE* data, UINT32 dataLength)
{
	EnterCriticalSection(&pdev->lock);
	ArrayList_RemoveAt(pdev->pending, index);
	if (req->abandoned)
	{
		LeaveCriticalSection(&pdev->lock);
		request_free(req);
		return;
	}
	if (req->in)
	{
		if (req->buffer && data && (dataLength > 0))
			memcpy(req->buffer, data, dataLength);
		req->actual = dataLength;
	}
	else
		req->actual = (h->actual_length < req->length) ? h->actual_length : req->length;
	req->status = h->status;
	req->done = TRUE;
	(void)SetEvent(req->event);
	LeaveCriticalSection(&pdev->lock);
}

/* RET_SUBMIT of an isochronous transfer: data packed (each packet's actual_length, as Linux's
 * stub sends it), then the packets' descriptors */
static void complete_iso_data(UDEVICE* pdev, USBIP_REQUEST* req, const USBIP_HEADER* h,
                              const BYTE* data, UINT32 dataLength, const BYTE* iso, UINT32 isoCount)
{
	const UINT32 n = req->numberOfPackets;
	const size_t packets = 12ull * n;
	const size_t dataAt = 48ull + packets;
	wStream* out = Stream_New(nullptr, dataAt + dataLength);
	if (!out)
	{
		request_free(req);
		return;
	}
	memset(Stream_Buffer(out), 0, dataAt);

	UINT32 usbd = usbip_status_to_usbd(h->status);
	UINT32 errorCount = req->ErrorCount;
	UINT32 index = 0; /* where the next packet's data goes in the completion */
	UINT32 src = 0;   /* where it is in what the server sent */
	BYTE* dst = Stream_Buffer(out) + dataAt;

	/* TS_URB_ISOCH_TRANSFER_RESULT's packets start 40 bytes into the completion */
	if (!Stream_SetPosition(out, 40))
	{
		Stream_Free(out, TRUE);
		request_free(req);
		return;
	}
	for (UINT32 i = 0; i < n; i++)
	{
		USBIP_ISO_PACKET p = { .status = -USBIP_EXDEV };
		if (i < isoCount)
			usbip_iso_packet_read(&iso[(size_t)i * USBIP_ISO_PACKET_LENGTH], &p);
		else
			p.actual_length = 0; /* the server answered fewer packets than asked */

		UINT32 act = p.actual_length;
		if (req->in && (act > dataLength - src))
		{
			/* more than it sent: report nothing for this packet and the rest */
			act = 0;
			p.status = -USBIP_EPROTO;
			src = dataLength;
		}
		const UINT32 pstatus = usbip_status_to_usbd(p.status);
		Stream_Write_UINT32(out, index);
		Stream_Write_UINT32(out, act);
		Stream_Write_UINT32(out, pstatus);

		if (p.status != 0)
			errorCount++;
		else if (req->in)
		{
			memcpy(&dst[index], &data[src], act);
			index += act;
		}
		else
			index += act;
		if (req->in)
			src += act;
	}

	if ((h->status == -USBIP_ECONNRESET) && (req->unlinkSeqnum != 0))
		usbd = USBD_STATUS_CANCELED;
	complete_iso(pdev, req, out, usbd, errorCount, index);
	request_free(req);
}

/* a RET_SUBMIT: FALSE on a protocol error (the connection is dropped) */
WINPR_ATTR_NODISCARD
static BOOL rx_ret_submit(UDEVICE* pdev, const USBIP_HEADER* h)
{
	URBDRC_PLUGIN* urbdrc = pdev->urbdrc;
	size_t index = 0;

	EnterCriticalSection(&pdev->lock);
	USBIP_REQUEST* req = find_request(pdev, h->seqnum, FALSE, &index);
	LeaveCriticalSection(&pdev->lock);

	/* without the request its data cannot be skipped: RET_SUBMIT has no direction (Linux's
	 * vhci-hcd drops the connection too) */
	if (!req)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP %s: RET_SUBMIT for unknown seqnum %" PRIu32,
		           pdev->info.busid, h->seqnum);
		return FALSE;
	}

	UINT32 dataLength = 0;
	if (req->in)
	{
		if (h->actual_length > req->length)
		{
			WLog_Print(urbdrc->log, WLOG_ERROR,
			           "USB/IP %s: RET_SUBMIT %" PRIu32 " carries %" PRIu32 " bytes, %" PRIu32
			           " asked",
			           pdev->info.busid, h->seqnum, h->actual_length, req->length);
			return FALSE;
		}
		dataLength = h->actual_length;
	}

	UINT32 isoCount = 0;
	if ((req->kind == USBIP_REQ_ISO) && USBIP_IS_ISO_PACKETS(h->number_of_packets))
	{
		if (h->number_of_packets > req->numberOfPackets)
		{
			WLog_Print(urbdrc->log, WLOG_ERROR,
			           "USB/IP %s: RET_SUBMIT %" PRIu32 " with %" PRIu32 " packets, %" PRIu32
			           " asked",
			           pdev->info.busid, h->seqnum, h->number_of_packets, req->numberOfPackets);
			return FALSE;
		}
		isoCount = h->number_of_packets;
	}

	switch (req->kind)
	{
		case USBIP_REQ_SYNC:
		{
			BYTE* data = nullptr;
			if (dataLength > 0)
			{
				data = malloc(dataLength);
				if (!data || !sock_recv_all(pdev->sock, data, dataLength))
				{
					free(data);
					return FALSE;
				}
			}
			complete_sync(pdev, req, index, h, data, dataLength);
			free(data);
			return TRUE;
		}

		case USBIP_REQ_BULK:
		{
			/* 36 bytes for the completion header, then the data where urbdrc expects it */
			wStream* out = Stream_New(nullptr, 36ull + dataLength);
			if (!out)
				return FALSE;
			if ((dataLength > 0) && !sock_recv_all(pdev->sock, Stream_Buffer(out) + 36, dataLength))
			{
				Stream_Free(out, TRUE);
				return FALSE;
			}

			EnterCriticalSection(&pdev->lock);
			ArrayList_RemoveAt(pdev->pending, index);
			LeaveCriticalSection(&pdev->lock);

			const UINT32 actual =
			    req->in ? dataLength
			            : ((h->actual_length < req->length) ? h->actual_length : req->length);
			complete_bulk(pdev, req, out, bulk_status(req, h->status), actual);
			request_free(req);
			return TRUE;
		}

		case USBIP_REQ_ISO:
		default:
		{
			const size_t isoLength = (size_t)isoCount * USBIP_ISO_PACKET_LENGTH;
			BYTE* payload = nullptr;
			if ((dataLength + isoLength) > 0)
			{
				payload = malloc(dataLength + isoLength);
				if (!payload || !sock_recv_all(pdev->sock, payload, dataLength + isoLength))
				{
					free(payload);
					return FALSE;
				}
			}

			EnterCriticalSection(&pdev->lock);
			ArrayList_RemoveAt(pdev->pending, index);
			LeaveCriticalSection(&pdev->lock);

			complete_iso_data(pdev, req, h, payload, dataLength,
			                  payload ? &payload[dataLength] : nullptr, isoCount);
			free(payload);
			return TRUE;
		}
	}
}

/* a RET_UNLINK: status 0 means the request completed before the unlink (its RET_SUBMIT came or
 * comes on its own); anything else means it was unlinked and no RET_SUBMIT follows */
static void rx_ret_unlink(UDEVICE* pdev, const USBIP_HEADER* h)
{
	size_t index = 0;
	EnterCriticalSection(&pdev->lock);
	USBIP_REQUEST* req = find_request(pdev, h->seqnum, TRUE, &index);
	if (!req || (h->status == 0))
	{
		LeaveCriticalSection(&pdev->lock);
		return;
	}
	ArrayList_RemoveAt(pdev->pending, index);
	LeaveCriticalSection(&pdev->lock);

	complete_without_data(pdev, req, h->status);
}

/* the connection is gone: every request still pending fails, the device manager is woken */
static void usbip_fail_all(UDEVICE* pdev)
{
	EnterCriticalSection(&pdev->lock);
	pdev->gone = TRUE;
	pdev->status |= URBDRC_DEVICE_NOT_FOUND;
	const BOOL closing = pdev->closing;
	const size_t count = ArrayList_Count(pdev->pending);
	USBIP_REQUEST** reqs = nullptr;
	if (count > 0)
		reqs = calloc(count, sizeof(USBIP_REQUEST*));
	size_t n = 0;
	if (reqs)
	{
		for (size_t i = 0; i < count; i++)
			reqs[n++] = ArrayList_GetItem(pdev->pending, i);
	}
	ArrayList_Clear(pdev->pending);
	LeaveCriticalSection(&pdev->lock);

	if (count > n)
		WLog_Print(pdev->urbdrc->log, WLOG_ERROR,
		           "USB/IP %s: out of memory, %" PRIuz " requests not completed", pdev->info.busid,
		           count - n);

	for (size_t i = 0; i < n; i++)
		complete_without_data(pdev, reqs[i], -USBIP_ENODEV);
	free((void*)reqs);

	if (!closing && pdev->wakeup)
		(void)SetEvent(pdev->wakeup);
}

static DWORD WINAPI usbip_receiver(LPVOID arg)
{
	UDEVICE* pdev = arg;
	WINPR_ASSERT(pdev);
	URBDRC_PLUGIN* urbdrc = pdev->urbdrc;

	for (;;)
	{
		BYTE raw[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
		USBIP_HEADER h = WINPR_C_ARRAY_INIT;
		if (!sock_recv_all(pdev->sock, raw, sizeof(raw)))
			break;
		if (!usbip_header_read(raw, &h))
		{
			WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP %s: unknown command 0x%08" PRIx32,
			           pdev->info.busid, h.command);
			break;
		}

		if (h.command == USBIP_RET_SUBMIT)
		{
			if (!rx_ret_submit(pdev, &h))
				break;
		}
		else if (h.command == USBIP_RET_UNLINK)
			rx_ret_unlink(pdev, &h);
		else
		{
			WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP %s: command %" PRIu32 " from the server",
			           pdev->info.busid, h.command);
			break;
		}
	}

	if (!pdev->closing)
		WLog_Print(urbdrc->log, WLOG_INFO, "USB/IP %s: the server closed the device",
		           pdev->info.busid);
	usbip_fail_all(pdev);
	return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* descriptors */

WINPR_ATTR_NODISCARD
static const USBIP_CONFIG_DESC* find_config(const UDEVICE* pdev, BYTE bConfigurationValue)
{
	for (size_t i = 0; i < pdev->numConfigs; i++)
	{
		if (pdev->configs[i].bConfigurationValue == bConfigurationValue)
			return &pdev->configs[i];
	}
	return nullptr;
}

/* the endpoint in the interfaces selected now, else anywhere in the active configuration */
WINPR_ATTR_NODISCARD
static const USBIP_ENDPOINT_DESC* find_endpoint(const UDEVICE* pdev, UINT32 EndpointAddress)
{
	const USBIP_CONFIG_DESC* config = pdev->active;
	if (!config)
		return nullptr;

	const MSUSB_CONFIG_DESCRIPTOR* MsConfig = pdev->MsConfig;
	if (MsConfig && MsConfig->MsInterfaces)
	{
		for (UINT32 inum = 0; inum < MsConfig->NumInterfaces; inum++)
		{
			const MSUSB_INTERFACE_DESCRIPTOR* MsInterface = MsConfig->MsInterfaces[inum];
			if (!MsInterface)
				continue;
			const USBIP_ALTSETTING_DESC* alt = usbip_config_find_altsetting(
			    config, MsInterface->InterfaceNumber, MsInterface->AlternateSetting);
			if (!alt)
				continue;
			for (BYTE e = 0; e < alt->bNumEndpoints; e++)
			{
				if (alt->endpoints[e].bEndpointAddress == EndpointAddress)
					return &alt->endpoints[e];
			}
		}
	}

	for (size_t a = 0; a < config->numAltsettings; a++)
	{
		const USBIP_ALTSETTING_DESC* alt = &config->altsettings[a];
		for (BYTE e = 0; e < alt->bNumEndpoints; e++)
		{
			if (alt->endpoints[e].bEndpointAddress == EndpointAddress)
				return &alt->endpoints[e];
		}
	}
	return nullptr;
}

/* the URB interval Linux's drivers set (usb_fill_int_urb): frames at low and full speed for
 * interrupt endpoints, 2^(bInterval-1) (micro)frames otherwise; the exporting side's
 * usb_submit_urb refuses 0 for interrupt and isochronous endpoints */
static UINT32 endpoint_interval(const UDEVICE* pdev, const USBIP_ENDPOINT_DESC* ep)
{
	const BYTE type = ep->bmAttributes & 0x03;
	BYTE b = ep->bInterval;
	if ((type == INTERRUPT_TRANSFER) && (pdev->info.speed < USBIP_SPEED_HIGH))
		return (b == 0) ? 1 : b;
	if ((type == INTERRUPT_TRANSFER) || (type == ISOCHRONOUS_TRANSFER))
	{
		if (b < 1)
			b = 1;
		if (b > 16)
			b = 16;
		return 1u << (b - 1);
	}
	return 0;
}

WINPR_ATTR_NODISCARD
static BOOL read_device_descriptor(UDEVICE* pdev)
{
	BYTE d[18] = WINPR_C_ARRAY_INIT;
	UINT32 actual = 0;
	const INT32 status =
	    usbip_control(pdev, 0x80, USB_REQ_GET_DESCRIPTOR, (UINT16)(USB_DT_DEVICE << 8), 0, d,
	                  sizeof(d), USBIP_DESCRIPTOR_TIMEOUT, &actual);
	if ((status != 0) || (actual < sizeof(d)) || (d[0] < sizeof(d)) || (d[1] != USB_DT_DEVICE))
	{
		WLog_Print(pdev->urbdrc->log, WLOG_ERROR,
		           "USB/IP %s: device descriptor unreadable (status %" PRId32 ", %" PRIu32
		           " bytes)",
		           pdev->info.busid, status, actual);
		return FALSE;
	}

	USBIP_DEVICE_DESC* dd = &pdev->devDescriptor;
	dd->bLength = d[0];
	dd->bDescriptorType = d[1];
	dd->bcdUSB = (UINT16)(d[2] | (d[3] << 8));
	dd->bDeviceClass = d[4];
	dd->bDeviceSubClass = d[5];
	dd->bDeviceProtocol = d[6];
	dd->bMaxPacketSize0 = d[7];
	dd->idVendor = (UINT16)(d[8] | (d[9] << 8));
	dd->idProduct = (UINT16)(d[10] | (d[11] << 8));
	dd->bcdDevice = (UINT16)(d[12] | (d[13] << 8));
	dd->iManufacturer = d[14];
	dd->iProduct = d[15];
	dd->iSerialNumber = d[16];
	dd->bNumConfigurations = d[17];
	return TRUE;
}

/* every configuration descriptor, in full (at most USBIP_MAX_CONFIGS) */
WINPR_ATTR_NODISCARD
static BOOL read_config_descriptors(UDEVICE* pdev)
{
	URBDRC_PLUGIN* urbdrc = pdev->urbdrc;
	BYTE n = pdev->devDescriptor.bNumConfigurations;
	if (n > USBIP_MAX_CONFIGS)
		n = USBIP_MAX_CONFIGS;

	for (BYTE index = 0; index < n; index++)
	{
		BYTE head[9] = WINPR_C_ARRAY_INIT;
		UINT32 actual = 0;
		const UINT16 wValue = (UINT16)((USB_DT_CONFIG << 8) | index);
		INT32 status = usbip_control(pdev, 0x80, USB_REQ_GET_DESCRIPTOR, wValue, 0, head,
		                             sizeof(head), USBIP_DESCRIPTOR_TIMEOUT, &actual);
		if ((status != 0) || (actual < sizeof(head)) || (head[1] != USB_DT_CONFIG))
		{
			WLog_Print(urbdrc->log, WLOG_WARN, "USB/IP %s: configuration %" PRIu8 " unreadable",
			           pdev->info.busid, index);
			continue;
		}

		const UINT16 total = (UINT16)(head[2] | (head[3] << 8));
		if (total < sizeof(head))
			continue;
		BYTE* full = malloc(total);
		if (!full)
			return FALSE;
		status = usbip_control(pdev, 0x80, USB_REQ_GET_DESCRIPTOR, wValue, 0, full, total,
		                       USBIP_DESCRIPTOR_TIMEOUT, &actual);
		if ((status == 0) && usbip_config_parse(full, actual, &pdev->configs[pdev->numConfigs]))
			pdev->numConfigs++;
		else
			WLog_Print(urbdrc->log, WLOG_WARN,
			           "USB/IP %s: configuration %" PRIu8 " invalid (%" PRIu32 " of %" PRIu16
			           " bytes)",
			           pdev->info.busid, index, actual, total);
		free(full);
	}

	if (pdev->numConfigs == 0)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP %s: no configuration descriptor",
		           pdev->info.busid);
		return FALSE;
	}

	/* the configuration the server's side has selected; else the first one, as libusb takes
	 * configuration 0 when none is active */
	pdev->active = find_config(pdev, pdev->info.bConfigurationValue);
	if (!pdev->active)
		pdev->active = &pdev->configs[0];
	return TRUE;
}

/* ------------------------------------------------------------------------------------------ */
/* IUDEVICE */

WINPR_ATTR_NODISCARD
static int usbip_udev_select_interface(IUDEVICE* idev, BYTE InterfaceNumber, BYTE AlternateSetting)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev || !pdev->urbdrc)
		return -1;

	UINT32 actual = 0;
	const INT32 status =
	    usbip_control(pdev, 0x01, USB_REQ_SET_INTERFACE, AlternateSetting, InterfaceNumber, nullptr,
	                  0, USBIP_DESCRIPTOR_TIMEOUT, &actual);
	if (status == 0)
		return 0;

	/* As Linux's usb_set_interface: a device may stall SET_INTERFACE for an interface with one
	 * altsetting only, that is no error (libusb's usbfs path behaves the same) */
	if ((status == -USBIP_EPIPE) &&
	    (usbip_config_count_altsettings(pdev->active, InterfaceNumber) == 1))
		return 0;

	WLog_Print(pdev->urbdrc->log, WLOG_ERROR,
	           "USB/IP %s: SET_INTERFACE %" PRIu8 " alt %" PRIu8 " failed [%" PRId32 "]",
	           pdev->info.busid, InterfaceNumber, AlternateSetting, status);
	return -1;
}

WINPR_ATTR_NODISCARD
static MSUSB_CONFIG_DESCRIPTOR*
usbip_udev_complete_msconfig_setup(IUDEVICE* idev, MSUSB_CONFIG_DESCRIPTOR* MsConfig)
{
	UDEVICE* pdev = (UDEVICE*)idev;

	if (!pdev || !pdev->active || !pdev->urbdrc || !MsConfig)
		return nullptr;

	URBDRC_PLUGIN* urbdrc = pdev->urbdrc;
	const USBIP_CONFIG_DESC* config = pdev->active;

	if (config->bNumInterfaces != MsConfig->NumInterfaces)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR,
		           "Select Configuration: device NumberInterfaces(%" PRIu8 ") is different "
		           "with MsConfig NumberInterfaces(%" PRIu32 ")",
		           config->bNumInterfaces, MsConfig->NumInterfaces);
		return nullptr;
	}

	MSUSB_INTERFACE_DESCRIPTOR** MsInterfaces = MsConfig->MsInterfaces;
	if (!MsInterfaces)
		return nullptr;

	for (UINT32 inum = 0; inum < MsConfig->NumInterfaces; inum++)
	{
		const MSUSB_INTERFACE_DESCRIPTOR* MsInterface = MsInterfaces[inum];
		if (!MsInterface)
			return nullptr;
		if (!usbip_config_find_altsetting(config, MsInterface->InterfaceNumber,
		                                  MsInterface->AlternateSetting))
		{
			WLog_Print(urbdrc->log, WLOG_ERROR,
			           "USB interface %" PRIu8 " alternate setting %" PRIu8 " not found",
			           MsInterface->InterfaceNumber, MsInterface->AlternateSetting);
			return nullptr;
		}
	}

	/* replace MsPipes with the endpoints of the selected altsettings */
	for (UINT32 inum = 0; inum < MsConfig->NumInterfaces; inum++)
	{
		MSUSB_INTERFACE_DESCRIPTOR* MsInterface = MsInterfaces[inum];
		const USBIP_ALTSETTING_DESC* alt = usbip_config_find_altsetting(
		    config, MsInterface->InterfaceNumber, MsInterface->AlternateSetting);
		WINPR_ASSERT(alt);
		const BYTE numEndpoints = alt->bNumEndpoints;
		MSUSB_PIPE_DESCRIPTOR** t_MsPipes = nullptr;
		if (numEndpoints > 0)
		{
			t_MsPipes =
			    (MSUSB_PIPE_DESCRIPTOR**)calloc(numEndpoints, sizeof(MSUSB_PIPE_DESCRIPTOR*));
			if (!t_MsPipes)
				return nullptr;
		}

		for (UINT32 pnum = 0; pnum < numEndpoints; pnum++)
		{
			MSUSB_PIPE_DESCRIPTOR* t_MsPipe =
			    (MSUSB_PIPE_DESCRIPTOR*)calloc(1, sizeof(MSUSB_PIPE_DESCRIPTOR));
			if (!t_MsPipe)
			{
				for (UINT32 x = 0; x < pnum; x++)
					free(t_MsPipes[x]);
				free((void*)t_MsPipes);
				return nullptr;
			}

			if ((pnum < MsInterface->NumberOfPipes) && MsInterface->MsPipes)
			{
				const MSUSB_PIPE_DESCRIPTOR* MsPipe = MsInterface->MsPipes[pnum];
				t_MsPipe->MaximumPacketSize = MsPipe->MaximumPacketSize;
				t_MsPipe->MaximumTransferSize = MsPipe->MaximumTransferSize;
				t_MsPipe->PipeFlags = MsPipe->PipeFlags;
			}
			else
			{
				t_MsPipe->MaximumPacketSize = 0;
				t_MsPipe->MaximumTransferSize = 0xffffffff;
				t_MsPipe->PipeFlags = 0;
			}
			t_MsPipes[pnum] = t_MsPipe;
		}

		msusb_mspipes_replace(MsInterface, t_MsPipes, numEndpoints);
	}

	/* ConfigurationHandle, InterfaceHandle and PipeHandle as libusb's backend builds them:
	 * bus_number << 24 | dev_number << 16 | the configuration value / interface / endpoint */
	UINT32 MsOutSize = 8;
	MsConfig->ConfigurationHandle = (uint32_t)MsConfig->bConfigurationValue |
	                                ((uint32_t)pdev->bus_number << 24) |
	                                (((uint32_t)pdev->dev_number << 16) & 0xFF0000);

	for (UINT32 inum = 0; inum < MsConfig->NumInterfaces; inum++)
	{
		MsOutSize += 16;
		MSUSB_INTERFACE_DESCRIPTOR* MsInterface = MsInterfaces[inum];
		const USBIP_ALTSETTING_DESC* alt = usbip_config_find_altsetting(
		    config, MsInterface->InterfaceNumber, MsInterface->AlternateSetting);
		WINPR_ASSERT(alt);

		MsInterface->InterfaceHandle =
		    (UINT32)alt->bInterfaceNumber | ((UINT32)alt->bAlternateSetting << 8) |
		    ((UINT32)pdev->dev_number << 16) | ((UINT32)pdev->bus_number << 24);
		const size_t len = 16 + (MsInterface->NumberOfPipes * 20);
		MsInterface->Length = WINPR_ASSERTING_INT_CAST(UINT16, len);
		MsInterface->bInterfaceClass = alt->bInterfaceClass;
		MsInterface->bInterfaceSubClass = alt->bInterfaceSubClass;
		MsInterface->bInterfaceProtocol = alt->bInterfaceProtocol;
		MsInterface->InitCompleted = 1;

		for (UINT32 pnum = 0; pnum < alt->bNumEndpoints; pnum++)
		{
			MsOutSize += 20;
			MSUSB_PIPE_DESCRIPTOR* MsPipe = MsInterface->MsPipes[pnum];
			const USBIP_ENDPOINT_DESC* ep = &alt->endpoints[pnum];

			MsPipe->PipeHandle = ep->bEndpointAddress |
			                     (((uint32_t)pdev->dev_number << 16) & 0xFF0000) |
			                     (((uint32_t)pdev->bus_number << 24) & 0xFF000000);
			/* the max packet size, times the transactions per microframe for interrupt and
			 * isochronous endpoints */
			unsigned max = ep->wMaxPacketSize & 0x07ff;
			const BYTE attr = ep->bmAttributes;
			if (((attr & 0x3) == 1) || ((attr & 0x3) == 3))
				max *= (1 + ((ep->wMaxPacketSize >> 11) & 3));

			MsPipe->MaximumPacketSize = WINPR_ASSERTING_INT_CAST(uint16_t, max);
			MsPipe->bEndpointAddress = ep->bEndpointAddress;
			MsPipe->bInterval = ep->bInterval;
			MsPipe->PipeType = attr & 0x3;
			MsPipe->InitCompleted = 1;
		}
	}

	MsConfig->MsOutSize = WINPR_ASSERTING_INT_CAST(int, MsOutSize);
	MsConfig->InitCompleted = 1;

	/* replace device's MsConfig */
	if (MsConfig != pdev->MsConfig)
	{
		msusb_msconfig_free(pdev->MsConfig);
		pdev->MsConfig = MsConfig;
	}

	return MsConfig;
}

WINPR_ATTR_NODISCARD
static int usbip_udev_select_configuration(IUDEVICE* idev, UINT32 bConfigurationValue)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev || !pdev->urbdrc || (bConfigurationValue > UINT8_MAX))
		return -1;

	const USBIP_CONFIG_DESC* config = nullptr;
	if (bConfigurationValue != 0)
	{
		config = find_config(pdev, (BYTE)bConfigurationValue);
		if (!config)
		{
			WLog_Print(pdev->urbdrc->log, WLOG_ERROR,
			           "USB/IP %s: no configuration %" PRIu32 " in the device's descriptors",
			           pdev->info.busid, bConfigurationValue);
			return -1;
		}
	}

	/* the exporting side applies SET_CONFIGURATION to the device (Linux's usbip-host
	 * intercepts it and calls usb_set_configuration) */
	UINT32 actual = 0;
	const INT32 status =
	    usbip_control(pdev, 0x00, USB_REQ_SET_CONFIGURATION, (UINT16)bConfigurationValue, 0,
	                  nullptr, 0, USBIP_DESCRIPTOR_TIMEOUT, &actual);
	if (status != 0)
	{
		WLog_Print(pdev->urbdrc->log, WLOG_ERROR,
		           "USB/IP %s: SET_CONFIGURATION %" PRIu32 " failed [%" PRId32 "]",
		           pdev->info.busid, bConfigurationValue, status);
		return -1;
	}

	pdev->active = config; /* nullptr: unconfigured */
	return 0;
}

/* those of an endpoint (or all with all), not yet unlinked: CMD_UNLINK for each */
static void usbip_cancel_matching(UDEVICE* pdev, BOOL all, BYTE endpoint)
{
	UINT32 pairs[2 * 64];
	BOOL more = TRUE;

	while (more)
	{
		size_t n = 0;
		more = FALSE;
		EnterCriticalSection(&pdev->lock);
		const size_t count = ArrayList_Count(pdev->pending);
		for (size_t i = 0; i < count; i++)
		{
			USBIP_REQUEST* req = ArrayList_GetItem(pdev->pending, i);
			if (!req || (req->kind == USBIP_REQ_SYNC) || (req->unlinkSeqnum != 0))
				continue;
			if (!all && (req->endpoint != endpoint))
				continue;
			if (n >= ARRAYSIZE(pairs) / 2)
			{
				more = TRUE;
				break;
			}
			req->unlinkSeqnum = next_seqnum(pdev);
			pairs[2 * n] = req->unlinkSeqnum;
			pairs[2 * n + 1] = req->seqnum;
			n++;
		}
		LeaveCriticalSection(&pdev->lock);

		for (size_t i = 0; i < n; i++)
			usbip_send_unlink(pdev, pairs[2 * i], pairs[2 * i + 1]);
	}
}

WINPR_ATTR_NODISCARD
static int usbip_udev_control_pipe_request(IUDEVICE* idev, WINPR_ATTR_UNUSED UINT32 RequestId,
                                           UINT32 EndpointAddress, UINT32* UsbdStatus, int command)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	WINPR_ASSERT(pdev);
	WINPR_ASSERT(UsbdStatus);
	WINPR_ASSERT(EndpointAddress <= UINT8_MAX);

	int error = 0;
	UINT32 actual = 0;
	switch (command)
	{
		case PIPE_CANCEL:
			/* URB_FUNCTION_ABORT_PIPE: the transfers of that pipe end. libusb's backend also
			 * sends SET_FEATURE(ENDPOINT_HALT) here, which halts the endpoint; not done here */
			usbip_cancel_matching(pdev, FALSE, (BYTE)EndpointAddress);
			break;

		case PIPE_RESET:
		{
			/* URB_FUNCTION_SYNC_RESET_PIPE_AND_CLEAR_STALL: libusb_clear_halt's request (Linux's
			 * usbip-host turns it into usb_clear_halt, which also resets the data toggle) */
			usbip_cancel_matching(pdev, FALSE, (BYTE)EndpointAddress);
			const INT32 status = usbip_control(pdev, 0x02, USB_REQ_CLEAR_FEATURE, USB_ENDPOINT_HALT,
			                                   (UINT16)EndpointAddress, nullptr, 0, 1000, &actual);
			if (status != 0)
				error = -1;
			break;
		}

		default:
			error = -0xff;
			break;
	}

	*UsbdStatus = 0;
	return error;
}

WINPR_ATTR_NODISCARD
static UINT32 usbip_udev_control_query_device_text(IUDEVICE* idev, UINT32 TextType, UINT16 LocaleId,
                                                   UINT8* BufferSize, BYTE* Buffer)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	const char strDesc[] = "Generic Usb String";
	char deviceLocation[25] = WINPR_C_ARRAY_INIT;
	WCHAR* text = WINPR_PACKED_ALIGN_CAST(WCHAR*, Buffer);

	WINPR_ASSERT(BufferSize);
	const UINT8 inSize = *BufferSize;
	*BufferSize = 0;
	if (!pdev || !pdev->urbdrc || !Buffer)
		return ERROR_INVALID_DATA;

	URBDRC_PLUGIN* urbdrc = pdev->urbdrc;

	switch (TextType)
	{
		case DeviceTextDescription:
		{
			BYTE data[0x100] = WINPR_C_ARRAY_INIT;
			UINT32 ret = 0;
			INT32 status = -USBIP_EINVAL;
			if (pdev->devDescriptor.iProduct != 0)
				status =
				    usbip_control(pdev, 0x80, USB_REQ_GET_DESCRIPTOR,
				                  (UINT16)((USB_DT_STRING << 8) | pdev->devDescriptor.iProduct),
				                  LocaleId, data, 0xFF, 1000, &ret);
			/* The returned data in the buffer is:
			 * 1 byte  length of following data
			 * 1 byte  descriptor type, must be 0x03 for strings
			 * n WCHAR unicode string (of length / 2 characters) including '\0'
			 */
			const BYTE slen = data[0];
			const BYTE type = data[1];

			if ((status != 0) || (ret <= 4) || (slen <= 4) || (type != USB_DT_STRING) ||
			    (ret > UINT8_MAX))
			{
				WLog_Print(urbdrc->log, WLOG_DEBUG,
				           "USB/IP %s: string descriptor %" PRIu8 ": status %" PRId32 ", %" PRIu32
				           " bytes",
				           pdev->info.busid, pdev->devDescriptor.iProduct, status, ret);

				const size_t chars = MIN(sizeof(strDesc), inSize / sizeof(WCHAR));
				for (size_t i = 0; i < chars; i++)
					text[i] = (WCHAR)strDesc[i];
				*BufferSize = (BYTE)(chars * sizeof(WCHAR));
			}
			else
			{
				size_t len = 0;
				if (inSize > 2 * sizeof(WCHAR))
				{
					const size_t maxlen = inSize - sizeof(WCHAR);
					/* the string length too: the server side does not honor strings with
					 * several '\0' well */
					const size_t rchar =
					    _wcsnlen((WCHAR*)&data[2], (sizeof(data) / sizeof(WCHAR)) - 1);
					len = MIN((BYTE)ret - 2, slen);
					len = MIN(len, rchar * sizeof(WCHAR));
					len = MIN(len, maxlen);
					len &= ~(size_t)1;

					memcpy(Buffer, &data[2], len);
					/* '\0' terminated, as QUERY_DEVICE_TEXT_RSP is (a string descriptor has no
					 * terminator of its own; libusb's backend checks bytes it did not write) */
					Buffer[len++] = '\0';
					Buffer[len++] = '\0';
				}
				*BufferSize = (BYTE)len;
			}
		}
		break;

		case DeviceTextLocationInformation:
		{
			(void)sprintf_s(deviceLocation, sizeof(deviceLocation),
			                "Port_#%04" PRIu8 ".Hub_#%04" PRIu8 "", pdev->dev_number,
			                pdev->bus_number);

			const size_t maxChars = inSize / sizeof(WCHAR);
			if (maxChars == 0)
				break;
			size_t len = strnlen(deviceLocation, MIN(sizeof(deviceLocation), maxChars - 1));
			for (size_t i = 0; i < len; i++)
				text[i] = (WCHAR)deviceLocation[i];
			text[len++] = '\0';
			*BufferSize = (UINT8)(len * sizeof(WCHAR));
		}
		break;

		default:
			WLog_Print(urbdrc->log, WLOG_DEBUG, "Query Text: unknown TextType %" PRIu32 "",
			           TextType);
			return ERROR_INVALID_DATA;
	}

	return S_OK;
}

WINPR_ATTR_NODISCARD
static int usbip_udev_os_feature_descriptor_request(IUDEVICE* idev,
                                                    WINPR_ATTR_UNUSED UINT32 RequestId,
                                                    BYTE Recipient, BYTE InterfaceNumber,
                                                    BYTE Ms_PageIndex, UINT16 Ms_featureDescIndex,
                                                    UINT32* UsbdStatus, UINT32* BufferSize,
                                                    BYTE* Buffer, UINT32 Timeout)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	BYTE ms_string_desc[0x13] = WINPR_C_ARRAY_INIT;

	WINPR_ASSERT(pdev);
	WINPR_ASSERT(pdev->urbdrc);
	WINPR_ASSERT(UsbdStatus);
	WINPR_ASSERT(BufferSize);

	if (*BufferSize > UINT16_MAX)
	{
		WLog_Print(pdev->urbdrc->log, WLOG_ERROR, "BufferSize %" PRIu32 " > %d", *BufferSize,
		           UINT16_MAX);
		return -1;
	}

	const UINT16 requestedSize = WINPR_ASSERTING_INT_CAST(UINT16, *BufferSize);
	*BufferSize = 0;

	/* the Microsoft OS string descriptor (index 0xEE) names the vendor code */
	UINT32 actual = 0;
	INT32 status = usbip_control(pdev, (BYTE)(0x80 | Recipient), USB_REQ_GET_DESCRIPTOR, 0x03ee, 0,
	                             ms_string_desc, 0x12, Timeout, &actual);
	if ((status == 0) && (actual > 16))
	{
		const BYTE bMS_Vendorcode = ms_string_desc[16];
		/** get os descriptor */
		status = usbip_control(pdev, (BYTE)(0x80 | 0x40 | Recipient), bMS_Vendorcode,
		                       (UINT16)((InterfaceNumber << 8) | Ms_PageIndex), Ms_featureDescIndex,
		                       Buffer, requestedSize, Timeout, &actual);
		if (status == 0)
			*BufferSize = actual;
	}
	else if (status == 0)
		status = -USBIP_EPIPE; /* too short to carry a vendor code */

	*UsbdStatus = (status == 0) ? USBD_STATUS_SUCCESS : USBD_STATUS_STALL_PID;
	return ERROR_SUCCESS;
}

WINPR_ATTR_NODISCARD
static enum device_speed usbip_udev_query_device_speed(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev)
		return DEVICE_SPEED_UNKNOWN;
	return (enum device_speed)usbip_speed_to_device_speed(pdev->info.speed);
}

WINPR_ATTR_NODISCARD
static int usbip_udev_query_device_descriptor(IUDEVICE* idev, int offset)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	const USBIP_DEVICE_DESC* dd = &pdev->devDescriptor;

	switch (offset)
	{
		case B_LENGTH:
			return dd->bLength;
		case B_DESCRIPTOR_TYPE:
			return dd->bDescriptorType;
		case BCD_USB:
			return dd->bcdUSB;
		case B_DEVICE_CLASS:
			return dd->bDeviceClass;
		case B_DEVICE_SUBCLASS:
			return dd->bDeviceSubClass;
		case B_DEVICE_PROTOCOL:
			return dd->bDeviceProtocol;
		case B_MAX_PACKET_SIZE0:
			return dd->bMaxPacketSize0;
		case ID_VENDOR:
			return dd->idVendor;
		case ID_PRODUCT:
			return dd->idProduct;
		case BCD_DEVICE:
			return dd->bcdDevice;
		case I_MANUFACTURER:
			return dd->iManufacturer;
		case I_PRODUCT:
			return dd->iProduct;
		case I_SERIAL_NUMBER:
			return dd->iSerialNumber;
		case B_NUM_CONFIGURATIONS:
			return dd->bNumConfigurations;
		default:
			return 0;
	}
}

/* the exporting side owns the device's drivers: nothing to detach or attach here */
WINPR_ATTR_NODISCARD
static BOOL usbip_udev_detach_kernel_driver(WINPR_ATTR_UNUSED IUDEVICE* idev)
{
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL usbip_udev_attach_kernel_driver(WINPR_ATTR_UNUSED IUDEVICE* idev)
{
	return TRUE;
}

WINPR_ATTR_NODISCARD
static int usbip_udev_is_composite_device(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	return pdev->isCompositeDevice;
}

WINPR_ATTR_NODISCARD
static int usbip_udev_is_exist(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	return (pdev->status & URBDRC_DEVICE_NOT_FOUND) ? 0 : 1;
}

WINPR_ATTR_NODISCARD
static int usbip_udev_is_channel_closed(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev || !pdev->urbdrc)
		return 1;

	IUDEVMAN* udevman = pdev->urbdrc->udevman;
	if (udevman && (udevman->status & URBDRC_DEVICE_CHANNEL_CLOSED))
		return 1;

	if (pdev->status & URBDRC_DEVICE_CHANNEL_CLOSED)
		return 1;

	return 0;
}

WINPR_ATTR_NODISCARD
static int usbip_udev_is_already_send(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	return (pdev->status & URBDRC_DEVICE_ALREADY_SEND) ? 1 : 0;
}

/* This is called from channel cleanup code.
 * Avoid double free, just remove the device and mark the channel closed. */
static void usbip_udev_mark_channel_closed(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (pdev && ((pdev->status & URBDRC_DEVICE_CHANNEL_CLOSED) == 0))
	{
		URBDRC_PLUGIN* urbdrc = pdev->urbdrc;
		const uint8_t busNr = idev->get_bus_number(idev);
		const uint8_t devNr = idev->get_dev_number(idev);

		pdev->status |= URBDRC_DEVICE_CHANNEL_CLOSED;
		pdev->iface.cancel_all_transfer_request(&pdev->iface);
		if (!urbdrc->udevman->unregister_udevice(urbdrc->udevman, busNr, devNr))
		{
			WLog_Print(pdev->urbdrc->log, WLOG_WARN, "unregister_udevice failed for %d, %d", busNr,
			           devNr);
		}
	}
}

/* This is called by local events where the device is removed or in an error
 * state (here: the USB/IP server closed it). Remove the device from redirection and close the
 * channel. */
static void usbip_udev_channel_closed(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (pdev && ((pdev->status & URBDRC_DEVICE_CHANNEL_CLOSED) == 0))
	{
		URBDRC_PLUGIN* urbdrc = pdev->urbdrc;
		const uint8_t busNr = idev->get_bus_number(idev);
		const uint8_t devNr = idev->get_dev_number(idev);
		IWTSVirtualChannel* channel = nullptr;

		IUDEVMAN* udevman = pdev->urbdrc->udevman;
		WINPR_ASSERT(udevman);

		udevman->loading_lock(udevman);
		if ((pdev->status & URBDRC_DEVICE_CHANNEL_CLOSED) == 0)
		{
			if (pdev->channelManager)
				channel = IFCALLRESULT(nullptr, pdev->channelManager->FindChannelById,
				                       pdev->channelManager, pdev->channelID);

			pdev->status |= URBDRC_DEVICE_CHANNEL_CLOSED;

			if (channel)
			{
				const UINT rc = channel->Write(channel, 0, nullptr, nullptr);
				if (rc != CHANNEL_RC_OK)
					WLog_Print(urbdrc->log, WLOG_WARN, "channel->Write failed with %" PRIu32, rc);
			}
		}
		udevman->loading_unlock(udevman);

		if (!urbdrc->udevman->unregister_udevice(urbdrc->udevman, busNr, devNr))
			WLog_Print(urbdrc->log, WLOG_WARN, "unregister_udevice failed for %d, %d", busNr,
			           devNr);
	}
}

static void usbip_udev_set_already_send(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	pdev->status |= URBDRC_DEVICE_ALREADY_SEND;
}

WINPR_ATTR_NODISCARD
static const char* usbip_udev_get_path(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	return pdev->path;
}

/* No hub to ask (libusb asks the root hub): the port is reported connected and enabled, from
 * the device's USB version, as urbdrc's usb_process_get_port_status writes it after an empty
 * hub answer */
WINPR_ATTR_NODISCARD
static int usbip_udev_query_device_port_status(IUDEVICE* idev, UINT32* UsbdStatus,
                                               UINT32* BufferSize, WINPR_ATTR_UNUSED BYTE* Buffer)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	WINPR_ASSERT(UsbdStatus);
	WINPR_ASSERT(BufferSize);

	if (!pdev || !pdev->urbdrc)
		return -1;

	*UsbdStatus = USBD_STATUS_SUCCESS;
	*BufferSize = 0;
	return 1;
}

/* The request Linux's usbip-host takes as a reset (stub_rx.c is_reset_device_cmd): a hub class
 * SET_FEATURE(PORT_RESET) on endpoint 0 */
WINPR_ATTR_NODISCARD
static int usbip_udev_reset_device(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev || !pdev->urbdrc)
		return -1;

	UINT32 actual = 0;
	const INT32 status = usbip_control(pdev, 0x23, USB_REQ_SET_FEATURE, USB_PORT_FEAT_RESET, 0,
	                                   nullptr, 0, 5000, &actual);
	WLog_Print(pdev->urbdrc->log, WLOG_DEBUG, "USB/IP %s: reset [%" PRId32 "]", pdev->info.busid,
	           status);
	return (status == 0) ? 0 : -1;
}

/* Isochronous: one CMD_SUBMIT with its packet descriptors; the packets' offsets come from the
 * TS_URB_ISOCH_TRANSFER's (BufferSize split evenly, as libusb does, when they make no sense) */
WINPR_ATTR_NODISCARD
static int usbip_udev_isoch_transfer(IUDEVICE* idev, GENERIC_CHANNEL_CALLBACK* callback,
                                     UINT32 MessageId, UINT32 RequestId, UINT32 EndpointAddress,
                                     WINPR_ATTR_UNUSED UINT32 TransferFlags, UINT32 StartFrame,
                                     UINT32 ErrorCount, BOOL NoAck,
                                     const BYTE* packetDescriptorData, UINT32 NumberOfPackets,
                                     UINT32 BufferSize, const BYTE* Buffer, int transferDir,
                                     t_isoch_transfer_cb cb, WINPR_ATTR_UNUSED UINT32 Timeout)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev || !pdev->urbdrc || !cb)
		return -1;

	URBDRC_PLUGIN* urbdrc = pdev->urbdrc;
	const BOOL in = (transferDir == USBD_TRANSFER_DIRECTION_IN);

	if ((NumberOfPackets == 0) || (NumberOfPackets > USBIP_MAX_ISO_PACKETS) ||
	    (BufferSize > USBIP_MAX_TRANSFER) || (EndpointAddress > UINT8_MAX) ||
	    (!in && (BufferSize > 0) && !Buffer))
	{
		WLog_Print(urbdrc->log, WLOG_ERROR,
		           "USB/IP %s: isochronous transfer of %" PRIu32 " packets, %" PRIu32
		           " bytes refused",
		           pdev->info.busid, NumberOfPackets, BufferSize);
		return -1;
	}

	const USBIP_ENDPOINT_DESC* ep = find_endpoint(pdev, EndpointAddress);
	if (!ep || ((ep->bmAttributes & 0x3) != ISOCHRONOUS_TRANSFER))
	{
		WLog_Print(urbdrc->log, WLOG_ERROR,
		           "USB/IP %s: endpoint 0x%02" PRIx32 " is no isochronous endpoint",
		           pdev->info.busid, EndpointAddress);
		return -1;
	}

	/* TS_USBD_ISO_PACKET_DESCRIPTOR: Offset, Length, Status (little-endian, 12 bytes) */
	BOOL offsetsValid = (packetDescriptorData != nullptr);
	for (UINT32 i = 0; offsetsValid && (i < NumberOfPackets); i++)
	{
		const BYTE* p = &packetDescriptorData[12ull * i];
		const UINT32 offset =
		    (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
		const BYTE* q = &packetDescriptorData[12ull * (i + 1)];
		const UINT32 next =
		    (i + 1 < NumberOfPackets)
		        ? ((UINT32)q[0] | ((UINT32)q[1] << 8) | ((UINT32)q[2] << 16) | ((UINT32)q[3] << 24))
		        : BufferSize;
		if ((offset > next) || (next > BufferSize) || ((i == 0) && (offset != 0)))
			offsetsValid = FALSE;
	}

	BYTE* iso = calloc(NumberOfPackets, USBIP_ISO_PACKET_LENGTH);
	USBIP_REQUEST* req = calloc(1, sizeof(USBIP_REQUEST));
	if (!iso || !req)
	{
		free(iso);
		free(req);
		return -1;
	}

	const UINT32 even = BufferSize / NumberOfPackets;
	for (UINT32 i = 0; i < NumberOfPackets; i++)
	{
		USBIP_ISO_PACKET p = WINPR_C_ARRAY_INIT;
		if (offsetsValid)
		{
			const BYTE* d = &packetDescriptorData[12ull * i];
			p.offset =
			    (UINT32)d[0] | ((UINT32)d[1] << 8) | ((UINT32)d[2] << 16) | ((UINT32)d[3] << 24);
			const UINT32 next = (i + 1 < NumberOfPackets)
			                        ? ((UINT32)d[12] | ((UINT32)d[13] << 8) |
			                           ((UINT32)d[14] << 16) | ((UINT32)d[15] << 24))
			                        : BufferSize;
			p.length = next - p.offset;
		}
		else
		{
			p.offset = i * even;
			p.length = even;
		}
		usbip_iso_packet_write(&iso[(size_t)i * USBIP_ISO_PACKET_LENGTH], &p);
	}

	req->kind = USBIP_REQ_ISO;
	req->requestId = RequestId & 0x7FFFFFFF;
	req->endpoint = (BYTE)EndpointAddress;
	req->in = in;
	req->length = BufferSize;
	req->callback = callback;
	req->cb = cb;
	req->MessageId = MessageId;
	req->noAck = NoAck;
	req->transferDir = transferDir;
	req->StartFrame = StartFrame;
	req->ErrorCount = ErrorCount;
	req->numberOfPackets = NumberOfPackets;

	USBIP_HEADER h = WINPR_C_ARRAY_INIT;
	h.direction = in ? USBIP_DIR_IN : USBIP_DIR_OUT;
	h.ep = EndpointAddress & 0x0F;
	h.transfer_flags = USBIP_URB_ISO_ASAP | (in ? USBIP_URB_DIR_IN : 0);
	h.transfer_buffer_length = BufferSize;
	h.number_of_packets = NumberOfPackets;
	h.interval = endpoint_interval(pdev, ep);

	const BOOL queued = usbip_submit(pdev, req, &h, in ? nullptr : Buffer, in ? 0 : BufferSize, iso,
	                                 (size_t)NumberOfPackets * USBIP_ISO_PACKET_LENGTH);
	free(iso);
	if (!queued)
	{
		request_free(req);
		return -1;
	}
	return 0;
}

WINPR_ATTR_NODISCARD
static BOOL usbip_udev_control_transfer(IUDEVICE* idev, WINPR_ATTR_UNUSED UINT32 RequestId,
                                        WINPR_ATTR_UNUSED UINT32 EndpointAddress,
                                        WINPR_ATTR_UNUSED UINT32 TransferFlags, BYTE bmRequestType,
                                        BYTE Request, UINT16 Value, UINT16 Index,
                                        UINT32* UrbdStatus, UINT32* BufferSize, BYTE* Buffer,
                                        UINT32 Timeout)
{
	UDEVICE* pdev = (UDEVICE*)idev;

	WINPR_ASSERT(BufferSize);
	WINPR_ASSERT(UrbdStatus);

	if (!pdev || !pdev->urbdrc)
		return FALSE;

	if (*BufferSize > UINT16_MAX)
	{
		WLog_Print(pdev->urbdrc->log, WLOG_ERROR, "BufferSize %" PRIu32 " > %d", *BufferSize,
		           UINT16_MAX);
		return FALSE;
	}

	/* always the default control pipe, as libusb_control_transfer does */
	UINT32 actual = 0;
	const INT32 status = usbip_control(pdev, bmRequestType, Request, Value, Index, Buffer,
	                                   (UINT16)*BufferSize, Timeout, &actual);
	if (status == 0)
		*BufferSize = actual;
	else
	{
		*BufferSize = 0;
		WLog_Print(pdev->urbdrc->log, WLOG_DEBUG,
		           "USB/IP %s: control 0x%02" PRIx8 "/0x%02" PRIx8 " failed [%" PRId32 "]",
		           pdev->info.busid, bmRequestType, Request, status);
	}
	*UrbdStatus = usbip_status_to_usbd(status);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static int usbip_udev_bulk_or_interrupt_transfer(IUDEVICE* idev, GENERIC_CHANNEL_CALLBACK* callback,
                                                 UINT32 MessageId, UINT32 RequestId,
                                                 UINT32 EndpointAddress, UINT32 TransferFlags,
                                                 BOOL NoAck, UINT32 BufferSize, const BYTE* data,
                                                 int transferDir, t_isoch_transfer_cb cb,
                                                 WINPR_ATTR_UNUSED UINT32 Timeout)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev || !pdev->urbdrc || !cb)
		return -1;

	URBDRC_PLUGIN* urbdrc = pdev->urbdrc;
	const BOOL in = (transferDir == USBD_TRANSFER_DIRECTION_IN);

	if ((BufferSize > USBIP_MAX_TRANSFER) || (EndpointAddress > UINT8_MAX) ||
	    (!in && (BufferSize > 0) && !data))
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP %s: transfer of %" PRIu32 " bytes refused",
		           pdev->info.busid, BufferSize);
		return -1;
	}

	const USBIP_ENDPOINT_DESC* ep = find_endpoint(pdev, EndpointAddress);
	if (!ep)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "find_endpoint: endpoint 0x%" PRIx32 " not found",
		           EndpointAddress);
		return -1;
	}

	const UINT32 transfer_type = ep->bmAttributes & 0x3;
	if ((transfer_type != BULK_TRANSFER) && (transfer_type != INTERRUPT_TRANSFER))
	{
		WLog_Print(urbdrc->log, WLOG_DEBUG,
		           "urb_bulk_or_interrupt_transfer: other transfer type 0x%" PRIX32 "",
		           transfer_type);
		return -1;
	}

	WLog_Print(urbdrc->log, WLOG_TRACE,
	           "USB/IP bulk/int: ep:0x%" PRIx32 " type %" PRIu32 " flags:%" PRIu32
	           " size:0x%" PRIx32,
	           EndpointAddress, transfer_type, TransferFlags, BufferSize);

	USBIP_REQUEST* req = calloc(1, sizeof(USBIP_REQUEST));
	if (!req)
		return -1;
	req->kind = USBIP_REQ_BULK;
	req->requestId = RequestId & 0x7FFFFFFF;
	req->endpoint = (BYTE)EndpointAddress;
	req->in = in;
	req->length = BufferSize;
	req->callback = callback;
	req->cb = cb;
	req->MessageId = MessageId;
	req->noAck = NoAck;
	req->transferDir = transferDir;

	USBIP_HEADER h = WINPR_C_ARRAY_INIT;
	h.direction = in ? USBIP_DIR_IN : USBIP_DIR_OUT;
	h.ep = EndpointAddress & 0x0F;
	h.transfer_flags = in ? USBIP_URB_DIR_IN : 0;
	h.transfer_buffer_length = BufferSize;
	h.number_of_packets = USBIP_NON_ISO_PACKETS;
	h.interval = endpoint_interval(pdev, ep);

	if (!usbip_submit(pdev, req, &h, in ? nullptr : data, in ? 0 : BufferSize, nullptr, 0))
	{
		request_free(req);
		return -1;
	}
	return 0;
}

static void usbip_udev_cancel_all_transfer_request(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev || !pdev->pending)
		return;
	usbip_cancel_matching(pdev, TRUE, 0);
}

/* CANCEL_REQUEST has no answer of its own: a request that is no longer pending (answered
 * already) or a sync one (it ends with its timeout) is no error. Only a pending bulk, interrupt
 * or isochronous transfer is unlinked, and completes when the server answers the unlink. */
WINPR_ATTR_NODISCARD
static int usbip_udev_cancel_transfer_request(IUDEVICE* idev, UINT32 RequestId)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev || !pdev->pending)
		return -1;

	const UINT32 id = RequestId & 0x7FFFFFFF;
	UINT32 victim = 0;
	UINT32 unlinkSeqnum = 0;

	EnterCriticalSection(&pdev->lock);
	const size_t count = ArrayList_Count(pdev->pending);
	for (size_t i = 0; i < count; i++)
	{
		USBIP_REQUEST* req = ArrayList_GetItem(pdev->pending, i);
		if (req && (req->kind != USBIP_REQ_SYNC) && (req->requestId == id) &&
		    (req->unlinkSeqnum == 0))
		{
			req->unlinkSeqnum = next_seqnum(pdev);
			unlinkSeqnum = req->unlinkSeqnum;
			victim = req->seqnum;
			break;
		}
	}
	LeaveCriticalSection(&pdev->lock);

	if (unlinkSeqnum != 0)
		usbip_send_unlink(pdev, unlinkSeqnum, victim);
	else
		WLog_Print(pdev->urbdrc->log, WLOG_DEBUG,
		           "USB/IP %s: cancel of request 0x%08" PRIx32 ": not pending", pdev->info.busid,
		           id);
	return 0;
}

BASIC_STATE_FUNC_DEFINED(channelManager, IWTSVirtualChannelManager*)
BASIC_STATE_FUNC_DEFINED(channelID, UINT32)
BASIC_STATE_FUNC_DEFINED(channelCallback, GENERIC_CHANNEL_CALLBACK*)
BASIC_STATE_FUNC_DEFINED(ReqCompletion, UINT32)
BASIC_STATE_FUNC_DEFINED(bus_number, BYTE)
BASIC_STATE_FUNC_DEFINED(dev_number, BYTE)
BASIC_STATE_FUNC_DEFINED(port_number, UINT8)
BASIC_STATE_FUNC_DEFINED(MsConfig, MSUSB_CONFIG_DESCRIPTOR*)

BASIC_POINT_FUNC_DEFINED(udev, void*)
BASIC_POINT_FUNC_DEFINED(prev, void*)
BASIC_POINT_FUNC_DEFINED(next, void*)

WINPR_ATTR_NODISCARD
static UINT32 udev_get_UsbDevice(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev)
		return 0;
	return pdev->UsbDevice;
}

static void udev_set_UsbDevice(IUDEVICE* idev, UINT32 val)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev)
		return;
	pdev->UsbDevice = val;
}

/* the connection goes (usbipd gives the device back to its own driver), the receiver ends after
 * completing what was pending */
static void usbip_udev_free(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev)
		return;

	if (pdev->locksInitialized)
	{
		EnterCriticalSection(&pdev->lock);
		pdev->closing = TRUE;
		LeaveCriticalSection(&pdev->lock);
	}

	usbip_break(pdev);
	if (pdev->thread)
	{
		(void)WaitForSingleObject(pdev->thread, INFINITE);
		(void)CloseHandle(pdev->thread);
	}
	if (pdev->sock != INVALID_SOCKET)
		(void)closesocket(pdev->sock);

	ArrayList_Free(pdev->pending);
	if (pdev->locksInitialized)
	{
		DeleteCriticalSection(&pdev->lock);
		DeleteCriticalSection(&pdev->sendLock);
	}
	for (size_t i = 0; i < pdev->numConfigs; i++)
		usbip_config_free(&pdev->configs[i]);
	msusb_msconfig_free(pdev->MsConfig);
	free(pdev);
}

static void udev_load_interface(UDEVICE* pdev)
{
	WINPR_ASSERT(pdev);

	/* Basic */
	BASIC_STATE_FUNC_REGISTER(channelManager, pdev);
	BASIC_STATE_FUNC_REGISTER(channelID, pdev);
	BASIC_STATE_FUNC_REGISTER(channelCallback, pdev);
	BASIC_STATE_FUNC_REGISTER(UsbDevice, pdev);
	BASIC_STATE_FUNC_REGISTER(ReqCompletion, pdev);
	BASIC_STATE_FUNC_REGISTER(bus_number, pdev);
	BASIC_STATE_FUNC_REGISTER(dev_number, pdev);
	BASIC_STATE_FUNC_REGISTER(port_number, pdev);
	BASIC_STATE_FUNC_REGISTER(MsConfig, pdev);
	BASIC_STATE_FUNC_REGISTER(p_udev, pdev);
	BASIC_STATE_FUNC_REGISTER(p_prev, pdev);
	BASIC_STATE_FUNC_REGISTER(p_next, pdev);
	pdev->iface.isCompositeDevice = usbip_udev_is_composite_device;
	pdev->iface.isExist = usbip_udev_is_exist;
	pdev->iface.isAlreadySend = usbip_udev_is_already_send;
	pdev->iface.isChannelClosed = usbip_udev_is_channel_closed;
	pdev->iface.setAlreadySend = usbip_udev_set_already_send;
	pdev->iface.setChannelClosed = usbip_udev_channel_closed;
	pdev->iface.markChannelClosed = usbip_udev_mark_channel_closed;
	pdev->iface.getPath = usbip_udev_get_path;
	/* Transfer */
	pdev->iface.isoch_transfer = usbip_udev_isoch_transfer;
	pdev->iface.control_transfer = usbip_udev_control_transfer;
	pdev->iface.bulk_or_interrupt_transfer = usbip_udev_bulk_or_interrupt_transfer;
	pdev->iface.select_interface = usbip_udev_select_interface;
	pdev->iface.select_configuration = usbip_udev_select_configuration;
	pdev->iface.complete_msconfig_setup = usbip_udev_complete_msconfig_setup;
	pdev->iface.control_pipe_request = usbip_udev_control_pipe_request;
	pdev->iface.control_query_device_text = usbip_udev_control_query_device_text;
	pdev->iface.os_feature_descriptor_request = usbip_udev_os_feature_descriptor_request;
	pdev->iface.cancel_all_transfer_request = usbip_udev_cancel_all_transfer_request;
	pdev->iface.cancel_transfer_request = usbip_udev_cancel_transfer_request;
	pdev->iface.query_device_descriptor = usbip_udev_query_device_descriptor;
	pdev->iface.query_device_speed = usbip_udev_query_device_speed;
	pdev->iface.detach_kernel_driver = usbip_udev_detach_kernel_driver;
	pdev->iface.attach_kernel_driver = usbip_udev_attach_kernel_driver;
	pdev->iface.query_device_port_status = usbip_udev_query_device_port_status;
	pdev->iface.reset_device = usbip_udev_reset_device;
	pdev->iface.free = usbip_udev_free;
}

IUDEVICE* usbip_udev_new(URBDRC_PLUGIN* urbdrc, UINT16 port, const char* busid, HANDLE wakeup)
{
	WINPR_ASSERT(urbdrc);
	WINPR_ASSERT(busid);

	UDEVICE* pdev = (UDEVICE*)calloc(1, sizeof(UDEVICE));
	if (!pdev)
		return nullptr;

	pdev->urbdrc = urbdrc;
	pdev->sock = INVALID_SOCKET;
	pdev->wakeup = wakeup;
	udev_load_interface(pdev);

	if (!InitializeCriticalSectionAndSpinCount(&pdev->lock, 4000))
		goto fail;
	if (!InitializeCriticalSectionAndSpinCount(&pdev->sendLock, 4000))
	{
		DeleteCriticalSection(&pdev->lock);
		goto fail;
	}
	pdev->locksInitialized = TRUE;

	pdev->pending = ArrayList_New(FALSE);
	if (!pdev->pending)
		goto fail;

	if (urbdrc->listener_callback)
		udev_set_channelManager(&pdev->iface, urbdrc->listener_callback->channel_mgr);

	if (!usbip_import(pdev, port, busid))
		goto fail;

	pdev->thread = CreateThread(nullptr, 0, usbip_receiver, pdev, 0, nullptr);
	if (!pdev->thread)
		goto fail;

	if (!read_device_descriptor(pdev) || !read_config_descriptors(pdev))
		goto fail;

	USBIP_DEVICE_DESC* dd = &pdev->devDescriptor;
	const USBIP_CONFIG_DESC* config = pdev->active;
	if (config->numAltsettings == 0)
	{
		WLog_Print(urbdrc->log, WLOG_ERROR, "USB/IP %s: configuration %" PRIu8 " has no interface",
		           busid, config->bConfigurationValue);
		goto fail;
	}
	const USBIP_ALTSETTING_DESC* first = &config->altsettings[0];

	WLog_Print(urbdrc->log, WLOG_INFO,
	           "USB/IP %s imported: Vid: 0x%04" PRIX16 " Pid: 0x%04" PRIX16
	           " InterfaceClass = 0x%02" PRIx8,
	           busid, dd->idVendor, dd->idProduct, first->bInterfaceClass);

	/* Check composite device (the rule of libusb's backend) */
	if ((dd->bNumConfigurations == 1) && (config->bNumInterfaces > 1) &&
	    (dd->bDeviceClass == USB_CLASS_PER_INTERFACE))
		pdev->isCompositeDevice = 1;
	else if ((dd->bDeviceClass == 0xef) && (dd->bDeviceSubClass == USB_CLASS_COMM) &&
	         (dd->bDeviceProtocol == 0x01))
		pdev->isCompositeDevice = 1;
	else
		pdev->isCompositeDevice = 0;

	/* set device class to first interface class, as libusb's backend does */
	dd->bDeviceClass = first->bInterfaceClass;
	dd->bDeviceSubClass = first->bInterfaceSubClass;
	dd->bDeviceProtocol = first->bInterfaceProtocol;

	/* the bus and device numbers name the device in urbdrc (handles, InstanceId) */
	pdev->bus_number = (BYTE)(pdev->info.busnum & 0xFF);
	pdev->dev_number = (BYTE)(pdev->info.devnum & 0xFF);
	pdev->port_number = pdev->dev_number;
	/* the busid, cut to the 16 characters urbdrc uses for InstanceId and ContainerId */
	(void)_snprintf(pdev->path, sizeof(pdev->path), "%.16s", pdev->info.busid);

	pdev->MsConfig = msusb_msconfig_new();
	if (!pdev->MsConfig)
		goto fail;

	return &pdev->iface;

fail:
	pdev->iface.free(&pdev->iface);
	return nullptr;
}

BOOL usbip_udev_is_gone(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev)
		return TRUE;
	EnterCriticalSection(&pdev->lock);
	const BOOL gone = pdev->gone;
	LeaveCriticalSection(&pdev->lock);
	return gone;
}

const char* usbip_udev_busid(IUDEVICE* idev)
{
	UDEVICE* pdev = (UDEVICE*)idev;
	if (!pdev)
		return "";
	return pdev->info.busid;
}
