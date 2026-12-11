/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The server's TS_URB requests, read back with the client's own parsers (urbdrc-common)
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

#include <winpr/stream.h>

#include <freerdp/server/urbdrc.h>

#include "../../common/msusb.h"
#include "../urbdrc_device.h"

#define CHECK(cond)                                                                        \
	do                                                                                     \
	{                                                                                      \
		if (!(cond))                                                                       \
		{                                                                                  \
			(void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			goto fail;                                                                     \
		}                                                                                  \
	} while (0)

/* a configuration: interface 0, a vendor-page HID with one interrupt IN endpoint (as the probe's
 * device); interface 1 with two alternate settings: none, then two bulk endpoints */
static const BYTE config[] = {
	9,    2,    66,   0,    2,    1,    0,
	0x80, 50, /* configuration: wTotalLength 66, 2 interfaces, value 1 */
	9,    4,    0,    0,    1,    3,    0,
	0,    0, /* interface 0 alt 0, 1 endpoint, HID */
	9,    0x21, 0x11, 0x01, 0,    1,    0x22,
	21,   0,                               /* HID descriptor */
	7,    5,    0x81, 3,    8,    0,    7, /* endpoint 0x81 interrupt, 8 bytes */
	9,    4,    1,    0,    0,    0xFF, 0,
	0,    0, /* interface 1 alt 0, no endpoint */
	9,    4,    1,    1,    2,    0xFF, 0,
	0,    0,                               /* interface 1 alt 1, 2 endpoints */
	7,    5,    0x02, 2,    0x00, 0x02, 0, /* endpoint 0x02 bulk, 512 */
	7,    5,    0x83, 2,    0x00, 0x02, 0, /* endpoint 0x83 bulk, 512 */
};

static BOOL check_header(wStream* s, UINT16 function, UINT32 requestId)
{
	const size_t length = Stream_GetPosition(s);
	Stream_ResetPosition(s);
	const UINT16 size = Stream_Get_UINT16(s);
	const UINT16 fn = Stream_Get_UINT16(s);
	const UINT32 id = Stream_Get_UINT32(s);
	return (size == length) && (fn == function) && (id == requestId);
}

static BOOL test_select_configuration(void)
{
	BOOL rc = FALSE;
	MSUSB_CONFIG_DESCRIPTOR* cfg = nullptr;
	wStream* s = Stream_New(nullptr, 256);
	wStream* out = Stream_New(nullptr, 256);
	CHECK(s && out);
	CHECK(urbdrc_server_write_select_configuration(s, 7, config, sizeof(config)));
	const size_t length = Stream_GetPosition(s);
	CHECK(check_header(s, URBDRC_TS_URB_SELECT_CONFIGURATION, 7));

	/* as the client's urb_select_configuration reads it */
	const BYTE valid = Stream_Get_UINT8(s);
	Stream_Seek(s, 3);
	const UINT32 interfaces = Stream_Get_UINT32(s);
	CHECK(valid == 1);
	CHECK(interfaces == 2); /* the first alternate setting of each */
	if (!Stream_SetLength(s, length))
		goto fail;
	cfg = msusb_msconfig_read(s, interfaces);
	CHECK(cfg);
	CHECK(cfg->bConfigurationValue == 1);
	CHECK(cfg->wTotalLength == sizeof(config));
	CHECK(cfg->MsInterfaces[0]->InterfaceNumber == 0);
	CHECK(cfg->MsInterfaces[0]->AlternateSetting == 0);
	CHECK(cfg->MsInterfaces[0]->NumberOfPipes == 1);
	CHECK(cfg->MsInterfaces[0]->MsPipes[0]->MaximumPacketSize == 8);
	CHECK(cfg->MsInterfaces[1]->InterfaceNumber == 1);
	CHECK(cfg->MsInterfaces[1]->NumberOfPipes == 0);
	CHECK(Stream_GetRemainingLength(s) == 3); /* the descriptor's last 3 bytes, unread */

	/* the client's result, read back: endpoint 0x81's pipe handle */
	cfg->ConfigurationHandle = 0x01020001;
	cfg->MsInterfaces[0]->InterfaceHandle = 0x00020000;
	cfg->MsInterfaces[0]->MsPipes[0]->bEndpointAddress = 0x81;
	cfg->MsInterfaces[0]->MsPipes[0]->PipeHandle = 0x01020081;
	Stream_Write_UINT16(out, 0); /* TS_URB_RESULT_HEADER, its size set below */
	Stream_Write_UINT16(out, 0);
	Stream_Write_UINT32(out, URBDRC_USBD_STATUS_SUCCESS);
	CHECK(msusb_msconfig_write(cfg, out));
	{
		UINT32 handle = 0;
		UINT32 pipes[32] = { 0 };
		CHECK(urbdrc_server_read_pipe_handles(Stream_Buffer(out), (UINT32)Stream_GetPosition(out),
		                                      TRUE, &handle, pipes));
		CHECK(handle == 0x01020001);
		CHECK(pipes[urbdrc_server_endpoint_index(0x81)] == 0x01020081);
		CHECK(pipes[urbdrc_server_endpoint_index(0x01)] == 0);
	}
	rc = TRUE;
fail:
	msusb_msconfig_free(cfg);
	Stream_Free(s, TRUE);
	Stream_Free(out, TRUE);
	return rc;
}

static BOOL test_select_interface(void)
{
	BOOL rc = FALSE;
	MSUSB_INTERFACE_DESCRIPTOR* iface = nullptr;
	wStream* s = Stream_New(nullptr, 256);
	CHECK(s);
	CHECK(urbdrc_server_write_select_interface(s, 9, 0x01020001, config, sizeof(config), 1, 1));
	const size_t length = Stream_GetPosition(s);
	CHECK(check_header(s, URBDRC_TS_URB_SELECT_INTERFACE, 9));
	CHECK(Stream_Get_UINT32(s) == 0x01020001);
	if (!Stream_SetLength(s, length))
		goto fail;
	iface = msusb_msinterface_read(s);
	CHECK(iface);
	CHECK(iface->InterfaceNumber == 1);
	CHECK(iface->AlternateSetting == 1);
	CHECK(iface->NumberOfPipes == 2);
	CHECK(iface->MsPipes[0]->MaximumPacketSize == 512);
	CHECK(Stream_GetRemainingLength(s) == 0);
	CHECK(!urbdrc_server_write_select_interface(s, 9, 0, config, sizeof(config), 1, 2));
	rc = TRUE;
fail:
	msusb_msinterface_free(iface);
	Stream_Free(s, TRUE);
	return rc;
}

static BOOL test_transfers(void)
{
	BOOL rc = FALSE;
	const BYTE setup[8] = { 0x80, 6, 0, 1, 0, 0, 18, 0 };
	wStream* s = Stream_New(nullptr, 64);
	CHECK(s);

	/* as the client's urb_control_transfer reads it (URB_CONTROL_TRANSFER_EXTERNAL) */
	CHECK(urbdrc_server_write_control_transfer(s, 0x7FFFFFFF, URBDRC_USBD_TRANSFER_DIRECTION_IN,
	                                           5000, setup));
	CHECK(Stream_GetPosition(s) == 28);
	CHECK(check_header(s, URBDRC_TS_URB_CONTROL_TRANSFER_EX, 0x7FFFFFFF));
	CHECK(Stream_Get_UINT32(s) == 0); /* PipeHandle: endpoint 0 */
	CHECK(Stream_Get_UINT32(s) == URBDRC_USBD_TRANSFER_DIRECTION_IN);
	CHECK(Stream_Get_UINT32(s) == 5000);
	CHECK(memcmp(Stream_ConstPointer(s), setup, 8) == 0);

	/* RequestId's bit 31 (NoAck) is never set */
	Stream_ResetPosition(s);
	CHECK(urbdrc_server_write_bulk_or_interrupt(s, 0x80000005, 0x01020081,
	                                            URBDRC_USBD_TRANSFER_DIRECTION_IN));
	CHECK(Stream_GetPosition(s) == 16);
	CHECK(check_header(s, URBDRC_TS_URB_BULK_OR_INTERRUPT_TRANSFER, 5));
	CHECK(Stream_Get_UINT32(s) == 0x01020081);

	Stream_ResetPosition(s);
	CHECK(urbdrc_server_write_pipe_request(s, 3, URBDRC_TS_URB_SYNC_RESET_PIPE_AND_CLEAR_STALL,
	                                       0x83));
	CHECK(Stream_GetPosition(s) == 12);
	CHECK(check_header(s, URBDRC_TS_URB_SYNC_RESET_PIPE_AND_CLEAR_STALL, 3));

	/* a broken descriptor is refused */
	Stream_ResetPosition(s);
	CHECK(!urbdrc_server_write_select_configuration(s, 1, config, 8));
	rc = TRUE;
fail:
	Stream_Free(s, TRUE);
	return rc;
}

static BOOL test_device_reference(void)
{
	/* A Windows server request example in MS-RDPEUSB 4.1.4 addresses device 0.
	 * The device channel has its own context after ADD_DEVICE. */
	for (UINT32 id = 0; id <= 5; id++)
	{
		if (!urbdrc_device_reference_valid(1, id))
		{
			(void)fprintf(stderr, "ADD_DEVICE rejected a valid device reference\n");
			return FALSE;
		}
	}
	return !urbdrc_device_reference_valid(0, 0) && !urbdrc_device_reference_valid(2, 5) &&
	       !urbdrc_device_reference_valid(1, 0x40000000u) &&
	       !urbdrc_device_reference_valid(1, 0x80000005u);
}

int TestUrbdrcServerRequests(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	if (!test_device_reference() || !test_select_configuration())
		return -1;
	if (!test_select_interface())
		return -1;
	if (!test_transfers())
		return -1;
	printf("TestUrbdrcServerRequests: PASS\n");
	return 0;
}
