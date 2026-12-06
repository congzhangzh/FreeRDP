/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * USB Devices Virtual Channel Extension [MS-RDPEUSB], server side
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

#include <freerdp/config.h>

#include <winpr/assert.h>
#include <winpr/collections.h>
#include <winpr/string.h>
#include <winpr/wtsapi.h>

#include <freerdp/channels/log.h>
#include <freerdp/server/urbdrc.h>

#define TAG CHANNELS_TAG("urbdrc.server")

/* the name Windows opens it with, and the one FreeRDP's client listens on */
#define URBDRC_SERVER_CHANNEL "URBDRC"

/* [MS-RDPEUSB] 2.2.1 Shared Message Header: InterfaceId's two top bits */
#define STREAM_ID_NONE 0x00000000u
#define STREAM_ID_PROXY 0x40000000u
#define STREAM_ID_STUB 0x80000000u
#define INTERFACE_ID_MASK 0x3FFFFFFFu

/* interfaces */
#define CAPABILITIES_NEGOTIATOR 0x00000000u
#define CLIENT_DEVICE_SINK 0x00000001u
#define SERVER_CHANNEL_NOTIFICATION 0x00000002u
#define CLIENT_CHANNEL_NOTIFICATION 0x00000003u

/* functions */
#define RIMCALL_RELEASE 0x00000001u
#define RIM_EXCHANGE_CAPABILITY_REQUEST 0x00000100u
#define CHANNEL_CREATED 0x00000100u
#define ADD_VIRTUAL_CHANNEL 0x00000100u
#define ADD_DEVICE 0x00000101u
#define CANCEL_REQUEST 0x00000100u
#define REGISTER_REQUEST_CALLBACK 0x00000101u
#define TRANSFER_IN_REQUEST 0x00000105u
#define TRANSFER_OUT_REQUEST 0x00000106u
#define RETRACT_DEVICE 0x00000107u
#define IOCONTROL_COMPLETION 0x00000100u
#define URB_COMPLETION 0x00000101u
#define URB_COMPLETION_NO_DATA 0x00000102u

#define RIM_CAPABILITY_VERSION_01 0x00000001u

/* RequestCompletion interface ids, apart from the client's own interfaces (1 and 3) */
#define REQUEST_COMPLETION_BASE 0x00000100u

typedef enum
{
	URBDRC_CH_PENDING, /* asked for, the client has not opened it yet */
	URBDRC_CH_OPEN,
	URBDRC_CH_CLOSED
} urbdrc_channel_state;

typedef struct
{
	HANDLE handle;
	HANDLE event;
	urbdrc_channel_state state;
	BOOL control;
	UINT32 messageId;
	BOOL hasDevice; /* ADD_DEVICE came, UsbDevice is set */
	BOOL admitted;
	UINT32 UsbDevice;
} urbdrc_channel;

typedef struct
{
	UrbdrcServerContext context;
	DWORD SessionId;
	urbdrc_channel* controlChannel;
	wArrayList* channels; /* urbdrc_channel*, the control channel first */
	wStream* buffer;
} urbdrc_server;

/* ------------------------------------------------------------------------------------------ */
/* channels */

static void channel_free(void* obj)
{
	urbdrc_channel* ch = obj;
	if (!ch)
		return;
	if (ch->handle)
		(void)WTSVirtualChannelClose(ch->handle);
	free(ch);
}

static urbdrc_channel* channel_open(urbdrc_server* srv, BOOL control)
{
	WINPR_ASSERT(srv);
	urbdrc_channel* ch = calloc(1, sizeof(urbdrc_channel));
	if (!ch)
		return nullptr;
	ch->control = control;

	char name[] = URBDRC_SERVER_CHANNEL;
	ch->handle = WTSVirtualChannelOpenEx(srv->SessionId, name, WTS_CHANNEL_OPTION_DYNAMIC);
	if (!ch->handle)
	{
		WLog_ERR(TAG, "WTSVirtualChannelOpenEx(%s) failed: %" PRIu32, name, GetLastError());
		goto fail;
	}

	void* buffer = nullptr;
	DWORD length = 0;
	if (!WTSVirtualChannelQuery(ch->handle, WTSVirtualEventHandle, &buffer, &length) ||
	    (length != sizeof(HANDLE)))
	{
		WLog_ERR(TAG, "WTSVirtualChannelQuery(WTSVirtualEventHandle) failed");
		WTSFreeMemory(buffer);
		goto fail;
	}
	ch->event = *(HANDLE*)buffer;
	WTSFreeMemory(buffer);
	ch->state = URBDRC_CH_PENDING;

	if (!ArrayList_Append(srv->channels, ch))
		goto fail;
	return ch;

fail:
	channel_free(ch);
	return nullptr;
}

/* 1 open, 0 not yet, -1 failed or closed */
static int channel_ready(urbdrc_channel* ch)
{
	void* buffer = nullptr;
	DWORD length = 0;
	if (!WTSVirtualChannelQuery(ch->handle, WTSVirtualChannelReady, &buffer, &length))
		return -1;
	const BOOL ready = (length == sizeof(BOOL)) ? *(BOOL*)buffer : FALSE;
	WTSFreeMemory(buffer);
	return ready ? 1 : 0;
}

