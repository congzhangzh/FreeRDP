/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the clipboard requests the server has not answered yet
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

#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/** What one answer of the server is wanted as. A program that asks for a picture as BMP and one
 * that asks for it as PNG wait for the same data of the server: it crosses the link once and is
 * converted to each of them when it is here. */
class ClipRequestTypes
{
  public:
	explicit ClipRequestTypes(std::string first) : _types{ std::move(first) }
	{
	}

	/** what it was sent for */
	[[nodiscard]] const std::string& first() const
	{
		return _types.front();
	}

	[[nodiscard]] const std::vector<std::string>& all() const
	{
		return _types;
	}

	/** Does the answer serve \p type? A picture's answer serves every type of picture, from now
	 * on also this one; text and files only what they were asked for.
	 * @param picture is this type a picture? */
	template <typename IsPicture>
	[[nodiscard]] bool serves(const std::string& type, IsPicture picture)
	{
		for (const auto& known : _types)
		{
			if (known == type)
				return true;
		}
		if (!picture(first()) || !picture(type))
			return false;
		_types.push_back(type);
		return true;
	}

  private:
	std::vector<std::string> _types; /* never empty */
};

/** A Format Data Response does not say which request it answers: the server answers them in order
 * ([MS-RDPECLIP] 1.3.2.2.3). So a request nobody waits for any more keeps its place here until its
 * answer came. Taken out at once, a picture that needed longer
 * than the wait would have been the answer to the next request, whatever that asked for.
 *
 * Times are in ms. A server that never answers one would shift every later answer by one: after
 * ForgetMs a given up request is forgotten. */
template <typename Request> class ClipRequestQueue
{
  public:
	using Id = uint64_t;
	/* longer than the slowest picture: 17 MB at 500 kbit/s beside a desktop that moves all the
	 * time need more than half an hour */
	static constexpr uint64_t ForgetMs = 2ull * 60ull * 60ull * 1000ull;

	Id push(Request request)
	{
		_entries.push_back({ ++_last, std::move(request), _offer, false, 0 });
		return _last;
	}

	[[nodiscard]] bool empty() const
	{
		return _entries.empty();
	}

	/** the request the next answer is for; only when not empty */
	[[nodiscard]] Request& front()
	{
		return _entries.front().request;
	}

	void pop()
	{
		_entries.pop_front();
	}

	/** it was never sent: no answer comes */
	void cancel(Id id)
	{
		_entries.remove_if([id](const Entry& e) { return e.id == id; });
	}

	/** nobody waits for it any more, its answer may still come */
	void giveUp(Id id, uint64_t now)
	{
		for (auto& entry : _entries)
		{
			if (entry.id == id)
			{
				entry.givenUp = true;
				entry.since = now;
			}
		}
	}

	/** The same is asked again (the user pastes once more, or a second program pastes) while the
	 * answer is still on its way: wait for that one, do not fetch it twice.
	 * @return its id, 0: there is none, send a request */
	template <typename Same> [[nodiscard]] Id revive(Same same)
	{
		for (auto& entry : _entries)
		{
			if ((entry.offer == _offer) && same(entry.request))
			{
				entry.givenUp = false;
				return entry.id;
			}
		}
		return 0;
	}

	/** the server offers something else now: what was asked before is not it, whoever waits for it
	 * must be told */
	void newOffer()
	{
		_offer++;
		_results.clear();
	}

	/** front()'s answer is here: takes the request out and keeps how it went for all who wait for
	 * it, in whatever order they look */
	void finish(bool success)
	{
		_results[_entries.front().id] = success;
		_entries.pop_front();
	}

	/** how it went, nothing: no answer yet (or the server offers something else now) */
	[[nodiscard]] std::optional<bool> result(Id id) const
	{
		const auto it = _results.find(id);
		if (it == _results.end())
			return std::nullopt;
		return it->second;
	}

	enum class Answer
	{
		Awaited, /* front()'s, somebody waits for it (or the queue is empty) */
		Late, /* front()'s, given up, but the server still offers this: keep it for the next time */
		Stale /* a request's of an older offer, which is taken out: drop it */
	};

	/** an answer came: whose is it? */
	[[nodiscard]] Answer answered(uint64_t now)
	{
		while (!_entries.empty() && _entries.front().givenUp &&
		       (now - _entries.front().since > ForgetMs))
			_entries.pop_front();
		if (_entries.empty())
			return Answer::Awaited;
		if (_entries.front().offer == _offer)
			return _entries.front().givenUp ? Answer::Late : Answer::Awaited;
		_entries.pop_front();
		return Answer::Stale;
	}

	/** the channel is gone, and the answers with it */
	void clear()
	{
		_entries.clear();
		_results.clear();
	}

  private:
	struct Entry
	{
		Id id;
		Request request;
		uint64_t offer;
		bool givenUp;
		uint64_t since;
	};
	std::list<Entry> _entries;   /* a ClipRequest can not be assigned */
	std::map<Id, bool> _results; /* of this offer */
	Id _last = 0;
	uint64_t _offer = 0;
};
