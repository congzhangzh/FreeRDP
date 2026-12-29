/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the USB devices of this computer and what the user chose for them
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

#include <algorithm>
#include <utility>

#include "sdl_usb_model.hpp"

namespace sdl::usb
{
	Model::Device* Model::withId(const std::string& id)
	{
		const auto it = std::find_if(_devices.begin(), _devices.end(),
		                             [&](const Device& d) { return d.here && (d.id == id); });
		return (it == _devices.end()) ? nullptr : &*it;
	}

	std::vector<Command> Model::update(const std::vector<Found>& found)
	{
		const bool first = !std::exchange(_everRead, true);
		const bool start = !std::exchange(_session, true);
		std::vector<Command> commands;

		for (auto& device : _devices)
		{
			if (std::none_of(found.begin(), found.end(),
			                 [&](const Found& f) { return f.id == device.id; }))
			{
				/* gone while it was switched on: one that restarts itself then would come again and
				 * again */
				if (device.here && device.waits)
					device.wanted = false;
				device.here = false;
				device.shared = false;
				device.waits = false;
				device.doubt = false;
			}
		}
		for (const auto& now : found)
		{
			/* the same socket and number may hold another device by now */
			auto* device = withId(now.id);
			if (device && (device->key != now.key) && (device->name != now.name))
			{
				device->here = false;
				device = nullptr;
			}
			if (!device)
			{
				const auto known =
				    std::find_if(_devices.begin(), _devices.end(),
				                 [&](const Device& d) { return !d.here && (d.key == now.key); });
				if (known == _devices.end())
				{
					_devices.push_back({});
					device = &_devices.back();
					device->asked = start || now.media;
					device->wanted = first && now.shared;
				}
				else
				{
					device = &*known;
					device->shared = false;
					device->waits = false;
					device->doubt = false;
				}
			}
			const size_t place = static_cast<size_t>(device - _devices.data());
			const bool had = device->shared;
			device->id = now.id;
			device->key = now.key;
			device->name = now.name;
			device->here = true;
			device->allowed = now.allowed;
			device->media = now.media;
			device->disk = now.disk;
			device->shared = now.shared;

			if (now.shared && !device->waits)
				device->wanted = true; /* the channel took one that was named, again */
			const bool doubt = std::exchange(device->doubt, false) && !now.shared;
			if (!doubt && had && !now.shared && device->wanted && !device->waits)
				device->doubt = true;
			else if (doubt && device->wanted)
			{
				device->wanted = false;
				_news.push_back({ News::Kind::Refused, place, now.name });
			}
			if (device->wanted && !now.shared && now.allowed && !device->waits && !device->doubt)
			{
				device->waits = true;
				commands.push_back({ now.id, true, false });
			}
			if (!device->asked && now.allowed)
			{
				device->asked = true;
				if (!device->wanted)
					_news.push_back({ News::Kind::Fresh, place, now.name });
			}
		}
		return commands;
	}

	void Model::switched(const std::string& id, bool on, End end)
	{
		auto* device = withId(id);
		if (!device)
			return;
		device->waits = false;
		auto kind = News::Kind::Failed;
		if (end == End::Busy)
			kind = News::Kind::Busy;
		else if (end == End::Done)
		{
			if (device->shared == on)
				return;
			if (on)
			{
				device->doubt = true; /* the server was faster than the list */
				return;
			}
		}
		device->wanted = !on;
		_news.push_back({ kind, static_cast<size_t>(device - _devices.data()), device->name });
	}

	void Model::lost()
	{
		_session = false;
		_news.clear();
		for (auto& device : _devices)
		{
			device.here = false;
			device.shared = false;
			device.waits = false;
			device.doubt = false;
		}
	}

	std::optional<Command> Model::press(size_t place, bool force)
	{
		if (place >= _devices.size())
			return std::nullopt;
		auto& device = _devices.at(place);
		if (!device.here || !device.allowed || device.waits)
			return std::nullopt;
		device.asked = true;
		if (std::exchange(device.doubt, false))
		{
			device.wanted = false; /* the server has it no more */
			return std::nullopt;
		}
		device.waits = true;
		device.wanted = !device.shared;
		return Command{ device.id, device.wanted, force };
	}

	std::optional<News> Model::news()
	{
		while (!_news.empty())
		{
			const auto next = _news.front();
			_news.erase(_news.begin());
			const auto& device = _devices.at(next.place);
			const bool asks = (next.kind == News::Kind::Fresh) || (next.kind == News::Kind::Busy);
			if (asks && (!device.here || device.waits ||
			             ((next.kind == News::Kind::Fresh) && device.shared)))
				continue;
			return next;
		}
		return std::nullopt;
	}

	std::vector<Row> Model::rows() const
	{
		std::vector<Row> rows;
		rows.reserve(_devices.size());
		for (const auto& device : _devices)
			rows.push_back(
			    { device.name, device.here && device.allowed, device.wanted, device.disk });
		return rows;
	}

	size_t Model::closed() const
	{
		return static_cast<size_t>(std::count_if(_devices.begin(), _devices.end(),
		                                         [](const Device& d)
		                                         { return d.here && !d.allowed; }));
	}
} // namespace sdl::usb
