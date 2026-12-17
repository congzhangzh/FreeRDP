/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the server's clipboard on Windows, fetched when a program pastes it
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

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <winpr/wtypes.h>
#include <winpr/wlog.h>

/** @brief owns the Windows clipboard for what was copied on the server
 *
 * SDL reads all data of an offer at once, on the thread of the session's window: a large picture
 * over a slow link stopped the window. Here a thread with a hidden window of its own owns the
 * clipboard. It offers a picture without its data, and Windows asks it (WM_RENDERFORMAT) when a
 * program pastes: only that program waits. Text is asked for right after the copy, so it is still
 * there when the session has ended.
 */
class SdlWin32Clip
{
  public:
	enum class Kind
	{
		Text,   /* UTF-8 */
		Picture /* a BMP file */
	};
	enum class Fetched
	{
		Data,
		None, /* there is none */
		Later /* not yet, arrived() may follow */
	};
	enum class How
	{
		Here, /* only what has arrived */
		Ask,  /* asks the server, does not wait */
		Wait  /* asks the server and waits for it */
	};
	/** gets the data of the latest offer, called on the clipboard's thread only */
	using Fetch = std::function<Fetched(Kind kind, How how, std::vector<BYTE>& data)>;

	SdlWin32Clip(Fetch fetch, wLog* log);
	/** a waiting fetch must have been ended before */
	~SdlWin32Clip();

	SdlWin32Clip(const SdlWin32Clip&) = delete;
	SdlWin32Clip(SdlWin32Clip&&) = delete;
	SdlWin32Clip& operator=(const SdlWin32Clip&) = delete;
	SdlWin32Clip& operator=(SdlWin32Clip&&) = delete;

	/** the server's clipboard replaces what this computer's has; returns at once */
	[[nodiscard]] bool offer(bool text, bool picture);
	/** the answer nobody waited for is here, data or none; returns at once */
	void arrived(Kind kind);
	/** the clipboard holds, or is about to hold, the server's data: no copy made here */
	[[nodiscard]] bool owns() const;
	/** an offer waits for the clipboard, another program has it open */
	[[nodiscard]] bool pending() const;

	/** for CF_UNICODETEXT and CF_DIB, empty if the data is broken */
	[[nodiscard]] static std::vector<BYTE> toClipboard(Kind kind, const std::vector<BYTE>& data);

  private:
	struct Offer
	{
		bool text = false;
		bool picture = false;
	};
	struct State
	{
		bool offered = false;
		bool here = false;  /* Windows has the data */
		bool place = false; /* it arrived, Windows gets it next */
	};

	static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
	void run(HANDLE ready);
	void work();
	[[nodiscard]] bool show(const Offer& offer);
	[[nodiscard]] bool place();
	void askText();
	void noText();
	void render(UINT format);
	[[nodiscard]] State& state(Kind kind);
	[[nodiscard]] bool give(Kind kind, const std::vector<BYTE>& data);

	Fetch _fetch;
	wLog* _log;
	std::atomic<HWND> _hwnd = nullptr;
	std::atomic<bool> _pending = false; /* an offer is not on the clipboard yet */
	std::mutex _lock;
	std::optional<Offer> _next; /* guarded by _lock */

	/* the clipboard's thread only */
	State _text;
	State _picture;
	bool _emptying = false;

	std::thread _thread;
};