static wStream* message_new(urbdrc_channel* ch, UINT32 InterfaceId, UINT32 FunctionId,
                            size_t payload)
{
	wStream* s = Stream_New(nullptr, 12 + payload);
	if (!s)
		return nullptr;
	Stream_Write_UINT32(s, InterfaceId);
	Stream_Write_UINT32(s, ch->messageId++);
	Stream_Write_UINT32(s, FunctionId);
	return s;
}

static UINT message_send(urbdrc_channel* ch, wStream* s)
{
	UINT error = CHANNEL_RC_OK;
	ULONG written = 0;
	const size_t length = Stream_GetPosition(s);

	if ((ch->state != URBDRC_CH_OPEN) || (length > UINT32_MAX))
		error = ERROR_INVALID_STATE;
	else if (!WTSVirtualChannelWrite(ch->handle, Stream_BufferAs(s, char), (ULONG)length,
	                                 &written) ||
	         (written != length))
		error = ERROR_INTERNAL_ERROR;

	Stream_Free(s, TRUE);
	return error;
}

static UINT send_capability_request(urbdrc_channel* ch)
{
	wStream* s = message_new(ch, STREAM_ID_NONE | CAPABILITIES_NEGOTIATOR,
	                         RIM_EXCHANGE_CAPABILITY_REQUEST, 4);
	if (!s)
		return ERROR_OUTOFMEMORY;
	Stream_Write_UINT32(s, RIM_CAPABILITY_VERSION_01); /* CapabilityValue */
	return message_send(ch, s);
}

static UINT send_channel_created(urbdrc_channel* ch)
{
	wStream* s =
	    message_new(ch, STREAM_ID_PROXY | SERVER_CHANNEL_NOTIFICATION, CHANNEL_CREATED, 12);
	if (!s)
		return ERROR_OUTOFMEMORY;
	Stream_Write_UINT32(s, 1); /* MajorVersion */
	Stream_Write_UINT32(s, 0); /* MinorVersion */
	Stream_Write_UINT32(s, 0); /* Capabilities */
	return message_send(ch, s);
}

/* FreeRDP's client announces its devices (control channel) or sends ADD_DEVICE (a device's
 * channel) only once the server releases the notification interface, as Windows does */
static UINT send_release(urbdrc_channel* ch, UINT32 InterfaceId)
{
	wStream* s = message_new(ch, InterfaceId, RIMCALL_RELEASE, 0);
	if (!s)
		return ERROR_OUTOFMEMORY;
	return message_send(ch, s);
}

static UINT send_register_request_callback(urbdrc_channel* ch)
{
	wStream* s = message_new(ch, STREAM_ID_PROXY | ch->UsbDevice, REGISTER_REQUEST_CALLBACK, 8);
	if (!s)
		return ERROR_OUTOFMEMORY;
	Stream_Write_UINT32(s, 1);                                       /* NumRequestCompletion */
	Stream_Write_UINT32(s, REQUEST_COMPLETION_BASE + ch->UsbDevice); /* RequestCompletion */
	return message_send(ch, s);
}

static urbdrc_channel* device_channel(urbdrc_server* srv, UINT32 UsbDevice)
{
	const size_t count = ArrayList_Count(srv->channels);
	for (size_t i = 0; i < count; i++)
	{
		urbdrc_channel* ch = ArrayList_GetItem(srv->channels, i);
		if (ch && ch->hasDevice && (ch->UsbDevice == UsbDevice) && (ch->state != URBDRC_CH_CLOSED))
			return ch;
	}
	return nullptr;
}

static void channel_closed(urbdrc_server* srv, urbdrc_channel* ch)
{
	if (ch->state == URBDRC_CH_CLOSED)
		return;
	ch->state = URBDRC_CH_CLOSED;
	if (ch->hasDevice)
	{
		WLog_INFO(TAG, "device %" PRIu32 " gone", ch->UsbDevice);
		IFCALL(srv->context.DeviceRemoved, &srv->context, ch->UsbDevice);
	}
}

/* ------------------------------------------------------------------------------------------ */
/* ADD_DEVICE */

/* a string block: cch(4), then cch UTF-16 code units; each string of a MULTI_SZ ends with a NUL.
 * The result: UTF-8, each string ended by a NUL and the list by one more */
static char* read_string_block(wStream* s)
{
	if (!Stream_CheckAndLogRequiredLength(TAG, s, 4))
		return nullptr;
	const UINT32 cch = Stream_Get_UINT32(s);
	if ((cch > 4096) || !Stream_CheckAndLogRequiredLengthOfSize(TAG, s, cch, sizeof(WCHAR)))
		return nullptr;

	const WCHAR* w = Stream_ConstPointer(s);
	char* out = calloc(1, 2);
	size_t outLength = 0;
	if (!out)
		return nullptr;

	size_t start = 0;
	for (size_t i = 0; i <= cch; i++)
	{
		const BOOL end = (i == cch) || (w[i] == 0);
		if (!end)
			continue;
		if (i > start)
		{
			size_t len = 0;
			char* u = ConvertWCharNToUtf8Alloc(&w[start], i - start, &len);
			if (!u)
			{
				free(out);
				return nullptr;
			}
			char* grown = realloc(out, outLength + len + 2);
			if (!grown)
			{
				free(u);
				free(out);
				return nullptr;
			}
			out = grown;
			memcpy(&out[outLength], u, len);
			outLength += len;
			out[outLength++] = '\0';
			out[outLength] = '\0';
			free(u);
		}
		start = i + 1;
	}
	Stream_Seek(s, 2ull * cch);
	return out;
}

