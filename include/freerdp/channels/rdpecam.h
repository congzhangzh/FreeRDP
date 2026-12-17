/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Video Capture Virtual Channel Extension
 *
 * Copyright 2022 Pascal Nowack <Pascal.Nowack@gmx.de>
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

#ifndef FREERDP_CHANNEL_RDPECAM_H
#define FREERDP_CHANNEL_RDPECAM_H

#include <string.h>

#include <freerdp/api.h>
#include <freerdp/dvc.h>
#include <freerdp/types.h>

/** The command line name of the channel
 *
 *  \since version 3.0.0
 */
#define RDPECAM_CHANNEL_NAME "rdpecam"
#define RDPECAM_DVC_CHANNEL_NAME "rdpecam"
#define RDPECAM_CONTROL_DVC_CHANNEL_NAME "RDCamera_Device_Enumerator"

/** @brief the name of the virtual camera a FreeRDP server shows its client's camera as (a
 *  v4l2loopback card label, a Windows virtual camera, a macOS camera extension). A client
 *  does not offer it back: that would send a server its own camera. Windows lists it as
 *  "FreeRDP Camera (Windows Virtual Camera)".
 *  @since version 3.34.0 */
#define RDPECAM_FREERDP_CAMERA_NAME "FreeRDP Camera"

/** @brief the channel argument that picks the cameras a client announces, as
 *  /dvc:rdpecam,device:<id>[,device:<id>...]: only the cameras listed; device:* every camera
 *  (as without any device: argument); device:-<id> every camera but that one. The ids are the
 *  ones /list:camera prints. A value may hold several ids separated by ';', as the .rdp key
 *  camerastoredirect does (which FreeRDP turns into device: arguments).
 *  @since version 3.34.0 */
#define RDPECAM_DEVICE_ARG "device:"

/** @brief the channel argument /list:camera gives the channel: list this computer's cameras
 *  and stop. Refused on a connection.
 *  @since version 3.34.0 */
#define RDPECAM_LIST_ARG "list"

/** @brief iOS: the NSNotification the camera channel posts (from any thread) when a program in
 *  the session opens a camera and iOS does not let the app use it, as the user decided before
 *  (not for the answer to iOS's own question: the user just gave it).
 *  @since version 3.34.0 */
#define RDPECAM_REFUSED_NOTIFICATION "org.freerdp.rdpecam.refused"

/** @brief iOS: the channel argument that says which of the device's cameras is behind the one
 *  camera the server sees, as /dvc:rdpecam,lens:<AVCaptureDevice uniqueID>. Without it: the back
 *  camera.
 *  @since version 3.34.0 */
#define RDPECAM_LENS_ARG "lens:"

/** @brief iOS: the NSNotification the application posts to put another of the device's cameras
 *  behind the one the server sees, its object the AVCaptureDevice's uniqueID (NSString). A
 *  running stream goes on with the new camera's picture.
 *  @since version 3.34.0 */
#define RDPECAM_LENS_NOTIFICATION "org.freerdp.rdpecam.lens"

/** @brief iOS: the NSNotification the camera channel posts (from any thread) when a camera could
 *  not be used, its object that camera's uniqueID. userInfo[RDPECAM_LENS_KEPT] is the uniqueID of
 *  the camera that goes on instead; without it no picture is sent.
 *  @since version 3.34.0 */
#define RDPECAM_LENS_FAILED_NOTIFICATION "org.freerdp.rdpecam.lens.failed"
#define RDPECAM_LENS_KEPT "kept"

