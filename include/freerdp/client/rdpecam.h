/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Camera Redirection Virtual Channel: the client's choice of cameras during a session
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

#ifndef FREERDP_CHANNEL_RDPECAM_CLIENT_RDPECAM_H
#define FREERDP_CHANNEL_RDPECAM_CLIENT_RDPECAM_H

#include <freerdp/api.h>
#include <freerdp/types.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** One camera of this computer.
	 * @param wanted the channel's device: arguments take it (all when there are none) */
	typedef void (*RdpecamFound)(void* arg, const char* deviceId, const char* deviceName,
	                             BOOL wanted);

	/** The interface the client gets when the server opens the camera channel (ChannelConnected,
	 * RDPECAM_CONTROL_DVC_CHANNEL_NAME), until ChannelDisconnected. A client that sets Ready then
	 * chooses the cameras, the channel offers none by itself.
	 * @since version 3.34.0 */
	typedef struct s_RdpecamClientContext RdpecamClientContext;
	struct s_RdpecamClientContext
	{
		void* handle; /**< the channel's own */
		void* custom; /**< the client's own */

		/** Set by the client: the server takes cameras from now on. The channel's thread */
		void (*Ready)(RdpecamClientContext* context);

		/** Calls found for each camera this computer has now. Any thread, not from Recording */
		WINPR_ATTR_NODISCARD UINT (*Enumerate)(RdpecamClientContext* context, RdpecamFound found,
		                                       void* arg);

		/** On: the server is offered the camera. Off, or no longer plugged in: its device is closed
		 * at once and the server told that it is gone; a server that asks for it all the same is
		 * refused. Any thread, not from Recording */
		WINPR_ATTR_NODISCARD UINT (*Switch)(RdpecamClientContext* context, const char* deviceId,
		                                    const char* deviceName, BOOL on);

		/** Set by the client, may be nullptr: the camera's device was opened (it records) or
		 * closed. Any thread: it must not wait for one that calls the functions above */
		void (*Recording)(RdpecamClientContext* context, const char* deviceId, BOOL recording);
	};

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CHANNEL_RDPECAM_CLIENT_RDPECAM_H */
