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
#include <utility>

#include <freerdp/channels/audin.h>
#include <freerdp/channels/rdpecam.h>
#include <freerdp/channels/rdpsnd.h>
#include <freerdp/channels/urbdrc.h>
#include <freerdp/client/channels.h>
#include <freerdp/client/cmdline.h>

#include "sdl_devices.hpp"
#include "sdl_context.hpp"

namespace
{
	constexpr Uint32 cameraLookMs = 500;
} // namespace

SdlDevices::SdlDevices(SdlContext* sdl) : _sdl(sdl), _usb(sdl)
{
}

SdlDevices::~SdlDevices()
{
	std::ignore = SDL_RemoveTimer(_timer);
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
		_cameraAsked =
		    freerdp_dynamic_channel_collection_find(settings, RDPECAM_CHANNEL_NAME) != nullptr;
	}
#if defined(CHANNEL_RDPECAM_CLIENT)
	if (!freerdp_dynamic_channel_collection_find(settings, RDPECAM_CHANNEL_NAME))
	{
		const char* const params[] = { RDPECAM_CHANNEL_NAME };
		if (!freerdp_client_add_dynamic_channel(settings, ARRAYSIZE(params), params))
			return false;
	}
#endif
#if defined(CHANNEL_URBDRC_CLIENT)
	/* listed and switched during a session on Linux only for now; elsewhere what /usb names */
	if (!freerdp_dynamic_channel_collection_find(settings, URBDRC_CHANNEL_NAME) &&
	    SdlUsb::possible())
	{
		const char* const params[] = { URBDRC_CHANNEL_NAME, URBDRC_ARG_CHOOSE };
		if (!freerdp_client_add_dynamic_channel(settings, ARRAYSIZE(params), params))
			return false;
	}
	_usb.loaded(freerdp_dynamic_channel_collection_find(settings, URBDRC_CHANNEL_NAME) != nullptr);
#endif
	/* /audio-mode:1: the sound is to stay at the server */
	const bool elsewhere = freerdp_settings_get_bool(settings, FreeRDP_RemoteConsoleAudio);

	/* loading follows these two, and sets them for a channel that was asked for by name */
	if (!freerdp_settings_set_bool(settings, FreeRDP_AudioPlayback, sound.on || !elsewhere) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_AudioCapture, TRUE))
		return false;
	if (!freerdp_client_load_channels(instance))
		return false;
	/* the login says what is on, also a microphone the user was not asked about yet */
	return freerdp_settings_set_bool(settings, FreeRDP_AudioPlayback, sound.on) &&
	       freerdp_settings_set_bool(settings, FreeRDP_AudioCapture,
	                                 microphone.on ||
	                                     (*_microphoneAnswer == sdl::watch::Access::Asking));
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

/* the same: it holds its lock */
void SdlDevices::microphoneRefused(AudinClientContext* context)
{
	auto* self = static_cast<SdlDevices*>(context->custom);
	self->at(Kind::Microphone).on = false;
	self->_microphoneFailed = true;
	WLog_Print(self->_sdl->getWLog(), WLOG_WARN, "microphone: it can't be opened, now off");
	self->_sdl->devicesChanged();
}

bool SdlDevices::microphoneFailed()
{
	return _microphoneFailed.exchange(false);
}

void SdlDevices::connected(const char* name, void* iface)
{
	if (!sdl::panel::replacesTopBar || !_known || !name || !iface)
		return;
	if (strcmp(name, RDPECAM_CONTROL_DVC_CHANNEL_NAME) == 0)
	{
		/* no lock here, see _cameraMutex; the rest follows when the server is ready */
		auto* camera = static_cast<RdpecamClientContext*>(iface);
		camera->custom = this;
		camera->Recording = cameraUsed;
		camera->Ready = camerasReady;
		return;
	}
	/* a server writes it in capitals */
	if (_stricmp(name, URBDRC_DVC_CHANNEL_NAME) == 0)
	{
		_usb.connected(static_cast<UrbdrcClientContext*>(iface));
		return;
	}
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
		_microphone->Failed = microphoneRefused;
		auto& on = at(Kind::Microphone).on;
		const auto access = sdl::watch::microphone();
		if (on && (access != sdl::watch::Access::Allowed))
		{
			on = false;
			if (access == sdl::watch::Access::Unasked)
				sdl::watch::askMicrophone(_microphoneAnswer);
			else
				*_microphoneAnswer = sdl::watch::Access::Denied;
		}
		std::ignore = _microphone->Switch(_microphone, on);
		at(Kind::Microphone).live = true;
		_sdl->devicesChanged();
	}
}

