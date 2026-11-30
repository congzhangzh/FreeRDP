/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The urbdrc usbip backend against a USB/IP server in this process (loopback, a thread)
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
 * The fake server is kit-web/test/usb-host/usbip-device.py's device in C: busid 1-1, VID:PID
 * 1d6b:0104, high speed, one HID interface with an interrupt IN endpoint 0x81. It answers
 * DEVLIST and IMPORT, the standard control requests, stalls SET_INTERFACE (the backend takes
 * that as success for a single altsetting), answers the first interrupt IN at once and holds the
 * second until it is unlinked.
 */

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#include "urbdrc_types.h"
#include "urbdrc_main.h"
#include "usbip.h"

#define CHECK(cond)                                                                 \
	do                                                                              \
	{                                                                               \
		if (!(cond))                                                                \
		{                                                                           \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			goto fail;                                                              \
		}                                                                           \
	} while (0)

UINT VCAPITYPE
usbip_freerdp_urbdrc_client_subsystem_entry(PFREERDP_URBDRC_SERVICE_ENTRY_POINTS pEntryPoints);

/* urbdrc_main.c's, which this test does not link: the device manager calls them */
BOOL add_device(IUDEVMAN* idevman, UINT32 flags, BYTE busnum, BYTE devnum, UINT16 idVendor,
                UINT16 idProduct)
{
	WINPR_UNUSED(idevman);
	WINPR_UNUSED(flags);
	WINPR_UNUSED(busnum);
	WINPR_UNUSED(devnum);
	WINPR_UNUSED(idVendor);
	WINPR_UNUSED(idProduct);
	return TRUE;
}

BOOL del_device(IUDEVMAN* idevman, UINT32 flags, BYTE busnum, BYTE devnum, UINT16 idVendor,
                UINT16 idProduct)
{
	WINPR_UNUSED(idevman);
	WINPR_UNUSED(flags);
	WINPR_UNUSED(busnum);
	WINPR_UNUSED(devnum);
	WINPR_UNUSED(idVendor);
	WINPR_UNUSED(idProduct);
	return FALSE; /* no listener: the device manager unregisters the device itself */
}

/* ------------------------------------------------------------------------------------------ */
/* the server */

static const BYTE kDevice[18] = { 18,   1,    0x00, 0x02, 0,    0, 0, 64, 0x6B,
	                              0x1D, 0x04, 0x01, 0x00, 0x01, 1, 2, 3,  1 };
static const BYTE kConfig[34] = { 9, 2, 34,   0,    1, 1, 0, 0x80, 50, 9, 4, 0, 0,    1, 3, 0, 0,
	                              0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 21, 0, 7, 5, 0x81, 3, 8, 0, 7 };

typedef struct
{
	SOCKET listener;
	UINT16 port;
	HANDLE thread;
	SOCKET device; /* the imported device's connection */
	UINT32 held;   /* the seqnum of the interrupt IN held, 0 when none */
	UINT32 interruptIns;
	UINT32 unlinks;
} FAKE_SERVER;

static BOOL send_all(SOCKET s, const void* data, size_t length)
{
	const char* p = data;
	while (length > 0)
	{
		const int n = _send(s, p, (int)length, 0);
		if (n <= 0)
			return FALSE;
		p += n;
		length -= (size_t)n;
	}
	return TRUE;
}

static BOOL recv_all(SOCKET s, void* data, size_t length)
{
	char* p = data;
	while (length > 0)
	{
		const int n = _recv(s, p, (int)length, 0);
		if (n <= 0)
			return FALSE;
		p += n;
		length -= (size_t)n;
	}
	return TRUE;
}

static void device_struct(BYTE out[USBIP_USB_DEVICE_LENGTH])
{
	USBIP_USB_DEVICE dev = { .busnum = 1,
		                     .devnum = 2,
		                     .speed = USBIP_SPEED_HIGH,
		                     .idVendor = 0x1D6B,
		                     .idProduct = 0x0104,
		                     .bcdDevice = 0x0100,
		                     .bConfigurationValue = 1,
		                     .bNumConfigurations = 1,
		                     .bNumInterfaces = 1 };
	(void)_snprintf(dev.path, sizeof(dev.path), "/sys/devices/fake/1-1");
	(void)_snprintf(dev.busid, sizeof(dev.busid), "1-1");
	usbip_usb_device_write(out, &dev);
}

