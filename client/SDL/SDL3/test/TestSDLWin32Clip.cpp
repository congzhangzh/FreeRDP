/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: test of the server's clipboard on Windows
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

/* Without arguments: the test. It replaces what the clipboard holds.
 *
 * TestSDLWin32Clip watch picture|both [seconds, 20]
 *   offers as the client does after a copy on the server, pastes nothing, and prints which program
 *   asked for what, and when. Shows if Windows or a clipboard manager reads every copy. */

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../sdl_win32_clip.hpp"

using Kind = SdlWin32Clip::Kind;
using How = SdlWin32Clip::How;
using Fetched = SdlWin32Clip::Fetched;
using Bytes = std::vector<BYTE>;

#define CHECK(x)                                                                        \
	do                                                                                  \
	{                                                                                   \
		if (!(x))                                                                       \
		{                                                                               \
			(void)fprintf(stderr, "line %d: %s [%lu]\n", __LINE__, #x, GetLastError()); \
			return 1;                                                                   \
		}                                                                               \
	} while (0)

static Bytes bytes(const char* text)
{
	return { text, text + strlen(text) };
}

/* 2 x 2 pixels, 24 bit; the size of the pixels may be left 0 */
static Bytes picture(BYTE colour, DWORD headerSize = sizeof(BITMAPINFOHEADER))
{
	BITMAPFILEHEADER file = {};
	BITMAPINFOHEADER info = {};
	Bytes rc(sizeof(file) + headerSize + 16, colour);
	file.bfType = 0x4d42;
	file.bfSize = static_cast<DWORD>(rc.size());
	file.bfOffBits = sizeof(file) + headerSize;
	info.biSize = headerSize;
	info.biWidth = 2;
	info.biHeight = 2;
	info.biPlanes = 1;
	info.biBitCount = 24;
	memcpy(rc.data(), &file, sizeof(file));
	memcpy(rc.data() + sizeof(file), &info, sizeof(info));
	return rc;
}

/* the server: answers when the test says so */
class Server
{
  public:
	Fetched fetch(Kind kind, How how, Bytes& data)
	{
		std::unique_lock lock(_lock);
		auto& item = (kind == Kind::Text) ? _text : _picture;
		if (how != How::Here)
			item.asked++;
		if (how == How::Wait)
		{
			_waiting++;
			_cond.wait_for(lock, std::chrono::milliseconds(WaitMs),
			               [&] { return item.here || _ended; });
			_waiting--;
		}
		if (_ended)
			return Fetched::None;
		if (!item.here)
			return (how == How::Here) ? Fetched::None : Fetched::Later;
		data = item.data;
		return item.none ? Fetched::None : Fetched::Data;
	}
	void set(Kind kind, const Bytes& data, bool none = false)
	{
		std::scoped_lock lock(_lock);
		auto& item = (kind == Kind::Text) ? _text : _picture;
		item.data = data;
		item.none = none;
		item.here = true;
		_cond.notify_all();
	}
	/* a new copy on the server: ends a wait, forgets the old one */
	void copied()
	{
		std::scoped_lock lock(_lock);
		_text = _picture = {};
	}
	void end()
	{
		std::scoped_lock lock(_lock);
		_ended = true;
		_cond.notify_all();
	}
	int asked(Kind kind)
	{
		std::scoped_lock lock(_lock);
		return (kind == Kind::Text) ? _text.asked : _picture.asked;
	}
	int waiting()
	{
		std::scoped_lock lock(_lock);
		return _waiting;
	}

	static constexpr int WaitMs = 700;

  private:
	struct Item
	{
		Bytes data;
		bool here = false;
		bool none = false;
		int asked = 0;
	};
	std::mutex _lock;
	std::condition_variable _cond;
	Item _text;
	Item _picture;
	int _waiting = 0;
	bool _ended = false;
};

template <typename Check> static bool until(Check check, DWORD ms = 5000)
{
	const ULONGLONG end = GetTickCount64() + ms;
	while (!check())
	{
		if (GetTickCount64() > end)
			return false;
		Sleep(5);
	}
	return true;
}

static bool openClipboard()
{
	return until([] { return OpenClipboard(nullptr) != 0; });
}

/* another program's paste: asks the clipboard, empty if it gives nothing */
static Bytes paste(UINT format, ULONGLONG* took = nullptr)
{
	Bytes rc;
	if (!openClipboard())
		return rc;
	const ULONGLONG start = GetTickCount64();
	HANDLE mem = GetClipboardData(format);
	if (took)
		*took = GetTickCount64() - start;
	if (mem)
	{
		const auto data = static_cast<const BYTE*>(GlobalLock(mem));
		if (data)
			rc.assign(data, data + GlobalSize(mem));
		(void)GlobalUnlock(mem);
	}
	(void)CloseClipboard();
	return rc;
}

static bool pastesText(const wchar_t* text)
{
	const auto data = paste(CF_UNICODETEXT);
	const size_t size = (wcslen(text) + 1) * sizeof(wchar_t);
	return (data.size() >= size) && (memcmp(data.data(), text, size) == 0);
}

static bool pastesPicture(BYTE colour)
{
	const auto data = paste(CF_DIB);
	return (data.size() >= sizeof(BITMAPINFOHEADER) + 16) &&
	       (data[sizeof(BITMAPINFOHEADER)] == colour);
}

static bool hasFormat(UINT format)
{
	return IsClipboardFormatAvailable(format) != 0;
}

/* a copy made on this computer, by another window */
static bool copyHere(const wchar_t* text)
{
	HWND hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, nullptr,
	                            nullptr);
	if (!hwnd || !until([hwnd] { return OpenClipboard(hwnd) != 0; }))
		return false;
	bool rc = EmptyClipboard() != 0;
	const size_t size = (wcslen(text) + 1) * sizeof(wchar_t);
	HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
	if (mem)
	{
		memcpy(GlobalLock(mem), text, size);
		(void)GlobalUnlock(mem);
	}
	rc = rc && mem && SetClipboardData(CF_UNICODETEXT, mem);
	(void)CloseClipboard();
	/* this thread handles no messages: no window of its may stay the owner */
	return DestroyWindow(hwnd) && rc;
}

