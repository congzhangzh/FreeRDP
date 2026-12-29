/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the browser's sound, microphone and cameras, switched by the web page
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

#include <freerdp/config.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <pthread.h>
#include <emscripten.h>

#include <winpr/assert.h>
#include <winpr/wlog.h>

#include <freerdp/channels/audin.h>
#include <freerdp/channels/rdpecam.h>
#include <freerdp/channels/rdpsnd.h>
#include <freerdp/client/audin.h>
#include <freerdp/client/channels.h>
#include <freerdp/client/cmdline.h>
#include <freerdp/client/rdpecam.h>
#include <freerdp/client/rdpsnd.h>
#include <freerdp/log.h>

#include "sdl_web_devices.hpp"

#define TAG CLIENT_TAG("SDL.web.devices")

/* in sdl_web_devices_emscripten.js */
extern "C" int freerdp_web_devices_wanted_js(void);
extern "C" void freerdp_web_devices_js(uint32_t live, uint32_t recording);

namespace
{
	/* the page's numbers, in both masks a bit each: a camera's is firstCamera + its place in
	 * Module.freerdpCameras, which is the "web<N>" of the camera channel */
	enum : uint32_t
	{
		kindSound = 0,
		kindMicrophone = 1,
		kindCamera = 2,
		firstCamera = 8
	};
	constexpr size_t maxCameras = 8;

	struct Wish
	{
		bool on = false;
		std::string name;
	};

	/* What the page wants. A switch is a wish and a thread that makes the channels follow it, so
	 * two quick presses end where the last one said, in whatever order their threads run. */
	std::mutex wishLock;
	bool taken = false; /* the page switches: what the command line asked for was read */
	bool wantSound = false;
	bool wantMicrophone = false;
	std::array<Wish, maxCameras> wantCamera;

	std::mutex audioLock;                     /* the interfaces; not taken by what they call */
	std::vector<RdpsndClientContext*> sounds; /* the static channel's and the dynamic one's */
	AudinClientContext* microphone = nullptr;

	/* Not audioLock, which a new channel waits for while it holds the list of listeners; a new
	 * camera is a listener. Taken again when a failed send closes the channel. */
	std::recursive_mutex cameraLock;
	RdpecamClientContext* cameras = nullptr;
	std::array<bool, maxCameras> told = {};

	std::mutex markLock;    /* so the page hears the last state last; held around nothing else */
	uint32_t live = 0;      /* what can be switched now, a bit per kind */
	uint32_t recording = 0; /* what is open */

	void mark(uint32_t& mask, uint32_t bit, bool on)
	{
		const std::scoped_lock lock(markLock);
		const uint32_t now = on ? (mask | (1U << bit)) : (mask & ~(1U << bit));
		if (std::exchange(mask, now) != now)
			freerdp_web_devices_js(live, recording);
	}

	/* called by the channels, some while they hold their own lock: no lock here */
	void soundOffered(RdpsndClientContext* /* context */)
	{
		mark(live, kindSound, true);
	}

	void microphoneUsed(AudinClientContext* /* context */, BOOL on)
	{
		mark(recording, kindMicrophone, on != FALSE);
	}

	void cameraUsed(RdpecamClientContext* /* context */, const char* id, BOOL on)
	{
		if (!id || (strncmp(id, "web", 3) != 0))
			return;
		const auto place = strtoul(id + 3, nullptr, 10);
		if (place < maxCameras)
			mark(recording, firstCamera + static_cast<uint32_t>(place), on != FALSE);
	}

	/* audioLock is held */
	void switchAudio()
	{
		bool sound = false;
		bool voice = false;
		{
			const std::scoped_lock wish(wishLock);
			sound = wantSound;
			voice = wantMicrophone;
		}
		/* a switch that stands there already does nothing */
		for (auto* one : sounds)
			std::ignore = one->Switch(one, sound);
		if (microphone && (microphone->Switch(microphone, voice) != CHANNEL_RC_OK))
			WLog_WARN(TAG, "the microphone could not be switched %s", voice ? "on" : "off");
	}

	void followAudio()
	{
		const std::scoped_lock lock(audioLock);
		switchAudio();
	}

	void followCameras()
	{
		const std::scoped_lock lock(cameraLock);
		for (size_t i = 0; cameras && (i < maxCameras); i++)
		{
			Wish wish;
			{
				const std::scoped_lock look(wishLock);
				wish = wantCamera.at(i);
			}
			if (told.at(i) == wish.on)
				continue;
			const auto id = "web" + std::to_string(i);
			told.at(i) = wish.on;
			if (cameras->Switch(cameras, id.c_str(), wish.name.c_str(), wish.on) != CHANNEL_RC_OK)
				WLog_WARN(TAG, "the server was not told of camera %s", id.c_str());
		}
	}

	void* followThread(void* arg)
	{
		if (arg)
			followCameras();
		else
			followAudio();
		return nullptr;
	}

	/* the channel's thread */
	void camerasReady(RdpecamClientContext* context)
	{
		{
			const std::scoped_lock lock(cameraLock);
			cameras = context;
			told.fill(false);
		}
		followCameras();
		mark(live, kindCamera, true);
	}
} // namespace