static UINT handle_add_device(urbdrc_server* srv, urbdrc_channel* ch, wStream* s)
{
	UINT error = ERROR_INVALID_DATA;
	char* instanceId = nullptr;
	char* hardwareIds = nullptr;
	char* compatibilityIds = nullptr;
	char* containerId = nullptr;
	URBDRC_SERVER_DEVICE dev = WINPR_C_ARRAY_INIT;

	if (ch->control || ch->hasDevice)
	{
		WLog_WARN(TAG, "ADD_DEVICE on a channel that has no place for it, ignored");
		return CHANNEL_RC_OK;
	}
	if (!Stream_CheckAndLogRequiredLength(TAG, s, 8))
		return ERROR_INVALID_DATA;
	const UINT32 NumUsbDevice = Stream_Get_UINT32(s);
	dev.UsbDevice = Stream_Get_UINT32(s);
	if ((NumUsbDevice != 1) || ((dev.UsbDevice & ~INTERFACE_ID_MASK) != 0) || (dev.UsbDevice < 5) ||
	    device_channel(srv, dev.UsbDevice))
	{
		WLog_ERR(TAG, "ADD_DEVICE: NumUsbDevice %" PRIu32 ", UsbDevice %" PRIu32 " refused",
		         NumUsbDevice, dev.UsbDevice);
		return ERROR_INVALID_DATA;
	}

	instanceId = read_string_block(s);
	hardwareIds = read_string_block(s);
	compatibilityIds = read_string_block(s);
	containerId = read_string_block(s);
	if (!instanceId || !hardwareIds || !compatibilityIds || !containerId)
		goto out;

	/* USB_DEVICE_CAPABILITIES */
	if (!Stream_CheckAndLogRequiredLength(TAG, s, 28))
		goto out;
	const UINT32 CbSize = Stream_Get_UINT32(s);
	Stream_Seek_UINT32(s); /* UsbBusInterfaceVersion */
	Stream_Seek_UINT32(s); /* USBDI_Version */
	dev.SupportedUsbVersion = Stream_Get_UINT32(s);
	Stream_Seek_UINT32(s); /* HcdCapabilities */
	dev.HighSpeed = (Stream_Get_UINT32(s) != 0);
	Stream_Seek_UINT32(s); /* NoAckIsochWriteJitterBufferSizeInMs */
	if (CbSize != 28)
		WLog_WARN(TAG, "USB_DEVICE_CAPABILITIES.CbSize %" PRIu32 ", expected 28", CbSize);

	{
		unsigned vid = 0;
		unsigned pid = 0;
		unsigned rev = 0;
		const int n = sscanf(hardwareIds, "USB\\VID_%4x&PID_%4x&REV_%4x", &vid, &pid, &rev);
		if (n < 2)
		{
			WLog_ERR(TAG, "ADD_DEVICE: no VID and PID in the hardware id '%s'", hardwareIds);
			goto out;
		}
		dev.VendorId = (UINT16)vid;
		dev.ProductId = (UINT16)pid;
		dev.Revision = (n == 3) ? (UINT16)rev : 0;
	}
	for (const char* id = compatibilityIds; *id; id += strlen(id) + 1)
	{
		unsigned c = 0;
		unsigned sc = 0;
		unsigned p = 0;
		if (strcmp(id, "USB\\COMPOSITE") == 0)
			dev.Composite = TRUE;
		else if (!dev.HasClass &&
		         (sscanf(id, "USB\\Class_%2x&SubClass_%2x&Prot_%2x", &c, &sc, &p) == 3))
		{
			dev.HasClass = TRUE;
			dev.DeviceClass = (BYTE)c;
			dev.DeviceSubClass = (BYTE)sc;
			dev.DeviceProtocol = (BYTE)p;
		}
	}
	dev.InstanceId = instanceId;
	dev.HardwareIds = hardwareIds;
	dev.CompatibilityIds = compatibilityIds;
	dev.ContainerId = containerId;

	ch->hasDevice = TRUE;
	ch->UsbDevice = dev.UsbDevice;
	WLog_INFO(TAG, "device %" PRIu32 ": %04" PRIx16 ":%04" PRIx16 " (%s%s)", dev.UsbDevice,
	          dev.VendorId, dev.ProductId, hardwareIds, dev.HighSpeed ? ", high speed" : "");

	ch->admitted = IFCALLRESULT(FALSE, srv->context.DeviceAdded, &srv->context, &dev);
	if (ch->admitted)
		error = send_register_request_callback(ch);
	else
	{
		WLog_INFO(TAG, "device %" PRIu32 " refused", dev.UsbDevice);
		error =
		    urbdrc_server_retract(&srv->context, dev.UsbDevice, URBDRC_RETRACT_BLOCKED_BY_POLICY);
	}

out:
	free(instanceId);
	free(hardwareIds);
	free(compatibilityIds);
	free(containerId);
	return error;
}

