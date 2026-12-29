/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the the USB channel and the panel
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

#pragma once

#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <freerdp/client/urbdrc.h>

#include "sdl_panel_model.hpp"
#include "sdl_types.hpp"
#include "sdl_usb_model.hpp"

/* Between the USB channel and the panel. Where possible() the channel is loaded in every session,
 * empty when the user named no device; it has its own thread for the slow work, so every function
 * here returns at once. */
class SdlUsb
{
  public:
	explicit SdlUsb(SdlContext* sdl);

	/** The channel came or went, its thread. Each shared device has a channel of the same name */
	void connected(UrbdrcClientContext* context);
	/** @return false when it is not the USB channel's */
	[[nodiscard]] bool disconnected(void* iface);

	/** This computer's devices can be listed and switched during a session (Linux) */
	[[nodiscard]] static bool possible();
	/** The channel is loaded in this connection */
	void loaded(bool yes);
	/** Any thread: what the panel says of USB */
	[[nodiscard]] sdl::panel::Usb state() const;
	[[nodiscard]] std::vector<sdl::usb::Row> rows() const;
	[[nodiscard]] size_t closed() const;
	[[nodiscard]] std::optional<sdl::usb::News> news();
	/** SDL's thread. @param force also when it is being written to */
	void toggle(size_t place, bool force);

  private:
	static void found(UrbdrcClientContext* context, const UrbdrcDevice* devices, size_t count);
	static void switched(UrbdrcClientContext* context, const char* id, BOOL on, UINT error);
	/** The lock is held; it only leaves work for the channel's thread */
	void run(const sdl::usb::Command& command);

	SdlContext* _sdl = nullptr;
	/** The channel's functions wait for nothing, so none of them can wait for this lock */
	mutable std::mutex _mutex;
	UrbdrcClientContext* _context = nullptr;
	size_t _channels = 0;
	bool _loaded = false;
	bool _live = false; /**< this connection's channel has a list */
	sdl::usb::Model _model;
};
