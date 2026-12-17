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

#include <cstring>

#include "sdl_win32_clip.hpp"

/* Windows' clipboard history (Win+V) and its cloud copy may read each copy at once, pasted or not:
 * a picture would be fetched and hold up the next copy. The marks count for the whole clipboard,
 * so a copy with text in it goes without them. false: pictures get no marks. */
static constexpr bool MarkPictures = true;

static constexpr UINT WM_CLIP_WORK = WM_APP + 1;
static constexpr UINT WM_CLIP_ARRIVED = WM_APP + 2;
static constexpr UINT_PTR RetryTimer = 1;
/* another program has the clipboard open, one that pastes for as long as it waits for us */
static constexpr UINT RetryMs = 20;

static const wchar_t s_class[] = L"FreeRDPServerClipboard";

static std::vector<BYTE> textToClipboard(const std::vector<BYTE>& utf8)
{
	if (utf8.empty())
		return {};
	const auto src = reinterpret_cast<const char*>(utf8.data());
	const int size = static_cast<int>(utf8.size());
	const int count = MultiByteToWideChar(CP_UTF8, 0, src, size, nullptr, 0);
	if (count <= 0)
		return {};
	std::wstring wide(static_cast<size_t>(count), L'\0');
	if (MultiByteToWideChar(CP_UTF8, 0, src, size, wide.data(), count) != count)
		return {};

	std::wstring text;
	text.reserve(wide.size() + 1);
	for (size_t x = 0; (x < wide.size()) && (wide[x] != L'\0'); x++)
	{
		if ((wide[x] == L'\n') && ((x == 0) || (wide[x - 1] != L'\r')))
			text.push_back(L'\r');
		text.push_back(wide[x]);
	}
	const auto bytes = reinterpret_cast<const BYTE*>(text.c_str());
	return { bytes, bytes + (text.size() + 1) * sizeof(wchar_t) };
}

/* A BMP file without its file header is a CF_DIB, if the pixels follow the header and its colours.
 * The longer headers (V4, V5) become the plain one: that is what CF_DIB promises. */
static std::vector<BYTE> pictureToClipboard(const std::vector<BYTE>& bmp)
{
	BITMAPFILEHEADER file = {};
	BITMAPINFOHEADER info = {};
	if (bmp.size() < sizeof(file) + sizeof(info))
		return {};
	memcpy(&file, bmp.data(), sizeof(file));
	memcpy(&info, bmp.data() + sizeof(file), sizeof(info));
	if ((file.bfType != 0x4d42) || (info.biSize < sizeof(info)) ||
	    (info.biSize > bmp.size() - sizeof(file)))
		return {};

	size_t colours = 0;
	if (info.biBitCount <= 8)
	{
		if (info.biClrUsed > 256)
			return {};
		colours = sizeof(RGBQUAD) * (info.biClrUsed ? info.biClrUsed : (1ull << info.biBitCount));
	}
	const bool plain = (info.biSize == sizeof(info));
	const size_t masks = (info.biCompression == BI_BITFIELDS) ? 3 * sizeof(DWORD) : 0;
	/* the plain header's masks follow it, in the longer ones they are the next fields */
	const size_t maskOffset = sizeof(file) + sizeof(info);
	const size_t colourOffset = sizeof(file) + info.biSize + (plain ? masks : 0);
	if ((maskOffset + masks > bmp.size()) || (colourOffset + colours > bmp.size()) ||
	    (file.bfOffBits < colourOffset + colours) || (file.bfOffBits >= bmp.size()))
		return {};

	info.biSize = sizeof(info);
	std::vector<BYTE> dib;
	dib.reserve(sizeof(info) + masks + colours + bmp.size() - file.bfOffBits);
	const auto head = reinterpret_cast<const BYTE*>(&info);
	const auto at = [&bmp](size_t offset)
	{ return bmp.begin() + static_cast<std::vector<BYTE>::difference_type>(offset); };
	dib.insert(dib.end(), head, head + sizeof(info));
	dib.insert(dib.end(), at(maskOffset), at(maskOffset + masks));
	dib.insert(dib.end(), at(colourOffset), at(colourOffset + colours));
	dib.insert(dib.end(), at(file.bfOffBits), bmp.end());
	return dib;
}