/* ------------------------------------------------------------------------------------------ */
/* completions */

static UINT handle_completion(urbdrc_server* srv, urbdrc_channel* ch, UINT32 FunctionId, wStream* s)
{
	URBDRC_SERVER_COMPLETION c = WINPR_C_ARRAY_INIT;
	c.FunctionId = FunctionId;

	if (!ch->hasDevice || !ch->admitted)
		return CHANNEL_RC_OK;

	switch (FunctionId)
	{
		case IOCONTROL_COMPLETION:
			if (!Stream_CheckAndLogRequiredLength(TAG, s, 16))
				return ERROR_INVALID_DATA;
			c.RequestId = Stream_Get_UINT32(s);
			c.HResult = Stream_Get_INT32(s);
			Stream_Seek_UINT32(s); /* Information */
			c.OutputBufferSize = Stream_Get_UINT32(s);
			if (!Stream_CheckAndLogRequiredLength(TAG, s, c.OutputBufferSize))
				return ERROR_INVALID_DATA;
			c.OutputBuffer = Stream_ConstPointer(s);
			break;

		case URB_COMPLETION:
		case URB_COMPLETION_NO_DATA:
			if (!Stream_CheckAndLogRequiredLength(TAG, s, 8))
				return ERROR_INVALID_DATA;
			c.RequestId = Stream_Get_UINT32(s);
			c.CbTsUrbResult = Stream_Get_UINT32(s);
			if ((c.CbTsUrbResult < 8) ||
			    !Stream_CheckAndLogRequiredLength(TAG, s, 8ull + c.CbTsUrbResult))
				return ERROR_INVALID_DATA;
			c.TsUrbResult = Stream_ConstPointer(s);
			c.UsbdStatus = winpr_Data_Get_UINT32(&c.TsUrbResult[4]);
			Stream_Seek(s, c.CbTsUrbResult);
			c.HResult = Stream_Get_INT32(s);
			c.OutputBufferSize = Stream_Get_UINT32(s);
			if (FunctionId == URB_COMPLETION)
			{
				if (!Stream_CheckAndLogRequiredLength(TAG, s, c.OutputBufferSize))
					return ERROR_INVALID_DATA;
				c.OutputBuffer = Stream_ConstPointer(s);
			}
			break;

		default:
			WLog_WARN(TAG, "unknown completion 0x%08" PRIx32, FunctionId);
			return CHANNEL_RC_OK;
	}

	IFCALL(srv->context.Completion, &srv->context, ch->UsbDevice, &c);
	return CHANNEL_RC_OK;
}

/* ------------------------------------------------------------------------------------------ */
/* one message */

static UINT handle_message(urbdrc_server* srv, urbdrc_channel* ch, wStream* s)
{
	if (!Stream_CheckAndLogRequiredLength(TAG, s, 12))
		return ERROR_INVALID_DATA;
	const UINT32 InterfaceId = Stream_Get_UINT32(s);
	Stream_Seek_UINT32(s); /* MessageId */
	const UINT32 FunctionId = Stream_Get_UINT32(s);

	switch (InterfaceId)
	{
		case STREAM_ID_NONE | CAPABILITIES_NEGOTIATOR:
		{
			/* RIM_EXCHANGE_CAPABILITY_RESPONSE: the version where a FunctionId would be */
			if (!Stream_CheckAndLogRequiredLength(TAG, s, 4))
				return ERROR_INVALID_DATA;
			const INT32 hr = Stream_Get_INT32(s);
			if ((FunctionId != RIM_CAPABILITY_VERSION_01) || (hr != 0))
			{
				WLog_ERR(TAG, "capability response: version %" PRIu32 ", HRESULT 0x%08" PRIx32,
				         FunctionId, (UINT32)hr);
				return ERROR_INVALID_DATA;
			}
			const UINT error = send_release(ch, STREAM_ID_NONE | CAPABILITIES_NEGOTIATOR);
			if (error)
				return error;
			return send_channel_created(ch);
		}

		case STREAM_ID_PROXY | CLIENT_CHANNEL_NOTIFICATION:
			if (FunctionId != CHANNEL_CREATED)
				return CHANNEL_RC_OK;
			if (!Stream_CheckAndLogRequiredLength(TAG, s, 12))
				return ERROR_INVALID_DATA;
			{
				const UINT32 major = Stream_Get_UINT32(s);
				const UINT32 minor = Stream_Get_UINT32(s);
				if ((major != 1) || (minor != 0))
					WLog_WARN(TAG, "client channel version %" PRIu32 ".%" PRIu32, major, minor);
			}
			return send_release(ch, STREAM_ID_PROXY | SERVER_CHANNEL_NOTIFICATION);

		case STREAM_ID_PROXY | CLIENT_DEVICE_SINK:
			if (FunctionId == ADD_VIRTUAL_CHANNEL)
			{
				/* one more URBDRC channel; the client puts its next device on it */
				if (!channel_open(srv, FALSE))
					return ERROR_INTERNAL_ERROR;
				return CHANNEL_RC_OK;
			}
			if (FunctionId == ADD_DEVICE)
				return handle_add_device(srv, ch, s);
			WLog_WARN(TAG, "device sink: unknown function 0x%08" PRIx32, FunctionId);
			return CHANNEL_RC_OK;

		default:
			if (((InterfaceId & ~INTERFACE_ID_MASK) == STREAM_ID_PROXY) && ch->hasDevice &&
			    ((InterfaceId & INTERFACE_ID_MASK) == REQUEST_COMPLETION_BASE + ch->UsbDevice))
				return handle_completion(srv, ch, FunctionId, s);
			WLog_DBG(TAG, "InterfaceId 0x%08" PRIx32 " FunctionId 0x%08" PRIx32 " ignored",
			         InterfaceId, FunctionId);
			return CHANNEL_RC_OK;
	}
}

