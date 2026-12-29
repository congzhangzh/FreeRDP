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

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

/* The USB channel tells what is plugged in and switches one device at a time, on its own thread and
 * in its own time. This is the memory between it and the panel: a device keeps its place in the
 * list for the whole run of the client, one that was chosen goes to the server again when it is
 * plugged in again or after a new connection, nothing new ever goes by itself. Knows neither SDL
 * nor the channel. */
namespace sdl::usb
{
	/** A device as the channel tells it */
	struct Found
	{
		std::string id;  /**< this one, until it is pulled out */
		std::string key; /**< the same when it is plugged in again */
		std::string name;
		bool shared = false;
		bool allowed = true; /**< the user may open it */
		bool media = false;  /**< a camera or a sound device: it has a switch of its own */
		bool disk = false;
	};

	/** What the channel is to do */
	struct Command
	{
		std::string id;
		bool on = false;
		bool force = false;
	};

	/** What the user is to be told or asked */
	struct News
	{
		enum class Kind
		{
			Fresh,  /**< plugged in: use it? */
			Busy,   /**< it is being written to: take it away anyway? */
			Failed, /**< this computer can't open it */
			Refused /**< the server gave it back */
		};
		Kind kind = Kind::Fresh;
		size_t place = 0;
		std::string name;
	};

	struct Row
	{
		std::string name;
		bool here = false; /**< plugged in, and the user may open it */
		bool on = false;
		bool disk = false;
	};

	class Model
	{
	  public:
		/** The list of a connection. The first one of a connection brings back what was chosen
		 * before; what the server has in the very first one was named by the user. A device counts
		 * as given back by the server when the next list still says so: at the end of a connection
		 * its devices go first, and no list comes after that */
		[[nodiscard]] std::vector<Command> update(const std::vector<Found>& found);
		/** The end of a command */
		enum class End
		{
			Done,
			Busy,
			Failed
		};
		void switched(const std::string& id, bool on, End end);
		/** The connection is gone, and with it the list */
		void lost();

		/** The switch of a row. @return nothing while its last press is still on its way */
		[[nodiscard]] std::optional<Command> press(size_t place, bool force = false);

		/** One at a time, the oldest first; what is no longer true by now is left out */
		[[nodiscard]] std::optional<News> news();
		[[nodiscard]] std::vector<Row> rows() const;
		/** Plugged in, but the user may not open them */
		[[nodiscard]] size_t closed() const;

	  private:
		struct Device
		{
			std::string id;
			std::string key;
			std::string name;
			bool here = false;
			bool allowed = false;
			bool media = false;
			bool disk = false;
			bool shared = false;
			bool wanted = false;
			bool waits = false; /**< a command is on its way */
			bool asked = false; /**< the user knows of it */
			bool doubt = false; /**< the server has it no more: given back, or is this the end? */
		};
		[[nodiscard]] Device* withId(const std::string& id);

		std::vector<Device> _devices;
		std::vector<News> _news;
		bool _everRead = false;
		bool _session = false; /**< a list of this connection was read */
	};
} // namespace sdl::usb
