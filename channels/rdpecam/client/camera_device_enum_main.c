/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM Implementation, Device Enumeration Channel
 *
 * Copyright 2024 Oleg Turovski <oleg2104@hotmail.com>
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

#include <winpr/assert.h>
#include <winpr/cast.h>
#include <winpr/cmdline.h>
#include <winpr/string.h>

#include "camera.h"

#define TAG CHANNELS_TAG("rdpecam-enum.client")

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
UINT ecam_channel_send_error_response(CameraPlugin* ecam, GENERIC_CHANNEL_CALLBACK* hchannel,
                                      CAM_ERROR_CODE code)
{
	CAM_MSG_ID msg = CAM_MSG_ID_ErrorResponse;

	WINPR_ASSERT(ecam);

	wStream* s = Stream_New(nullptr, CAM_HEADER_SIZE + 4);
	if (!s)
	{
		WLog_ERR(TAG, "Stream_New failed!");
		return ERROR_NOT_ENOUGH_MEMORY;
	}

	Stream_Write_UINT8(s, WINPR_ASSERTING_INT_CAST(uint8_t, ecam->version));
	Stream_Write_UINT8(s, WINPR_ASSERTING_INT_CAST(uint8_t, msg));
	Stream_Write_UINT32(s, code);

	return ecam_channel_write(ecam, hchannel, msg, s, TRUE);
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
UINT ecam_channel_send_generic_msg(CameraPlugin* ecam, GENERIC_CHANNEL_CALLBACK* hchannel,
                                   CAM_MSG_ID msg)
{
	WINPR_ASSERT(ecam);

	wStream* s = Stream_New(nullptr, CAM_HEADER_SIZE);
	if (!s)
	{
		WLog_ERR(TAG, "Stream_New failed!");
		return ERROR_NOT_ENOUGH_MEMORY;
	}

	Stream_Write_UINT8(s, WINPR_ASSERTING_INT_CAST(uint8_t, ecam->version));
	Stream_Write_UINT8(s, WINPR_ASSERTING_INT_CAST(uint8_t, msg));

	return ecam_channel_write(ecam, hchannel, msg, s, TRUE);
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
UINT ecam_channel_write(WINPR_ATTR_UNUSED CameraPlugin* ecam, GENERIC_CHANNEL_CALLBACK* hchannel,
                        CAM_MSG_ID msg, wStream* out, BOOL freeStream)
{
	if (!hchannel || !out)
		return ERROR_INVALID_PARAMETER;

	Stream_SealLength(out);

	const ULONG len = WINPR_ASSERTING_INT_CAST(ULONG, Stream_Length(out));

	WLog_DBG(TAG, "ChannelId=%" PRIu32 ", MessageId=0x%02" PRIx8 ", Length=%" PRIu32,
	         hchannel->channel_mgr->GetChannelId(hchannel->channel), msg, len);

	const UINT error =
	    hchannel->channel->Write(hchannel->channel, len, Stream_Buffer(out), nullptr);

	if (freeStream)
		Stream_Free(out, TRUE);

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_send_device_added_notification(CameraPlugin* ecam,
                                                GENERIC_CHANNEL_CALLBACK* hchannel,
                                                const char* deviceName, const char* channelName)
{
	CAM_MSG_ID msg = CAM_MSG_ID_DeviceAddedNotification;

	WINPR_ASSERT(ecam);

	wStream* s = Stream_New(nullptr, 256);
	if (!s)
	{
		WLog_ERR(TAG, "Stream_New failed!");
		return ERROR_NOT_ENOUGH_MEMORY;
	}

	Stream_Write_UINT8(s, WINPR_ASSERTING_INT_CAST(uint8_t, ecam->version));
	Stream_Write_UINT8(s, WINPR_ASSERTING_INT_CAST(uint8_t, msg));

	const size_t devNameLen = strlen(deviceName);
	const SSIZE_T devNameWLen = ConvertUtf8ToWChar(deviceName, nullptr, 0);
	if ((devNameWLen < 0) ||
	    Stream_Write_UTF16_String_From_UTF8(s, WINPR_ASSERTING_INT_CAST(size_t, devNameWLen) + 1ull,
	                                        deviceName, devNameLen, TRUE) < 0)
	{
		Stream_Free(s, TRUE);
		return ERROR_INTERNAL_ERROR;
	}
	Stream_Write(s, channelName, strlen(channelName) + 1);

	return ecam_channel_write(ecam, hchannel, msg, s, TRUE);
}

static UINT ecam_send_device_removed_notification(CameraPlugin* ecam,
                                                  GENERIC_CHANNEL_CALLBACK* hchannel,
                                                  const char* channelName)
{
	const CAM_MSG_ID msg = CAM_MSG_ID_DeviceRemovedNotification;

	WINPR_ASSERT(ecam);

	const size_t len = strlen(channelName) + 1;
	wStream* s = Stream_New(nullptr, CAM_HEADER_SIZE + len);
	if (!s)
	{
		WLog_ERR(TAG, "Stream_New failed!");
		return ERROR_NOT_ENOUGH_MEMORY;
	}

	Stream_Write_UINT8(s, WINPR_ASSERTING_INT_CAST(uint8_t, ecam->version));
	Stream_Write_UINT8(s, WINPR_ASSERTING_INT_CAST(uint8_t, msg));
	Stream_Write(s, channelName, len);

	return ecam_channel_write(ecam, hchannel, msg, s, TRUE);
}

/* the lock is held */
static CameraDevice* ecam_get_device(CameraPlugin* ecam, const char* deviceId,
                                     const char* deviceName)
{
	CameraDevice* dev = HashTable_GetItemValue(ecam->devices, deviceId);
	if (dev)
	{
		WLog_DBG(TAG, "Device %s already exists", deviceId);
		return dev;
	}

	dev = ecam_dev_create(ecam, deviceId, deviceName);
	if (dev && !HashTable_Insert(ecam->devices, deviceId, dev))
	{
		ecam_dev_destroy(dev);
		return nullptr;
	}
	return dev;
}

static BOOL ecam_wants(CameraPlugin* ecam, const char* deviceId, const char* deviceName, BOOL tell)
{
	const char* reason = nullptr;
	const BOOL wanted = ecam_device_filter_wants(ecam->filter, deviceId, &reason);
	if (tell)
		WLog_INFO(TAG, "camera %s \"%s\": %s, %s", deviceId, deviceName,
		          wanted ? "announced" : "not announced", reason);
	return wanted;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_ihal_device_added_callback(CameraPlugin* ecam, GENERIC_CHANNEL_CALLBACK* hchannel,
                                            const char* deviceId, const char* deviceName)
{
	WLog_DBG(TAG, "deviceId=%s, deviceName=%s", deviceId, deviceName);

	if (!ecam_wants(ecam, deviceId, deviceName, TRUE))
		return CHANNEL_RC_OK;

	if (!ecam_get_device(ecam, deviceId, deviceName))
		return ERROR_INTERNAL_ERROR;

	ecam_send_device_added_notification(ecam, hchannel, deviceName, deviceId /*channelName*/);

	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_enumerate_devices(CameraPlugin* ecam, GENERIC_CHANNEL_CALLBACK* hchannel)
{
	ecam_device_filter_begin(ecam->filter);
	const UINT count =
	    ecam->ihal->Enumerate(ecam->ihal, ecam_ihal_device_added_callback, ecam, hchannel);
	(void)ecam_device_filter_end(ecam->filter);
	return count;
}

static UINT ecam_client_found(CameraPlugin* ecam,
                              WINPR_ATTR_UNUSED GENERIC_CHANNEL_CALLBACK* hchannel,
                              const char* deviceId, const char* deviceName)
{
	ecam->found(ecam->foundArg, deviceId, deviceName,
	            ecam_wants(ecam, deviceId, deviceName, ecam->tell));
	return CHANNEL_RC_OK;
}

static UINT ecam_client_enumerate(RdpecamClientContext* context, RdpecamFound found, void* arg)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(found);
	CameraPlugin* ecam = context->handle;
	WINPR_ASSERT(ecam);

	if (!ecam->ihal)
		return ERROR_NOT_SUPPORTED;

	EnterCriticalSection(&ecam->lock);
	ecam->found = found;
	ecam->foundArg = arg;
	/* once the server can take cameras, and only when the user named some: which are chosen, and
	 * which are not there. Without a name the client's own switches decide, they have their line. */
	const BOOL tell = ecam->ready && !ecam->told && ecam_device_filter_active(ecam->filter);
	ecam->tell = tell;
	ecam_device_filter_begin(ecam->filter);
	const UINT count = ecam->ihal->Enumerate(ecam->ihal, ecam_client_found, ecam, nullptr);
	if (tell)
	{
		(void)ecam_device_filter_end(ecam->filter);
		ecam->told = TRUE;
		ecam->tell = FALSE;
	}
	LeaveCriticalSection(&ecam->lock);
	WLog_DBG(TAG, "%" PRIu32 " cameras", count);
	return CHANNEL_RC_OK;
}

static UINT ecam_client_switch(RdpecamClientContext* context, const char* deviceId,
                               const char* deviceName, BOOL on)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(deviceId);
	WINPR_ASSERT(deviceName);
	CameraPlugin* ecam = context->handle;
	WINPR_ASSERT(ecam);

	UINT error = CHANNEL_RC_OK;
	EnterCriticalSection(&ecam->lock);
	CameraDevice* dev = on ? ecam_get_device(ecam, deviceId, deviceName)
	                       : HashTable_GetItemValue(ecam->devices, deviceId);
	if (on && !dev)
		error = ERROR_INTERNAL_ERROR;
	else if (dev)
	{
		ecam_dev_switch(dev, on);
		if (!ecam->ready)
			error = ERROR_NOT_READY;
		else if (on)
			error = ecam_send_device_added_notification(ecam, ecam->ready, deviceName, deviceId);
		else
			error = ecam_send_device_removed_notification(ecam, ecam->ready, deviceId);
	}
	LeaveCriticalSection(&ecam->lock);
	WLog_INFO(TAG, "camera %s \"%s\" switched %s%s", deviceId, deviceName, on ? "on" : "off",
	          (error == CHANNEL_RC_OK) ? "" : ": failed");
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_process_select_version_response(CameraPlugin* ecam,
                                                 GENERIC_CHANNEL_CALLBACK* hchannel,
                                                 WINPR_ATTR_UNUSED wStream* s, BYTE serverVersion)
{
	const BYTE clientVersion = ECAM_PROTO_VERSION;

	/* check remaining s capacity */

	WLog_DBG(TAG, "ServerVersion=%" PRIu8 ", ClientVersion=%" PRIu8, serverVersion, clientVersion);

	if (serverVersion > clientVersion)
	{
		WLog_ERR(TAG,
		         "Incompatible protocol version server=%" PRIu8 ", client supports version=%" PRIu8,
		         serverVersion, clientVersion);
		return CHANNEL_RC_OK;
	}
	ecam->version = serverVersion;

	if (!ecam->ihal)
		WLog_ERR(TAG, "No HAL registered");
	else if (ecam->client.Ready)
	{
		EnterCriticalSection(&ecam->lock);
		ecam->ready = hchannel;
		ecam->told = FALSE;
		LeaveCriticalSection(&ecam->lock);
		ecam->client.Ready(&ecam->client);
	}
	else
	{
		EnterCriticalSection(&ecam->lock);
		ecam_enumerate_devices(ecam, hchannel);
		LeaveCriticalSection(&ecam->lock);
	}

	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_on_data_received(IWTSVirtualChannelCallback* pChannelCallback, wStream* data)
{
	UINT error = CHANNEL_RC_OK;
	BYTE version = 0;
	BYTE messageId = 0;
	GENERIC_CHANNEL_CALLBACK* hchannel = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;

	if (!hchannel || !data)
		return ERROR_INVALID_PARAMETER;

	CameraPlugin* ecam = (CameraPlugin*)hchannel->plugin;

	if (!ecam)
		return ERROR_INTERNAL_ERROR;

	if (!Stream_CheckAndLogRequiredLength(TAG, data, CAM_HEADER_SIZE))
		return ERROR_NO_DATA;

	Stream_Read_UINT8(data, version);
	Stream_Read_UINT8(data, messageId);
	WLog_DBG(TAG, "ChannelId=%" PRIu32 ", MessageId=0x%02" PRIx8 ", Version=%d",
	         hchannel->channel_mgr->GetChannelId(hchannel->channel), messageId, version);

	switch (messageId)
	{
		case CAM_MSG_ID_SelectVersionResponse:
			error = ecam_process_select_version_response(ecam, hchannel, data, version);
			break;

		default:
			WLog_WARN(TAG, "unknown MessageId=0x%02" PRIx8 "", messageId);
			error = ERROR_INVALID_DATA;
			ecam_channel_send_error_response(ecam, hchannel, CAM_ERROR_CODE_OperationNotSupported);
			break;
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_on_open(IWTSVirtualChannelCallback* pChannelCallback)
{
	GENERIC_CHANNEL_CALLBACK* hchannel = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;
	WINPR_ASSERT(hchannel);

	CameraPlugin* ecam = (CameraPlugin*)hchannel->plugin;
	WINPR_ASSERT(ecam);

	WLog_DBG(TAG, "entered");
	return ecam_channel_send_generic_msg(ecam, hchannel, CAM_MSG_ID_SelectVersionRequest);
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_on_close(IWTSVirtualChannelCallback* pChannelCallback)
{
	GENERIC_CHANNEL_CALLBACK* hchannel = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;
	WINPR_ASSERT(hchannel);

	WLog_DBG(TAG, "entered");
	CameraPlugin* ecam = (CameraPlugin*)hchannel->plugin;
	WINPR_ASSERT(ecam);

	ecam->connected = FALSE;
	EnterCriticalSection(&ecam->lock);
	if (ecam->ready == hchannel)
		ecam->ready = nullptr;
	LeaveCriticalSection(&ecam->lock);

	free(hchannel);
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_on_new_channel_connection(IWTSListenerCallback* pListenerCallback,
                                           IWTSVirtualChannel* pChannel,
                                           WINPR_ATTR_UNUSED BYTE* Data,
                                           WINPR_ATTR_UNUSED BOOL* pbAccept,
                                           IWTSVirtualChannelCallback** ppCallback)
{
	GENERIC_LISTENER_CALLBACK* hlistener = (GENERIC_LISTENER_CALLBACK*)pListenerCallback;

	if (!hlistener || !hlistener->plugin)
		return ERROR_INTERNAL_ERROR;

	WLog_DBG(TAG, "entered");

	CameraPlugin* ecam = (CameraPlugin*)hlistener->plugin;
	WINPR_ASSERT(ecam);

	if (ecam->connected)
	{
		WLog_ERR(TAG, "Channel already connected, terminating.");
		return ERROR_DEVICE_ALREADY_ATTACHED;
	}

	GENERIC_CHANNEL_CALLBACK* hchannel =
	    (GENERIC_CHANNEL_CALLBACK*)calloc(1, sizeof(GENERIC_CHANNEL_CALLBACK));

	if (!hchannel)
	{
		WLog_ERR(TAG, "calloc failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	hchannel->iface.OnDataReceived = ecam_on_data_received;
	hchannel->iface.OnOpen = ecam_on_open;
	hchannel->iface.OnClose = ecam_on_close;
	hchannel->plugin = hlistener->plugin;
	hchannel->channel_mgr = hlistener->channel_mgr;
	hchannel->channel = pChannel;
	*ppCallback = &hchannel->iface;
	ecam->connected = TRUE;
	return CHANNEL_RC_OK;
}

static void ecam_dev_destroy_pv(void* obj)
{
	CameraDevice* dev = obj;
	ecam_dev_destroy(dev);
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_plugin_initialize(IWTSPlugin* pPlugin, IWTSVirtualChannelManager* pChannelMgr)
{
	CameraPlugin* ecam = (CameraPlugin*)pPlugin;

	WLog_DBG(TAG, "entered");

	if (!ecam || !pChannelMgr)
		return ERROR_INVALID_PARAMETER;

	if (ecam->initialized)
	{
		WLog_ERR(TAG, "[%s] plugin initialized twice, aborting", RDPECAM_CONTROL_DVC_CHANNEL_NAME);
		return ERROR_INVALID_DATA;
	}

	ecam->version = ECAM_PROTO_VERSION;

	ecam->devices = HashTable_New(FALSE);
	if (!ecam->devices)
	{
		WLog_ERR(TAG, "HashTable_New failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	if (!HashTable_SetupForStringData(ecam->devices, FALSE))
	{
		HashTable_Free(ecam->devices);
		ecam->devices = nullptr;
		return ERROR_INTERNAL_ERROR;
	}

	wObject* obj = HashTable_ValueObject(ecam->devices);
	WINPR_ASSERT(obj);
	obj->fnObjectFree = ecam_dev_destroy_pv;

	ecam->hlistener = (GENERIC_LISTENER_CALLBACK*)calloc(1, sizeof(GENERIC_LISTENER_CALLBACK));

	if (!ecam->hlistener)
	{
		WLog_ERR(TAG, "calloc failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	ecam->hlistener->iface.OnNewChannelConnection = ecam_on_new_channel_connection;
	ecam->hlistener->plugin = pPlugin;
	ecam->hlistener->channel_mgr = pChannelMgr;
	const UINT rc = pChannelMgr->CreateListener(pChannelMgr, RDPECAM_CONTROL_DVC_CHANNEL_NAME, 0,
	                                            &ecam->hlistener->iface, &ecam->listener);

	ecam->initialized = (rc == CHANNEL_RC_OK);
	if (ecam->initialized)
		ecam->listener->pInterface = &ecam->client;
	return rc;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_plugin_terminated(IWTSPlugin* pPlugin)
{
	CameraPlugin* ecam = (CameraPlugin*)pPlugin;

	if (!ecam)
		return ERROR_INVALID_DATA;

	WLog_DBG(TAG, "entered");

	if (ecam->hlistener)
	{
		IWTSVirtualChannelManager* mgr = ecam->hlistener->channel_mgr;
		if (mgr)
			IFCALL(mgr->DestroyListener, mgr, ecam->listener);
	}

	free(ecam->hlistener);

	HashTable_Free(ecam->devices);
	ecam_device_filter_free(ecam->filter);

	UINT rc = CHANNEL_RC_OK;
	if (ecam->ihal)
		rc = ecam->ihal->Free(ecam->ihal);

	DeleteCriticalSection(&ecam->lock);
	free(ecam);
	return rc;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_plugin_attached(IWTSPlugin* pPlugin)
{
	CameraPlugin* ecam = (CameraPlugin*)pPlugin;
	UINT error = CHANNEL_RC_OK;

	if (!ecam)
		return ERROR_INVALID_PARAMETER;

	ecam->attached = TRUE;
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_plugin_detached(IWTSPlugin* pPlugin)
{
	CameraPlugin* ecam = (CameraPlugin*)pPlugin;
	UINT error = CHANNEL_RC_OK;

	if (!ecam)
		return ERROR_INVALID_PARAMETER;

	ecam->attached = FALSE;
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_register_hal_plugin(IWTSPlugin* pPlugin, ICamHal* ihal)
{
	CameraPlugin* ecam = (CameraPlugin*)pPlugin;

	WINPR_ASSERT(ecam);

	if (ecam->ihal)
	{
		WLog_DBG(TAG, "already registered");
		return ERROR_ALREADY_EXISTS;
	}

	WLog_DBG(TAG, "HAL registered");
	ecam->ihal = ihal;
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_load_hal_plugin(CameraPlugin* ecam, const char* name, const ADDIN_ARGV* args)
{
	WINPR_ASSERT(ecam);

	FREERDP_CAMERA_HAL_ENTRY_POINTS entryPoints = WINPR_C_ARRAY_INIT;
	UINT error = ERROR_INTERNAL_ERROR;
	union
	{
		PVIRTUALCHANNELENTRY pvce;
		const PFREERDP_CAMERA_HAL_ENTRY entry;
	} cnv;
	cnv.pvce = freerdp_load_channel_addin_entry(RDPECAM_CHANNEL_NAME, name, nullptr, 0);

	if (cnv.entry == nullptr)
	{
		WLog_ERR(TAG,
		         "freerdp_load_channel_addin_entry did not return any function pointers for %s ",
		         name);
		return ERROR_INVALID_FUNCTION;
	}

	entryPoints.plugin = &ecam->iface;
	entryPoints.pRegisterCameraHal = ecam_register_hal_plugin;
	entryPoints.args = args;
	entryPoints.ecam = ecam;

	error = cnv.entry(&entryPoints);
	if (error)
	{
		WLog_ERR(TAG, "%s entry returned error %" PRIu32 ".", name, error);
		return error;
	}

	WLog_INFO(TAG, "Loaded %s HAL for ecam", name);
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * picks the subsystem given by sys:<name> and the cameras given by device:<id> (malformed ones
 * refuse the channel), sees whether /list:camera asked for the list; the other arguments are
 * left to the subsystem
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static BOOL ecam_process_addin_args(CameraPlugin* ecam, const ADDIN_ARGV* args, BOOL* list)
{
	WINPR_ASSERT(ecam);
	WINPR_ASSERT(list);

	COMMAND_LINE_ARGUMENT_A ecam_args[] = {
		{ "sys", COMMAND_LINE_VALUE_REQUIRED, "<subsystem>", nullptr, nullptr, -1, nullptr,
		  "subsystem" },
		{ RDPECAM_LIST_ARG, COMMAND_LINE_VALUE_FLAG, nullptr, nullptr, nullptr, -1, nullptr,
		  "list the cameras (/list:camera)" },
		{ nullptr, 0, nullptr, nullptr, nullptr, -1, nullptr, nullptr }
	};

	*list = FALSE;

	BOOL malformed = FALSE;
	ecam->filter = ecam_device_filter_new(args, &malformed);
	if (!ecam->filter)
		return FALSE;

	if (!args || (args->argc <= 1))
		return TRUE;

	const DWORD flags =
	    COMMAND_LINE_SIGIL_NONE | COMMAND_LINE_SEPARATOR_COLON | COMMAND_LINE_IGN_UNKNOWN_KEYWORD;
	const int status = CommandLineParseArgumentsA(args->argc, args->argv, ecam_args, flags, ecam,
	                                              nullptr, nullptr);
	if (status != 0)
		return FALSE;

	const COMMAND_LINE_ARGUMENT_A* arg = CommandLineFindArgumentA(ecam_args, "sys");
	if (arg && (arg->Flags & COMMAND_LINE_VALUE_PRESENT))
	{
		/* the value points into args, which outlive the plugin */
		ecam->subsystem = arg->Value;
	}

	arg = CommandLineFindArgumentA(ecam_args, RDPECAM_LIST_ARG);
	if (arg && (arg->Flags & COMMAND_LINE_ARGUMENT_PRESENT))
		*list = TRUE;
	return TRUE;
}

/** prints one camera of /list:camera: "  <id>\t<name>", a control character in the name
 * (a tab, a line break) printed as a space so that each camera stays one line */
static UINT ecam_list_device_callback(WINPR_ATTR_UNUSED CameraPlugin* ecam,
                                      WINPR_ATTR_UNUSED GENERIC_CHANNEL_CALLBACK* hchannel,
                                      const char* deviceId, const char* deviceName)
{
	if (!deviceId)
		return CHANNEL_RC_OK;
	printf("  %s\t", deviceId);
	for (const char* cur = deviceName ? deviceName : ""; *cur; cur++)
	{
		const unsigned char c = (unsigned char)*cur;
		(void)putchar(((c < 0x20) || (c == 0x7F)) ? ' ' : c);
	}
	printf("\n");
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * /list:camera: prints this computer's cameras, with the ids device:<id> takes, as the channel
 * would announce them (a FreeRDP server's own camera left out)
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ecam_list_devices(CameraPlugin* ecam)
{
	WINPR_ASSERT(ecam);

	if (!ecam->ihal)
	{
		WLog_ERR(TAG, "camera: no camera subsystem in this build, no camera to list");
		return ERROR_NOT_SUPPORTED;
	}
	printf("Cameras for /dvc:rdpecam," RDPECAM_DEVICE_ARG "<id> (subsystem %s):\n",
	       ecam->subsystem);
	const UINT count = ecam->ihal->Enumerate(ecam->ihal, ecam_list_device_callback, ecam, nullptr);
	(void)fflush(stdout);
	WLog_DBG(TAG, "camera: %" PRIu32 " listed", count);
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
FREERDP_ENTRY_POINT(UINT VCAPITYPE rdpecam_DVCPluginEntry(IDRDYNVC_ENTRY_POINTS* pEntryPoints))
{
	UINT error = CHANNEL_RC_INITIALIZATION_ERROR;

	WINPR_ASSERT(pEntryPoints);
	WINPR_ASSERT(pEntryPoints->GetPlugin);
	CameraPlugin* ecam = (CameraPlugin*)pEntryPoints->GetPlugin(pEntryPoints, RDPECAM_CHANNEL_NAME);

	if (ecam != nullptr)
		return CHANNEL_RC_ALREADY_INITIALIZED;

	ecam = (CameraPlugin*)calloc(1, sizeof(CameraPlugin));

	if (!ecam)
	{
		WLog_ERR(TAG, "calloc failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	if (!InitializeCriticalSectionEx(&ecam->lock, 0, 0))
	{
		free(ecam);
		return ERROR_INTERNAL_ERROR;
	}
	ecam->client.handle = ecam;
	ecam->client.Enumerate = ecam_client_enumerate;
	ecam->client.Switch = ecam_client_switch;

	ecam->attached = TRUE;
	ecam->iface.Initialize = ecam_plugin_initialize;
	ecam->iface.Connected = nullptr; /* server connects to client */
	ecam->iface.Disconnected = nullptr;
	ecam->iface.Terminated = ecam_plugin_terminated;
	ecam->iface.Attached = ecam_plugin_attached;
	ecam->iface.Detached = ecam_plugin_detached;

	/* TODO: camera redirect only supported for platforms with Video4Linux, Android, macOS/iOS,
	 * Windows or a browser */
#if defined(WITH_V4L)
	ecam->subsystem = "v4l";
#elif defined(__ANDROID__)
	ecam->subsystem = "android";
#elif defined(__APPLE__)
	ecam->subsystem = "avfoundation";
#elif defined(WITH_RDPECAM_MF)
	ecam->subsystem = "mf";
#elif defined(__EMSCRIPTEN__)
	ecam->subsystem = "emscripten";
#else
	ecam->subsystem = nullptr;
#endif

	BOOL list = FALSE;
	const ADDIN_ARGV* args = pEntryPoints->GetPluginData(pEntryPoints);
	if (!ecam_process_addin_args(ecam, args, &list))
	{
		WLog_ERR(TAG, "Invalid rdpecam arguments");
		error = ERROR_INVALID_PARAMETER;
		goto out;
	}

	/* the list is for /list:camera, which runs without a connection: a connection given it
	 * would silently share no camera */
	if (list && pEntryPoints->GetRdpContext && pEntryPoints->GetRdpContext(pEntryPoints))
	{
		WLog_ERR(TAG, "camera: \"" RDPECAM_LIST_ARG "\" is for /list:camera, not for a connection");
		error = ERROR_INVALID_PARAMETER;
		goto out;
	}

	if (ecam->subsystem)
	{
		if ((error = ecam_load_hal_plugin(ecam, ecam->subsystem, args)))
		{
			WLog_ERR(TAG,
			         "Unable to load camera redirection subsystem %s because of error %" PRIu32 "",
			         ecam->subsystem, error);
			goto out;
		}
	}

	if (list)
	{
		error = ecam_list_devices(ecam);
		goto out;
	}

	error = pEntryPoints->RegisterPlugin(pEntryPoints, RDPECAM_CHANNEL_NAME, &ecam->iface);
	if (error == CHANNEL_RC_OK)
		return error;

out:
	ecam_plugin_terminated(&ecam->iface);
	return error;
}