/* reads and handles every message the channel has; FALSE when it is gone */
static BOOL channel_read(urbdrc_server* srv, urbdrc_channel* ch)
{
	for (;;)
	{
		ULONG length = 0;
		wStream* s = srv->buffer;
		Stream_ResetPosition(s);

		/* an empty queue is FALSE with ERROR_NO_DATA: nothing more, not a closed channel */
		SetLastError(ERROR_SUCCESS);
		if (!WTSVirtualChannelRead(ch->handle, 0, nullptr, 0, &length))
			return (GetLastError() == ERROR_NO_DATA) && (channel_ready(ch) > 0);
		if (length == 0)
			return TRUE;
		if (!Stream_EnsureCapacity(s, length))
			return FALSE;
		if (!WTSVirtualChannelRead(ch->handle, 0, Stream_BufferAs(s, char),
		                           (ULONG)Stream_Capacity(s), &length))
			return FALSE;
		if (!Stream_SetLength(s, length))
			return FALSE;

		const UINT error = handle_message(srv, ch, s);
		if (error)
			WLog_WARN(TAG, "message on channel %p: error 0x%08" PRIx32, ch->handle, error);

		/* the message may have closed this channel (a device the policy refuses, or one the host
		 * can't attach, is retracted: its handle is gone), so it is not read again */
		if ((ch->state == URBDRC_CH_CLOSED) || !ch->handle)
			return TRUE;
	}
}

/* ------------------------------------------------------------------------------------------ */
/* the API */

UINT urbdrc_server_open(UrbdrcServerContext* context)
{
	urbdrc_server* srv = (urbdrc_server*)context;
	WINPR_ASSERT(srv);
	if (srv->controlChannel)
		return ERROR_INVALID_STATE;

	PULONG pSessionId = nullptr;
	DWORD bytes = 0;
	if (!WTSQuerySessionInformationA(context->vcm, WTS_CURRENT_SESSION, WTSSessionId,
	                                 (LPSTR*)&pSessionId, &bytes) ||
	    !pSessionId)
	{
		WLog_ERR(TAG, "WTSQuerySessionInformationA failed");
		return ERROR_INTERNAL_ERROR;
	}
	srv->SessionId = (DWORD)*pSessionId;
	WTSFreeMemory(pSessionId);

	srv->controlChannel = channel_open(srv, TRUE);
	return srv->controlChannel ? CHANNEL_RC_OK : ERROR_INTERNAL_ERROR;
}

UINT urbdrc_server_close(UrbdrcServerContext* context)
{
	urbdrc_server* srv = (urbdrc_server*)context;
	WINPR_ASSERT(srv);

	/* the devices first, then the control channel (the list's first) */
	const size_t count = ArrayList_Count(srv->channels);
	for (size_t i = count; i > 0; i--)
	{
		urbdrc_channel* ch = ArrayList_GetItem(srv->channels, i - 1);
		if (ch)
			channel_closed(srv, ch);
	}
	ArrayList_Clear(srv->channels);
	srv->controlChannel = nullptr;
	return CHANNEL_RC_OK;
}

DWORD urbdrc_server_get_event_handles(UrbdrcServerContext* context, HANDLE* handles, DWORD count)
{
	urbdrc_server* srv = (urbdrc_server*)context;
	WINPR_ASSERT(srv);
	DWORD n = 0;
	const size_t channels = ArrayList_Count(srv->channels);
	for (size_t i = 0; (i < channels) && (n < count); i++)
	{
		const urbdrc_channel* ch = ArrayList_GetItem(srv->channels, i);
		if (ch && (ch->state != URBDRC_CH_CLOSED) && ch->event)
			handles[n++] = ch->event;
	}
	return n;
}

BOOL urbdrc_server_is_pending(UrbdrcServerContext* context)
{
	urbdrc_server* srv = (urbdrc_server*)context;
	WINPR_ASSERT(srv);
	const size_t channels = ArrayList_Count(srv->channels);
	for (size_t i = 0; i < channels; i++)
	{
		const urbdrc_channel* ch = ArrayList_GetItem(srv->channels, i);
		if (ch && (ch->state == URBDRC_CH_PENDING))
			return TRUE;
	}
	return FALSE;
}