#ifdef __cplusplus
extern "C"
{
#endif

	/** @brief TRUE for the virtual camera of a FreeRDP server: RDPECAM_FREERDP_CAMERA_NAME, or
	 *  that name with a suffix in parentheses (as Windows lists its virtual cameras). A client
	 *  does not offer it, and a server refuses it, so that a server never gets its own camera
	 *  back. Only this one: other virtual or loopback cameras (OBS') are cameras like any other.
	 *  @since version 3.34.0 */
	static inline BOOL rdpecam_is_freerdp_camera(const char* name)
	{
		if (!name)
			return FALSE;
		const size_t len = strlen(RDPECAM_FREERDP_CAMERA_NAME);
		if (strncmp(name, RDPECAM_FREERDP_CAMERA_NAME, len) != 0)
			return FALSE;
		return (name[len] == '\0') || (strncmp(&name[len], " (", 2) == 0);
	}

	/** @brief TRUE when the value of a device: argument (RDPECAM_DEVICE_ARG, the text after
	 *  "device:") is well formed: one or more ids separated by ';', each "*", "<id>" or
	 *  "-<id>", with no space or control character; empty pieces (a trailing ';') are allowed
	 *  as long as one id is there. The command line and the channel both refuse anything else,
	 *  rather than announcing cameras the user did not mean to share.
	 *  @since version 3.34.0 */
	static inline BOOL rdpecam_device_arg_valid(const char* value)
	{
		if (!value)
			return FALSE;
		size_t ids = 0;
		const char* cur = value;
		while (*cur)
		{
			const char* end = strchr(cur, ';');
			const size_t len = end ? (size_t)(end - cur) : strlen(cur);
			if (len > 0)
			{
				const BOOL excluded = (cur[0] == '-');
				const char* id = excluded ? &cur[1] : cur;
				const size_t idLen = excluded ? len - 1 : len;
				if (idLen == 0)
					return FALSE; /* a bare "-" */
				if (excluded && (idLen == 1) && (id[0] == '*'))
					return FALSE; /* "-*" excludes every camera: leave the channel out instead */
				for (size_t x = 0; x < idLen; x++)
				{
					const unsigned char c = (unsigned char)id[x];
					if ((c <= 0x20) || (c == 0x7F))
						return FALSE;
				}
				ids++;
			}
			if (!end)
				break;
			cur = end + 1;
		}
		return ids > 0;
	}

	typedef enum
	{
		CAM_MSG_ID_Invalid = 0x00,
		CAM_MSG_ID_SuccessResponse = 0x01,
		CAM_MSG_ID_ErrorResponse = 0x02,
		CAM_MSG_ID_SelectVersionRequest = 0x03,
		CAM_MSG_ID_SelectVersionResponse = 0x04,
		CAM_MSG_ID_DeviceAddedNotification = 0x05,
		CAM_MSG_ID_DeviceRemovedNotification = 0x06,
		CAM_MSG_ID_ActivateDeviceRequest = 0x07,
		CAM_MSG_ID_DeactivateDeviceRequest = 0x08,
		CAM_MSG_ID_StreamListRequest = 0x09,
		CAM_MSG_ID_StreamListResponse = 0x0A,
		CAM_MSG_ID_MediaTypeListRequest = 0x0B,
		CAM_MSG_ID_MediaTypeListResponse = 0x0C,
		CAM_MSG_ID_CurrentMediaTypeRequest = 0x0D,
		CAM_MSG_ID_CurrentMediaTypeResponse = 0x0E,
		CAM_MSG_ID_StartStreamsRequest = 0x0F,
		CAM_MSG_ID_StopStreamsRequest = 0x10,
		CAM_MSG_ID_SampleRequest = 0x11,
		CAM_MSG_ID_SampleResponse = 0x12,
		CAM_MSG_ID_SampleErrorResponse = 0x13,
		CAM_MSG_ID_PropertyListRequest = 0x14,
		CAM_MSG_ID_PropertyListResponse = 0x15,
		CAM_MSG_ID_PropertyValueRequest = 0x16,
		CAM_MSG_ID_PropertyValueResponse = 0x17,
		CAM_MSG_ID_SetPropertyValueRequest = 0x18,
	} CAM_MSG_ID;

#define CAM_HEADER_SIZE 2

typedef struct
{
	BYTE Version;
	CAM_MSG_ID MessageId;
} CAM_SHARED_MSG_HEADER;

/* Messages Exchanged on the Device Enumeration Channel (2.2.2) */

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
} CAM_SELECT_VERSION_REQUEST;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
} CAM_SELECT_VERSION_RESPONSE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	WCHAR* DeviceName;
	char* VirtualChannelName;
} CAM_DEVICE_ADDED_NOTIFICATION;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	char* VirtualChannelName;
} CAM_DEVICE_REMOVED_NOTIFICATION;

