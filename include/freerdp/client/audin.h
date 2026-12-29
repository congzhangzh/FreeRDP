/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Audio Input Redirection Virtual Channel
 *
 * Copyright 2010-2011 Vic Lee
 * Copyright 2015 Thincast Technologies GmbH
 * Copyright 2015 DI (FH) Martin Haimberger <martin.haimberger@thincast.com>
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

#ifndef FREERDP_CHANNEL_AUDIN_CLIENT_AUDIN_H
#define FREERDP_CHANNEL_AUDIN_CLIENT_AUDIN_H

#include <freerdp/api.h>
#include <freerdp/types.h>

#include <freerdp/channels/audin.h>
#include <freerdp/codec/audio.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** The microphone's switch during a session: the interface the client gets when the server
	 * opens the channel (ChannelConnected, AUDIN_DVC_CHANNEL_NAME), until ChannelDisconnected.
	 * @since version 3.34.0 */
	typedef struct s_AudinClientContext AudinClientContext;
	struct s_AudinClientContext
	{
		void* handle; /**< the channel's own */
		void* custom; /**< the client's own */

		/** Off: the device is closed at once and nothing more is sent, the server keeps its
		 * microphone, which is silent. On (as a session starts): the device is opened when the
		 * server records, now if it does already. Any thread, not from Recording.
		 * @return CHANNEL_RC_OK, or an error when the device does not open: it is off then */
		WINPR_ATTR_NODISCARD UINT (*Switch)(AudinClientContext* context, BOOL on);

		/** Set by the client, may be nullptr: the device was opened (it records) or closed. The
		 * channel's thread, or Switch's: it must not wait for a thread that calls Switch */
		void (*Recording)(AudinClientContext* context, BOOL recording);

		/** Set by the client, may be nullptr: the server records, but the device does not open. It
		 * is switched off now and the server's microphone silent; without this function the
		 * channel ends. Called as Recording is */
		void (*Failed)(AudinClientContext* context);
	};

	/**
	 * Subsystem Interface
	 */

	typedef UINT (*AudinReceive)(const AUDIO_FORMAT* format, const BYTE* data, size_t size,
	                             void* userData);

	typedef struct s_IAudinDevice IAudinDevice;
	struct s_IAudinDevice
	{
		WINPR_ATTR_NODISCARD UINT (*Open)(IAudinDevice* devplugin, AudinReceive receive,
		                                  void* userData);
		WINPR_ATTR_NODISCARD BOOL (*FormatSupported)(IAudinDevice* devplugin,
		                                             const AUDIO_FORMAT* format);
		WINPR_ATTR_NODISCARD UINT (*SetFormat)(IAudinDevice* devplugin, const AUDIO_FORMAT* format,
		                                       UINT32 FramesPerPacket);
		WINPR_ATTR_NODISCARD UINT (*Close)(IAudinDevice* devplugin);
		WINPR_ATTR_NODISCARD UINT (*Free)(IAudinDevice* devplugin);
	};

#define AUDIN_DEVICE_EXPORT_FUNC_NAME "freerdp_audin_client_subsystem_entry"

	typedef UINT (*PREGISTERAUDINDEVICE)(IWTSPlugin* plugin, IAudinDevice* device);

	typedef struct
	{
		IWTSPlugin* plugin;
		WINPR_ATTR_NODISCARD PREGISTERAUDINDEVICE pRegisterAudinDevice;
		const ADDIN_ARGV* args;
		rdpContext* rdpcontext;
	} FREERDP_AUDIN_DEVICE_ENTRY_POINTS;
typedef FREERDP_AUDIN_DEVICE_ENTRY_POINTS* PFREERDP_AUDIN_DEVICE_ENTRY_POINTS;

typedef UINT(VCAPITYPE* PFREERDP_AUDIN_DEVICE_ENTRY)(
	PFREERDP_AUDIN_DEVICE_ENTRY_POINTS pEntryPoints);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CHANNEL_AUDIN_CLIENT_AUDIN_H */
