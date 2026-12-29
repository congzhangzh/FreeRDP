/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM client: a camera that ends by itself leaves no sample request without an answer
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

#include "../camera.h"

#define CHECK(x)                                                         \
	do                                                                   \
	{                                                                    \
		if (!(x))                                                        \
		{                                                                \
			(void)fprintf(stderr, "line %d failed: %s\n", __LINE__, #x); \
			return -1;                                                   \
		}                                                                \
	} while (0)

#define WIDTH 4
#define HEIGHT 2

/* what the client sent: the kinds of its answers, and the last one's bytes */
static CAM_MSG_ID s_sent[16];
static size_t s_count = 0;
static BYTE s_last[512];
static size_t s_lastSize = 0;

/* the camera */
static CAM_ERROR_CODE s_start = CAM_ERROR_CODE_None;
static size_t s_starts = 0;
static ICamHalSampleCapturedCallback s_deliver = nullptr;

static IWTSListenerCallback* s_listener = nullptr;

/* the channel's side of camera_device_enum_main.c */
static void sent(CAM_MSG_ID msg, const BYTE* data, size_t size)
{
	if (s_count < ARRAYSIZE(s_sent))
		s_sent[s_count] = msg;
	s_count++;
	s_lastSize = (size < sizeof(s_last)) ? size : sizeof(s_last);
	if (s_lastSize > 0)
		memcpy(s_last, data, s_lastSize);
}

UINT ecam_channel_write(WINPR_ATTR_UNUSED CameraPlugin* ecam,
                        WINPR_ATTR_UNUSED GENERIC_CHANNEL_CALLBACK* hchannel, CAM_MSG_ID msg,
                        wStream* out, BOOL freeStream)
{
	sent(msg, Stream_Buffer(out), Stream_GetPosition(out));
	if (freeStream)
		Stream_Free(out, TRUE);
	return CHANNEL_RC_OK;
}

UINT ecam_channel_send_generic_msg(WINPR_ATTR_UNUSED CameraPlugin* ecam,
                                   WINPR_ATTR_UNUSED GENERIC_CHANNEL_CALLBACK* hchannel,
                                   CAM_MSG_ID msg)
{
	sent(msg, nullptr, 0);
	return CHANNEL_RC_OK;
}

UINT ecam_channel_send_error_response(WINPR_ATTR_UNUSED CameraPlugin* ecam,
                                      WINPR_ATTR_UNUSED GENERIC_CHANNEL_CALLBACK* hchannel,
                                      WINPR_ATTR_UNUSED CAM_ERROR_CODE code)
{
	sent(CAM_MSG_ID_ErrorResponse, nullptr, 0);
	return CHANNEL_RC_OK;
}

static INT16 hal_media_types(WINPR_ATTR_UNUSED ICamHal* hal, WINPR_ATTR_UNUSED const char* id,
                             WINPR_ATTR_UNUSED size_t streamIndex,
                             const CAM_MEDIA_FORMAT_INFO* formats, size_t count,
                             CAM_MEDIA_TYPE_DESCRIPTION* types, size_t* typeCount)
{
	for (size_t x = 0; x < count; x++)
	{
		if ((formats[x].inputFormat != CAM_MEDIA_FORMAT_NV12) ||
		    (formats[x].outputFormat != CAM_MEDIA_FORMAT_NV12))
			continue;
		const CAM_MEDIA_TYPE_DESCRIPTION type = { .Format = CAM_MEDIA_FORMAT_NV12,
			                                      .Width = WIDTH,
			                                      .Height = HEIGHT,
			                                      .FrameRateNumerator = 30,
			                                      .FrameRateDenominator = 1,
			                                      .PixelAspectRatioNumerator = 1,
			                                      .PixelAspectRatioDenominator = 1 };
		types[0] = type;
		*typeCount = 1;
		return (INT16)x;
	}
	return -1;
}

static CAM_ERROR_CODE hal_start(WINPR_ATTR_UNUSED ICamHal* hal, WINPR_ATTR_UNUSED CameraDevice* dev,
                                WINPR_ATTR_UNUSED size_t streamIndex,
                                WINPR_ATTR_UNUSED const CAM_MEDIA_TYPE_DESCRIPTION* type,
                                ICamHalSampleCapturedCallback callback)
{
	s_starts++;
	s_deliver = callback;
	return s_start;
}

static CAM_ERROR_CODE hal_stop(WINPR_ATTR_UNUSED ICamHal* hal, WINPR_ATTR_UNUSED const char* id,
                               WINPR_ATTR_UNUSED size_t streamIndex)
{
	return CAM_ERROR_CODE_None;
}

static UINT mgr_create(WINPR_ATTR_UNUSED IWTSVirtualChannelManager* mgr,
                       WINPR_ATTR_UNUSED const char* name, WINPR_ATTR_UNUSED ULONG flags,
                       IWTSListenerCallback* callback, WINPR_ATTR_UNUSED IWTSListener** listener)
{
	s_listener = callback;
	return CHANNEL_RC_OK;
}

static UINT32 mgr_id(WINPR_ATTR_UNUSED IWTSVirtualChannel* channel)
{
	return 1;
}

/* a message of the server: the header, the stream's index, more */
static UINT server(IWTSVirtualChannelCallback* channel, CAM_MSG_ID msg, const BYTE* more,
                   size_t size)
{
	BYTE buffer[64] = { ECAM_PROTO_VERSION, (BYTE)msg, 0 };
	if (size > 0)
		memcpy(&buffer[3], more, size);
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticConstInit(&sbuffer, buffer, 3 + size);
	s_count = 0;
	return channel->OnDataReceived(channel, s);
}

static int test_lost(CameraDevice* dev, IWTSVirtualChannelCallback* channel)
{
	const BYTE frame[WIDTH * HEIGHT * 3 / 2] = { 1, 2, 3 };

	CHECK(server(channel, CAM_MSG_ID_MediaTypeListRequest, nullptr, 0) == CHANNEL_RC_OK);
	CHECK((s_count == 1) && (s_sent[0] == CAM_MSG_ID_MediaTypeListResponse));
	CHECK(s_lastSize == 2 + 26);
	BYTE type[26] = WINPR_C_ARRAY_INIT;
	memcpy(type, &s_last[2], sizeof(type));

	CHECK(server(channel, CAM_MSG_ID_StartStreamsRequest, type, sizeof(type)) == CHANNEL_RC_OK);
	CHECK((s_count == 1) && (s_sent[0] == CAM_MSG_ID_SuccessResponse) && (s_starts == 1));

	/* no picture yet: the requests wait */
	CHECK(server(channel, CAM_MSG_ID_SampleRequest, nullptr, 0) == CHANNEL_RC_OK);
	CHECK(server(channel, CAM_MSG_ID_SampleRequest, nullptr, 0) == CHANNEL_RC_OK);
	CHECK(s_count == 0);

	/* the camera ends by itself: each of them gets the error, once */
	ecam_dev_capture_lost(dev, 0, CAM_ERROR_CODE_OperationNotSupported);
	CHECK((s_count == 2) && (s_sent[0] == CAM_MSG_ID_SampleErrorResponse) &&
	      (s_sent[1] == CAM_MSG_ID_SampleErrorResponse));
	CHECK((s_lastSize == 7) && (s_last[3] == CAM_ERROR_CODE_OperationNotSupported));
	ecam_dev_capture_lost(dev, 0, CAM_ERROR_CODE_OperationNotSupported);
	CHECK(s_count == 2);

	/* still refused: the next request gets the error at once */
	s_start = CAM_ERROR_CODE_OperationNotSupported;
	CHECK(server(channel, CAM_MSG_ID_SampleRequest, nullptr, 0) != CHANNEL_RC_OK);
	CHECK((s_starts == 2) && (s_count == 1) && (s_sent[0] == CAM_MSG_ID_SampleErrorResponse));

	/* the camera is back: the next request starts it and gets its picture */
	s_start = CAM_ERROR_CODE_None;
	CHECK(server(channel, CAM_MSG_ID_SampleRequest, nullptr, 0) == CHANNEL_RC_OK);
	CHECK((s_starts == 3) && (s_count == 0));
	CHECK(s_deliver(dev, 0, frame, sizeof(frame)) == CHANNEL_RC_OK);
	CHECK((s_count == 1) && (s_sent[0] == CAM_MSG_ID_SampleResponse));
	CHECK((s_lastSize == 3 + sizeof(frame)) && (memcmp(&s_last[3], frame, sizeof(frame)) == 0));

	CHECK(server(channel, CAM_MSG_ID_StopStreamsRequest, nullptr, 0) == CHANNEL_RC_OK);
	ecam_dev_capture_lost(dev, 0, CAM_ERROR_CODE_OperationNotSupported);
	CHECK((s_count == 1) && (s_sent[0] == CAM_MSG_ID_SuccessResponse));
	return 0;
}

static void recording(RdpecamClientContext* client, WINPR_ATTR_UNUSED const char* id, BOOL on)
{
	*(BOOL*)client->custom = on;
}

/* switched off, or pulled out, while the server uses it */
static int test_off(CameraDevice* dev, IWTSVirtualChannelCallback* channel)
{
	BOOL open = FALSE;
	dev->ecam->client.custom = &open;
	dev->ecam->client.Recording = recording;

	CHECK(server(channel, CAM_MSG_ID_MediaTypeListRequest, nullptr, 0) == CHANNEL_RC_OK);
	BYTE type[26] = WINPR_C_ARRAY_INIT;
	memcpy(type, &s_last[2], sizeof(type));
	const size_t starts = s_starts;
	CHECK(server(channel, CAM_MSG_ID_StartStreamsRequest, type, sizeof(type)) == CHANNEL_RC_OK);
	CHECK(open && (s_starts == starts + 1));

	ecam_dev_switch(dev, FALSE);
	CHECK(!open);
	CHECK(server(channel, CAM_MSG_ID_SampleRequest, nullptr, 0) == CHANNEL_RC_OK);
	CHECK((s_count == 1) && (s_sent[0] == CAM_MSG_ID_SampleErrorResponse));
	CHECK(server(channel, CAM_MSG_ID_StartStreamsRequest, type, sizeof(type)) == CHANNEL_RC_OK);
	CHECK((s_count == 1) && (s_sent[0] == CAM_MSG_ID_ErrorResponse));
	CHECK(!open && (s_starts == starts + 1));

	ecam_dev_switch(dev, TRUE);
	CHECK(server(channel, CAM_MSG_ID_StartStreamsRequest, type, sizeof(type)) == CHANNEL_RC_OK);
	CHECK(open && (s_starts == starts + 2));
	CHECK(server(channel, CAM_MSG_ID_StopStreamsRequest, nullptr, 0) == CHANNEL_RC_OK);
	CHECK(!open);
	return 0;
}

int TestRdpecamCaptureLost(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	ICamHal hal = { .RequestDrivenCapture = TRUE,
		            .GetMediaTypeDescriptions = hal_media_types,
		            .StartStream = hal_start,
		            .StopStream = hal_stop };
	IWTSVirtualChannelManager mgr = { .CreateListener = mgr_create, .GetChannelId = mgr_id };
	GENERIC_LISTENER_CALLBACK listener = { .channel_mgr = &mgr };
	CameraPlugin ecam = { .hlistener = &listener, .ihal = &hal, .version = ECAM_PROTO_VERSION };

	CHECK(InitializeCriticalSectionEx(&ecam.lock, 0, 0));
	CameraDevice* dev = ecam_dev_create(&ecam, "cam", "Camera");
	CHECK(dev && s_listener);
	IWTSVirtualChannelCallback* channel = nullptr;
	BOOL accept = TRUE;
	CHECK(s_listener->OnNewChannelConnection(s_listener, nullptr, nullptr, &accept, &channel) ==
	      CHANNEL_RC_OK);

	int rc = test_lost(dev, channel);
	if (rc == 0)
		rc = test_off(dev, channel);
	const UINT closed = channel->OnClose(channel);
	ecam_dev_destroy(dev);
	DeleteCriticalSection(&ecam.lock);
	CHECK(closed == CHANNEL_RC_OK);
	return rc;
}