static int testConvert()
{
	const auto text = SdlWin32Clip::toClipboard(Kind::Text, bytes("a\nb\r\n\xc3\xa9"));
	const wchar_t want[] = L"a\r\nb\r\n\u00e9";
	CHECK((text.size() == sizeof(want)) && (memcmp(text.data(), want, sizeof(want)) == 0));
	CHECK(SdlWin32Clip::toClipboard(Kind::Text, {}).empty());

	const auto plain = SdlWin32Clip::toClipboard(Kind::Picture, picture(7));
	CHECK(plain.size() == sizeof(BITMAPINFOHEADER) + 16);
	CHECK(SdlWin32Clip::toClipboard(Kind::Picture, picture(7, sizeof(BITMAPV5HEADER))) == plain);

	auto broken = picture(7);
	broken.resize(40);
	CHECK(SdlWin32Clip::toClipboard(Kind::Picture, broken).empty());
	broken = picture(7);
	broken[10] = 0xff; /* bfOffBits */
	CHECK(SdlWin32Clip::toClipboard(Kind::Picture, broken).empty());
	broken = picture(7);
	broken[14] = 0xff; /* biSize */
	CHECK(SdlWin32Clip::toClipboard(Kind::Picture, broken).empty());
	return 0;
}

static int testClipboard(wLog* log)
{
	Server server;
	ULONGLONG took = 0;
	{
		SdlWin32Clip clip([&server](Kind kind, How how, Bytes& data)
		                  { return server.fetch(kind, how, data); }, log);
		const auto shown = [&clip] { return clip.owns() && !clip.pending(); };

		/* a picture: asked for at a paste, not before; ours from the offer on */
		CHECK(copyHere(L"here"));
		CHECK(!clip.owns());
		CHECK(clip.offer(false, true));
		CHECK(clip.owns());
		CHECK(until(shown));
		CHECK(hasFormat(CF_DIB) && !hasFormat(CF_UNICODETEXT));
		CHECK(hasFormat(RegisterClipboardFormatW(L"CanIncludeInClipboardHistory")));
		Sleep(200);
		CHECK(server.asked(Kind::Picture) == 0);
		server.set(Kind::Picture, picture(1));
		CHECK(pastesPicture(1));
		CHECK(pastesPicture(1));
		CHECK(server.asked(Kind::Picture) == 1);
		CHECK(clip.owns());

		/* text: asked for at once, placed when it comes, no marks; the line ends are Windows' */
		server.copied();
		CHECK(clip.offer(true, true));
		CHECK(until([&] { return server.asked(Kind::Text) == 1; }));
		CHECK(!hasFormat(RegisterClipboardFormatW(L"CanIncludeInClipboardHistory")));
		server.set(Kind::Text, bytes("one\ntwo"));
		clip.arrived(Kind::Text);
		CHECK(pastesText(L"one\r\ntwo"));
		CHECK(server.asked(Kind::Picture) == 0);

		/* announced, but there is none: it goes from the list, the picture stays */
		server.copied();
		CHECK(clip.offer(true, true));
		CHECK(until([&] { return server.asked(Kind::Text) == 1; }));
		server.set(Kind::Text, {}, true);
		clip.arrived(Kind::Text);
		CHECK(until([] { return !hasFormat(CF_UNICODETEXT); }));
		CHECK(until(shown) && hasFormat(CF_DIB));

		/* too late for the first paste, there for the next; still not a copy made here */
		server.copied();
		CHECK(clip.offer(false, true));
		CHECK(until(shown));
		CHECK(paste(CF_DIB, &took).empty());
		CHECK((took >= Server::WaitMs - 50) && (took < Server::WaitMs + 1000));
		server.set(Kind::Picture, picture(2));
		const DWORD sequence = GetClipboardSequenceNumber();
		clip.arrived(Kind::Picture);
		CHECK(until([&] { return GetClipboardSequenceNumber() != sequence; }));
		CHECK(clip.owns());
		CHECK(pastesPicture(2));
		CHECK(server.asked(Kind::Picture) == 1);

		/* a new copy on the server while a program waits: the clipboard is open all that time */
		server.copied();
		CHECK(clip.offer(false, true));
		CHECK(until(shown));
		Bytes pasted(1);
		std::thread paster([&pasted] { pasted = paste(CF_DIB); });
		const bool waits = until([&] { return server.waiting() == 1; });
		const bool second = clip.offer(true, false);
		const bool ours = clip.owns();
		paster.join();
		CHECK(waits && second && ours && pasted.empty());
		CHECK(until(shown));
		CHECK(hasFormat(CF_UNICODETEXT) && !hasFormat(CF_DIB));

		/* the same with a program that just keeps it open */
		CHECK(openClipboard());
		CHECK(clip.offer(false, true));
		Sleep(100);
		CHECK(clip.pending() && clip.owns());
		(void)CloseClipboard();
		CHECK(until(shown));
		CHECK(hasFormat(CF_DIB));

		/* a copy made here is newer: what still comes is dropped */
		CHECK(paste(CF_DIB).empty());
		CHECK(copyHere(L"mine"));
		CHECK(!clip.owns());
		server.set(Kind::Picture, picture(3));
		clip.arrived(Kind::Picture);
		Sleep(100);
		CHECK(!clip.owns() && !hasFormat(CF_DIB) && pastesText(L"mine"));

		/* the end of the session: a waiting paste ends, the rest never waits */
		server.copied();
		CHECK(clip.offer(false, true));
		CHECK(until(shown));
		std::thread last([&pasted] { pasted = paste(CF_DIB); });
		const bool waiting = until([&] { return server.waiting() == 1; });
		took = GetTickCount64();
		server.end();
		last.join();
		CHECK(waiting && pasted.empty());
	}
	CHECK(GetTickCount64() - took < 300);
	CHECK(paste(CF_DIB, &took).empty() && (took < 100));

	/* pasted once: it stays after the session; an unpasted one is gone without a question */
	for (const bool once : { true, false })
	{
		Server other;
		other.set(Kind::Picture, picture(4));
		{
			SdlWin32Clip clip([&other](Kind kind, How how, Bytes& data)
			                  { return other.fetch(kind, how, data); }, log);
			CHECK(clip.offer(false, true));
			CHECK(until([&] { return clip.owns() && !clip.pending(); }));
			if (once)
				CHECK(pastesPicture(4));
			CHECK(other.asked(Kind::Picture) == (once ? 1 : 0));
		}
		CHECK(other.asked(Kind::Picture) == (once ? 1 : 0));
		CHECK(pastesPicture(4) == once);
	}
	return 0;
}