bool sdl_web_devices_load(freerdp* instance)
{
	WINPR_ASSERT(instance);
	auto* settings = instance->context->settings;
	if (!freerdp_web_devices_wanted_js() ||
	    freerdp_settings_get_bool(settings, FreeRDP_RemoteApplicationMode) ||
	    freerdp_settings_get_bool(settings, FreeRDP_AuthenticationOnly))
		return freerdp_client_load_channels(instance);

	bool sound = false;
	bool voice = false;
	{
		const std::scoped_lock wish(wishLock);
		/* a reconnect keeps what was switched since */
		if (!taken)
		{
			taken = true;
			wantSound = freerdp_settings_get_bool(settings, FreeRDP_AudioPlayback) ||
			            freerdp_static_channel_collection_find(settings, RDPSND_CHANNEL_NAME) ||
			            freerdp_dynamic_channel_collection_find(settings, RDPSND_CHANNEL_NAME);
			wantMicrophone = freerdp_settings_get_bool(settings, FreeRDP_AudioCapture) ||
			                 freerdp_dynamic_channel_collection_find(settings, AUDIN_CHANNEL_NAME);
		}
		sound = wantSound;
		voice = wantMicrophone;
	}
#if defined(CHANNEL_RDPECAM_CLIENT)
	if (!freerdp_dynamic_channel_collection_find(settings, RDPECAM_CHANNEL_NAME))
	{
		const char* const params[] = { RDPECAM_CHANNEL_NAME };
		if (!freerdp_client_add_dynamic_channel(settings, ARRAYSIZE(params), params))
			return false;
	}
#endif
	/* /audio-mode:1: the sound is to stay at the server */
	const bool elsewhere = freerdp_settings_get_bool(settings, FreeRDP_RemoteConsoleAudio);

	/* loading follows these two; the login says what is on */
	return freerdp_settings_set_bool(settings, FreeRDP_AudioPlayback, sound || !elsewhere) &&
	       freerdp_settings_set_bool(settings, FreeRDP_AudioCapture, TRUE) &&
	       freerdp_client_load_channels(instance) &&
	       freerdp_settings_set_bool(settings, FreeRDP_AudioPlayback, sound) &&
	       freerdp_settings_set_bool(settings, FreeRDP_AudioCapture, voice);
}

void sdl_web_devices_connected(const char* name, void* iface)
{
	if (!name || !iface)
		return;
	{
		const std::scoped_lock wish(wishLock);
		if (!taken)
			return;
	}
	if (strcmp(name, RDPECAM_CONTROL_DVC_CHANNEL_NAME) == 0)
	{
		/* no lock here, see cameraLock; the rest follows when the server is ready */
		auto* context = static_cast<RdpecamClientContext*>(iface);
		context->Recording = cameraUsed;
		context->Ready = camerasReady;
		return;
	}
	const std::scoped_lock lock(audioLock);
	if ((strcmp(name, RDPSND_CHANNEL_NAME) == 0) || (strcmp(name, RDPSND_DVC_CHANNEL_NAME) == 0))
	{
		auto* context = static_cast<RdpsndClientContext*>(iface);
		context->Offered = soundOffered;
		sounds.push_back(context);
		switchAudio();
	}
	else if (strcmp(name, AUDIN_DVC_CHANNEL_NAME) == 0)
	{
		microphone = static_cast<AudinClientContext*>(iface);
		microphone->Recording = microphoneUsed;
		switchAudio();
		mark(live, kindMicrophone, true);
	}
}

void sdl_web_devices_disconnected(void* iface)
{
	if (!iface)
		return;
	{
		const std::scoped_lock lock(cameraLock);
		if (cameras == iface)
		{
			cameras->Recording = nullptr;
			cameras->Ready = nullptr;
			cameras = nullptr;
			mark(live, kindCamera, false);
			for (uint32_t i = 0; i < maxCameras; i++)
				mark(recording, firstCamera + i, false);
			return;
		}
	}
	const std::scoped_lock lock(audioLock);
	const auto sound = std::find(sounds.begin(), sounds.end(), iface);
	if (sound != sounds.end())
	{
		(*sound)->Offered = nullptr;
		sounds.erase(sound);
		if (sounds.empty())
			mark(live, kindSound, false);
	}
	else if (microphone && (microphone == iface))
	{
		microphone->Recording = nullptr;
		microphone = nullptr;
		mark(live, kindMicrophone, false);
		mark(recording, kindMicrophone, false);
	}
}

/** The page's switch of one device; before the connection too, for its cameras (sound and
 *  microphone start as the command line says). It is done by a thread of its own, so the page's
 *  thread never waits on a channel. A channel that is not there keeps the wish for the next login
 *  of this client.
 *  @param kind  0 the sound, 1 the microphone, 2 a camera
 *  @param place the camera's place in Module.freerdpCameras, which must hold it by now; its name
 *               is what the server shows
 *  @return 1 on its way, 0 no such device */
extern "C" EMSCRIPTEN_KEEPALIVE int freerdp_web_devices_switch(uint32_t kind, uint32_t place,
                                                               const char* name, int on);
extern "C" EMSCRIPTEN_KEEPALIVE int freerdp_web_devices_switch(uint32_t kind, uint32_t place,
                                                               const char* name, int on)
{
	const bool camera = kind == kindCamera;
	bool session = false;
	if ((kind > kindCamera) || (camera && (place >= maxCameras)))
		return 0;
	{
		const std::scoped_lock wish(wishLock);
		if (camera)
		{
			wantCamera.at(place).on = on != 0;
			if (name && (strnlen(name, 1) > 0))
				wantCamera.at(place).name = name;
		}
		else
			((kind == kindSound) ? wantSound : wantMicrophone) = on != 0;
		session = taken;
	}
	/* a channel that comes later looks at the wishes itself */
	if (!session)
		return 1;
	pthread_t tid = {};
	if (pthread_create(&tid, nullptr, followThread, camera ? &cameras : nullptr) != 0)
		return 0;
	pthread_detach(tid);
	return 1;
}