void SdlDevices::disconnected(void* iface)
{
	if (!iface || _usb.disconnected(iface))
		return;
	{
		const std::scoped_lock lock(_cameraMutex);
		if (_camera == iface)
		{
			_camera->Recording = nullptr;
			_camera->Ready = nullptr;
			_camera = nullptr;
			std::ignore = SDL_RemoveTimer(_timer.exchange(0));
			{
				const std::scoped_lock used(_usedMutex);
				_used.clear();
			}
			_sdl->devicesChanged();
			return;
		}
	}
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
		_microphone->Failed = nullptr;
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

std::optional<bool> SdlDevices::microphoneAnswered()
{
	using sdl::watch::Access;
	const auto answer = _microphoneAnswer->load();
	if ((answer != Access::Allowed) && (answer != Access::Denied))
		return std::nullopt;
	*_microphoneAnswer = Access::Unasked;
	WLog_Print(_sdl->getWLog(), WLOG_INFO, "microphone: the system %s it",
	           (answer == Access::Allowed) ? "allows" : "refuses");
	if (answer == Access::Denied)
		return false;
	auto& microphone = at(Kind::Microphone);
	if (!microphone.live) /* the connection is gone: it is on in the next one */
		microphone.on = true;
	return microphone.on || toggle(Kind::Microphone);
}

bool SdlDevices::toggle(Kind kind)
{
	const std::scoped_lock lock(_mutex);
	auto& what = at(kind);
	const bool on = !what.on;
	if (on && (kind == Kind::Microphone))
	{
		using sdl::watch::Access;
		/* it is switched on by the answer */
		if (*_microphoneAnswer == Access::Asking)
			return true;
		const auto access = sdl::watch::microphone();
		if (access == Access::Unasked)
			sdl::watch::askMicrophone(_microphoneAnswer);
		if (access != Access::Allowed)
			return access == Access::Unasked;
	}
	const bool rc = turn(kind, on);
	what.on = on && rc;
	WLog_Print(_sdl->getWLog(), WLOG_INFO, "panel: %s %s%s",
	           (kind == Kind::Sound) ? "sound" : "microphone", on ? "on" : "off",
	           rc ? "" : " failed");
	return rc;
}

Uint32 SDLCALL SdlDevices::cameraTimer(void* self, SDL_TimerID /* id */, Uint32 interval)
{
	auto* devices = static_cast<SdlDevices*>(self);
	const auto now = sdl::watch::cameras();
	if (devices->_nodes.exchange(now) != now)
		devices->_looks = sdl::watch::looksPerChange;
	if (devices->_looks > 0)
	{
		devices->_looks--;
		devices->_nodesChanged = true;
		devices->_sdl->devicesChanged();
	}
	return interval;
}

/* the channel's thread */
void SdlDevices::camerasReady(RdpecamClientContext* context)
{
	auto* self = static_cast<SdlDevices*>(context->custom);
	const std::scoped_lock lock(self->_cameraMutex);
	self->_camera = context;
	self->_nodes = sdl::watch::cameras();
	self->_nodesChanged = false;
	std::ignore = self->readCameras(true);
	if (self->_timer == 0)
		self->_timer = SDL_AddTimer(cameraLookMs, cameraTimer, self);
	self->_sdl->devicesChanged();
}

/* a capture thread, or one that holds the lock of the cameras: only its own lock here */
void SdlDevices::cameraUsed(RdpecamClientContext* context, const char* id, BOOL recording)
{
	auto* self = static_cast<SdlDevices*>(context->custom);
	{
		const std::scoped_lock lock(self->_usedMutex);
		self->_used[id] = (recording != FALSE);
	}
	WLog_Print(self->_sdl->getWLog(), WLOG_INFO, "camera: %s is %s", id,
	           recording ? "open" : "closed");
	self->_sdl->devicesChanged();
}

/* The lock is held, the server is ready. A new session is told of all that is on, in the first one
 * that is what the user gave for the connection; later nothing new is switched on by itself. */
std::optional<size_t> SdlDevices::readCameras(bool session)
{
	struct Found
	{
		std::string id;
		std::string name;
		bool wanted;
	};
	std::vector<Found> found;
	const UINT rc = _camera->Enumerate(
	    _camera,
	    [](void* arg, const char* id, const char* name, BOOL wanted)
	    {
		    auto* list = static_cast<std::vector<Found>*>(arg);
		    /* two devices of one camera (a picture and an infrared one) share its id */
		    if (std::none_of(list->begin(), list->end(),
		                     [&](const Found& f) { return f.id == id; }))
			    list->push_back({ id, name, wanted != FALSE });
	    },
	    &found);
	if (rc != CHANNEL_RC_OK)
		return std::nullopt;

	const auto tell = [this](const Camera& camera, bool on)
	{
		if (_camera &&
		    (_camera->Switch(_camera, camera.id.c_str(), camera.name.c_str(), on) != CHANNEL_RC_OK))
			WLog_Print(_sdl->getWLog(), WLOG_WARN, "camera: the server was not told of %s",
			           camera.id.c_str());
	};
	const auto withId = [&](const std::string& id)
	{
		return std::find_if(found.begin(), found.end(), [&](const Found& f) { return f.id == id; });
	};

	const bool first = !std::exchange(_camerasRead, true);
	for (auto& camera : _cameras)
	{
		const bool was = std::exchange(camera.here, withId(camera.id) != found.end());
		if (camera.on && (session ? camera.here : (was != camera.here)))
			tell(camera, camera.here);
	}

	std::optional<size_t> fresh;
	for (const auto& now : found)
	{
		if (std::any_of(_cameras.begin(), _cameras.end(),
		                [&](const Camera& camera) { return camera.id == now.id; }))
			continue;
		/* in another socket it has another id */
		const auto moved = std::find_if(_cameras.begin(), _cameras.end(), [&](const Camera& camera)
		                                { return !camera.here && (camera.name == now.name); });
		if (moved != _cameras.end())
		{
			moved->id = now.id;
			moved->here = true;
			if (moved->on)
				tell(*moved, true);
			continue;
		}
		_cameras.push_back({ now.id, now.name, true, first && _cameraAsked && now.wanted });
		if (_cameras.back().on)
			tell(_cameras.back(), true);
		else if (!session)
			fresh = _cameras.size() - 1;
	}
	return fresh;
}

std::optional<size_t> SdlDevices::lookForCameras()
{
	if (!_nodesChanged.exchange(false))
		return std::nullopt;
	const std::scoped_lock lock(_cameraMutex);
	return _camera ? readCameras(false) : std::nullopt;
}

SdlUsb& SdlDevices::usb()
{
	return _usb;
}

std::vector<sdl::panel::Camera> SdlDevices::cameras()
{
	const std::scoped_lock lock(_cameraMutex);
	std::vector<sdl::panel::Camera> list;
	if (!_camera)
		return list;
	const std::scoped_lock usedLock(_usedMutex);
	for (const auto& camera : _cameras)
	{
		const auto used = _used.find(camera.id);
		list.push_back(
		    { camera.name, camera.here, camera.on, (used != _used.end()) && used->second });
	}
	return list;
}

bool SdlDevices::toggleCamera(size_t place)
{
	const std::scoped_lock lock(_cameraMutex);
	if (!_camera || (place >= _cameras.size()) || !_cameras.at(place).here)
		return false;
	auto& camera = _cameras.at(place);
	camera.on = !camera.on;
	const bool rc = _camera->Switch(_camera, camera.id.c_str(), camera.name.c_str(), camera.on) ==
	                CHANNEL_RC_OK;
	WLog_Print(_sdl->getWLog(), WLOG_INFO, "panel: camera \"%s\" %s%s", camera.name.c_str(),
	           camera.on ? "on" : "off", rc ? "" : " failed");
	if (!rc)
		camera.on = false;
	return rc;
}
