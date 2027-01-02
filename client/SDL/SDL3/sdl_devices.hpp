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

#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <freerdp/freerdp.h>
#include <SDL3/SDL_timer.h>

#include <freerdp/client/audin.h>
#include <freerdp/client/rdpecam.h>
#include <freerdp/client/rdpsnd.h>

#include "sdl_devices_watch.hpp"
#include "sdl_panel_model.hpp"
#include "sdl_types.hpp"
#include "sdl_usb.hpp"

/* What the panel's switches turn. The channels of what the user did not choose are loaded too, but
 * switched off, and the login still says that this client has no sound or no microphone: a server
 * that goes by the login (Windows) stays as it was and the switch says "From the next connection";
 * one that offers the channel anyway (the shadow server) can be switched on at once. A switch
 * keeps its place over a reconnect. The camera channel is loaded in the same way and offers what is
 * switched on; a camera pulled out leaves the server and comes back by itself when it is plugged in
 * again. The USB channel is the same, see SdlUsb. A microphone the system wants to ask its user
 * about (the Mac) stays off until the answer. Where there is no panel nothing of this happens. */
class SdlDevices
{
  public:
	enum class Kind : size_t
	{
		Sound,
		Microphone
	};

	explicit SdlDevices(SdlContext* sdl);
	SdlDevices(const SdlDevices& other) = delete;
	SdlDevices(SdlDevices&& other) = delete;
	~SdlDevices();

	SdlDevices& operator=(const SdlDevices& other) = delete;
	SdlDevices& operator=(SdlDevices&& other) = delete;

	/** The instance's LoadChannels */
	[[nodiscard]] bool load(freerdp* instance);
	/** A channel came or went, its thread */
	void connected(const char* name, void* iface);
	void disconnected(void* iface);

	/** Any thread */
	[[nodiscard]] sdl::panel::Device state(Kind kind) const;
	/** SDL's thread. @return false when the device can't be used: it is off then */
	/** No sound, and nothing recorded, whatever is switched on: the user is in another session */
	void quiet(bool on);
	[[nodiscard]] bool toggle(Kind kind);
	/** SDL's thread: the user answered the system's question, a microphone they allowed is on.
	 * @return false when it can't be used, nothing while there is no answer */
	[[nodiscard]] std::optional<bool> microphoneAnswered();

	/** SDL's thread: the server recorded and the microphone could not be opened, it is off now.
	 * @return true once for each time */
	[[nodiscard]] bool microphoneFailed();

	/** Any thread. Each camera seen keeps its place */
	[[nodiscard]] std::vector<sdl::panel::Camera> cameras();
	/** Any thread: done by the cameras' own thread, a list of them can take seconds (Windows) */
	void toggleCamera(size_t place);
	/** The place of a camera that was plugged in, each once */
	[[nodiscard]] std::optional<size_t> pluggedCamera();

	[[nodiscard]] SdlUsb& usb();

  private:
	static void soundOffered(RdpsndClientContext* context);
	static void microphoneUsed(AudinClientContext* context, BOOL recording);
	static void microphoneRefused(AudinClientContext* context);
	[[nodiscard]] bool turn(Kind kind, bool on);

	struct Camera
	{
		std::string id;
		std::string name;
		bool here = false;
		bool on = false;
	};
	static void camerasReady(RdpecamClientContext* context);
	static void cameraUsed(RdpecamClientContext* context, const char* id, BOOL recording);
	static Uint32 SDLCALL cameraTimer(void* self, SDL_TimerID id, Uint32 interval);
	/** @return the place of a camera that was never seen before */
	std::optional<size_t> readCameras(bool session);
	/** The lock is held: what cameras() says from now on */
	void showCameras();
	/** The cameras' thread; it runs from the first camera channel on */
	void cameraWork();
	void look();
	void switchCamera(size_t place, bool on);

	struct Switch
	{
		std::atomic<bool> on = false;
		std::atomic<bool> live = false;
		std::atomic<bool> used = false;
	};
	[[nodiscard]] Switch& at(Kind kind);

	SdlContext* _sdl = nullptr;
	bool _known = false; /**< what the user chose for the first connection was read */
	std::array<Switch, 2> _switches;
	std::mutex _mutex; /**< the channels' interfaces; not taken by what they call */
	bool _quiet = false; /**< the user left this session for another one (an iPhone) */
	std::vector<RdpsndClientContext*> _sounds; /**< the static channel's and the dynamic one's */
	AudinClientContext* _microphone = nullptr;
	std::atomic<bool> _microphoneFailed = false;
	std::shared_ptr<std::atomic<sdl::watch::Access>> _microphoneAnswer =
	    std::make_shared<std::atomic<sdl::watch::Access>>(sdl::watch::Access::Unasked);

	bool _cameraAsked = false; /**< the user gave /dvc:rdpecam */
	/** The cameras and their channel. Not _mutex, which a new channel waits for while it holds the
	 * list of listeners; a new camera is a listener. Taken again when a failed send closes the
	 * channel. */
	std::recursive_mutex _cameraMutex;
	RdpecamClientContext* _camera = nullptr;
	bool _camerasRead = false;
	std::vector<Camera> _cameras;
	std::mutex _usedMutex; /**< a capture thread and SDL's take it: never held around a call */
	std::map<std::string, bool> _used;
	std::vector<Camera> _shown;     /**< for cameras(): _cameras as last read, none without them */
	std::optional<size_t> _plugged; /**< for pluggedCamera() */
	std::mutex _workMutex;          /**< the thread's orders: never held around a call either */
	std::condition_variable _workThere;
	std::vector<std::pair<size_t, bool>> _switchTo;
	bool _lookNow = false;
	bool _workEnds = false;
	std::thread _worker;
	std::atomic<SDL_TimerID> _timer = 0;
	std::atomic<uint64_t> _nodes = 0; /**< the video devices as last seen */
	std::atomic<unsigned> _looks = 0; /**< how often they are still to be listed */

	SdlUsb _usb;
};