UINT urbdrc_server_check_events(UrbdrcServerContext* context)
{
	urbdrc_server* srv = (urbdrc_server*)context;
	WINPR_ASSERT(srv);
	if (!srv->controlChannel)
		return ERROR_INVALID_STATE;

	/* channel_read may append device channels: walk by index, the count each time */
	for (size_t i = 0; i < ArrayList_Count(srv->channels); i++)
	{
		urbdrc_channel* ch = ArrayList_GetItem(srv->channels, i);
		if (!ch || (ch->state == URBDRC_CH_CLOSED))
			continue;

		if (ch->state == URBDRC_CH_PENDING)
		{
			const int ready = channel_ready(ch);
			if (ready == 0)
				continue;
			if (ready < 0)
			{
				WLog_INFO(TAG, "the client did not open a %s channel",
				          ch->control ? "control" : "device");
				channel_closed(srv, ch);
				continue;
			}
			ch->state = URBDRC_CH_OPEN;
			if (send_capability_request(ch) != CHANNEL_RC_OK)
			{
				channel_closed(srv, ch);
				continue;
			}
		}

		if (!channel_read(srv, ch))
			channel_closed(srv, ch);
	}

	/* closed device channels go; the control channel stays in place (index 0) */
	for (size_t i = ArrayList_Count(srv->channels); i > 1; i--)
	{
		urbdrc_channel* ch = ArrayList_GetItem(srv->channels, i - 1);
		if (ch && (ch->state == URBDRC_CH_CLOSED))
			ArrayList_RemoveAt(srv->channels, i - 1);
	}

	return (srv->controlChannel->state == URBDRC_CH_CLOSED) ? ERROR_NOT_CONNECTED : CHANNEL_RC_OK;
}

UINT urbdrc_server_transfer(UrbdrcServerContext* context, UINT32 UsbDevice, BOOL in, wStream* tsUrb,
                            UINT32 OutputBufferSize, const BYTE* outData)
{
	urbdrc_server* srv = (urbdrc_server*)context;
	WINPR_ASSERT(srv);
	WINPR_ASSERT(tsUrb);
	urbdrc_channel* ch = device_channel(srv, UsbDevice);
	if (!ch || !ch->admitted)
		return ERROR_NOT_FOUND;

	const size_t cbTsUrb = Stream_GetPosition(tsUrb);
	const size_t data = in ? 0 : OutputBufferSize;
	if ((cbTsUrb < 8) || (cbTsUrb > UINT16_MAX) || (!in && OutputBufferSize && !outData))
		return ERROR_INVALID_PARAMETER;

	wStream* s = message_new(ch, STREAM_ID_PROXY | UsbDevice,
	                         in ? TRANSFER_IN_REQUEST : TRANSFER_OUT_REQUEST, 8 + cbTsUrb + data);
	if (!s)
		return ERROR_OUTOFMEMORY;
	Stream_Write_UINT32(s, (UINT32)cbTsUrb);
	Stream_Write(s, Stream_Buffer(tsUrb), cbTsUrb);
	Stream_Write_UINT32(s, OutputBufferSize);
	if (data)
		Stream_Write(s, outData, data);
	return message_send(ch, s);
}

UINT urbdrc_server_cancel(UrbdrcServerContext* context, UINT32 UsbDevice, UINT32 RequestId)
{
	urbdrc_server* srv = (urbdrc_server*)context;
	WINPR_ASSERT(srv);
	urbdrc_channel* ch = device_channel(srv, UsbDevice);
	if (!ch)
		return ERROR_NOT_FOUND;
	wStream* s = message_new(ch, STREAM_ID_PROXY | UsbDevice, CANCEL_REQUEST, 4);
	if (!s)
		return ERROR_OUTOFMEMORY;
	Stream_Write_UINT32(s, RequestId);
	return message_send(ch, s);
}

UINT urbdrc_server_retract(UrbdrcServerContext* context, UINT32 UsbDevice, UINT32 Reason)
{
	urbdrc_server* srv = (urbdrc_server*)context;
	WINPR_ASSERT(srv);
	urbdrc_channel* ch = device_channel(srv, UsbDevice);
	if (!ch)
		return ERROR_NOT_FOUND;
	wStream* s = message_new(ch, STREAM_ID_PROXY | UsbDevice, RETRACT_DEVICE, 4);
	UINT error = ERROR_OUTOFMEMORY;
	if (s)
	{
		Stream_Write_UINT32(s, Reason);
		error = message_send(ch, s);
	}
	/* FreeRDP's client only logs RETRACT_DEVICE: closing the channel is what lets the device go */
	(void)WTSVirtualChannelClose(ch->handle);
	ch->handle = nullptr;
	ch->event = nullptr;
	channel_closed(srv, ch);
	return error;
}

/* ------------------------------------------------------------------------------------------ */
/* TS_URB helpers */

/* TS_URB_HEADER with its Size to fill in; returns the start */
static size_t ts_urb_begin(wStream* s, UINT16 Function, UINT32 RequestId)
{
	const size_t start = Stream_GetPosition(s);
	Stream_Write_UINT16(s, 0); /* Size, set by ts_urb_end */
	Stream_Write_UINT16(s, Function);
	Stream_Write_UINT32(s, RequestId & 0x7FFFFFFF); /* bit 31 would be NoAck */
	return start;
}

