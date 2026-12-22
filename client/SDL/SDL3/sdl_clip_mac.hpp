/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the Mac's pasteboard, what SDL has no function for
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
#include <set>
#include <string>
#include <vector>

/** The Mac asks for the data of an offer once: a paste that got nothing, because the server's
 * answer took longer than the pasting program can wait, gets nothing ever after, although the
 * answer came. This keeps what was asked for in vain, until its data can be put into the offer.
 * Not thread safe. */
class ClipUnpasted
{
  public:
	/** a program asked for \p mime and got nothing, the answer may still come */
	void missed(const std::string& mime)
	{
		_mimes.insert(mime);
	}

	/** the offer is not the newest copy any more (the server's, the user's), or the session ended
	 */
	void forget()
	{
		_mimes.clear();
	}

	[[nodiscard]] bool empty() const
	{
		return _mimes.empty();
	}

	/** @return those of which \p here says that the data is here now; each is returned once */
	template <typename Here> [[nodiscard]] std::vector<std::string> take(Here here)
	{
		std::vector<std::string> found;
		for (auto it = _mimes.begin(); it != _mimes.end();)
		{
			if (here(*it))
			{
				found.push_back(*it);
				it = _mimes.erase(it);
			}
			else
				it++;
		}
		return found;
	}

  private:
	std::set<std::string> _mimes;
};

namespace sdl::mac
{
	/** The pasteboard's number: another one after each copy, whoever made it. Main thread. */
	[[nodiscard]] int64_t pasteboardChange();

	/** Put the data of \p mime into the offer SDL made as number \p change. This is no new copy.
	 * macOS itself refuses it when another program has copied since. Main thread.
	 * @return false when the pasteboard holds something else now, or has no such type */
	[[nodiscard]] bool pasteboardAdd(int64_t change, const std::string& mime, const void* data,
	                                 size_t size);
}