/* Messages Exchanged on Device Channels (2.2.3) */

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
} CAM_SUCCESS_RESPONSE;

typedef enum
{
	CAM_ERROR_CODE_None = 0x00000000,
	CAM_ERROR_CODE_UnexpectedError = 0x00000001,
	CAM_ERROR_CODE_InvalidMessage = 0x00000002,
	CAM_ERROR_CODE_NotInitialized = 0x00000003,
	CAM_ERROR_CODE_InvalidRequest = 0x00000004,
	CAM_ERROR_CODE_InvalidStreamNumber = 0x00000005,
	CAM_ERROR_CODE_InvalidMediaType = 0x00000006,
	CAM_ERROR_CODE_OutOfMemory = 0x00000007,
	CAM_ERROR_CODE_ItemNotFound = 0x00000008,
	CAM_ERROR_CODE_SetNotFound = 0x00000009,
	CAM_ERROR_CODE_OperationNotSupported = 0x0000000A,
} CAM_ERROR_CODE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	CAM_ERROR_CODE ErrorCode;
} CAM_ERROR_RESPONSE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
} CAM_ACTIVATE_DEVICE_REQUEST;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
} CAM_DEACTIVATE_DEVICE_REQUEST;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
} CAM_STREAM_LIST_REQUEST;

typedef enum
{
	CAM_STREAM_FRAME_SOURCE_TYPE_Color = 0x0001,
	CAM_STREAM_FRAME_SOURCE_TYPE_Infrared = 0x0002,
	CAM_STREAM_FRAME_SOURCE_TYPE_Custom = 0x0008,
} CAM_STREAM_FRAME_SOURCE_TYPES;

typedef enum
{
	CAM_STREAM_CATEGORY_Capture = 0x01,
} CAM_STREAM_CATEGORY;

typedef struct
{
	CAM_STREAM_FRAME_SOURCE_TYPES FrameSourceTypes;
	CAM_STREAM_CATEGORY StreamCategory;
	BYTE Selected;
	BYTE CanBeShared;
} CAM_STREAM_DESCRIPTION;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	BYTE N_Descriptions;
	CAM_STREAM_DESCRIPTION StreamDescriptions[255];
} CAM_STREAM_LIST_RESPONSE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	BYTE StreamIndex;
} CAM_MEDIA_TYPE_LIST_REQUEST;

typedef enum
{
	CAM_MEDIA_FORMAT_INVALID = 0x00,
	CAM_MEDIA_FORMAT_H264 = 0x01,
	CAM_MEDIA_FORMAT_MJPG = 0x02,
	CAM_MEDIA_FORMAT_YUY2 = 0x03,
	CAM_MEDIA_FORMAT_NV12 = 0x04,
	CAM_MEDIA_FORMAT_I420 = 0x05,
	CAM_MEDIA_FORMAT_RGB24 = 0x06,
	CAM_MEDIA_FORMAT_RGB32 = 0x07,
} CAM_MEDIA_FORMAT;

typedef enum
{
	AM_MEDIA_TYPE_DESCRIPTION_FLAG_Invalid = 0x00,
	CAM_MEDIA_TYPE_DESCRIPTION_FLAG_DecodingRequired = 0x01,
	CAM_MEDIA_TYPE_DESCRIPTION_FLAG_BottomUpImage = 0x02,
} CAM_MEDIA_TYPE_DESCRIPTION_FLAGS;

typedef struct
{
	CAM_MEDIA_FORMAT Format;
	UINT32 Width;
	UINT32 Height;
	UINT32 FrameRateNumerator;
	UINT32 FrameRateDenominator;
	UINT32 PixelAspectRatioNumerator;
	UINT32 PixelAspectRatioDenominator;
	CAM_MEDIA_TYPE_DESCRIPTION_FLAGS Flags;
} CAM_MEDIA_TYPE_DESCRIPTION;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	size_t N_Descriptions;
	CAM_MEDIA_TYPE_DESCRIPTION* MediaTypeDescriptions;
} CAM_MEDIA_TYPE_LIST_RESPONSE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	BYTE StreamIndex;
} CAM_CURRENT_MEDIA_TYPE_REQUEST;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	CAM_MEDIA_TYPE_DESCRIPTION MediaTypeDescription;
} CAM_CURRENT_MEDIA_TYPE_RESPONSE;

