/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Advanced Input Virtual Channel Extension
 *
 * Copyright 2022 Armin Novak <anovak@thincast.com>
 * Copyright 2022 Thincast Technologies GmbH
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

#include <freerdp/config.h>

#include <stdio.h>
#include <stdlib.h>

#include <winpr/crt.h>
#include <winpr/assert.h>
#include <winpr/stream.h>
#include <winpr/sysinfo.h>

#include <freerdp/freerdp.h>
#include <freerdp/input.h>

#include "ainput_main.h"
#include <freerdp/channels/log.h>
#include <freerdp/client/channels.h>
#include <freerdp/client/ainput.h>
#include <freerdp/channels/ainput.h>

#include "../common/ainput_common.h"

#define TAG CHANNELS_TAG("ainput.client")

#define AINPUT_BUTTONS                                                             \
	((UINT64)(AINPUT_FLAGS_BUTTON1 | AINPUT_FLAGS_BUTTON2 | AINPUT_FLAGS_BUTTON3 | \
	          AINPUT_XFLAGS_BUTTON1 | AINPUT_XFLAGS_BUTTON2))

typedef struct AINPUT_PLUGIN_ AINPUT_PLUGIN;
struct AINPUT_PLUGIN_
{
	GENERIC_DYNVC_PLUGIN base;
	AInputClientContext* context;
	UINT32 MajorVersion;
	UINT32 MinorVersion;
	CRITICAL_SECTION lock;
	rdpContext* rdpcontext;

	/* with the lock */
	UINT64 down;  /* the buttons the server knows to be pressed */
	BOOL dropped; /* something was, while input was held */
	BOOL relative;
	INT32 x;
	INT32 y;
};

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ainput_on_data_received(IWTSVirtualChannelCallback* pChannelCallback, wStream* data)
{
	UINT16 type = 0;
	AINPUT_PLUGIN* ainput = nullptr;
	GENERIC_CHANNEL_CALLBACK* callback = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;

	WINPR_ASSERT(callback);
	WINPR_ASSERT(data);

	ainput = (AINPUT_PLUGIN*)callback->plugin;
	WINPR_ASSERT(ainput);

	if (!Stream_CheckAndLogRequiredLength(TAG, data, 2))
		return ERROR_NO_DATA;
	Stream_Read_UINT16(data, type);
	switch (type)
	{
		case MSG_AINPUT_VERSION:
			if (!Stream_CheckAndLogRequiredLength(TAG, data, 8))
				return ERROR_NO_DATA;
			Stream_Read_UINT32(data, ainput->MajorVersion);
			Stream_Read_UINT32(data, ainput->MinorVersion);
			break;
		default:
			WLog_WARN(TAG, "Received unsupported message type 0x%04" PRIx16, type);
			break;
	}

	return CHANNEL_RC_OK;
}

/* the caller holds the lock */
static UINT ainput_write(AINPUT_PLUGIN* ainput, UINT64 flags, INT32 x, INT32 y)
{
	BYTE buffer[32] = WINPR_C_ARRAY_INIT;
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticInit(&sbuffer, buffer, sizeof(buffer));

	WINPR_ASSERT(s);
	WINPR_ASSERT(ainput);

	const UINT64 time = GetTickCount64();
	{
		char ebuffer[128] = WINPR_C_ARRAY_INIT;
		WLog_VRB(TAG, "sending timestamp=0x%08" PRIx64 ", flags=%s, %" PRId32 "x%" PRId32, time,
		         ainput_flags_to_string(flags, ebuffer, sizeof(ebuffer)), x, y);
	}

	/* Message type */
	Stream_Write_UINT16(s, MSG_AINPUT_MOUSE);

	/* Event data */
	Stream_Write_UINT64(s, time);
	Stream_Write_UINT64(s, flags);
	Stream_Write_INT32(s, x);
	Stream_Write_INT32(s, y);
	Stream_SealLength(s);

	/* ainput back what we have received. AINPUT does not have any message IDs. */
	UINT rc = CHANNEL_RC_NOT_OPEN;
	GENERIC_CHANNEL_CALLBACK* callback = ainput->base.listener_callback->channel_callback;
	/* The channel might have been closed by the server in the meantime, ainput_on_close
	 * resets the callback pointer in that case. Let the caller fall back to the default
	 * input channel. */
	if (callback)
	{
		WINPR_ASSERT(callback->channel);
		WINPR_ASSERT(callback->channel->Write);
		rc = callback->channel->Write(callback->channel, (ULONG)Stream_Length(s), Stream_Buffer(s),
		                              nullptr);
	}
	return rc;
}

/* What was sent just now, the caller holds the lock */
static void ainput_note(AINPUT_PLUGIN* ainput, UINT64 flags, INT32 x, INT32 y)
{
	if (flags & AINPUT_FLAGS_WHEEL)
		return;
	if (flags & AINPUT_FLAGS_DOWN)
		ainput->down |= (flags & AINPUT_BUTTONS);
	else
		ainput->down &= ~(flags & AINPUT_BUTTONS);
	ainput->relative = (flags & AINPUT_FLAGS_REL) != 0;
	if (!ainput->relative)
	{
		ainput->x = x;
		ainput->y = y;
	}
}