static std::string openedBy()
{
	DWORD pid = 0;
	char name[MAX_PATH] = {};
	DWORD size = sizeof(name);
	HWND hwnd = GetOpenClipboardWindow();
	if (!hwnd)
		return "a program without a window";
	(void)GetWindowThreadProcessId(hwnd, &pid);
	HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (process)
	{
		if (!QueryFullProcessImageNameA(process, 0, name, &size))
			name[0] = '\0';
		(void)CloseHandle(process);
	}
	const char* file = strrchr(name, '\\');
	return std::string(file ? file + 1 : "?") + " (" + std::to_string(pid) + ")";
}

static int watch(wLog* log, bool text, DWORD seconds)
{
	const ULONGLONG start = GetTickCount64();
	std::atomic<int> asked = 0;
	const auto fetch = [&](Kind kind, How how, Bytes& data)
	{
		if (how == How::Wait)
		{
			asked++;
			(void)printf("%6llu ms: %s asks for the %s\n", GetTickCount64() - start,
			             openedBy().c_str(), (kind == Kind::Text) ? "text" : "picture");
			(void)fflush(stdout);
		}
		data = (kind == Kind::Text) ? bytes("FreeRDP clipboard test") : picture(128);
		return Fetched::Data;
	};
	SdlWin32Clip clip(fetch, log);
	CHECK(clip.offer(text, true));
	CHECK(until([&] { return clip.owns() && !clip.pending(); }));
	(void)printf("offered a picture%s; paste nothing for %lu s\n", text ? " and text" : "",
	             seconds);
	(void)fflush(stdout);
	Sleep(seconds * 1000);
	(void)printf("asked %d times\n", asked.load());
	return 0;
}

int main(int argc, char* argv[])
{
	wLog* log = WLog_Get("com.freerdp.client.sdl.cliprdr.test");
	if ((argc >= 3) && (strcmp(argv[1], "watch") == 0))
	{
		const unsigned long seconds = (argc >= 4) ? strtoul(argv[3], nullptr, 10) : 20;
		return watch(log, strcmp(argv[2], "both") == 0, std::min(seconds, 60ul));
	}
	const int rc = testConvert();
	return (rc != 0) ? rc : testClipboard(log);
}
