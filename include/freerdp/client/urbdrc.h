/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * USB devices of the client's computer, for the client itself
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

#ifndef FREERDP_CHANNEL_URBDRC_CLIENT_URBDRC_H
#define FREERDP_CHANNEL_URBDRC_CLIENT_URBDRC_H

#include <freerdp/api.h>
#include <freerdp/types.h>

/** The channel's argument of a client that chooses the devices during the session
 * (UrbdrcClientContext) and names none: where USB can't be used at all the connection goes on
 * without the channel.
 * @since version 3.34.0 */
#define URBDRC_ARG_CHOOSE "choose"

#ifdef __cplusplus
extern "C"
{
#endif

	/** A USB device that can be shared. A hub, a keyboard, a mouse, a Bluetooth adapter, a network
	 * adapter in use and the disk this computer runs from are never listed, unless they are shared
	 * already because the user named them.
	 * @since version 3.34.0 */
	typedef struct
	{
		const char* id;   /**< this one, until it is pulled out */
		const char* key;  /**< the same when it is plugged in again */
		const char* name; /**< its own name, UTF-8 */
		BOOL shared;      /**< the server has it */
		BOOL allowed;     /**< the user may open it */
		BOOL media;       /**< a camera or a sound device: a client has other switches for these */
		BOOL disk;        /**< the server may still hold back what it is to write to it */
	} UrbdrcDevice;

	/** The interface the client gets when the server opens the USB channel (ChannelConnected,
	 * URBDRC_DVC_CHANNEL_NAME), until ChannelDisconnected. Each shared device has a channel of the
	 * same name, so both come more than once with the same interface. The callbacks come from a
	 * thread of the channel that holds no lock.
	 * @since version 3.34.0 */
	typedef struct s_UrbdrcClientContext UrbdrcClientContext;
	struct s_UrbdrcClientContext
	{
		void* handle; /**< the channel's own */
		void* custom; /**< the client's own */

		/** Starts the list: Devices is called with what is there now, and again at each change
		 * and half a second after it.
		 * Any thread, waits for nothing. ERROR_NOT_SUPPORTED: this backend has no list */
		WINPR_ATTR_NODISCARD UINT (*Watch)(UrbdrcClientContext* context);

		/** On: this computer lets the device go and the server is offered it. Off: the other way
		 * round. Done by the channel's thread, Switched tells the end. A disk that is being
		 * written to is only switched when force is set, else Switched says ERROR_BUSY.
		 * Any thread, waits for nothing */
		WINPR_ATTR_NODISCARD UINT (*Switch)(UrbdrcClientContext* context, const char* id, BOOL on,
		                                    BOOL force);

		/** Set by the client: all devices there are now */
		void (*Devices)(UrbdrcClientContext* context, const UrbdrcDevice* devices, size_t count);

		/** Set by the client: the end of a Switch, CHANNEL_RC_OK or why it was not done. Devices
		 * was called before */
		void (*Switched)(UrbdrcClientContext* context, const char* id, BOOL on, UINT error);
	};

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CHANNEL_URBDRC_CLIENT_URBDRC_H */