static BOOL ts_urb_end(wStream* s, size_t start)
{
	const size_t size = Stream_GetPosition(s) - start;
	if (size > UINT16_MAX)
		return FALSE;
	winpr_Data_Write_UINT16(Stream_Buffer(s) + start, (UINT16)size);
	return TRUE;
}

BOOL urbdrc_server_write_control_transfer(wStream* s, UINT32 RequestId, UINT32 TransferFlags,
                                          UINT32 Timeout, const BYTE setup[8])
{
	if (!Stream_EnsureRemainingCapacity(s, 28))
		return FALSE;
	const size_t start = ts_urb_begin(s, URBDRC_TS_URB_CONTROL_TRANSFER_EX, RequestId);
	Stream_Write_UINT32(s, 0); /* PipeHandle: the default pipe, endpoint 0 */
	Stream_Write_UINT32(s, TransferFlags);
	Stream_Write_UINT32(s, Timeout);
	Stream_Write(s, setup, 8);
	return ts_urb_end(s, start);
}

BOOL urbdrc_server_write_bulk_or_interrupt(wStream* s, UINT32 RequestId, UINT32 PipeHandle,
                                           UINT32 TransferFlags)
{
	if (!Stream_EnsureRemainingCapacity(s, 16))
		return FALSE;
	const size_t start = ts_urb_begin(s, URBDRC_TS_URB_BULK_OR_INTERRUPT_TRANSFER, RequestId);
	Stream_Write_UINT32(s, PipeHandle);
	Stream_Write_UINT32(s, TransferFlags);
	return ts_urb_end(s, start);
}

BOOL urbdrc_server_write_pipe_request(wStream* s, UINT32 RequestId, UINT16 Function,
                                      UINT32 PipeHandle)
{
	if (!Stream_EnsureRemainingCapacity(s, 12))
		return FALSE;
	const size_t start = ts_urb_begin(s, Function, RequestId);
	Stream_Write_UINT32(s, PipeHandle);
	return ts_urb_end(s, start);
}

/* the endpoints of the interface descriptor at config[at]: their wMaxPacketSize, how many */
static size_t config_endpoints(const BYTE* config, size_t length, size_t at, UINT16 maxPacket[32])
{
	size_t n = 0;
	for (size_t i = at + config[at]; (i + 2 <= length) && (config[i] >= 2); i += config[i])
	{
		if (i + config[i] > length)
			break;
		if (config[i + 1] == 4) /* the next interface */
			break;
		if ((config[i + 1] == 5) && (config[i] >= 7) && (n < 32))
			maxPacket[n++] = winpr_Data_Get_UINT16(&config[i + 4]);
	}
	return n;
}

/* TS_USBD_INTERFACE_INFORMATION for the request ([MS-RDPEUSB] 2.2.9.2.1) */
static BOOL write_interface(wStream* s, BYTE number, BYTE alternate, size_t pipes,
                            const UINT16 maxPacket[32])
{
	if (!Stream_EnsureRemainingCapacity(s, 12 + 12 * pipes))
		return FALSE;
	Stream_Write_UINT16(s, (UINT16)(12 + 12 * pipes)); /* Length */
	Stream_Write_UINT16(s, (UINT16)pipes);             /* NumberOfPipesExpected */
	Stream_Write_UINT8(s, number);
	Stream_Write_UINT8(s, alternate);
	Stream_Write_UINT16(s, 0); /* Padding */
	Stream_Write_UINT32(s, (UINT32)pipes);
	for (size_t p = 0; p < pipes; p++)
	{
		Stream_Write_UINT16(s, maxPacket[p]);
		Stream_Write_UINT16(s, 0);       /* Padding */
		Stream_Write_UINT32(s, 0x10000); /* MaximumTransferSize */
		Stream_Write_UINT32(s, 0);       /* PipeFlags */
	}
	return TRUE;
}

static BOOL config_valid(const BYTE* config, size_t length)
{
	return config && (length >= 9) && (config[0] == 9) && (config[1] == 2);
}

BOOL urbdrc_server_write_select_configuration(wStream* s, UINT32 RequestId, const BYTE* config,
                                              size_t length)
{
	if (!config_valid(config, length) || !Stream_EnsureRemainingCapacity(s, 16))
		return FALSE;

	const size_t start = ts_urb_begin(s, URBDRC_TS_URB_SELECT_CONFIGURATION, RequestId);
	Stream_Write_UINT8(s, 1); /* ConfigurationDescriptorIsValid */
	Stream_Zero(s, 3);
	const size_t numAt = Stream_GetPosition(s);
	Stream_Write_UINT32(s, 0); /* NumInterfaces, set below */

	UINT32 interfaces = 0;
	for (size_t i = 0; (i + 2 <= length) && (config[i] >= 2); i += config[i])
	{
		if (i + config[i] > length)
			return FALSE;
		if ((config[i + 1] != 4) || (config[i] < 9) || (config[i + 3] != 0))
			continue; /* an interface's first alternate setting only */
		UINT16 maxPacket[32] = WINPR_C_ARRAY_INIT;
		const size_t pipes = config_endpoints(config, length, i, maxPacket);
		if (!write_interface(s, config[i + 2], 0, pipes, maxPacket))
			return FALSE;
		interfaces++;
	}
	winpr_Data_Write_UINT32(Stream_Buffer(s) + numAt, interfaces);

	/* the configuration descriptor's own 9 bytes */
	if (!Stream_EnsureRemainingCapacity(s, 9))
		return FALSE;
	Stream_Write(s, config, 9);
	return ts_urb_end(s, start);
}