static BOOL ret_submit(SOCKET s, UINT32 seqnum, INT32 status, const BYTE* data, UINT32 length)
{
	BYTE h[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	const USBIP_HEADER r = {
		.command = USBIP_RET_SUBMIT, .seqnum = seqnum, .status = status, .actual_length = length
	};
	if (!usbip_header_write(h, &r) || !send_all(s, h, sizeof(h)))
		return FALSE;
	return (length == 0) || send_all(s, data, length);
}

static BOOL control(SOCKET s, const USBIP_HEADER* h)
{
	const BYTE* setup = h->setup;
	const UINT16 value = (UINT16)(setup[2] | (setup[3] << 8));
	const UINT16 length = (UINT16)(setup[6] | (setup[7] << 8));
	BYTE reply[256] = WINPR_C_ARRAY_INIT;
	size_t n = 0;
	INT32 status = 0;

	if ((setup[0] == 0x80) && (setup[1] == 6))
	{
		switch (value >> 8)
		{
			case 1:
				memcpy(reply, kDevice, sizeof(kDevice));
				n = sizeof(kDevice);
				break;
			case 2:
				memcpy(reply, kConfig, sizeof(kConfig));
				n = sizeof(kConfig);
				break;
			case 3:
			{
				const char text[] = "Kit Test Device";
				if ((value & 0xFF) != 2)
				{
					status = -USBIP_EPIPE;
					break;
				}
				reply[0] = (BYTE)(2 + 2 * (sizeof(text) - 1));
				reply[1] = 3;
				for (size_t i = 0; i < sizeof(text) - 1; i++)
					reply[2 + 2 * i] = (BYTE)text[i];
				n = reply[0];
				break;
			}
			default:
				status = -USBIP_EPIPE;
				break;
		}
	}
	else if ((setup[0] == 0x00) && (setup[1] == 9)) /* SET_CONFIGURATION */
		n = 0;
	else
		status = -USBIP_EPIPE; /* SET_INTERFACE and anything else */

	if (n > length)
		n = length;
	return ret_submit(s, h->seqnum, status, reply, (UINT32)n);
}

static void serve_device(FAKE_SERVER* srv, SOCKET s)
{
	for (;;)
	{
		BYTE raw[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
		USBIP_HEADER h = WINPR_C_ARRAY_INIT;
		if (!recv_all(s, raw, sizeof(raw)) || !usbip_header_read(raw, &h))
			return;

		if (h.command == USBIP_CMD_SUBMIT)
		{
			BYTE out[256] = WINPR_C_ARRAY_INIT;
			if ((h.direction == USBIP_DIR_OUT) && (h.transfer_buffer_length > 0))
			{
				if ((h.transfer_buffer_length > sizeof(out)) ||
				    !recv_all(s, out, h.transfer_buffer_length))
					return;
			}
			if (h.ep == 0)
			{
				if (!control(s, &h))
					return;
			}
			else if ((h.ep == 1) && (h.direction == USBIP_DIR_IN) && (h.interval == 64))
			{
				srv->interruptIns++;
				if (srv->interruptIns == 1)
				{
					const BYTE report[8] = { 'K', 'I', 'T', 1, 0, 0, 0, 0 };
					if (!ret_submit(s, h.seqnum, 0, report, sizeof(report)))
						return;
				}
				else
					srv->held = h.seqnum;
			}
			else if (!ret_submit(s, h.seqnum, -USBIP_EPIPE, nullptr, 0))
				return;
		}
		else if (h.command == USBIP_CMD_UNLINK)
		{
			srv->unlinks++;
			const BOOL held = (srv->held != 0) && (h.unlink_seqnum == srv->held);
			if (held)
				srv->held = 0;
			BYTE r[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
			const USBIP_HEADER u = { .command = USBIP_RET_UNLINK,
				                     .seqnum = h.seqnum,
				                     .status = held ? -USBIP_ECONNRESET : 0 };
			if (!usbip_header_write(r, &u) || !send_all(s, r, sizeof(r)))
				return;
		}
		else
			return;
	}
}

static DWORD WINAPI server_thread(LPVOID arg)
{
	FAKE_SERVER* srv = arg;
	for (;;)
	{
		struct sockaddr_in peer = WINPR_C_ARRAY_INIT;
		int peerLength = sizeof(peer); /* WinPR's _accept needs both */
		SOCKET s = _accept(srv->listener, (struct sockaddr*)&peer, &peerLength);
		if (s == INVALID_SOCKET)
			return 0;

		BYTE op[USBIP_OP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
		UINT16 code = 0;
		if (recv_all(s, op, sizeof(op)))
		{
			usbip_op_header_read(op, nullptr, &code, nullptr);
			BYTE dev[USBIP_USB_DEVICE_LENGTH] = WINPR_C_ARRAY_INIT;
			device_struct(dev);

			if (code == USBIP_OP_REQ_DEVLIST)
			{
				BYTE reply[USBIP_OP_HEADER_LENGTH + 4] = WINPR_C_ARRAY_INIT;
				const BYTE iface[USBIP_USB_INTERFACE_LENGTH] = { 3, 0, 0, 0 };
				usbip_op_header_write(reply, USBIP_OP_REP_DEVLIST, 0);
				usbip_put32(&reply[USBIP_OP_HEADER_LENGTH], 1);
				(void)(send_all(s, reply, sizeof(reply)) && send_all(s, dev, sizeof(dev)) &&
				       send_all(s, iface, sizeof(iface)));
			}
			else if (code == USBIP_OP_REQ_IMPORT)
			{
				BYTE busid[USBIP_BUSID_SIZE] = WINPR_C_ARRAY_INIT;
				BYTE reply[USBIP_OP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
				const BOOL known =
				    recv_all(s, busid, sizeof(busid)) && (strcmp((const char*)busid, "1-1") == 0);
				usbip_op_header_write(reply, USBIP_OP_REP_IMPORT, known ? 0 : 1);
				if (known && send_all(s, reply, sizeof(reply)) && send_all(s, dev, sizeof(dev)))
				{
					srv->device = s;
					serve_device(srv, s);
					srv->device = INVALID_SOCKET;
				}
				else
					(void)send_all(s, reply, sizeof(reply));
			}
		}
		(void)closesocket(s);
	}
}

static BOOL server_start(FAKE_SERVER* srv)
{
	srv->device = INVALID_SOCKET;
	srv->listener = _socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (srv->listener == INVALID_SOCKET)
		return FALSE;

	struct sockaddr_in addr = WINPR_C_ARRAY_INIT;
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0; /* any free port */
	int len = sizeof(addr);
	if ((_bind(srv->listener, (struct sockaddr*)&addr, sizeof(addr)) != 0) ||
	    (_listen(srv->listener, 4) != 0) ||
	    (_getsockname(srv->listener, (struct sockaddr*)&addr, &len) != 0))
		return FALSE;
	srv->port = ntohs(addr.sin_port);
	srv->thread = CreateThread(nullptr, 0, server_thread, srv, 0, nullptr);
	return srv->thread != nullptr;
}

static void server_stop(FAKE_SERVER* srv)
{
	if (srv->listener != INVALID_SOCKET)
	{
		(void)_shutdown(srv->listener, 2);
		(void)closesocket(srv->listener);
	}
	if (srv->thread)
	{
		(void)WaitForSingleObject(srv->thread, 5000);
		(void)CloseHandle(srv->thread);
	}
}

/* ------------------------------------------------------------------------------------------ */
/* the client side: a URBDRC_PLUGIN with nothing but what the backend uses */

static IUDEVMAN* g_udevman = nullptr;

static BOOL register_udevman(IWTSPlugin* plugin, IUDEVMAN* udevman)
{
	URBDRC_PLUGIN* urbdrc = (URBDRC_PLUGIN*)plugin;
	urbdrc->udevman = udevman;
	g_udevman = udevman;
	return TRUE;
}

typedef struct
{
	HANDLE event;
	UINT32 status;
	UINT32 size;
	UINT32 requestId;
	BYTE data[8];
} COMPLETION;

static COMPLETION g_completion;

static void transfer_cb(IUDEVICE* idev, GENERIC_CHANNEL_CALLBACK* callback, wStream* out,
                        UINT32 InterfaceId, BOOL noAck, UINT32 MessageId, UINT32 RequestId,
                        UINT32 NumberOfPackets, UINT32 status, UINT32 StartFrame, UINT32 ErrorCount,
                        UINT32 OutputBufferSize, int transferDir)
{
	WINPR_UNUSED(idev);
	WINPR_UNUSED(callback);
	WINPR_UNUSED(InterfaceId);
	WINPR_UNUSED(noAck);
	WINPR_UNUSED(MessageId);
	WINPR_UNUSED(NumberOfPackets);
	WINPR_UNUSED(StartFrame);
	WINPR_UNUSED(ErrorCount);
	WINPR_UNUSED(transferDir);

	g_completion.status = status;
	g_completion.size = OutputBufferSize;
	g_completion.requestId = RequestId;
	if ((OutputBufferSize <= sizeof(g_completion.data)) &&
	    (Stream_Capacity(out) >= 36 + OutputBufferSize))
		memcpy(g_completion.data, Stream_Buffer(out) + 36, OutputBufferSize);
	Stream_Free(out, TRUE);
	(void)SetEvent(g_completion.event);
}

int TestUsbipClient(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = -1;
	FAKE_SERVER srv = { .listener = INVALID_SOCKET };
	URBDRC_PLUGIN urbdrc = WINPR_C_ARRAY_INIT;
	MSUSB_CONFIG_DESCRIPTOR* MsConfig = nullptr;
	WSADATA wsa = WINPR_C_ARRAY_INIT;
	char portArg[32] = WINPR_C_ARRAY_INIT;
	char* args[] = { "urbdrc", "sys:usbip", portArg };
	const ADDIN_ARGV argv2 = { .argc = ARRAYSIZE(args), .argv = args };
	FREERDP_URBDRC_SERVICE_ENTRY_POINTS ep = WINPR_C_ARRAY_INIT;

	g_completion.event = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	CHECK(g_completion.event);
	CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
	CHECK(server_start(&srv));
	(void)_snprintf(portArg, sizeof(portArg), "port:%" PRIu16, srv.port);

	urbdrc.log = WLog_Get(TAG);
	ep.plugin = &urbdrc.iface;
	ep.pRegisterUDEVMAN = register_udevman;
	ep.args = &argv2;
	CHECK(usbip_freerdp_urbdrc_client_subsystem_entry(&ep) == CHANNEL_RC_OK);
	CHECK(g_udevman);

	/* DEVLIST, IMPORT, device and configuration descriptors */
	CHECK(g_udevman->register_udevice(g_udevman, 0, 0, 0x1D6B, 0x0104,
	                                  UDEVMAN_FLAG_ADD_BY_VID_PID) == 1);
	CHECK(g_udevman->get_device_num(g_udevman) == 1);
	g_udevman->rewind(g_udevman);
	IUDEVICE* dev = g_udevman->get_next(g_udevman);
	CHECK(dev);
	CHECK(dev->query_device_descriptor(dev, ID_VENDOR) == 0x1D6B);
	CHECK(dev->query_device_descriptor(dev, ID_PRODUCT) == 0x0104);
	CHECK(dev->query_device_descriptor(dev, BCD_USB) == 0x0200);
	CHECK(dev->query_device_descriptor(dev, B_DEVICE_CLASS) == 3); /* the first interface's */
	CHECK(dev->query_device_speed(dev) == DEVICE_SPEED_HIGH);
	CHECK(strcmp(dev->getPath(dev), "1-1") == 0);
	CHECK((dev->get_bus_number(dev) == 1) && (dev->get_dev_number(dev) == 2));
	CHECK(dev->isExist(dev) == 1);
	CHECK(dev->isCompositeDevice(dev) == 0);

	/* a sync control transfer */
	{
		BYTE buffer[64] = WINPR_C_ARRAY_INIT;
		UINT32 size = 18;
		UINT32 usbd = 0xFFFFFFFF;
		CHECK(dev->control_transfer(dev, 1, 0, 0, 0x80, 6, 0x0100, 0, &usbd, &size, buffer, 1000));
		CHECK((usbd == USBD_STATUS_SUCCESS) && (size == 18));
		CHECK(memcmp(buffer, kDevice, sizeof(kDevice)) == 0);

		size = 0;
		CHECK(dev->control_transfer(dev, 2, 0, 0, 0x40, 0x77, 0, 0, &usbd, &size, buffer, 1000));
		CHECK(usbd == USBD_STATUS_STALL_PID);
	}

	/* device text from the product string */
	{
		BYTE text[0x100] = WINPR_C_ARRAY_INIT;
		UINT8 size = 0xFF;
		CHECK(dev->control_query_device_text(dev, DeviceTextDescription, 0x0409, &size, text) ==
		      S_OK);
		CHECK(size == 2 * 16); /* "Kit Test Device" and its '\0' */
		CHECK((text[0] == 'K') && (text[2] == 'i') && (text[30] == 0) && (text[31] == 0));
	}

	/* select configuration 1, its interface (stalled by the server: one altsetting, no error),
	 * then the pipes */
	CHECK(dev->select_configuration(dev, 1) == 0);
	CHECK(dev->select_interface(dev, 0, 0) == 0);
	MsConfig = msusb_msconfig_new();
	CHECK(MsConfig);
	MsConfig->bConfigurationValue = 1;
	MsConfig->NumInterfaces = 1;
	MsConfig->MsInterfaces = calloc(1, sizeof(MSUSB_INTERFACE_DESCRIPTOR*));
	CHECK(MsConfig->MsInterfaces);
	MsConfig->MsInterfaces[0] = calloc(1, sizeof(MSUSB_INTERFACE_DESCRIPTOR));
	CHECK(MsConfig->MsInterfaces[0]);
	CHECK(dev->complete_msconfig_setup(dev, MsConfig) == MsConfig);
	{
		MSUSB_CONFIG_DESCRIPTOR* cfg = MsConfig;
		MsConfig = nullptr; /* the device owns it now */
		CHECK(cfg->ConfigurationHandle == 0x01020001);
		CHECK(cfg->MsInterfaces[0]->NumberOfPipes == 1);
		const MSUSB_PIPE_DESCRIPTOR* pipe = cfg->MsInterfaces[0]->MsPipes[0];
		CHECK(pipe->PipeHandle == 0x01020081);
		CHECK((pipe->MaximumPacketSize == 8) && (pipe->PipeType == INTERRUPT_TRANSFER));
	}

	/* an interrupt IN answered at once (interval: 2^(7-1) microframes at high speed) */
	(void)ResetEvent(g_completion.event);
	CHECK(dev->bulk_or_interrupt_transfer(dev, nullptr, 10, 0x21, 0x81, 1, FALSE, 8, nullptr,
	                                      USBD_TRANSFER_DIRECTION_IN, transfer_cb, 10000) == 0);
	CHECK(WaitForSingleObject(g_completion.event, 5000) == WAIT_OBJECT_0);
	CHECK((g_completion.status == USBD_STATUS_SUCCESS) && (g_completion.size == 8));
	CHECK((g_completion.requestId == 0x21) && (memcmp(g_completion.data, "KIT\x01", 4) == 0));

	/* one the server holds: cancelled, it completes without data and with a success status */
	(void)ResetEvent(g_completion.event);
	CHECK(dev->bulk_or_interrupt_transfer(dev, nullptr, 11, 0x22, 0x81, 1, FALSE, 8, nullptr,
	                                      USBD_TRANSFER_DIRECTION_IN, transfer_cb, 10000) == 0);
	CHECK(WaitForSingleObject(g_completion.event, 300) == WAIT_TIMEOUT);
	CHECK(dev->cancel_transfer_request(dev, 0x22) == 0);
	CHECK(WaitForSingleObject(g_completion.event, 5000) == WAIT_OBJECT_0);
	CHECK((g_completion.status == USBD_STATUS_SUCCESS) && (g_completion.size == 0));
	CHECK(g_completion.requestId == 0x22);
	CHECK(srv.unlinks == 1);

	/* a request that is not pending: no error, nothing on the wire */
	CHECK(dev->cancel_transfer_request(dev, 0x22) == 0);
	CHECK(dev->cancel_transfer_request(dev, 0x1234) == 0);

	/* the server lets the device go: it fails, the device manager retracts it */
	CHECK(srv.device != INVALID_SOCKET);
	(void)_shutdown(srv.device, 2);
	for (int i = 0; (i < 50) && (g_udevman->get_device_num(g_udevman) != 0); i++)
		Sleep(100);
	CHECK(g_udevman->get_device_num(g_udevman) == 0);

	rc = 0;
fail:
	msusb_msconfig_free(MsConfig);
	if (g_udevman)
		g_udevman->free(g_udevman);
	server_stop(&srv);
	if (g_completion.event)
		(void)CloseHandle(g_completion.event);
	(void)WSACleanup();
	return rc;
}