std::vector<BYTE> SdlWin32Clip::toClipboard(Kind kind, const std::vector<BYTE>& data)
{
	return (kind == Kind::Text) ? textToClipboard(data) : pictureToClipboard(data);
}

/* the clipboard is open */
[[nodiscard]] static bool setData(UINT format, const void* data, size_t size)
{
	HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
	if (!mem)
		return false;
	void* dst = GlobalLock(mem);
	if (dst)
	{
		memcpy(dst, data, size);
		GlobalUnlock(mem);
		if (SetClipboardData(format, mem))
			return true; /* Windows' now */
	}
	GlobalFree(mem);
	return false;
}

static void setMark(const wchar_t* name)
{
	const DWORD no = 0;
	const UINT format = RegisterClipboardFormatW(name);
	if (format != 0)
		(void)setData(format, &no, sizeof(no));
}

SdlWin32Clip::SdlWin32Clip(Fetch fetch, wLog* log) : _fetch(std::move(fetch)), _log(log)
{
	HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!ready)
		return;
	_thread = std::thread([this, ready] { run(ready); });
	(void)WaitForSingleObject(ready, INFINITE);
	(void)CloseHandle(ready);
	if (!_hwnd)
		WLog_Print(_log, WLOG_ERROR, "no window for the server's clipboard");
}

SdlWin32Clip::~SdlWin32Clip()
{
	HWND hwnd = _hwnd;
	if (hwnd)
		(void)PostMessageW(hwnd, WM_CLOSE, 0, 0);
	if (_thread.joinable())
		_thread.join();
}

bool SdlWin32Clip::offer(bool text, bool picture)
{
	HWND hwnd = _hwnd;
	if (!hwnd)
		return false;
	{
		std::scoped_lock lock(_lock);
		_next = Offer{ text, picture };
		_pending = true;
	}
	return PostMessageW(hwnd, WM_CLIP_WORK, 0, 0) != 0;
}

void SdlWin32Clip::arrived(Kind kind)
{
	HWND hwnd = _hwnd;
	if (hwnd)
		(void)PostMessageW(hwnd, WM_CLIP_ARRIVED, static_cast<WPARAM>(kind), 0);
}

bool SdlWin32Clip::owns() const
{
	HWND hwnd = _hwnd;
	return _pending || (hwnd && (GetClipboardOwner() == hwnd));
}

bool SdlWin32Clip::pending() const
{
	return _pending;
}

SdlWin32Clip::State& SdlWin32Clip::state(Kind kind)
{
	return (kind == Kind::Text) ? _text : _picture;
}

void SdlWin32Clip::run(HANDLE ready)
{
	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = windowProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = s_class;
	(void)RegisterClassExW(&wc); /* fails the second time, the class is there */

	/* never shown; not a message-only window, which SDL found to get no WM_RENDERFORMAT */
	HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, s_class, L"", WS_POPUP, 0, 0,
	                            0, 0, nullptr, nullptr, wc.hInstance, this);
	_hwnd = hwnd;
	(void)SetEvent(ready);
	if (!hwnd)
		return;

	MSG msg = {};
	while (GetMessageW(&msg, nullptr, 0, 0) > 0)
		(void)DispatchMessageW(&msg);
}

LRESULT CALLBACK SdlWin32Clip::windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (msg == WM_NCCREATE)
	{
		const auto create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		(void)SetWindowLongPtrW(hwnd, GWLP_USERDATA,
		                        reinterpret_cast<LONG_PTR>(create->lpCreateParams));
	}
	auto self = reinterpret_cast<SdlWin32Clip*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (!self)
		return DefWindowProcW(hwnd, msg, wParam, lParam);

	switch (msg)
	{
		case WM_CLIP_WORK:
		case WM_TIMER:
			self->work();
			return 0;
		case WM_CLIP_ARRIVED:
			self->state(static_cast<Kind>(wParam)).place = true;
			self->work();
			return 0;
		case WM_RENDERFORMAT:
			self->render(static_cast<UINT>(wParam));
			return 0;
		case WM_RENDERALLFORMATS:
			/* the session ends, and never waits for the server: what nobody pasted is gone */
			return 0;
		case WM_DESTROYCLIPBOARD:
			/* a copy made here is the newer one: what still arrives is dropped */
			if (!self->_emptying)
				self->_text = self->_picture = {};
			return 0;
		case WM_CLOSE:
			self->_hwnd = nullptr;
			(void)DestroyWindow(hwnd);
			return 0;
		case WM_DESTROY:
			PostQuitMessage(0);
			return 0;
		default:
			return DefWindowProcW(hwnd, msg, wParam, lParam);
	}
}

