/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: this computer's sound and microphone, switched during a session
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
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

#include <algorithm>
#include <cstring>

#include <freerdp/channels/audin.h>
#include <freerdp/channels/rdpsnd.h>
#include <freerdp/client/channels.h>
#include <freerdp/client/cmdline.h>

#include "sdl_devices.hpp"
#include "sdl_context.hpp"

SdlDevices::SdlDevices(SdlContext* sdl) : _sdl(sdl)
{
}

SdlDevices::Switch& SdlDevices::at(Kind kind)
{
	return _switches.at(static_cast<size_t>(kind));
}

sdl::panel::Device SdlDevices::state(Kind kind) const
{
	const auto& now = _switches.at(static_cast<size_t>(kind));
	return { now.on, now.live, now.used };
}

bool SdlDevices::load(freerdp* instance)
{
	WINPR_ASSERT(instance);
	auto* settings = instance->context->settings;
	if (!sdl::panel::replacesTopBar ||
	    freerdp_settings_get_bool(settings, FreeRDP_RemoteApplicationMode) ||
	    freerdp_settings_get_bool(settings, FreeRDP_AuthenticationOnly))
		return freerdp_client_load_channels(instance);

	auto& sound = at(Kind::Sound);
	auto& microphone = at(Kind::Microphone);
	if (!_known)
	{
		_known = true;
		sound.on = freerdp_settings_get_bool(settings, FreeRDP_AudioPlayback) ||
		           freerdp_static_channel_collection_find(settings, RDPSND_CHANNEL_NAME) ||
		           freerdp_dynamic_channel_collection_find(settings, RDPSND_CHANNEL_NAME);
		microphone.on = freerdp_settings_get_bool(settings, FreeRDP_AudioCapture) ||
		                freerdp_dynamic_channel_collection_find(settings, AUDIN_CHANNEL_NAME);
	}
	/* /audio-mode:1: the sound is to stay at the server */
	const bool elsewhere = freerdp_settings_get_bool(settings, FreeRDP_RemoteConsoleAudio);

	/* loading follows these two, and sets them for a channel that was asked for by name */
	if (!freerdp_settings_set_bool(settings, FreeRDP_AudioPlayback, sound.on || !elsewhere) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_AudioCapture, TRUE))
		return false;
	if (!freerdp_client_load_channels(instance))
		return false;
	/* the login says what is on */
	return freerdp_settings_set_bool(settings, FreeRDP_AudioPlayback, sound.on) &&
	       freerdp_settings_set_bool(settings, FreeRDP_AudioCapture, microphone.on);
}

/* called by the channel while it holds its own lock: no lock here */
void SdlDevices::soundOffered(RdpsndClientContext* context)
{
	auto* self = static_cast<SdlDevices*>(context->custom);
	self->at(Kind::Sound).live = true;
	self->_sdl->devicesChanged();
}

void SdlDevices::microphoneUsed(AudinClientContext* context, BOOL recording)
{
	auto* self = static_cast<SdlDevices*>(context->custom);
	self->at(Kind::Microphone).used = (recording != FALSE);
	WLog_Print(self->_sdl->getWLog(), WLOG_INFO, "microphone: this computer's is %s",
	           recording ? "open" : "closed");
	self->_sdl->devicesChanged();
}

void SdlDevices::connected(const char* name, void* iface)
{
	if (!sdl::panel::replacesTopBar || !_known || !name || !iface)
		return;
	const std::scoped_lock lock(_mutex);
	if ((strcmp(name, RDPSND_CHANNEL_NAME) == 0) || (strcmp(name, RDPSND_DVC_CHANNEL_NAME) == 0))
	{
		auto* sound = static_cast<RdpsndClientContext*>(iface);
		sound->custom = this;
		sound->Offered = soundOffered;
		_sounds.push_back(sound);
		std::ignore = sound->Switch(sound, at(Kind::Sound).on);
	}
	else if (strcmp(name, AUDIN_DVC_CHANNEL_NAME) == 0)
	{
		_microphone = static_cast<AudinClientContext*>(iface);
		_microphone->custom = this;
		_microphone->Recording = microphoneUsed;
		std::ignore = _microphone->Switch(_microphone, at(Kind::Microphone).on);
		at(Kind::Microphone).live = true;
		_sdl->devicesChanged();
	}
}

void SdlDevices::disconnected(void* iface)
{
	const std::scoped_lock lock(_mutex);
	const auto sound = std::find(_sounds.begin(), _sounds.end(), iface);
	if (sound != _sounds.end())
	{
		(*sound)->Offered = nullptr;
		_sounds.erase(sound);
		if (_sounds.empty())
			at(Kind::Sound).live = false;
	}
	else if (_microphone && (_microphone == iface))
	{
		_microphone->Recording = nullptr;
		_microphone = nullptr;
		at(Kind::Microphone).live = false;
		at(Kind::Microphone).used = false;
	}
	else
		return;
	_sdl->devicesChanged();
}

/* the lock is held */
bool SdlDevices::turn(Kind kind, bool on)
{
	if (kind == Kind::Microphone)
		return _microphone && (_microphone->Switch(_microphone, on) == CHANNEL_RC_OK);
	bool rc = !_sounds.empty();
	for (auto* sound : _sounds)
		rc = (sound->Switch(sound, on) == CHANNEL_RC_OK) && rc;
	return rc;
}

bool SdlDevices::toggle(Kind kind)
{
	const std::scoped_lock lock(_mutex);
	auto& what = at(kind);
	const bool on = !what.on;
	const bool rc = turn(kind, on);
	what.on = on && rc;
	WLog_Print(_sdl->getWLog(), WLOG_INFO, "panel: %s %s%s",
	           (kind == Kind::Sound) ? "sound" : "microphone", on ? "on" : "off",
	           rc ? "" : " failed");
	return rc;
}