typedef struct
{
	BYTE StreamIndex;
	CAM_MEDIA_TYPE_DESCRIPTION MediaTypeDescription;
} CAM_START_STREAM_INFO;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	BYTE N_Infos;
	CAM_START_STREAM_INFO StartStreamsInfo[255];
} CAM_START_STREAMS_REQUEST;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
} CAM_STOP_STREAMS_REQUEST;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	BYTE StreamIndex;
} CAM_SAMPLE_REQUEST;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	BYTE StreamIndex;
	size_t SampleSize;
	BYTE* Sample;
} CAM_SAMPLE_RESPONSE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	BYTE StreamIndex;
	CAM_ERROR_CODE ErrorCode;
} CAM_SAMPLE_ERROR_RESPONSE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
} CAM_PROPERTY_LIST_REQUEST;

typedef enum
{
	CAM_PROPERTY_SET_CameraControl = 0x01,
	CAM_PROPERTY_SET_VideoProcAmp = 0x02
} CAM_PROPERTY_SET;

/* CameraControl properties */
typedef enum
{
	CAM_PROPERTY_ID_CAMERA_CONTROL_Exposure = 0x01,
	CAM_PROPERTY_ID_CAMERA_CONTROL_Focus = 0x02,
	CAM_PROPERTY_ID_CAMERA_CONTROL_Pan = 0x03,
	CAM_PROPERTY_ID_CAMERA_CONTROL_Roll = 0x04,
	CAM_PROPERTY_ID_CAMERA_CONTROL_Tilt = 0x05,
	CAM_PROPERTY_ID_CAMERA_CONTROL_Zoom = 0x06
} CAM_PROPERTY_ID;

/* VideoProcAmp properties */
typedef enum
{
	CAM_PROPERTY_ID_VIDEO_PROC_AMP_BacklightCompensation = 0x01,
	CAM_PROPERTY_ID_VIDEO_PROC_AMP_Brightness = 0x02,
	CAM_PROPERTY_ID_VIDEO_PROC_AMP_Contrast = 0x03,
	CAM_PROPERTY_ID_VIDEO_PROC_AMP_Hue = 0x04,
	CAM_PROPERTY_ID_VIDEO_PROC_AMP_WhiteBalance = 0x05
} CAM_PROPERTY_ID_VIDEO;

typedef enum
{
	CAM_PROPERTY_CAPABILITY_Manual = 0x01u,
	CAM_PROPERTY_CAPABILITY_Auto = 0x02u
} CAM_PROPERTY_CAPABILITIES;

typedef struct
{
	CAM_PROPERTY_SET PropertySet;
	BYTE PropertyId;
	UINT32 Capabilities;
	INT32 MinValue;
	INT32 MaxValue;
	INT32 Step;
	INT32 DefaultValue;
} CAM_PROPERTY_DESCRIPTION;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	size_t N_Properties;
	CAM_PROPERTY_DESCRIPTION* Properties;
} CAM_PROPERTY_LIST_RESPONSE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	CAM_PROPERTY_SET PropertySet;
	BYTE PropertyId;
} CAM_PROPERTY_VALUE_REQUEST;

typedef enum
{
	CAM_PROPERTY_MODE_Manual = 0x01,
	CAM_PROPERTY_MODE_Auto = 0x02,
} CAM_PROPERTY_MODE;

typedef struct
{
	CAM_PROPERTY_MODE Mode;
	INT32 Value;
} CAM_PROPERTY_VALUE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	CAM_PROPERTY_VALUE PropertyValue;
} CAM_PROPERTY_VALUE_RESPONSE;

typedef struct
{
	CAM_SHARED_MSG_HEADER Header;
	CAM_PROPERTY_SET PropertySet;
	BYTE PropertyId;
	CAM_PROPERTY_VALUE PropertyValue;
} CAM_SET_PROPERTY_VALUE_REQUEST;

#ifdef __cplusplus
}
#endif
#endif /* FREERDP_CHANNEL_RDPECAM_H */
