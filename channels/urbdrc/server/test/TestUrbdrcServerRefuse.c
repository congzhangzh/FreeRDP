/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A refused device closes its channel inside the read loop: the server never reads it again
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
#include <winpr/synch.h>
#include <winpr/wtsapi.h>

#include <freerdp/server/urbdrc.h>

/* A fake WTS layer: the server's channels are entries of this table. The first channel opened is
 * the control channel, which holds ADD_VIRTUAL_CHANNEL; the second, the device channel, holds
 * ADD_DEVICE for a device that no DeviceAdded admits (none is set), so the server retracts it and
 * closes that channel from inside its read loop (the shadow server's crash of 2026-12-06: the next
 * read went to a closed handle and hit WINPR_ASSERT(channel) in FreeRDP_WTSVirtualChannelRead) */

typedef struct
{
	BOOL open;
	HANDLE event;
	BYTE msg[512];
	size_t length; /* 0: nothing queued */
} fake_channel;

static fake_channel channels[4];
static size_t opened = 0;
static size_t badReads = 0;
static ULONG sessionId = 1;

static fake_channel* fake(HANDLE h)
{
	for (size_t i = 0; i < opened; i++)
	{
		if (h == &channels[i])
			return &channels[i];
	}
	return nullptr;
}

static BOOL WINAPI fake_query_session(HANDLE hServer, DWORD SessionId, WTS_INFO_CLASS c,
                                      LPSTR* ppBuffer, DWORD* pBytes)
{
	WINPR_UNUSED(hServer);
	WINPR_UNUSED(SessionId);
	if (c != WTSSessionId)
		return FALSE;
	*ppBuffer = (LPSTR)&sessionId;
	*pBytes = sizeof(sessionId);
	return TRUE;
}

static VOID WINAPI fake_free_memory(PVOID p)
{
	if (p != &sessionId)
		free(p);
}

static void put_header(wStream* s, UINT32 InterfaceId, UINT32 FunctionId)
{
	Stream_Write_UINT32(s, InterfaceId);
	Stream_Write_UINT32(s, 0); /* MessageId */
	Stream_Write_UINT32(s, FunctionId);
}

static void put_string(wStream* s, const char* a, size_t lengthWithNuls)
{
	Stream_Write_UINT32(s, (UINT32)lengthWithNuls);
	for (size_t i = 0; i < lengthWithNuls; i++)
		Stream_Write_UINT16(s, (UINT16)(BYTE)a[i]);
}

static HANDLE WINAPI fake_open(DWORD SessionId, LPSTR name, DWORD flags)
{
	WINPR_UNUSED(SessionId);
	WINPR_UNUSED(name);
	WINPR_UNUSED(flags);
	if (opened >= ARRAYSIZE(channels))
		return nullptr;
	fake_channel* ch = &channels[opened++];
	ch->open = TRUE;
	ch->event = CreateEventA(nullptr, TRUE, FALSE, nullptr);

	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticInit(&sbuffer, ch->msg, sizeof(ch->msg));
	if (opened == 1)
		put_header(s, 0x40000000u | 0x1u /* CLIENT_DEVICE_SINK */, 0x100 /* ADD_VIRTUAL_CHANNEL */);
	else
	{
		put_header(s, 0x40000000u | 0x1u, 0x101 /* ADD_DEVICE */);
		Stream_Write_UINT32(s, 1); /* NumUsbDevice */
		Stream_Write_UINT32(s, 5); /* UsbDevice */
		put_string(s, "1\0", 2);
		put_string(s, "USB\\VID_0781&PID_5591\0\0", 23);
		put_string(s, "USB\\Class_08&SubClass_06&Prot_50\0\0", 34);
		put_string(s, "{0}\0", 4);
		Stream_Write_UINT32(s, 28); /* USB_DEVICE_CAPABILITIES.CbSize */
		Stream_Zero(s, 24);
	}
	ch->length = Stream_GetPosition(s);
	return ch;
}