/* All that needs the clipboard open. Never waits for it: the program that has it open may be
 * waiting for this thread's render(). */
void SdlWin32Clip::work()
{
	if (!_pending && !_text.place && !_picture.place)
	{
		(void)KillTimer(_hwnd, RetryTimer);
		return;
	}
	if (!OpenClipboard(_hwnd))
	{
		(void)SetTimer(_hwnd, RetryTimer, RetryMs, nullptr);
		return;
	}
	(void)KillTimer(_hwnd, RetryTimer);

	std::optional<Offer> next;
	{
		std::scoped_lock lock(_lock);
		next.swap(_next);
	}
	const bool ok = next ? show(*next) : place();
	if (!ok)
		WLog_Print(_log, WLOG_WARN, "cannot set the clipboard [%lu]", GetLastError());
	(void)CloseClipboard();
	{
		std::scoped_lock lock(_lock);
		_pending = _next.has_value();
	}
	if (next && _text.offered)
		askText();
}

/* the clipboard is open */
bool SdlWin32Clip::show(const Offer& offer)
{
	_text = _picture = {};
	_emptying = true;
	const bool empty = EmptyClipboard();
	_emptying = false;
	if (!empty)
		return false;

	/* NULL: Windows asks with WM_RENDERFORMAT when a program wants it */
	if (offer.text)
		(void)SetClipboardData(CF_UNICODETEXT, nullptr);
	if (offer.picture)
		(void)SetClipboardData(CF_DIB, nullptr);
	if (MarkPictures && offer.picture && !offer.text)
	{
		setMark(L"CanIncludeInClipboardHistory");
		setMark(L"CanUploadToCloudClipboard");
	}
	_text.offered = offer.text;
	_picture.offered = offer.picture;
	return true;
}

/* the clipboard is open */
bool SdlWin32Clip::place()
{
	bool rc = true;
	for (const auto kind : { Kind::Text, Kind::Picture })
	{
		auto& item = state(kind);
		const bool wanted = item.place && item.offered && !item.here;
		item.place = false;
		if (!wanted || (GetClipboardOwner() != _hwnd))
			continue;
		std::vector<BYTE> data;
		if (_fetch(kind, How::Here, data) == Fetched::Data)
			rc = give(kind, data) && rc;
		else if (kind == Kind::Text)
			noText();
	}
	return rc;
}

/* the clipboard is open */
bool SdlWin32Clip::give(Kind kind, const std::vector<BYTE>& data)
{
	const auto converted = toClipboard(kind, data);
	if (converted.empty())
		return false;
	if (!setData((kind == Kind::Text) ? CF_UNICODETEXT : CF_DIB, converted.data(),
	             converted.size()))
		return false;
	state(kind).here = true;
	return true;
}

void SdlWin32Clip::askText()
{
	std::vector<BYTE> data;
	switch (_fetch(Kind::Text, How::Ask, data))
	{
		case Fetched::Data:
			arrived(Kind::Text);
			break;
		case Fetched::None:
			noText();
			break;
		case Fetched::Later:
			break;
	}
}

/* announced, but there is none, e.g. copied files: no program shall offer to paste it */
void SdlWin32Clip::noText()
{
	{
		std::scoped_lock lock(_lock);
		if (_next)
			return;
		_next = Offer{ false, _picture.offered };
		_pending = true;
	}
	(void)PostMessageW(_hwnd, WM_CLIP_WORK, 0, 0);
}

/* a program pastes, it has the clipboard open and waits */
void SdlWin32Clip::render(UINT format)
{
	if ((format != CF_UNICODETEXT) && (format != CF_DIB))
		return;
	const auto kind = (format == CF_UNICODETEXT) ? Kind::Text : Kind::Picture;
	if (!state(kind).offered)
		return;
	std::vector<BYTE> data;
	if (_fetch(kind, How::Wait, data) != Fetched::Data)
		return;
	if (!give(kind, data))
		WLog_Print(_log, WLOG_WARN, "cannot give the clipboard's data [%lu]", GetLastError());
}
