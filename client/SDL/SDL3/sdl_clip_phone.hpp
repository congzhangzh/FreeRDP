/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what is new on an iPhone's clipboard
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

/** iOS tells an app nothing of what was copied in another one: it has a number that grows with
 * each change, to be compared when the app comes back. From that number, whose the clipboard's
 * content is and whether the server is to be told of it. */
class PhoneClipboard
{
  public:
	/** The server's copy was just put on the phone's clipboard, which has this number now */
	void setByUs(int64_t change)
	{
		_ours = change;
		_told = change;
	}

	/** The clipboard still holds what the server copied */
	[[nodiscard]] bool ours(int64_t change) const
	{
		return _ours == change;
	}

	/** The clipboard may have changed: whether the server gets a new list.
	 * @param text there is something on it that can be sent (text or a link). Without it (a
	 *             picture) the server keeps its own clipboard.
	 * @param first a connection's first list: the server waits for it, whatever is in it */
	[[nodiscard]] bool tell(int64_t change, bool text, bool first)
	{
		const bool news = (change != _told);
		_told = change;
		return first || (news && text);
	}

  private:
	static constexpr int64_t none = -1;
	int64_t _ours = none;
	int64_t _told = none;
};