static BOOL WINAPI fake_close(HANDLE h)
{
	fake_channel* ch = fake(h);
	if (!ch)
		return FALSE;
	ch->open = FALSE;
	(void)CloseHandle(ch->event);
	ch->event = nullptr;
	return TRUE;
}

static BOOL WINAPI fake_query(HANDLE h, WTS_VIRTUAL_CLASS c, PVOID* ppBuffer, DWORD* pBytes)
{
	fake_channel* ch = fake(h);
	if (!ch || !ch->open)
		return FALSE;
	if (c == WTSVirtualEventHandle)
	{
		HANDLE* e = calloc(1, sizeof(HANDLE));
		if (!e)
			return FALSE;
		*e = ch->event;
		*ppBuffer = e;
		*pBytes = sizeof(HANDLE);
		return TRUE;
	}
	if (c == WTSVirtualChannelReady)
	{
		BOOL* r = calloc(1, sizeof(BOOL));
		if (!r)
			return FALSE;
		*r = TRUE;
		*ppBuffer = r;
		*pBytes = sizeof(BOOL);
		return TRUE;
	}
	return FALSE;
}

static BOOL WINAPI fake_read(HANDLE h, ULONG TimeOut, PCHAR Buffer, ULONG BufferSize,
                             PULONG pBytesRead)
{
	WINPR_UNUSED(TimeOut);
	fake_channel* ch = fake(h);
	if (!ch || !ch->open)
	{
		/* the real server asserts here */
		badReads++;
		(void)fprintf(stderr, "read on a %s channel\n", h ? "closed" : "NULL");
		SetLastError(ERROR_INVALID_HANDLE);
		return FALSE;
	}
	if (ch->length == 0)
	{
		SetLastError(ERROR_NO_DATA);
		*pBytesRead = 0;
		return FALSE;
	}
	*pBytesRead = (ULONG)ch->length;
	if (!Buffer)
		return TRUE;
	if (BufferSize < ch->length)
		return FALSE;
	memcpy(Buffer, ch->msg, ch->length);
	ch->length = 0;
	return TRUE;
}

static BOOL WINAPI fake_write(HANDLE h, PCHAR Buffer, ULONG Length, PULONG pBytesWritten)
{
	WINPR_UNUSED(Buffer);
	fake_channel* ch = fake(h);
	if (!ch || !ch->open)
		return FALSE;
	*pBytesWritten = Length;
	return TRUE;
}

int TestUrbdrcServerRefuse(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	static WtsApiFunctionTable table = WINPR_C_ARRAY_INIT;
	table.pQuerySessionInformationA = fake_query_session;
	table.pVirtualChannelOpenEx = fake_open;
	table.pVirtualChannelClose = fake_close;
	table.pVirtualChannelRead = fake_read;
	table.pVirtualChannelWrite = fake_write;
	table.pVirtualChannelQuery = fake_query;
	table.pFreeMemory = fake_free_memory;
	if (!WTSRegisterWtsApiFunctionTable(&table))
		return -1;

	int rc = -1;
	UrbdrcServerContext* context = urbdrc_server_context_new((HANDLE)&table);
	if (!context)
		return -1;
	if (urbdrc_server_open(context) != CHANNEL_RC_OK)
		goto out;

	/* pass 1: the control channel asks for a device channel; the same pass opens that channel,
	 * reads ADD_DEVICE, refuses the device and closes the channel. Pass 2: nothing left to read */
	for (int pass = 0; pass < 2; pass++)
		(void)urbdrc_server_check_events(context);

	if (opened != 2)
	{
		(void)fprintf(stderr, "%zu channels opened, expected 2\n", opened);
		goto out;
	}
	if (channels[1].open)
	{
		(void)fprintf(stderr, "the refused device's channel is still open\n");
		goto out;
	}
	if (badReads != 0)
	{
		(void)fprintf(stderr, "%zu reads on a closed channel\n", badReads);
		goto out;
	}
	rc = 0;
out:
	(void)urbdrc_server_close(context);
	urbdrc_server_context_free(context);
	return rc;
}