BOOL urbdrc_server_write_select_interface(wStream* s, UINT32 RequestId, UINT32 ConfigurationHandle,
                                          const BYTE* config, size_t length, BYTE InterfaceNumber,
                                          BYTE AlternateSetting)
{
	if (!config_valid(config, length) || !Stream_EnsureRemainingCapacity(s, 12))
		return FALSE;

	for (size_t i = 0; (i + 2 <= length) && (config[i] >= 2); i += config[i])
	{
		if (i + config[i] > length)
			return FALSE;
		if ((config[i + 1] != 4) || (config[i] < 9) || (config[i + 2] != InterfaceNumber) ||
		    (config[i + 3] != AlternateSetting))
			continue;
		UINT16 maxPacket[32] = WINPR_C_ARRAY_INIT;
		const size_t pipes = config_endpoints(config, length, i, maxPacket);
		const size_t start = ts_urb_begin(s, URBDRC_TS_URB_SELECT_INTERFACE, RequestId);
		Stream_Write_UINT32(s, ConfigurationHandle);
		if (!write_interface(s, InterfaceNumber, AlternateSetting, pipes, maxPacket))
			return FALSE;
		return ts_urb_end(s, start);
	}
	return FALSE;
}

/* TS_USBD_INTERFACE_INFORMATION_RESULT: its pipes' handles by endpoint */
static BOOL read_interface_result(wStream* s, UINT32 pipeHandles[32])
{
	if (!Stream_CheckAndLogRequiredLength(TAG, s, 16))
		return FALSE;
	Stream_Seek(s, 12); /* Length, numbers, class, InterfaceHandle */
	const UINT32 pipes = Stream_Get_UINT32(s);
	if ((pipes > 32) || !Stream_CheckAndLogRequiredLengthOfSize(TAG, s, pipes, 20))
		return FALSE;
	for (UINT32 p = 0; p < pipes; p++)
	{
		Stream_Seek_UINT16(s); /* MaximumPacketSize */
		const BYTE address = Stream_Get_UINT8(s);
		Stream_Seek_UINT8(s);  /* Interval */
		Stream_Seek_UINT32(s); /* PipeType */
		pipeHandles[urbdrc_server_endpoint_index(address)] = Stream_Get_UINT32(s);
		Stream_Seek(s, 8); /* MaximumTransferSize, PipeFlags */
	}
	return TRUE;
}

BOOL urbdrc_server_read_pipe_handles(const BYTE* tsUrbResult, UINT32 cbTsUrbResult,
                                     BOOL configuration, UINT32* ConfigurationHandle,
                                     UINT32 pipeHandles[32])
{
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticConstInit(&sbuffer, tsUrbResult, cbTsUrbResult);
	if (!s || !Stream_CheckAndLogRequiredLength(TAG, s, 8))
		return FALSE;
	Stream_Seek(s, 8); /* TS_URB_RESULT_HEADER */

	if (!configuration)
		return read_interface_result(s, pipeHandles);

	if (!Stream_CheckAndLogRequiredLength(TAG, s, 8))
		return FALSE;
	const UINT32 handle = Stream_Get_UINT32(s);
	const UINT32 interfaces = Stream_Get_UINT32(s);
	if (ConfigurationHandle)
		*ConfigurationHandle = handle;
	for (UINT32 i = 0; i < interfaces; i++)
	{
		if (!read_interface_result(s, pipeHandles))
			return FALSE;
	}
	return TRUE;
}

/* ------------------------------------------------------------------------------------------ */

UrbdrcServerContext* urbdrc_server_context_new(HANDLE vcm)
{
	urbdrc_server* srv = calloc(1, sizeof(urbdrc_server));
	if (!srv)
		return nullptr;
	srv->context.vcm = vcm;
	srv->channels = ArrayList_New(FALSE);
	srv->buffer = Stream_New(nullptr, 4096);
	if (!srv->channels || !srv->buffer)
		goto fail;
	{
		wObject* obj = ArrayList_Object(srv->channels);
		WINPR_ASSERT(obj);
		obj->fnObjectFree = channel_free;
	}
	return &srv->context;

fail:
	urbdrc_server_context_free(&srv->context);
	return nullptr;
}

void urbdrc_server_context_free(UrbdrcServerContext* context)
{
	urbdrc_server* srv = (urbdrc_server*)context;
	if (!srv)
		return;
	if (srv->channels)
		(void)urbdrc_server_close(context);
	ArrayList_Free(srv->channels);
	Stream_Free(srv->buffer, TRUE);
	free(srv);
}
