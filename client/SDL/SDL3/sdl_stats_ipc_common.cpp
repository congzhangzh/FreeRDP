/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what the local socket and the named pipe share (/sdl-stats-ipc, /control)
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

#include <chrono>
#include <thread>
#include <utility>

#include "sdl_stats_ipc.hpp"

std::unique_ptr<SdlStatsIpc> SdlStatsIpc::open(const std::string& path, std::string& error)
{
	return openWith(path, error, nullptr, {});
}

std::unique_ptr<SdlStatsIpc> SdlStatsIpc::open(const std::string& path, std::string& error,
                                               Handler handler, std::string greeting)
{
	if (!handler)
	{
		error = "a two-way door needs a handler";
		return nullptr;
	}
	return openWith(path, error, std::move(handler), std::move(greeting));
}

void SdlStatsIpc::reply(uint64_t reader, std::string line)
{
	if (!_handler)
		return;
	line += '\n';
	{
		std::scoped_lock lock(_mutex);
		_replies[reader] += line;
		_unsent += line.size();
	}
	wake();
}

bool SdlStatsIpc::flush(uint32_t ms)
{
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	while (_unsent > 0)
	{
		if (std::chrono::steady_clock::now() >= until)
			return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return true;
}

std::string SdlStatsIpc::takeReplies(uint64_t reader)
{
	auto it = _replies.find(reader);
	if (it == _replies.end())
		return {};
	std::string out = std::move(it->second);
	_replies.erase(it);
	return out;
}

bool SdlStatsIpc::lines(uint64_t reader, std::string& buffer)
{
	size_t start = 0;
	for (;;)
	{
		const auto end = buffer.find('\n', start);
		if (end == std::string::npos)
			break;
		_handler(reader, buffer.substr(start, end - start));
		start = end + 1;
	}
	buffer.erase(0, start);
	return buffer.size() <= maxLineIn;
}