/* Input was held and is not any more: the server gets the releases that it missed. The caller
 * holds the lock. */
static UINT ainput_release_pressed(AINPUT_PLUGIN* ainput)
{
	static const UINT64 buttons[] = { AINPUT_FLAGS_BUTTON1, AINPUT_FLAGS_BUTTON2,
		                              AINPUT_FLAGS_BUTTON3, AINPUT_XFLAGS_BUTTON1,
		                              AINPUT_XFLAGS_BUTTON2 };
	UINT rc = CHANNEL_RC_OK;
	for (size_t i = 0; (i < ARRAYSIZE(buttons)) && (rc == CHANNEL_RC_OK); i++)
	{
		if (!(ainput->down & buttons[i]))
			continue;
		if (ainput->relative)
			rc = ainput_write(ainput, buttons[i] | AINPUT_FLAGS_REL, 0, 0);
		else
			rc = ainput_write(ainput, buttons[i], ainput->x, ainput->y);
		if (rc == CHANNEL_RC_OK)
			ainput->down &= ~buttons[i];
	}
	if (rc == CHANNEL_RC_OK)
		ainput->dropped = FALSE;
	return rc;
}

static UINT ainput_send_input_event(AInputClientContext* context, UINT64 flags, INT32 x, INT32 y)
{
	WINPR_ASSERT(context);

	AINPUT_PLUGIN* ainput = (AINPUT_PLUGIN*)context->handle;
	WINPR_ASSERT(ainput);

	if (ainput->MajorVersion != AINPUT_VERSION_MAJOR)
	{
		WLog_WARN(TAG, "Unsupported channel version %" PRIu32 ".%" PRIu32 ", aborting.",
		          ainput->MajorVersion, ainput->MinorVersion);
		return CHANNEL_RC_UNSUPPORTED_VERSION;
	}

	UINT rc = CHANNEL_RC_OK;
	EnterCriticalSection(&ainput->lock);
	/* OK, not an error: the caller would send it the ordinary way instead */
	if (ainput->rdpcontext && freerdp_input_is_held(ainput->rdpcontext->input))
		ainput->dropped = TRUE;
	else
	{
		if (ainput->dropped)
			rc = ainput_release_pressed(ainput);
		if (rc == CHANNEL_RC_OK)
			rc = ainput_write(ainput, flags, x, y);
		if (rc == CHANNEL_RC_OK)
			ainput_note(ainput, flags, x, y);
	}
	LeaveCriticalSection(&ainput->lock);
	return rc;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT ainput_on_close(IWTSVirtualChannelCallback* pChannelCallback)
{
	GENERIC_CHANNEL_CALLBACK* callback = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;

	if (callback)
	{
		AINPUT_PLUGIN* ainput = (AINPUT_PLUGIN*)callback->plugin;
		WINPR_ASSERT(ainput);

		/* Lock here to ensure that no ainput_send_input_event is in progress and
		 * reset the listener callback pointer so that no later one uses the freed callback. */
		EnterCriticalSection(&ainput->lock);
		if (ainput->base.listener_callback->channel_callback == callback)
		{
			ainput->base.listener_callback->channel_callback = nullptr;
			/* the next channel's server knows of no pressed button */
			ainput->down = 0;
			ainput->dropped = FALSE;
		}
		free(callback);
		LeaveCriticalSection(&ainput->lock);
	}
	return CHANNEL_RC_OK;
}

static UINT init_plugin_cb(GENERIC_DYNVC_PLUGIN* base, rdpContext* rcontext,
                           WINPR_ATTR_UNUSED rdpSettings* settings)
{
	AINPUT_PLUGIN* ainput = (AINPUT_PLUGIN*)base;
	AInputClientContext* context = (AInputClientContext*)calloc(1, sizeof(AInputClientContext));
	if (!context)
		return CHANNEL_RC_NO_MEMORY;

	context->handle = (void*)base;
	context->AInputSendInputEvent = ainput_send_input_event;

	InitializeCriticalSection(&ainput->lock);

	EnterCriticalSection(&ainput->lock);
	ainput->context = context;
	ainput->rdpcontext = rcontext;
	ainput->base.iface.pInterface = context;
	LeaveCriticalSection(&ainput->lock);
	return CHANNEL_RC_OK;
}

static void terminate_plugin_cb(GENERIC_DYNVC_PLUGIN* base)
{
	AINPUT_PLUGIN* ainput = (AINPUT_PLUGIN*)base;
	WINPR_ASSERT(ainput);

	DeleteCriticalSection(&ainput->lock);
	free(ainput->context);
}

static const IWTSVirtualChannelCallback ainput_functions = { ainput_on_data_received,
	                                                         nullptr, /* Open */
	                                                         ainput_on_close, nullptr };

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
FREERDP_ENTRY_POINT(UINT VCAPITYPE ainput_DVCPluginEntry(IDRDYNVC_ENTRY_POINTS* pEntryPoints))
{
	return freerdp_generic_DVCPluginEntry(pEntryPoints, TAG, AINPUT_DVC_CHANNEL_NAME,
	                                      sizeof(AINPUT_PLUGIN), sizeof(GENERIC_CHANNEL_CALLBACK),
	                                      &ainput_functions, init_plugin_cb, terminate_plugin_cb);
}
