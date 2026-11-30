/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#include <freerdp/channels/cliprdr.h>

#include "shadow.h"

#include "shadow_channels.h"
#include "shadow_cliprdr.h"
#if defined(WITH_SHADOW_CAMERA)
#include "camera/shadow_camera.h"
#endif
#if defined(WITH_SHADOW_USB)
#include "usb/shadow_usb.h"
#endif
#if defined(WITH_SHADOW_DRIVE)
#include "drive/shadow_drive.h"
#endif

UINT shadow_client_channels_post_connect(rdpShadowClient* client)
{
	if (WTSVirtualChannelManagerIsChannelJoined(client->vcm, ENCOMSP_SVC_CHANNEL_NAME))
	{
		if (shadow_client_encomsp_init(client) < 0)
			return ERROR_NOT_READY;
	}

	if (WTSVirtualChannelManagerIsChannelJoined(client->vcm, REMDESK_SVC_CHANNEL_NAME))
	{
		if (shadow_client_remdesk_init(client) < 0)
			return ERROR_NOT_READY;
	}

	if (WTSVirtualChannelManagerIsChannelJoined(client->vcm, RDPSND_CHANNEL_NAME))
	{
		if (shadow_client_rdpsnd_init(client) < 0)
			return ERROR_NOT_READY;
	}

	if (!shadow_client_audin_init(client))
		return ERROR_NOT_READY;

#if defined(WITH_SHADOW_CAMERA)
	if (!shadow_camera_client_init(client))
		return ERROR_NOT_READY;
#endif

#if defined(WITH_SHADOW_USB)
	if (!shadow_usb_client_init(client))
		return ERROR_NOT_READY;
#endif

#if defined(WITH_SHADOW_DRIVE)
	if (!shadow_drive_client_init(client))
		return ERROR_NOT_READY;
#endif

	if (WTSVirtualChannelManagerIsChannelJoined(client->vcm, CLIPRDR_SVC_CHANNEL_NAME))
	{
		if (shadow_client_cliprdr_init(client) < 0)
			return ERROR_NOT_READY;
	}

	if (shadow_client_rdpgfx_init(client) < 0)
		return ERROR_NOT_READY;

	if (!shadow_client_disp_init(client))
		return ERROR_NOT_READY;

	return CHANNEL_RC_OK;
}

void shadow_client_channels_free(rdpShadowClient* client)
{
	shadow_client_disp_uninit(client);
	shadow_client_rdpgfx_uninit(client);
	shadow_client_cliprdr_uninit(client);
#if defined(WITH_SHADOW_DRIVE)
	shadow_drive_client_uninit(client);
#endif
#if defined(WITH_SHADOW_USB)
	shadow_usb_client_uninit(client);
#endif
#if defined(WITH_SHADOW_CAMERA)
	shadow_camera_client_uninit(client);
#endif
	shadow_client_audin_uninit(client);
	shadow_client_rdpsnd_uninit(client);
	shadow_client_remdesk_uninit(client);
	shadow_client_encomsp_uninit(client);
}
