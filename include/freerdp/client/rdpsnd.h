/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Audio Output Virtual Channel
 *
 * Copyright 2010-2011 Vic Lee
 * Copyright 2012-2013 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#ifndef FREERDP_CHANNEL_RDPSND_CLIENT_RDPSND_H
#define FREERDP_CHANNEL_RDPSND_CLIENT_RDPSND_H

#include <freerdp/channels/rdpsnd.h>
#include <freerdp/settings.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** The sound's switch during a session: the interface of the static channel and of the
	 * dynamic one (ChannelConnected, RDPSND_CHANNEL_NAME and RDPSND_DVC_CHANNEL_NAME), until
	 * ChannelDisconnected. A server uses one of the two.
	 * @since version 3.34.0 */
	typedef struct s_RdpsndClientContext RdpsndClientContext;
	struct s_RdpsndClientContext
	{
		void* handle; /**< the channel's own */
		void* custom; /**< the client's own */

		/** Off: the device is closed and what the server sends is dropped. Off before the server
		 * offers its formats, the client takes none and the server sends nothing; switched on
		 * later it tells the server its formats then. On is how a session starts. Any thread. */
		WINPR_ATTR_NODISCARD UINT (*Switch)(RdpsndClientContext* context, BOOL on);

		/** Set by the client, may be nullptr: the server offered its sound on this channel.
		 * The channel's thread */
		void (*Offered)(RdpsndClientContext* context);
	};

	/**
	 * Subsystem Interface
	 */
	typedef struct rdpsnd_plugin rdpsndPlugin;

	typedef struct rdpsnd_device_plugin rdpsndDevicePlugin;

	typedef BOOL (*pcFormatSupported)(rdpsndDevicePlugin* device, const AUDIO_FORMAT* format);
	typedef BOOL (*pcOpen)(rdpsndDevicePlugin* device, const AUDIO_FORMAT* format, UINT32 latency);
	typedef UINT32 (*pcGetVolume)(rdpsndDevicePlugin* device);
	typedef BOOL (*pcSetVolume)(rdpsndDevicePlugin* device, UINT32 value);
	typedef UINT (*pcPlay)(rdpsndDevicePlugin* device, const BYTE* data, size_t size);
	typedef UINT (*pcPlayEx)(rdpsndDevicePlugin* device, const AUDIO_FORMAT* format,
	                         const BYTE* data, size_t size);
	typedef void (*pcStart)(rdpsndDevicePlugin* device);
	typedef void (*pcClose)(rdpsndDevicePlugin* device);
	typedef void (*pcFree)(rdpsndDevicePlugin* device);
	typedef BOOL (*pcDefaultFormat)(rdpsndDevicePlugin* device, const AUDIO_FORMAT* desired,
	                                AUDIO_FORMAT* defaultFormat);
	typedef UINT (*pcServerFormatAnnounce)(rdpsndDevicePlugin* device, const AUDIO_FORMAT* formats,
	                                       size_t count);

	struct rdpsnd_device_plugin
	{
		rdpsndPlugin* rdpsnd;

		WINPR_ATTR_NODISCARD pcFormatSupported FormatSupported;
		WINPR_ATTR_NODISCARD pcOpen Open;
		WINPR_ATTR_NODISCARD pcGetVolume GetVolume;
		WINPR_ATTR_NODISCARD pcSetVolume SetVolume;
		WINPR_ATTR_NODISCARD pcPlay Play;
		pcStart Start; /* Deprecated, unused. */
		pcClose Close;
		pcFree Free;
		WINPR_ATTR_NODISCARD pcDefaultFormat DefaultFormat;
		WINPR_ATTR_NODISCARD pcServerFormatAnnounce ServerFormatAnnounce;
		WINPR_ATTR_NODISCARD pcPlayEx PlayEx;
	};

#define RDPSND_DEVICE_EXPORT_FUNC_NAME "freerdp_rdpsnd_client_subsystem_entry"

typedef void (*PREGISTERRDPSNDDEVICE)(rdpsndPlugin* rdpsnd, rdpsndDevicePlugin* device);

typedef struct
{
	rdpsndPlugin* rdpsnd;
	PREGISTERRDPSNDDEVICE pRegisterRdpsndDevice;
	const ADDIN_ARGV* args;
} FREERDP_RDPSND_DEVICE_ENTRY_POINTS;
typedef FREERDP_RDPSND_DEVICE_ENTRY_POINTS* PFREERDP_RDPSND_DEVICE_ENTRY_POINTS;

typedef UINT(VCAPITYPE* PFREERDP_RDPSND_DEVICE_ENTRY)(
	PFREERDP_RDPSND_DEVICE_ENTRY_POINTS pEntryPoints);

WINPR_ATTR_NODISCARD
FREERDP_API rdpContext* freerdp_rdpsnd_get_context(rdpsndPlugin* plugin);

#ifdef __cplusplus
}
#endif
#endif /* FREERDP_CHANNEL_RDPSND_CLIENT_RDPSND_H */
