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

#include <filesystem>
#include <string>
#include <system_error>
#include <tuple>

#include <winpr/assert.h>
#include <winpr/error.h>

#include "sdl_context.hpp"
#include "sdl_usb.hpp"

SdlUsb::SdlUsb(SdlContext* sdl) : _sdl(sdl)
{
}

void SdlUsb::connected(UrbdrcClientContext* context)
{
	WINPR_ASSERT(context);
	{
		const std::scoped_lock lock(_mutex);
		if (_context == context)
		{
			_channels++;
			return;
		}
		_context = context;
		_channels = 1;
		_context->custom = this;
		_context->Devices = found;
		_context->Switched = switched;
		_live = _context->Watch(_context) == CHANNEL_RC_OK;
	}
	_sdl->devicesChanged();
}

bool SdlUsb::disconnected(void* iface)
{
	{
		const std::scoped_lock lock(_mutex);
		if (!iface || (_context != iface))
			return false;
		if (--_channels > 0)
			return true;
		/* the callbacks stay: the channel's thread may be about to call one, which then sees that
		 * this is no longer its connection */
		_context = nullptr;
		_live = false;
		_model.lost();
	}
	_sdl->devicesChanged();
	return true;
}

void SdlUsb::run(const sdl::usb::Command& command)
{
	if (!_context)
		return;
	const UINT rc = _context->Switch(_context, command.id.c_str(), command.on, command.force);
	if (rc != CHANNEL_RC_OK)
		_model.switched(command.id, command.on, sdl::usb::Model::End::Failed);
}

/* the channel's thread */
void SdlUsb::found(UrbdrcClientContext* context, const UrbdrcDevice* devices, size_t count)
{
	auto* self = static_cast<SdlUsb*>(context->custom);
	{
		const std::scoped_lock lock(self->_mutex);
		if (self->_context != context)
			return;
		std::vector<sdl::usb::Found> list;
		for (size_t i = 0; i < count; i++)
		{
			const auto& now = devices[i];
			list.push_back({ now.id, now.key, now.name, now.shared != FALSE, now.allowed != FALSE,
			                 now.media != FALSE, now.disk != FALSE });
		}
		for (const auto& command : self->_model.update(list))
			self->run(command);
	}
	self->_sdl->devicesChanged();
}

/* the channel's thread */
void SdlUsb::switched(UrbdrcClientContext* context, const char* id, BOOL on, UINT error)
{
	auto* self = static_cast<SdlUsb*>(context->custom);
	using End = sdl::usb::Model::End;
	{
		const std::scoped_lock lock(self->_mutex);
		if (self->_context != context)
			return;
		const auto end = (error == CHANNEL_RC_OK) ? End::Done
		                 : (error == ERROR_BUSY)  ? End::Busy
		                                          : End::Failed;
		self->_model.switched(id, on != FALSE, end);
	}
	WLog_Print(self->_sdl->getWLog(), WLOG_INFO, "USB: device %s %s%s", id, on ? "on" : "off",
	           (error == CHANNEL_RC_OK) ? ""
	           : (error == ERROR_BUSY)  ? ": it is being written to"
	                                    : " failed");
	self->_sdl->devicesChanged();
}

bool SdlUsb::possible()
{
#if defined(__linux__) && !defined(__ANDROID__)
	/* where the kernel shows none (a container, no USB at all) libusb does not start either */
	std::error_code ec;
	return std::filesystem::is_directory("/dev/bus/usb", ec);
#else
	return false;
#endif
}

void SdlUsb::loaded(bool yes)
{
	const std::scoped_lock lock(_mutex);
	_loaded = yes;
}

sdl::panel::Usb SdlUsb::state() const
{
	using sdl::panel::Usb;
	const std::scoped_lock lock(_mutex);
	if (_live)
		return Usb::Listed;
	if (_context)
		return Usb::Unlisted;
	return _loaded ? Usb::Refused : Usb::None;
}

std::vector<sdl::usb::Row> SdlUsb::rows() const
{
	const std::scoped_lock lock(_mutex);
	return _model.rows();
}

size_t SdlUsb::closed() const
{
	const std::scoped_lock lock(_mutex);
	return _model.closed();
}

std::optional<sdl::usb::News> SdlUsb::news()
{
	const std::scoped_lock lock(_mutex);
	return _model.news();
}

void SdlUsb::toggle(size_t place, bool force)
{
	const std::scoped_lock lock(_mutex);
	const auto command = _model.press(place, force);
	if (!command)
		return;
	WLog_Print(_sdl->getWLog(), WLOG_INFO, "panel: USB \"%s\" %s",
	           _model.rows().at(place).name.c_str(), command->on ? "on" : "off");
	run(*command);
}
