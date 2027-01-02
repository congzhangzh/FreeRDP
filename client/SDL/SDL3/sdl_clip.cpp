/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client clipboard helper
 *
 * Copyright 2024 Armin Novak <armin.novak@thincast.com>
 * Copyright 2024 Thincast Technologies GmbH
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

#include <memory>
#include <string>
#include <sstream>
#include <mutex>
#include <iterator>
#include <algorithm>
#include <utility>
#include <cstring>

#include <winpr/wlog.h>
#include <winpr/image.h>

#include <string_view>
#include "sdl_clip.hpp"
#if defined(WITH_SDL_CLIP_FILES)
#include "sdl_ios.hpp"
#endif
#include "sdl_context.hpp"
#include "sdl_events_of.hpp"
#include "sdl_freerdp.hpp"
#include "sdl_stall.hpp"

/* SDL reads our offer on its own thread, for each paste, and takes the data as the return value of
 * ClipDataCb(): X11, Wayland and macOS have no way to answer later. A picture can take minutes on a
 * slow link, so the session's event loop goes on inside of that wait. Windows has a thread of its
 * own for it (SdlWin32Clip). */
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(SDL_PLATFORM_IOS) && \
    !defined(SDL_PLATFORM_ANDROID)
#define SDL_CLIP_RUNS_LOOP
#endif

#if defined(__EMSCRIPTEN__)
#include <mutex>
class sdlClip;
/* The clipboard the page talks to. s_web_lock keeps uninit() from tearing it down while an
 * offer from the page is being sent. */
static std::mutex s_web_lock;
static sdlClip* s_web_clip = nullptr;
/* Does the server take files: 1 it said so, 0 it did not, -1 not known yet */
static std::atomic<int> s_web_server_files{ -1 };
#include <emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#include <winpr/string.h>
#include <pthread.h>
#endif

#define TAG CLIENT_TAG("sdl.cliprdr")

#define mime_text_plain "text/plain"
const char mime_text_utf8[] = "text/plain;charset=utf-8";

static const char* first_announcement[] = {
	"sdl-clipboard-monitor-ready-4b8c7d9b-6d5c-4dcc-add1-21573ca564b0"
};

[[nodiscard]] static const std::vector<const char*>& s_mime_text()
{
	static std::vector<const char*> values;
	if (values.empty())
	{
		values = std::vector<const char*>(
		    { mime_text_utf8, "UTF8_STRING", mime_text_plain, "TEXT", "STRING" });
	}
	return values;
}

static const char s_mime_jxl[] = "image/jxl";
static const char s_mime_avif[] = "image/avif";
static const char s_mime_png[] = "image/png";
static const char s_mime_webp[] = "image/webp";
static const char s_mime_jpg[] = "image/jpeg";

static const char s_mime_tiff[] = "image/tiff";
static const char s_mime_uri_list[] = "text/uri-list";
/* SDL reports the native pasteboard types on macOS, Finder files have no MIME type */
static const char s_type_file_url[] = "public.file-url";
static const char s_mime_html[] = "text/html";

#define BMP_MIME_LIST "image/bmp", "image/x-bmp", "image/x-MS-bmp", "image/x-win-bitmap"

[[nodiscard]] static const std::vector<const char*>& s_mime_bitmap()
{
	static std::vector<const char*> values;
	if (values.empty())
	{
		values = std::vector<const char*>({ BMP_MIME_LIST });
	}
	return values;
}

[[nodiscard]] static const std::vector<const char*>& s_mime_image()
{
	static std::vector<const char*> values;
	if (values.empty())
	{
		if (winpr_image_format_is_supported(WINPR_IMAGE_WEBP))
			values.push_back(s_mime_webp);

		if (winpr_image_format_is_supported(WINPR_IMAGE_PNG))
			values.push_back(s_mime_png);

		if (winpr_image_format_is_supported(WINPR_IMAGE_JPEG))
			values.push_back(s_mime_jpg);

		auto bmp = std::vector<const char*>({ BMP_MIME_LIST });
		values.insert(values.end(), bmp.begin(), bmp.end());
	}
	return values;
}

/* Local image types winpr can turn into a CF_DIB, in order of preference: BMP only needs its
 * file header stripped, the others need the matching winpr image support compiled in. */
[[nodiscard]] static const std::vector<const char*>& s_mime_dib_sources()
{
	static const std::vector<const char*> values = []()
	{
		std::vector<const char*> v({ BMP_MIME_LIST });
		if (winpr_image_format_is_supported(WINPR_IMAGE_PNG))
			v.push_back(s_mime_png);
		if (winpr_image_format_is_supported(WINPR_IMAGE_WEBP))
			v.push_back(s_mime_webp);
		if (winpr_image_format_is_supported(WINPR_IMAGE_JPEG))
			v.push_back(s_mime_jpg);
		return v;
	}();
	return values;
}

/* Local image types an "HTML Format" request may be answered from */
[[nodiscard]] static const std::vector<const char*>& s_mime_html_image_sources()
{
	static const std::vector<const char*> values({ s_mime_jpg, s_mime_png, s_mime_webp, s_mime_avif,
	                                               s_mime_jxl, s_mime_tiff, BMP_MIME_LIST });
	return values;
}

/* The mime types SDL has cached for the current clipboard owner. Unlike SDL_HasClipboardData
 * this does no clipboard I/O: on X11, SDL_HasClipboardData transfers the data, and calls our
 * own ClipDataCb when we are the owner. */
[[nodiscard]] static std::vector<std::string> localMimeTypes()
{
	std::vector<std::string> list;
	size_t count = 0;
	auto mimes = SDL_GetClipboardMimeTypes(&count);
	for (size_t x = 0; mimes && (x < count); x++)
	{
		if (mimes[x])
			list.emplace_back(mimes[x]);
	}
	SDL_free(static_cast<void*>(mimes));
	return list;
}

[[nodiscard]] static bool hasMime(const std::vector<std::string>& list, const char* mime)
{
	return std::find(list.begin(), list.end(), mime) != list.end();
}

[[nodiscard]] static const char* firstOffered(const std::vector<std::string>& offered,
                                              const std::vector<const char*>& candidates)
{
	for (const auto& m : candidates)
	{
		if (hasMime(offered, m))
			return m;
	}
	return nullptr;
}

/* WinPR synthesizes text with its terminating '\0' included in the size, as the RDP
 * wire formats require. Local applications expect the bare string, so cut it at the
 * first '\0' (as the X11 client does). */
[[nodiscard]] static uint32_t textLength(const void* data, uint32_t size)
{
	const auto end = memchr(data, '\0', size);
	if (!end)
		return size;
	return WINPR_ASSERTING_INT_CAST(uint32_t,
	                                static_cast<const char*>(end) - static_cast<const char*>(data));
}

static const char s_mime_gnome_copied_files[] = "x-special/gnome-copied-files";
static const char s_mime_mate_copied_files[] = "x-special/mate-copied-files";

static const char s_mime_freerdp_update[] = "x-special/freerdp-clipboard-update";

static const char* s_type_HtmlFormat = "HTML Format";
static const char* s_type_FileGroupDescriptorW = "FileGroupDescriptorW";

class ClipboardLockGuard
{
  public:
	explicit ClipboardLockGuard(wClipboard* clipboard) : _clipboard(clipboard)
	{
		ClipboardLock(_clipboard);
	}
	ClipboardLockGuard(const ClipboardLockGuard& other) = delete;
	ClipboardLockGuard(ClipboardLockGuard&& other) = delete;

	ClipboardLockGuard& operator=(const ClipboardLockGuard& rhs) = delete;
	ClipboardLockGuard& operator=(ClipboardLockGuard&& rhs) = delete;

	~ClipboardLockGuard()
	{
		ClipboardUnlock(_clipboard);
	}

  private:
	wClipboard* _clipboard;
};

static bool operator<(const CLIPRDR_FORMAT& lhs, const CLIPRDR_FORMAT& rhs)
{
	return (lhs.formatId < rhs.formatId);
}

static bool operator==(const CLIPRDR_FORMAT& lhs, const CLIPRDR_FORMAT& rhs)
{
	return (lhs.formatId == rhs.formatId);
}

#if defined(WITH_SDL_CLIP_FILES)
/* the request for the server's file list, see requestFileList() */
static const char s_mime_file_list[] = "x-freerdp-file-list";
static sdlClip* s_files_clip = nullptr; /* main thread */
#endif

sdlClip::sdlClip(SdlContext* sdl)
    : _sdl(sdl), _file(cliprdr_file_context_new(this)), _log(WLog_Get(TAG)),
      _system(ClipboardCreate()), _event(CreateEventA(nullptr, TRUE, FALSE, nullptr)),
      _uuid(sdl::utils::generate_uuid_v4())
{
	WINPR_ASSERT(sdl);

	std::stringstream ss;
	ss << s_mime_freerdp_update << "-" << _uuid;
	_mime_uuid = ss.str();

	std::ignore = cliprdr_file_context_set_locally_available(_file, TRUE);
#if defined(_WIN32)
	_win32 = std::make_unique<SdlWin32Clip>(
	    [this](SdlWin32Clip::Kind kind, SdlWin32Clip::How how, std::vector<BYTE>& data)
	    {
		    const bool text = (kind == SdlWin32Clip::Kind::Text);
		    const auto mode = (how == SdlWin32Clip::How::Here)  ? How::Here
		                      : (how == SdlWin32Clip::How::Ask) ? How::Ask
		                                                        : How::Wait;
		    std::shared_ptr<void> ptr;
		    size_t size = 0;
		    switch (fetch(text ? mime_text_utf8 : "image/bmp", mode, ptr, size))
		    {
			    case Fetched::Data:
			    {
				    if (size == 0)
					    return SdlWin32Clip::Fetched::None;
				    const auto bytes = static_cast<const BYTE*>(ptr.get());
				    data.assign(bytes, bytes + size);
				    return SdlWin32Clip::Fetched::Data;
			    }
			    case Fetched::Later:
				    return SdlWin32Clip::Fetched::Later;
			    default:
				    return SdlWin32Clip::Fetched::None;
		    }
	    },
	    _log);
#endif
#if defined(WITH_SDL_CLIP_FILES)
	_save_cancel = CreateEventA(nullptr, TRUE, FALSE, nullptr);
	cliprdr_file_context_set_upload_callback(
	    _file,
	    [](void* userdata, UINT32 index, UINT64 offset, UINT32 size) -> BOOL
	    {
		    return static_cast<sdlClip*>(userdata)->_copies.asked(index, offset, size,
		                                                          SDL_GetTicks());
	    },
	    this);
	s_files_clip = this;
	sdl::ios::filesSession(true);
#endif
#if defined(SDL_PLATFORM_IOS)
	sdl::ios::watchClipboard();
#endif
}

sdlClip::~sdlClip()
{
	{
		std::scoped_lock lock(_lock);
		_closing = true;
		endWaiting();
	}
#if defined(_WIN32)
	_win32.reset();
#endif
#if defined(WITH_SDL_CLIP_FILES)
	if (s_files_clip == this)
		s_files_clip = nullptr;
	std::ignore = SetEvent(_save_cancel);
	if (_save.joinable())
		_save.join();
	std::ignore = CloseHandle(_save_cancel);
	sdl::ios::filesLost(_copies.lastWord(sdl::shell::langOf(sdl::ios::language()), SDL_GetTicks()));
	/* another session may have the button by now */
	if (!s_files_clip)
		sdl::ios::filesSession(false);
#endif
#if defined(__EMSCRIPTEN__)
	{
		std::scoped_lock web(s_web_lock);
		if (s_web_clip == this)
		{
			s_web_clip = nullptr;
			s_web_server_files = -1;
		}
	}
#endif
	cliprdr_file_context_free(_file);
	ClipboardDestroy(_system);
	std::ignore = CloseHandle(_event);
}

bool sdlClip::init(CliprdrClientContext* clip)
{
	WINPR_ASSERT(clip);
	ClipboardLockGuard systemlock(_system);
	std::scoped_lock lock(_lock);
	_ctx = clip;
	clip->custom = this;
	_ctx->MonitorReady = sdlClip::MonitorReady;
	_ctx->ServerCapabilities = sdlClip::ReceiveServerCapabilities;
	_ctx->ServerFormatList = sdlClip::ReceiveServerFormatList;
	_ctx->ServerFormatListResponse = sdlClip::ReceiveFormatListResponse;
	_ctx->ServerFormatDataRequest = sdlClip::ReceiveFormatDataRequest;
	_ctx->ServerFormatDataResponse = sdlClip::ReceiveFormatDataResponse;
#if defined(__EMSCRIPTEN__)
	{
		std::scoped_lock web(s_web_lock);
		s_web_clip = this;
		s_web_server_files = -1;
	}
#endif

	if (!cliprdr_file_context_init(_file, _ctx))
		return false;
#if defined(__EMSCRIPTEN__)
	/* no local paths and no FUSE: the page reads and saves the files */
	_ctx->ServerFileContentsRequest = sdlClip::webReceiveFileRequest;
	_ctx->ServerFileContentsResponse = sdlClip::webReceiveFileResponse;
#endif
	return true;
}

bool sdlClip::uninit(CliprdrClientContext* clip)
{
	WINPR_ASSERT(clip);
#if defined(__EMSCRIPTEN__)
	{
		std::scoped_lock web(s_web_lock);
		if (s_web_clip == this)
		{
			s_web_clip = nullptr;
			s_web_server_files = -1;
		}
	}
#endif
	ClipboardLockGuard systemlock(_system);
	std::scoped_lock lock(_lock);
	/* The object outlives the channel: after a reconnect or redirect the new channel must see
	 * its Monitor Ready before we announce the local clipboard ([MS-RDPECLIP] 1.3.2.1). */
	_sync = false;
	if (!cliprdr_file_context_uninit(_file, _ctx))
		return false;
#if defined(WITH_SDL_CLIP_FILES)
	_local_files.clear();
	_copies.connectionLost(SDL_GetTicks());
#endif
	_ctx = nullptr;
	clip->custom = nullptr;
	_server_requests.clear();
	/* their answers will not come on the next connection */
	_request_queue.clear();
	endWaiting();
	return true;
}

bool sdlClip::contains(const char** mime_types, Sint32 count)
{
	for (Sint32 x = 0; x < count; x++)
	{
		const auto mime = mime_types[x];
		if (mime && (strcmp(_mime_uuid.c_str(), mime) == 0))
			return true;
	}
	return false;
}

bool sdlClip::ownsClipboard() const
{
#if defined(_WIN32)
	/* SDL knows nothing of it, for SDL it looks like a copy made by another program */
	return _win32->owns();
#else
	return hasMime(localTypes(), _mime_uuid.c_str());
#endif
}

std::vector<std::string> sdlClip::localTypes() const
{
#if defined(SDL_PLATFORM_IOS)
	/* SDL knows only what it put there itself, and keeps it after another app's copy */
	if (!_phone.ours(sdl::ios::clipboardChange()))
	{
		if (!sdl::ios::clipboardHasText())
			return {};
		return { mime_text_utf8 };
	}
#endif
	return localMimeTypes();
}

bool sdlClip::handleEvent(const SDL_ClipboardEvent& ev)
{
	std::unique_ptr<char*, decltype(&SDL_free)> current(nullptr, SDL_free);
	const char** mime_types = ev.mime_types;
	size_t nformats = WINPR_ASSERTING_INT_CAST(size_t, ev.num_mime_types);
	bool connected = false;
	{
		std::scoped_lock lock(_lock);
		connected = (_ctx != nullptr);
	}
	if (connected && _ctx && _sync && ev.owner && (ev.num_mime_types == 1))
	{
		if (strcmp(first_announcement[0], ev.mime_types[0]) == 0)
		{
			current.reset(SDL_GetClipboardMimeTypes(&nformats));
			mime_types = const_cast<const char**>(current.get());
			if (!mime_types)
				nformats = 0;
		}
	}
	else if (!connected || !_ctx || !_sync || ev.owner)
	{
		_last_timestamp = ev.timestamp;

		/* The channel thread replaces _current_mimetypes on every server format list, so take
		 * them under the lock instead of trusting pointers carried in the event. */
		std::vector<std::string> mimes;
		{
			ClipboardLockGuard systemlock(_system);
			std::scoped_lock lock(_lock);
			mimes.swap(_current_mimetypes);
			if (!mimes.empty())
				_cache_data.clear();
		}
		if (mimes.empty())
			return true;

#if defined(_WIN32)
		/* SDL would read all of it now, on this thread: its window stood still for a picture.
		 * As with SDL, text and a picture are all that other programs get. */
		if (!_win32->offer(std::any_of(mimes.begin(), mimes.end(), mime_is_text),
		                   std::any_of(mimes.begin(), mimes.end(), mime_is_bmp)))
			WLog_Print(_log, WLOG_WARN, "cannot offer the server's clipboard here");
		return true;
#else
		std::vector<const char*> cmimes;
		cmimes.reserve(mimes.size());
		for (const auto& m : mimes)
			cmimes.push_back(m.c_str());

		/* Server files need native clipboard items on some platforms (macOS), which only the
		 * file context can offer. It requests the data with ClipDataCb like SDL does. */
		if (cliprdr_file_context_set_local_clipboard_data(_file, sdlClip::ClipDataCb, this,
		                                                  cmimes.data(), cmimes.size()))
			return true;

		/* SDL copies the mime type strings */
		const bool set = SDL_SetClipboardData(sdlClip::ClipDataCb, sdlClip::ClipCleanCb, this,
		                                      cmimes.data(), cmimes.size());
#if defined(SDL_PLATFORM_IOS)
		_phone.setByUs(sdl::ios::clipboardChange());
#endif
#if defined(SDL_PLATFORM_MACOS)
		_offered = set ? sdl::mac::pasteboardChange() : -1;
#endif
#if defined(WITH_SDL_CLIP_FILES)
		/* after SDL, which may have read text with ClipDataCb() just now */
		requestFileList();
#endif
		/* Without this offer a paste here gets nothing, the session goes on. On Windows SDL reads
		 * a picture right away: one that came too late made this fail, and the client ended. */
		if (!set)
			WLog_Print(_log, WLOG_WARN, "cannot offer the server's clipboard here: %s",
			           SDL_GetError());
		return true;
#endif
	}

	if (ev.timestamp == _last_timestamp)
		return true;

#if defined(SDL_PLATFORM_IOS)
	/* SDL says that the clipboard changed, not to what */
	const auto phoneTypes = localTypes();
	std::vector<const char*> phoneMimes;
	phoneMimes.reserve(phoneTypes.size());
	for (const auto& m : phoneTypes)
		phoneMimes.push_back(m.c_str());
	mime_types = phoneMimes.data();
	nformats = phoneMimes.size();
	if (!_phone.tell(sdl::ios::clipboardChange(), nformats > 0, ev.owner))
		return true;
#endif

	if (contains(mime_types, WINPR_ASSERTING_INT_CAST(Sint32, nformats)))
		return true;

	/* SDL holds this session's server data right now, so this update was queued before our
	 * later SDL_SetClipboardData took effect: typically the selection a compositor re-sends on
	 * focus-in, racing a server format list. Announcing it would replace the fresh server
	 * clipboard with the stale local one (and the server would then ask us for data we no
	 * longer own). A genuine local change cancels our data before its update is queued. */
	if (ownsClipboard())
	{
		WLog_Print(_log, WLOG_DEBUG, "ignoring stale local clipboard update");
		return true;
	}

	{
		ClipboardLockGuard systemlock(_system);
		std::scoped_lock lock(_lock);
		clearServerFormats();
#if defined(WITH_SDL_CLIP_FILES)
		_local_files.clear();
		_copies.offerGone();
#endif
	}

	const std::string mime_html = s_mime_html;

	const std::vector<std::string> mime_bitmap = { BMP_MIME_LIST };
	const std::string mime_webp = s_mime_webp;
	const std::string mime_png = s_mime_png;
	const std::string mime_jpeg = s_mime_jpg;
	const std::string mime_tiff = s_mime_tiff;
	const std::vector<std::string> mime_images = { mime_webp, mime_png,    mime_jpeg,
		                                           mime_tiff, s_mime_avif, s_mime_jxl };

	std::vector<std::string> clientFormatNames;
	std::vector<CLIPRDR_FORMAT> clientFormats;

	const char** clipboard_mime_formats = mime_types;

	WLog_Print(_log, WLOG_TRACE, "SDL has %" PRIuz " formats", nformats);

	bool textPushed = false;
	bool imgPushed = false;
	bool filePushed = false;

	for (size_t i = 0; i < nformats; i++)
	{
		std::string local_mime = clipboard_mime_formats[i];
		WLog_Print(_log, WLOG_TRACE, " - %s", local_mime.c_str());

		if (std::find(s_mime_text().begin(), s_mime_text().end(), local_mime) !=
		    s_mime_text().end())
		{
			/* text formats */
			if (!textPushed)
			{
				clientFormats.push_back({ CF_TEXT, nullptr });
				clientFormats.push_back({ CF_OEMTEXT, nullptr });
				clientFormats.push_back({ CF_UNICODETEXT, nullptr });
				textPushed = true;
			}
		}
		else if (local_mime == mime_html)
			/* html */
			clientFormatNames.emplace_back(s_type_HtmlFormat);
		else if ((std::find(mime_bitmap.begin(), mime_bitmap.end(), local_mime) !=
		          mime_bitmap.end()) ||
		         (std::find(mime_images.begin(), mime_images.end(), local_mime) !=
		          mime_images.end()))
		{
			/* image formats */
			if (!imgPushed)
			{
				clientFormats.push_back({ CF_DIB, nullptr });
#if defined(WINPR_UTILS_IMAGE_DIBv5)
				clientFormats.push_back({ CF_DIBV5, nullptr });
#endif

				if (winpr_image_format_is_supported(WINPR_IMAGE_BITMAP))
				{
					for (auto& bmp : mime_bitmap)
						clientFormatNames.emplace_back(bmp);
				}

				if (winpr_image_format_is_supported(WINPR_IMAGE_JPEG))
					clientFormatNames.emplace_back(mime_jpeg);
				if (winpr_image_format_is_supported(WINPR_IMAGE_WEBP))
					clientFormatNames.emplace_back(mime_webp);
				if (winpr_image_format_is_supported(WINPR_IMAGE_PNG))
					clientFormatNames.emplace_back(mime_png);

				clientFormatNames.emplace_back(s_type_HtmlFormat);
				imgPushed = true;
			}
			clientFormatNames.emplace_back(local_mime);
		}
		else if (mime_is_file(local_mime) || (local_mime == s_type_file_url))
		{
			if (!filePushed)
			{
				clientFormatNames.emplace_back(s_type_FileGroupDescriptorW);
				filePushed = true;
			}
		}
	}

	std::sort(clientFormatNames.begin(), clientFormatNames.end());
	clientFormatNames.erase(std::unique(clientFormatNames.begin(), clientFormatNames.end()),
	                        clientFormatNames.end());

	for (auto& name : clientFormatNames)
	{
		clientFormats.push_back({ ClipboardRegisterFormat(_system, name.c_str()), name.data() });
	}

	std::sort(clientFormats.begin(), clientFormats.end(),
	          [](const auto& a, const auto& b) { return a < b; });
	auto u = std::unique(clientFormats.begin(), clientFormats.end());
	clientFormats.erase(u, clientFormats.end());

	const CLIPRDR_FORMAT_LIST formatList = {
		{ CB_FORMAT_LIST, 0, 0 },
		static_cast<UINT32>(clientFormats.size()),
		clientFormats.data(),
	};

	WLog_Print(_log, WLOG_TRACE,
	           "-------------- client format list [%" PRIu32 "] ------------------",
	           formatList.numFormats);
	for (UINT32 x = 0; x < formatList.numFormats; x++)
	{
		auto format = &formatList.formats[x];
		WLog_Print(_log, WLOG_TRACE, "client announces %" PRIu32 " [%s][%s]", format->formatId,
		           ClipboardGetFormatIdString(format->formatId), format->formatName);
	}

	/* The RDP thread may have closed the channel since the check above (see uninit) */
	ClipboardLockGuard systemlock(_system);
	std::scoped_lock lock(_lock);
	if (!_ctx || !_sync)
		return true;

	if (cliprdr_file_context_notify_new_client_format_list(_file) != CHANNEL_RC_OK)
		return false;

	WINPR_ASSERT(_ctx);
	WINPR_ASSERT(_ctx->ClientFormatList);
	return _ctx->ClientFormatList(_ctx, &formatList) == CHANNEL_RC_OK;
}

UINT sdlClip::MonitorReady(CliprdrClientContext* context, const CLIPRDR_MONITOR_READY* monitorReady)
{
#if defined(__EMSCRIPTEN__)
	/* capabilities come before this, if a server sends any */
	int unknown = -1;
	s_web_server_files.compare_exchange_strong(unknown, 0);
#endif
	WINPR_UNUSED(monitorReady);
	WINPR_ASSERT(context);
	WINPR_ASSERT(monitorReady);

	auto clipboard = static_cast<sdlClip*>(
	    cliprdr_file_context_get_context(static_cast<CliprdrFileContext*>(context->custom)));
	WINPR_ASSERT(clipboard);

	auto ret = clipboard->SendClientCapabilities();
	if (ret != CHANNEL_RC_OK)
		return ret;

	clipboard->_sync = true;
	SDL_Event ev = {};
	ev.clipboard.type = SDL_EVENT_CLIPBOARD_UPDATE;
	ev.clipboard.owner = true;
	ev.clipboard.timestamp = SDL_GetTicksNS();
	ev.clipboard.num_mime_types = ARRAYSIZE(first_announcement);
	ev.clipboard.mime_types = first_announcement;

	const sdl::events::Of of(clipboard->_sdl->session());
	if (!sdl::events::push(ev))
		return ERROR_INTERNAL_ERROR;

	return CHANNEL_RC_OK;
}

UINT sdlClip::SendClientCapabilities()
{
	CLIPRDR_GENERAL_CAPABILITY_SET generalCapabilitySet = {
		CB_CAPSTYPE_GENERAL, 12, CB_CAPS_VERSION_2,
		CB_USE_LONG_FORMAT_NAMES | cliprdr_file_context_current_flags(_file)
	};
	const CLIPRDR_CAPABILITIES capabilities = {
		{ CB_TYPE_NONE, 0, 0 }, 1, reinterpret_cast<CLIPRDR_CAPABILITY_SET*>(&generalCapabilitySet)
	};

	WINPR_ASSERT(_ctx);
	WINPR_ASSERT(_ctx->ClientCapabilities);
	return _ctx->ClientCapabilities(_ctx, &capabilities);
}

void sdlClip::clearServerFormats()
{
	{
		ClipboardLockGuard systemlock(_system);
		std::scoped_lock lock(_lock);
		_serverFormats.clear();
		_cache_data.clear();
		_request_queue.newOffer();
		endWaiting();
		/* The WinPR clipboard may still hold local data converted for an earlier server request.
		 * ClipDataCb() would hand that out instead of requesting the new server data. */
		ClipboardEmpty(_system);
	}
	cliprdr_file_context_clear(_file);
}

UINT sdlClip::SendFormatListResponse(BOOL status)
{
	const CLIPRDR_FORMAT_LIST_RESPONSE formatListResponse = {
		{ CB_FORMAT_LIST_RESPONSE, static_cast<UINT16>(status ? CB_RESPONSE_OK : CB_RESPONSE_FAIL),
		  0 }
	};
	WINPR_ASSERT(_ctx);
	WINPR_ASSERT(_ctx->ClientFormatListResponse);
	return _ctx->ClientFormatListResponse(_ctx, &formatListResponse);
}

UINT sdlClip::SendDataResponse(const BYTE* data, size_t size)
{
	CLIPRDR_FORMAT_DATA_RESPONSE response = {};

	if (size > UINT32_MAX)
		return ERROR_INVALID_PARAMETER;

	response.common.msgFlags = (data) ? CB_RESPONSE_OK : CB_RESPONSE_FAIL;
	response.common.dataLen = static_cast<UINT32>(size);
	response.requestedFormatData = data;

	WINPR_ASSERT(_ctx);
	WINPR_ASSERT(_ctx->ClientFormatDataResponse);
	return _ctx->ClientFormatDataResponse(_ctx, &response);
}

UINT sdlClip::SendDataRequest(uint32_t formatID, const std::string& mime,
                              ClipRequestQueue<ClipRequest>::Id* id)
{
	const CLIPRDR_FORMAT_DATA_REQUEST request = { { CB_TYPE_NONE, 0, 0 }, formatID };

	const auto sent = _request_queue.push({ formatID, mime });
	if (id)
		*id = sent;

	WINPR_ASSERT(_ctx);
	WINPR_ASSERT(_ctx->ClientFormatDataRequest);
	UINT ret = _ctx->ClientFormatDataRequest(_ctx, &request);
	if (ret != CHANNEL_RC_OK)
	{
		WLog_Print(_log, WLOG_ERROR, "error sending ClientFormatDataRequest, cancelling request");
		_request_queue.cancel(sent);
	}

	return ret;
}

std::string sdlClip::getServerFormat(uint32_t id)
{
	for (auto& fmt : _serverFormats)
	{
		if (fmt.formatId() == id)
		{
			if (fmt.formatName())
				return fmt.formatName();
			break;
		}
	}

	return "";
}

uint32_t sdlClip::serverIdForMime(const std::string& mime)
{
	std::string cmp = mime;
	if (mime_is_html(mime))
		cmp = s_type_HtmlFormat;
	if (mime_is_file(mime))
		cmp = s_type_FileGroupDescriptorW;

	for (auto& format : _serverFormats)
	{
		if (!format.formatName())
			continue;
		if (cmp == format.formatName())
			return format.formatId();
	}

	if (mime_is_image(mime) || mime_is_bmp(mime))
	{
		/* not offered under this name: CF_DIB, or any other image format of the server; the
		 * WinPR clipboard converts it */
		uint32_t named = 0;
		for (auto& format : _serverFormats)
		{
			if ((format.formatId() == CF_DIB) || (format.formatId() == CF_DIBV5))
				return format.formatId();
			if (!named && format.formatName() &&
			    (mime_is_image(format.formatName()) || mime_is_bmp(format.formatName())))
				named = format.formatId();
		}
		return named ? named : CF_DIB;
	}
	if (mime_is_text(mime))
		return CF_UNICODETEXT;

	return 0;
}

UINT sdlClip::ReceiveServerCapabilities(CliprdrClientContext* context,
                                        const CLIPRDR_CAPABILITIES* capabilities)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(capabilities);

	auto capsPtr = reinterpret_cast<const BYTE*>(capabilities->capabilitySets);
	WINPR_ASSERT(capsPtr);

	auto clipboard = static_cast<sdlClip*>(
	    cliprdr_file_context_get_context(static_cast<CliprdrFileContext*>(context->custom)));
	WINPR_ASSERT(clipboard);

	if (!cliprdr_file_context_remote_set_flags(clipboard->_file, 0))
		return ERROR_INTERNAL_ERROR;

#if defined(__EMSCRIPTEN__)
	s_web_server_files = 0;
#endif
	for (UINT32 i = 0; i < capabilities->cCapabilitiesSets; i++)
	{
		auto caps = reinterpret_cast<const CLIPRDR_CAPABILITY_SET*>(capsPtr);

		if (caps->capabilitySetType == CB_CAPSTYPE_GENERAL)
		{
			auto generalCaps = reinterpret_cast<const CLIPRDR_GENERAL_CAPABILITY_SET*>(caps);

			if (!cliprdr_file_context_remote_set_flags(clipboard->_file, generalCaps->generalFlags))
				return ERROR_INTERNAL_ERROR;
#if defined(__EMSCRIPTEN__)
			if ((generalCaps->generalFlags & CB_STREAM_FILECLIP_ENABLED) != 0)
				s_web_server_files = 1;
#endif
		}

		capsPtr += caps->capabilitySetLength;
	}

	return CHANNEL_RC_OK;
}

UINT sdlClip::ReceiveServerFormatList(CliprdrClientContext* context,
                                      const CLIPRDR_FORMAT_LIST* formatList)
{
	BOOL html = FALSE;
	BOOL text = FALSE;
	BOOL image = FALSE;
	BOOL file = FALSE;

	if (!context || !context->custom)
		return ERROR_INVALID_PARAMETER;

	auto filecontext = static_cast<CliprdrFileContext*>(context->custom);
	auto clipboard = static_cast<sdlClip*>(cliprdr_file_context_get_context(filecontext));
	WINPR_ASSERT(clipboard);

	ClipboardLockGuard systemlock(clipboard->_system);
	std::scoped_lock lock(clipboard->_lock);

	clipboard->clearServerFormats();
#if defined(WITH_SDL_CLIP_FILES)
	clipboard->_copies.offerGone();
#endif
	/* _system may still hold local clipboard data converted for an earlier server request.
	 * ClipDataCb converts from _system before asking the server, so left in place it would
	 * answer the next local paste with that stale local data instead of the new server data. */
	ClipboardEmpty(clipboard->_system);

	for (UINT32 i = 0; i < formatList->numFormats; i++)
	{
		const CLIPRDR_FORMAT* format = &formatList->formats[i];

		clipboard->_serverFormats.emplace_back(format->formatId, format->formatName);

		if (format->formatName)
		{
			if (strcmp(format->formatName, s_type_HtmlFormat) == 0)
			{
				text = TRUE;
				html = TRUE;
			}
			else if (strcmp(format->formatName, s_type_FileGroupDescriptorW) == 0)
			{
				file = TRUE;
				text = TRUE;
			}
			else if (mime_is_image(format->formatName) || mime_is_bmp(format->formatName))
			{
				/* e.g. GNOME Remote Desktop offers image/png alone for PNG-only sources */
				image = TRUE;
			}
		}
		else
		{
			switch (format->formatId)
			{
				case CF_TEXT:
				case CF_OEMTEXT:
				case CF_UNICODETEXT:
					text = TRUE;
					break;

				case CF_DIB:
					image = TRUE;
					break;

				default:
					break;
			}
		}
	}

	clipboard->_current_mimetypes.clear();

	{
		auto res = cliprdr_file_context_notify_new_server_format_list(filecontext);
		if (res != CHANNEL_RC_OK)
			return res;
	}

	if (text)
	{
		clipboard->_current_mimetypes.insert(clipboard->_current_mimetypes.end(),
		                                     s_mime_text().begin(), s_mime_text().end());
	}
	if (image)
	{
		clipboard->_current_mimetypes.insert(clipboard->_current_mimetypes.end(),
		                                     s_mime_bitmap().begin(), s_mime_bitmap().end());
		clipboard->_current_mimetypes.insert(clipboard->_current_mimetypes.end(),
		                                     s_mime_image().begin(), s_mime_image().end());
	}
	if (html)
	{
		clipboard->_current_mimetypes.emplace_back(s_mime_html);
	}
	if (file)
	{
		clipboard->_current_mimetypes.emplace_back(s_mime_uri_list);
		clipboard->_current_mimetypes.emplace_back(s_mime_gnome_copied_files);
		clipboard->_current_mimetypes.emplace_back(s_mime_mate_copied_files);
	}
	clipboard->_current_mimetypes.emplace_back(clipboard->_mime_uuid.c_str());

	auto& mime = clipboard->_current_mimetypes;
	mime.erase(std::unique(mime.begin(), mime.end()), mime.end());

	WLog_Print(clipboard->_log, WLOG_TRACE,
	           "-------------- server mime types [%" PRIuz "] ------------------", mime.size());
	for (const auto& m : mime)
	{
		WLog_Print(clipboard->_log, WLOG_TRACE, "server announces %s]", m.c_str());
	}

	/* handleEvent picks the mime types up from _current_mimetypes. Set every field: an
	 * initializer list only initializes the union's first member (type). */
	SDL_Event ev = {};
	ev.clipboard.type = SDL_EVENT_CLIPBOARD_UPDATE;
	ev.clipboard.owner = true;
	ev.clipboard.timestamp = SDL_GetTicksNS();
	ev.clipboard.num_mime_types = 0;
	ev.clipboard.mime_types = nullptr;

	const sdl::events::Of of(clipboard->_sdl->session());
	auto rc = sdl::events::push(ev);
	const UINT ret = clipboard->SendFormatListResponse(rc);
#if defined(__EMSCRIPTEN__)
	clipboard->_web_offers.serverAnnounced();
	if (ret == CHANNEL_RC_OK)
		std::ignore = clipboard->webRequestServerText();
#endif
	return ret;
}

UINT sdlClip::ReceiveFormatListResponse(WINPR_ATTR_UNUSED CliprdrClientContext* context,
                                        const CLIPRDR_FORMAT_LIST_RESPONSE* formatListResponse)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(formatListResponse);

	if (formatListResponse->common.msgFlags & CB_RESPONSE_FAIL)
		WLog_WARN(TAG, "format list update failed");
	return CHANNEL_RC_OK;
}

std::shared_ptr<BYTE> sdlClip::getLocalData(uint32_t formatId, uint32_t& len)
{
	len = 0;

	const auto offered = localTypes();

	std::string files; /* the ones the user picked, which are on no clipboard here */
#if defined(WITH_SDL_CLIP_FILES)
	{
		ClipboardLockGuard systemlock(_system);
		std::scoped_lock lock(_lock);
		if (formatId == ClipboardGetFormatId(_system, s_type_FileGroupDescriptorW))
			files = _local_files;
	}
#endif

	/* The local clipboard still holds what this session received from the server (the
	 * server asked before our format list reached it). Reading it through SDL would call
	 * ClipDataCb and ask the server for its own data, so fail the request instead. */
	if (files.empty() && ownsClipboard())
	{
		WLog_Print(_log, WLOG_DEBUG, "local clipboard holds server data, not answering request");
		return {};
	}

	UINT32 fileFormatId = 0;
	UINT32 htmlFormatId = 0;
	{
		ClipboardLockGuard systemlock(_system);
		std::scoped_lock lock(_lock);
		WLog_Print(_log, WLOG_DEBUG, "Requesting format %s [0x%08" PRIx32 "] [%s]",
		           ClipboardGetFormatIdString(formatId), formatId,
		           ClipboardGetFormatName(_system, formatId));
		fileFormatId = ClipboardGetFormatId(_system, s_type_FileGroupDescriptorW);
		htmlFormatId = ClipboardGetFormatId(_system, s_type_HtmlFormat);
	}

	/* Local mime types to try, in order, and the _system format each is stored as for winpr to
	 * convert: its registered format, the requested one, or a newly registered one. */
	enum class Store
	{
		Lookup,
		Requested,
		Register
	};
	struct Candidate
	{
		const char* mime;
		Store store;
	};
	std::vector<Candidate> candidates;

	switch (formatId)
	{
		case CF_TEXT:
		case CF_OEMTEXT:
		case CF_UNICODETEXT:
		{
			const char* mime = firstOffered(offered, s_mime_text());
			if (mime)
				candidates.push_back({ mime, Store::Lookup });
		}
		break;

		case CF_DIB:
		case CF_DIBV5:
			/* Every convertible type on offer (screenshot tools offer image/png only, never
			 * image/bmp), in case a decoder rejects one of them. */
			for (const auto& mime : s_mime_dib_sources())
			{
				if (hasMime(offered, mime))
					candidates.push_back({ mime, Store::Register });
			}
			break;

		case CF_TIFF:
			candidates.push_back({ s_mime_tiff, Store::Requested });
			break;

		default:
			if (formatId == fileFormatId)
				candidates.push_back({ s_mime_uri_list, Store::Lookup });
			else if (formatId == htmlFormatId)
			{
				/* In case HTML format was requested but we only have images in local clipboard */
				const char* mime = hasMime(offered, s_mime_html)
				                       ? s_mime_html
				                       : firstOffered(offered, s_mime_html_image_sources());
				if (mime)
					candidates.push_back({ mime, Store::Lookup });
			}
			else
			{
				ClipboardLockGuard systemlock(_system);
				std::scoped_lock lock(_lock);
				const char* formatName = ClipboardGetFormatName(_system, formatId);
				if (formatName && hasMime(offered, formatName))
				{
					/* the name is owned by _system and outlives this function */
					candidates.push_back({ formatName, Store::Lookup });
				}
				else if (formatName && (mime_is_image(formatName) || mime_is_bmp(formatName)))
				{
					/* We announce every image format WinPR can convert to, but the SDL backend
					 * may only provide some of them (Windows: image/bmp). Take the ones on
					 * offer and let the WinPR clipboard convert to the requested format. */
					for (const auto& mime : s_mime_dib_sources())
					{
						if (hasMime(offered, mime))
							candidates.push_back({ mime, Store::Register });
					}
				}
			}
			break;
	}

	std::shared_ptr<BYTE> data;
	for (const auto& candidate : candidates)
	{
		/* Read without holding our locks: on X11 this pumps events and can take a while, and
		 * the channel thread needs the locks to deliver server data. */
		size_t size = 0;
		std::shared_ptr<void> sdldata;
		if (!files.empty())
		{
			sdldata = std::shared_ptr<void>(strdup(files.c_str()), free);
			size = files.size();
		}
		else if (formatId == fileFormatId)
			sdldata =
			    std::shared_ptr<void>(cliprdr_file_context_get_local_uri_list(_file, &size), free);
		if (!sdldata)
		{
			const sdl::stall::Step step("reading the clipboard");
#if defined(SDL_PLATFORM_IOS)
			/* text alone is offered here; SDL would leave out a link */
			const auto text = sdl::ios::clipboardText();
			size = text.size();
			if (size > 0)
				sdldata = std::shared_ptr<void>(strdup(text.c_str()), free);
#else
			sdldata = std::shared_ptr<void>(SDL_GetClipboardData(candidate.mime, &size), SDL_free);
#endif
		}
		if (!sdldata || (size > UINT32_MAX))
			continue;

		ClipboardLockGuard systemlock(_system);
		std::scoped_lock lock(_lock);

		if (formatId == fileFormatId)
		{
			auto bdata = static_cast<const char*>(sdldata.get());
			if (!cliprdr_file_context_update_client_data(_file, bdata, size))
				continue;
		}

		UINT32 storeId = formatId;
		if (candidate.store == Store::Lookup)
			storeId = ClipboardGetFormatId(_system, candidate.mime);
		else if (candidate.store == Store::Register)
			storeId = ClipboardRegisterFormat(_system, candidate.mime);

		uint32_t ptrlen = 0;
		BYTE* ptr = nullptr;
		if (ClipboardSetData(_system, storeId, sdldata.get(), static_cast<uint32_t>(size)))
			ptr = static_cast<BYTE*>(ClipboardGetData(_system, formatId, &ptrlen));

		/* _system is also where ClipDataCb looks for server data: leave no local data behind,
		 * or a later local paste would be answered with it. */
		ClipboardEmpty(_system);

		if (!ptr)
		{
			WLog_Print(_log, WLOG_DEBUG, "could not convert local %s", candidate.mime);
			continue;
		}

		data = std::shared_ptr<BYTE>(ptr, free);
		len = ptrlen;

		if (formatId == fileFormatId)
		{
			BYTE* ddata = nullptr;
			UINT32 dsize = 0;
			const UINT32 flags = cliprdr_file_context_remote_get_flags(_file);
			const UINT32 error = cliprdr_serialize_file_list_ex(
			    flags, reinterpret_cast<const FILEDESCRIPTORW*>(data.get()),
			    ptrlen / sizeof(FILEDESCRIPTORW), &ddata, &dsize);
			data = std::shared_ptr<BYTE>(ddata, free);
			len = dsize;
			if (error)
			{
				data.reset();
				len = 0;
			}
		}
		break;
	}
	return data;
}

UINT sdlClip::ReceiveFormatDataRequest(CliprdrClientContext* context,
                                       const CLIPRDR_FORMAT_DATA_REQUEST* formatDataRequest)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(formatDataRequest);

	auto clipboard = static_cast<sdlClip*>(
	    cliprdr_file_context_get_context(static_cast<CliprdrFileContext*>(context->custom)));
	WINPR_ASSERT(clipboard);

#if defined(__EMSCRIPTEN__)
	/* In the browser, never fall through to the SDL path below: SDL has no browser clipboard,
	 * its internal one ends in ClipDataCb(), which requests the data from the server and waits
	 * for the reply on this very channel thread, so nothing can arrive (the server times out and
	 * all clipboard traffic stalls). Answer from the browser data, or fail at once. */
	if (!clipboard->webAnswerDataRequest(formatDataRequest))
		return clipboard->SendDataResponse(nullptr, 0);
	return CHANNEL_RC_OK;
#endif
	{
		std::scoped_lock lock(clipboard->_lock);
		const UINT32 mask = freerdp_settings_get_uint32(context->rdpcontext->settings,
		                                                FreeRDP_ClipboardFeatureMask);

		const UINT32 fileId =
		    ClipboardRegisterFormat(clipboard->_system, s_type_FileGroupDescriptorW);
		if (fileId == formatDataRequest->requestedFormatId)
		{
			if ((mask & CLIPRDR_FLAG_LOCAL_TO_REMOTE_FILES) == 0)
				return clipboard->SendDataResponse(nullptr, 0);
		}
		else
		{
			if ((mask & CLIPRDR_FLAG_LOCAL_TO_REMOTE) == 0)
				return clipboard->SendDataResponse(nullptr, 0);
		}

		/* ClipDataCb is waiting on the main thread for the server: a local application is
		 * reading our offer of server data, so the local clipboard holds no client data to
		 * give. Answer now. Queued for the main thread, the request would wait for the end of
		 * that read while the server may hold its reply until we answer (seen with Windows:
		 * a 9 s freeze until ClipDataCb timed out). */
		if (clipboard->_reading_server > 0)
		{
			WLog_Print(clipboard->_log, WLOG_DEBUG,
			           "local read of server data in progress, failing server request");
			return clipboard->SendDataResponse(nullptr, 0);
		}
		clipboard->_server_requests.push_back(formatDataRequest->requestedFormatId);
	}

	/* This runs on the channel thread, but the SDL clipboard API is main-thread only: on
	 * Wayland, reading the selection offer here races the main thread replacing it. */
	if (!SDL_RunOnMainThread([](void* userdata)
	                         { static_cast<sdlClip*>(userdata)->handleDataRequests(); }, clipboard,
	                         false))
	{
		std::scoped_lock lock(clipboard->_lock);
		if (!clipboard->_server_requests.empty())
			clipboard->_server_requests.pop_back();
		return clipboard->SendDataResponse(nullptr, 0);
	}
	return CHANNEL_RC_OK;
}

void sdlClip::handleDataRequests()
{
	for (;;)
	{
		uint32_t formatId = 0;
		{
			std::scoped_lock lock(_lock);
			if (_server_requests.empty())
				return;
			formatId = _server_requests.front();
			_server_requests.pop_front();
			if (!_ctx)
				continue;
		}

		uint32_t len = 0;
		auto data = getLocalData(formatId, len);
		std::scoped_lock lock(_lock);
		if (!_ctx)
			continue;
		if (SendDataResponse(data.get(), len) != CHANNEL_RC_OK)
			WLog_Print(_log, WLOG_WARN, "failed to send clipboard data response");
	}
}

UINT sdlClip::ReceiveFormatDataResponse(CliprdrClientContext* context,
                                        const CLIPRDR_FORMAT_DATA_RESPONSE* formatDataResponse)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(formatDataResponse);

	const UINT32 size = formatDataResponse->common.dataLen;
	const BYTE* data = formatDataResponse->requestedFormatData;

	auto clipboard = static_cast<sdlClip*>(
	    cliprdr_file_context_get_context(static_cast<CliprdrFileContext*>(context->custom)));
	WINPR_ASSERT(clipboard);

#if defined(__EMSCRIPTEN__)
	if (clipboard->webTakeDataResponse(formatDataResponse))
		return CHANNEL_RC_OK;
#endif
	ClipboardLockGuard systemlock(clipboard->_system);
	std::scoped_lock lock(clipboard->_lock);
	const auto answer = clipboard->_request_queue.answered(SDL_GetTicks());
	if (answer == ClipRequestQueue<ClipRequest>::Answer::Stale)
	{
		WLog_Print(clipboard->_log, WLOG_WARN,
		           "late clipboard answer (%" PRIu32 " bytes) of an older offer, ignoring", size);
		return CHANNEL_RC_OK;
	}
#if defined(WITH_SDL_CLIP_FILES)
	if (clipboard->takeFileList(formatDataResponse))
		return CHANNEL_RC_OK;
#endif
	if (clipboard->_request_queue.empty())
	{
		/* An answer nobody asked for. Dropping it is harmless; returning an error here would
		 * kill the cliprdr channel thread and tear down the whole session. Warn and continue
		 * instead. */
		WLog_Print(clipboard->_log, WLOG_WARN,
		           "format data response with no pending request, ignoring");
		return CHANNEL_RC_OK;
	}

	do
	{
		UINT32 srcFormatId = 0;
		auto& request = clipboard->_request_queue.front();
		bool success = (formatDataResponse->common.msgFlags & CB_RESPONSE_OK) &&
		               !(formatDataResponse->common.msgFlags & CB_RESPONSE_FAIL);
		request.setSuccess(success);

		if (!success)
		{
			WLog_Print(clipboard->_log, WLOG_WARN,
			           "clipboard data request for format %" PRIu32 " [%s], mime %s failed",
			           request.format(), request.formatstr().c_str(), request.mime().c_str());
			break;
		}

		switch (request.format())
		{
			case CF_TEXT:
			case CF_OEMTEXT:
			case CF_UNICODETEXT:
				srcFormatId = request.format();
				break;

			case CF_DIB:
			case CF_DIBV5:
				srcFormatId = request.format();
				break;

			default:
			{
				auto name = clipboard->getServerFormat(request.format());
				if (!name.empty())
				{
					if (name == s_type_FileGroupDescriptorW)
					{
						srcFormatId =
						    ClipboardGetFormatId(clipboard->_system, s_type_FileGroupDescriptorW);

						if (cliprdr_file_context_has_local_support(clipboard->_file))
						{
							if (!cliprdr_file_context_update_server_data(
							        clipboard->_file, clipboard->_system, data, size))
							{
								WLog_Print(clipboard->_log, WLOG_WARN,
								           "File clipboard failed to update");
							}
						}
					}
					else if (name == s_type_HtmlFormat)
					{
						srcFormatId = ClipboardGetFormatId(clipboard->_system, s_type_HtmlFormat);
					}
					else if (mime_is_image(name) || mime_is_bmp(name))
					{
						srcFormatId = ClipboardGetFormatId(clipboard->_system, name.c_str());
					}
				}
			}
			break;
		}

		if (!ClipboardSetData(clipboard->_system, srcFormatId, data, size))
		{
			/* Fail this request only: an error return here would end the clipboard channel
			 * and, without auto-reconnect, the session. */
			WLog_Print(clipboard->_log, WLOG_ERROR, "error when setting clipboard data");
			request.setSuccess(false);
			break;
		}
		WLog_Print(clipboard->_log, WLOG_DEBUG, "updated clipboard data %s [0x%08" PRIx32 "]",
		           ClipboardGetFormatName(clipboard->_system, srcFormatId), srcFormatId);
	} while (false);

	/* Converted here, not by who waits: the next answer takes this one's place in _system, and a
	 * picture takes a while to convert */
	const auto types = clipboard->_request_queue.front().types().all();
	bool success = false;
	if (clipboard->_request_queue.front().success())
	{
		for (const auto& type : types)
		{
			/* one that can't be converted does not take the others with it */
			if (clipboard->cacheFromSystem(type))
				success = true;
			else
				WLog_Print(clipboard->_log, WLOG_ERROR, "error retrieving clipboard data as %s",
				           type.c_str());
		}
	}
	clipboard->_request_queue.finish(success);

	if (answer == ClipRequestQueue<ClipRequest>::Answer::Late)
	{
		/* nobody waits for it now; the next paste finds it in the clipboard */
		if (success)
			WLog_Print(clipboard->_log, mime_is_text(types.front()) ? WLOG_DEBUG : WLOG_INFO,
			           "late clipboard answer (%" PRIu32 " bytes), kept for the next paste", size);
		for (const auto& type : types)
			clipboard->answerArrived(type);
	}
	clipboard->tellWaiting();
	return CHANNEL_RC_OK;
}

const void* sdlClip::ClipDataCb(void* userdata, const char* mime_type, size_t* size)
{
	auto clip = static_cast<sdlClip*>(userdata);
	WINPR_ASSERT(clip);
	WINPR_ASSERT(size);
	WINPR_ASSERT(mime_type);

	auto how = How::Wait;
#if defined(SDL_CLIP_RUNS_LOOP)
	/* no wait then: the answer is kept for the next paste */
	if (SDL_IsMainThread() && !sdl_can_run_while())
	{
		how = How::Ask;
		WLog_Print(clip->_log, WLOG_INFO,
		           "a paste of %s came while an event was handled: it can't wait for the server",
		           mime_type);
	}
#endif
	std::shared_ptr<void> data;
	const auto fetched = clip->fetch(mime_type, how, data, *size);
#if defined(SDL_PLATFORM_MACOS)
	/* after this paste: what it waited for may be here already, see giveLate() */
	std::ignore = sdl_push_user_event(SDL_EVENT_USER_CLIPBOARD);
#endif
	if (fetched != Fetched::Data)
		return nullptr;
	clip->_given = std::move(data);
	return clip->_given.get();
}

/* called with the locks held, when an answer came that nobody waits for */
void sdlClip::answerArrived([[maybe_unused]] const std::string& mime)
{
#if defined(_WIN32)
	if (mime_is_text(mime))
		_win32->arrived(SdlWin32Clip::Kind::Text);
	else if (mime_is_bmp(mime))
		_win32->arrived(SdlWin32Clip::Kind::Picture);
#elif defined(SDL_PLATFORM_MACOS)
	std::ignore = sdl_push_user_event(SDL_EVENT_USER_CLIPBOARD);
#endif
}

#if defined(SDL_PLATFORM_MACOS)
void sdlClip::giveLate()
{
	/* Held to the end: a newer copy of the server is taken before this or after it, not in between.
	 * The user's own copy macOS looks for itself. */
	ClipboardLockGuard systemlock(_system);
	std::scoped_lock lock(_lock);

	/* not while a program waits for its paste: the event comes again after it */
	if (!_ctx || _closing || (_reading_server > 0))
		return;

	const auto name = [](const std::string& mime) -> std::string
	{
		if (!mime_is_text(mime))
			return mime;
		return mime_is_utf8(mime) ? mime_text_utf8 : mime_text_plain;
	};
	const auto here = [this, &name](const std::string& mime)
	{ return (_cache_data.count(name(mime)) > 0) || cacheFromSystem(name(mime)); };

	for (const auto& mime : _unpasted.take(here))
	{
		const auto& entry = _cache_data.at(name(mime));
		const bool added = sdl::mac::pasteboardAdd(_offered, mime, entry.ptr.get(), entry.size);
		WLog_Print(_log, WLOG_INFO, "late clipboard data (%s, %" PRIuz " bytes): %s", mime.c_str(),
		           entry.size,
		           added ? "the next paste gets it"
		                 : "not given, the clipboard has no such offer of ours now");
	}
}
#endif

/** how long a paste waits for the server, in ms */
[[nodiscard]] static uint64_t waitLimit(const rdpSettings* settings)
{
#if defined(SDL_CLIP_RUNS_LOOP) && !defined(__APPLE__)
	/* The program that pastes decides how long it waits, and nothing here stands still. Not
	 * forever: a server may never answer. */
	WINPR_UNUSED(settings);
	return 5ull * 60ull * 1000ull;
#else
	/* the program that pastes stands still until we answer */
	return freerdp_settings_get_uint32(settings, FreeRDP_TcpAckTimeout);
#endif
}

sdlClip::Fetched sdlClip::later([[maybe_unused]] const std::string& asked)
{
#if defined(SDL_PLATFORM_MACOS)
	_unpasted.missed(asked);
#endif
	return Fetched::Later;
}

sdlClip::Fetched sdlClip::fetch(const char* mime_type, How how, std::shared_ptr<void>& data,
                                size_t& size)
{
	size = 0;
	ClipRequestQueue<ClipRequest>::Id id = 0;
	uint64_t ends = 0;
	const std::string asked = mime_type;

	if (mime_is_text(mime_type))
	{
		if (mime_is_utf8(mime_type))
			mime_type = mime_text_utf8;
		else
			mime_type = mime_text_plain;
	}
	/* a copy: SDL frees its own when a newer offer comes during the wait */
	const std::string mime = mime_type;

	{
		ClipboardLockGuard systemlock(_system);
		std::scoped_lock lock(_lock);

		if (!_ctx || _closing)
			return Fetched::None;

		/* check if we already used this mime type */
		auto cache = _cache_data.find(mime);

		/* Can we convert the data from existing formats in the clibpard? */
		if ((cache == _cache_data.end()) && cacheFromSystem(mime))
			cache = _cache_data.find(mime);
		if (cache != _cache_data.end())
		{
			size = cache->second.size;
			data = cache->second.ptr;
			return Fetched::Data;
		}

		const auto formatID = serverIdForMime(mime);
		if (how == How::Here)
			return Fetched::None;

		WLog_Print(_log, WLOG_DEBUG, "requesting format %s [%s 0x%08" PRIx32 "]", mime.c_str(),
		           ClipboardGetFormatName(_system, formatID), formatID);

		/* From here until the reply, server data requests are answered on arrival (see
		 * ReceiveFormatDataRequest). Those already queued get the same answer now: a local
		 * application is reading our offer, so there is no client data to give. */
		while (!_server_requests.empty())
		{
			_server_requests.pop_front();
			WLog_Print(_log, WLOG_DEBUG,
			           "local read of server data in progress, failing queued server request");
			std::ignore = SendDataResponse(nullptr, 0);
		}

		id = _request_queue.revive(
		    [formatID, &mime](ClipRequest& request)
		    {
			    return (request.format() == formatID) &&
			           request.types().serves(mime, [](const std::string& type)
			                                  { return mime_is_image(type) || mime_is_bmp(type); });
		    });
		if (id != 0)
			WLog_Print(_log, WLOG_DEBUG, "its answer is on the way already");
		else if (SendDataRequest(formatID, mime, &id))
			return Fetched::None;
		if (how == How::Ask)
		{
			_request_queue.giveUp(id, SDL_GetTicks());
			return later(asked);
		}
		_reading_server++;
		ends = _ends;
	}

	const uint64_t timeout = waitLimit(_sdl->context()->settings);
	const uint64_t start = SDL_GetTicks();
	bool goesOn = true;
	for (;;)
	{
		uint64_t seen = 0;
		const uint64_t passed = SDL_GetTicks() - start;
		{
			std::scoped_lock lock(_lock);
			const bool ended = !goesOn || (_ends != ends) || !_ctx || _closing;
			const auto result = _request_queue.result(id);
			if (ended || result || (passed >= timeout))
			{
				_reading_server--;
				if (!ended && result)
				{
					const auto it = _cache_data.find(mime);
					if (!*result || (it == _cache_data.end()))
						return Fetched::None;
					size = it->second.size;
					data = it->second.ptr;
					return Fetched::Data;
				}
				_request_queue.giveUp(id, SDL_GetTicks());
				if (ended)
					return Fetched::None;
				WLog_Print(_log, WLOG_ERROR, "no reply in %" PRIu64 " ms, returning empty content",
				           timeout);
				return later(asked);
			}
			seen = _news;
			std::ignore = ResetEvent(_event);
		}
		goesOn = waitForNews(seen, timeout - passed);
	}
}

bool sdlClip::waitForNews([[maybe_unused]] uint64_t seen, uint64_t ms)
{
#if defined(SDL_CLIP_RUNS_LOOP)
	if (SDL_IsMainThread())
		return sdl_run_while(_sdl, [this, seen]() { return _news == seen; }, ms);
#endif
	HANDLE hdl[] = { freerdp_abort_event(_sdl->context()), _event };
	return WaitForMultipleObjects(ARRAYSIZE(hdl), hdl, FALSE, static_cast<DWORD>(ms)) !=
	       WAIT_OBJECT_0;
}

void sdlClip::tellWaiting()
{
	_news++;
	std::ignore = SetEvent(_event);
#if defined(SDL_CLIP_RUNS_LOOP)
	if (_reading_server > 0)
		std::ignore = sdl_push_user_event(SDL_EVENT_USER_CLIPBOARD);
#endif
}

void sdlClip::endWaiting()
{
	_ends++;
#if defined(SDL_PLATFORM_MACOS)
	_unpasted.forget();
#endif
	tellWaiting();
}

/* _system's data as \p mime, if it has that or something winpr converts to it */
bool sdlClip::cacheFromSystem(const std::string& mime)
{
	uint32_t size = 0;
	auto data = ClipboardGetData(_system, ClipboardRegisterFormat(_system, mime.c_str()), &size);
	if (!data)
		return false;
	auto ptr = std::shared_ptr<void>(data, free);
	if (mime_is_text(mime))
		size = textLength(data, size);
	_cache_data.insert_or_assign(mime, cache_entry{ size, ptr });
	return true;
}

void sdlClip::ClipCleanCb(void* userdata)
{
	auto clip = static_cast<sdlClip*>(userdata);
	WINPR_ASSERT(clip);
	ClipboardLockGuard give_me_a_name(clip->_system);
	std::scoped_lock lock(clip->_lock);
	ClipboardEmpty(clip->_system);
	/* our offer is gone here, and with it who read it */
	clip->endWaiting();
}

bool sdlClip::mime_is_file(const std::string& mime)
{
	if (strncmp(s_mime_uri_list, mime.c_str(), sizeof(s_mime_uri_list)) == 0)
		return true;
	if (strncmp(s_mime_gnome_copied_files, mime.c_str(), sizeof(s_mime_gnome_copied_files)) == 0)
		return true;
	if (strncmp(s_mime_mate_copied_files, mime.c_str(), sizeof(s_mime_mate_copied_files)) == 0)
		return true;
	return false;
}

bool sdlClip::mime_is_text(const std::string& mime)
{
	for (const auto& tmime : s_mime_text())
	{
		assert(tmime != nullptr);
		if (mime == tmime)
			return true;
	}

	return false;
}

bool sdlClip::mime_is_utf8(const std::string& mime)
{
	if (mime == std::string(mime_text_utf8))
		return true;

	return mime == std::string("UTF8_STRING");
}

bool sdlClip::mime_is_image(const std::string& mime)
{
	for (const auto& imime : s_mime_image())
	{
		assert(imime != nullptr);
		if (mime == imime)
			return true;
	}

	return false;
}

bool sdlClip::mime_is_bmp(const std::string& mime)
{
	for (const auto& imime : s_mime_bitmap())
	{
		assert(imime != nullptr);
		if (mime == imime)
			return true;
	}

	return false;
}

bool sdlClip::mime_is_html(const std::string& mime)
{
	return mime.compare(s_mime_html) == 0;
}

ClipRequest::ClipRequest(UINT32 format, const std::string& mime)
    : _format(format), _types(mime), _success(false)
{
}

uint32_t ClipRequest::format() const
{
	return _format;
}

std::string ClipRequest::formatstr() const
{
	return ClipboardGetFormatIdString(_format);
}

std::string ClipRequest::mime() const
{
	return _types.first();
}

ClipRequestTypes& ClipRequest::types()
{
	return _types;
}

bool ClipRequest::success() const
{
	return _success;
}

void ClipRequest::setSuccess(bool status)
{
	_success = status;
}

CliprdrFormat::CliprdrFormat(uint32_t formatID, const char* formatName) : _formatID(formatID)
{
	if (formatName)
		_formatName = formatName;
}

uint32_t CliprdrFormat::formatId() const
{
	return _formatID;
}

const char* CliprdrFormat::formatName() const
{
	if (_formatName.empty())
		return nullptr;
	return _formatName.c_str();
}

#if defined(WITH_SDL_CLIP_FILES)
sdlClip* sdlClip::current()
{
	return s_files_clip;
}

void sdlClip::makeCurrent()
{
	if (s_files_clip == this)
		return;
	s_files_clip = this;
	sdl::ios::filesSession(true);
}

sdl::files::Copies& sdlClip::copies()
{
	return _copies;
}

bool sdlClip::takesFiles()
{
	std::scoped_lock lock(_lock);
	return (cliprdr_file_context_remote_get_flags(_file) & CB_STREAM_FILECLIP_ENABLED) != 0;
}

bool sdlClip::takesHugeFiles()
{
	std::scoped_lock lock(_lock);
	return (cliprdr_file_context_remote_get_flags(_file) & CB_HUGE_FILE_SUPPORT_ENABLED) != 0;
}

bool sdlClip::isConnected()
{
	std::scoped_lock lock(_lock);
	return _ctx && _sync;
}

bool sdlClip::offerFiles(const std::vector<sdl::files::Entry>& files,
                         const std::vector<std::string>& paths, bool jpeg)
{
	WINPR_ASSERT(files.size() == paths.size());

	ClipboardLockGuard systemlock(_system);
	std::scoped_lock lock(_lock);
	if (!_ctx || !_sync || files.empty())
		return false;

	clearServerFormats();
	_copies.offerGone();
	if (cliprdr_file_context_notify_new_client_format_list(_file) != CHANNEL_RC_OK)
		return false;

	_local_files = sdl::files::uriList(paths);
	_copies.picked(files, SDL_GetTicks(), jpeg);

	char name[] = "FileGroupDescriptorW";
	CLIPRDR_FORMAT format = {};
	format.formatId = ClipboardRegisterFormat(_system, s_type_FileGroupDescriptorW);
	format.formatName = name;
	CLIPRDR_FORMAT_LIST list = {};
	list.common.msgType = CB_FORMAT_LIST;
	list.numFormats = 1;
	list.formats = &format;
	WINPR_ASSERT(_ctx->ClientFormatList);
	return _ctx->ClientFormatList(_ctx, &list) == CHANNEL_RC_OK;
}

/* Only the list of what the server copied: the contents follow when the user saves them */
void sdlClip::requestFileList()
{
	ClipboardLockGuard systemlock(_system);
	std::scoped_lock lock(_lock);
	if (!_ctx || !_sync)
		return;
	for (const auto& format : _serverFormats)
	{
		if (format.formatName() && (strcmp(format.formatName(), s_type_FileGroupDescriptorW) == 0))
		{
			_files_generation = cliprdr_file_context_download_generation(_file);
			std::ignore = SendDataRequest(format.formatId(), s_mime_file_list);
			return;
		}
	}
}

/* called with the locks held */
bool sdlClip::takeFileList(const CLIPRDR_FORMAT_DATA_RESPONSE* response)
{
	if (_request_queue.empty() || (_request_queue.front().mime() != s_mime_file_list))
		return false;
	_request_queue.pop();

	if ((response->common.msgFlags & CB_RESPONSE_OK) == 0)
	{
		WLog_Print(_log, WLOG_WARN, "the server did not give the list of its files");
		return true;
	}
	if (_files_generation != cliprdr_file_context_download_generation(_file))
		return true; /* of an earlier copy */

	auto offer = sdl::files::parseOffer(response->requestedFormatData, response->common.dataLen);
	offer.generation = _files_generation;
	WLog_Print(_log, WLOG_DEBUG,
	           "the server copied %" PRIuz " files, left out: %" PRIuz " folders, %" PRIuz " names",
	           offer.files.size(), offer.folders, offer.unusable);
	if (!_copies.offered(std::move(offer), SDL_GetTicks()))
	{
		/* Our own files, announced back: the server still reads them from us, but its format
		 * list made the file context forget them */
		if (!_local_files.empty())
			std::ignore = cliprdr_file_context_update_client_data(_file, _local_files.c_str(),
			                                                      _local_files.size());
	}
	return true;
}

bool sdlClip::saveFiles(
    const std::string& workDir, std::function<std::optional<uint64_t>()> space,
    std::function<sdl::files::Place(const std::string& path, const std::string& name)> place,
    std::function<void()> done)
{
	const auto offer = _copies.offer();
	if (!offer || !_copies.startSaving(SDL_GetTicks()))
		return false;

	/* startSaving() says that the last one is over, its thread only has to return */
	if (_save.joinable())
		_save.join();
	std::ignore = ResetEvent(_save_cancel);

	sdl::files::Platform platform;
	platform.space = std::move(space);
	platform.place = std::move(place);
	platform.fetch = [this, generation = offer->generation](
	                     const sdl::files::Entry& file, const std::string& path,
	                     const sdl::files::Platform::Progress& progress)
	{
		return cliprdr_file_context_download_file(
		    _file, generation, file.index, &file.descriptor, path.c_str(), _save_cancel,
		    [](void* userdata, UINT32, UINT64 bytes, UINT64)
		    { (*static_cast<const sdl::files::Platform::Progress*>(userdata))(bytes); },
		    const_cast<sdl::files::Platform::Progress*>(&progress));
	};
	_save = std::thread(
	    [this, offer = *offer, workDir, platform = std::move(platform), done = std::move(done)]
	    {
		    const auto result = sdl::files::save(offer, workDir, platform, [this](uint64_t bytes)
		                                         { _copies.progress(bytes); });
		    WLog_Print(_log, WLOG_INFO, "saved %" PRIuz " of %" PRIuz " files [%d]", result.saved,
		               offer.files.size(), static_cast<int>(result.end));
		    done();
		    _copies.saved(result, SDL_GetTicks());
	    });
	return true;
}

void sdlClip::cancelFiles()
{
	if (_copies.cancel(SDL_GetTicks()))
		std::ignore = SetEvent(_save_cancel);
}
#endif

#if defined(__EMSCRIPTEN__)
/* Browser clipboard (text and images). The page calls freerdp_web_clipboard_offer() with what
 * the browser clipboard holds (UTF-8 text and/or an image converted to CF_DIB); we announce the
 * formats and answer the server's requests from that data. When the server announces text or a
 * CF_DIB image, we fetch it at once and hand it to the page (Module.freerdpClipboardWrite /
 * freerdpClipboardWriteImage), which writes it with the async Clipboard API (images as PNG). */
static const char s_web_mime_text[] = "x-freerdp-web-text";
static const char s_web_mime_dib[] = "x-freerdp-web-dib";
static const char s_web_mime_png[] = "x-freerdp-web-png";
static const char s_web_mime_files[] = "x-freerdp-web-files";

/* in sdl_clip_emscripten.js */
extern "C" void freerdp_web_clipboard_write_js(const char* utf8);
extern "C" void freerdp_web_clipboard_write_image_js(const BYTE* data, size_t size, int png);
extern "C" void freerdp_web_clipboard_files_js(const BYTE* list, size_t size);
extern "C" void freerdp_web_clipboard_file_request_js(UINT32 streamId, UINT32 listIndex,
                                                      UINT32 flags, UINT32 offsetLow,
                                                      UINT32 offsetHigh, UINT32 size);
extern "C" void freerdp_web_clipboard_file_data_js(UINT32 streamId, int ok, const BYTE* data,
                                                   UINT32 size);

typedef struct
{
	char* text;
	BYTE* dib;
	size_t size;
	bool png;
} web_write_job;

static void web_write_on_main(void* arg)
{
	auto job = static_cast<web_write_job*>(arg);
	if (job->text)
		freerdp_web_clipboard_write_js(job->text);
	if (job->dib)
		freerdp_web_clipboard_write_image_js(job->dib, job->size, job->png ? 1 : 0);
	free(job->text);
	free(job->dib);
	free(job);
}

static void web_write(char* text, BYTE* dib, size_t size, bool png = false)
{
	auto job = static_cast<web_write_job*>(calloc(1, sizeof(web_write_job)));
	if (!job)
	{
		free(text);
		free(dib);
		return;
	}
	job->text = text;
	job->dib = dib;
	job->size = size;
	job->png = png;
	if (emscripten_is_main_browser_thread())
		web_write_on_main(job);
	else if (!emscripten_proxy_async(emscripten_proxy_get_system_queue(),
	                                 emscripten_main_runtime_thread_id(), web_write_on_main, job))
	{
		free(text);
		free(dib);
		free(job);
	}
}

/* What goes to the page runs on the main browser thread */
static bool web_on_main(void (*fn)(void*), void* arg)
{
	if (emscripten_is_main_browser_thread())
	{
		fn(arg);
		return true;
	}
	return emscripten_proxy_async(emscripten_proxy_get_system_queue(),
	                              emscripten_main_runtime_thread_id(), fn, arg);
}

typedef struct
{
	BYTE* data;
	size_t size;
} web_files_job;

static void web_files_on_main(void* arg)
{
	auto job = static_cast<web_files_job*>(arg);
	freerdp_web_clipboard_files_js(job->data, job->size);
	free(job->data);
	free(job);
}

/* The session's list of files, or none: the page offers to save them */
static void web_files(const BYTE* data, size_t size)
{
	auto job = static_cast<web_files_job*>(calloc(1, sizeof(web_files_job)));
	if (!job)
		return;
	if (data && size)
	{
		job->data = static_cast<BYTE*>(malloc(size));
		if (!job->data)
		{
			free(job);
			return;
		}
		memcpy(job->data, data, size);
		job->size = size;
	}
	if (!web_on_main(web_files_on_main, job))
	{
		free(job->data);
		free(job);
	}
}

bool sdlClip::webOffer(const char* utf8, const BYTE* dib, size_t dibSize)
{
	std::scoped_lock web(s_web_lock);
	auto clip = s_web_clip;
	if (!clip || !clip->_ctx || !clip->_ctx->ClientFormatList)
		return false;
	std::vector<CLIPRDR_FORMAT> formats;
	{
		std::scoped_lock lock(clip->_lock);
		const std::string text = utf8 ? utf8 : "";
		if (!clip->_web_offers.offer(text, dib, dibSize))
			return true;
		clip->_web_local = text;
		clip->_web_local_dib.assign(dib, dib ? dib + dibSize : dib);
		clip->_web_local_files.clear();
		/* remember what we offered: the server may announce it back much later */
		if (!clip->_web_local.empty())
			clip->_web_recent.push_back(std::hash<std::string>{}(clip->_web_local));
		if (dib && dibSize)
			clip->_web_recent.push_back(std::hash<std::string_view>{}(
			    std::string_view(reinterpret_cast<const char*>(dib), dibSize)));
		while (clip->_web_recent.size() > 16)
			clip->_web_recent.pop_front();
		if (!clip->_web_local.empty())
		{
			formats.push_back({ CF_UNICODETEXT, nullptr });
			formats.push_back({ CF_TEXT, nullptr });
		}
		if (!clip->_web_local_dib.empty())
			formats.push_back({ CF_DIB, nullptr });
	}
	if (formats.empty())
		return false;
	CLIPRDR_FORMAT_LIST list = {};
	list.common.msgType = CB_FORMAT_LIST;
	list.numFormats = static_cast<UINT32>(formats.size());
	list.formats = formats.data();
	return clip->_ctx->ClientFormatList(clip->_ctx, &list) == CHANNEL_RC_OK;
}

bool sdlClip::webOfferFiles(const BYTE* list, size_t size)
{
	std::scoped_lock web(s_web_lock);
	auto clip = s_web_clip;
	if (!clip || !clip->_ctx || !clip->_ctx->ClientFormatList || !list || !size)
		return false;

	char name[] = "FileGroupDescriptorW";
	CLIPRDR_FORMAT format = {};
	{
		ClipboardLockGuard systemlock(clip->_system);
		std::scoped_lock lock(clip->_lock);
		clip->_web_local.clear();
		clip->_web_local_dib.clear();
		clip->_web_local_files.assign(list, list + size);
		format.formatId = ClipboardRegisterFormat(clip->_system, s_type_FileGroupDescriptorW);
		format.formatName = name;
	}
	CLIPRDR_FORMAT_LIST formats = {};
	formats.common.msgType = CB_FORMAT_LIST;
	formats.numFormats = 1;
	formats.formats = &format;
	return clip->_ctx->ClientFormatList(clip->_ctx, &formats) == CHANNEL_RC_OK;
}

bool sdlClip::webSendFileRequest(UINT32 streamId, UINT32 listIndex, UINT32 flags, UINT64 offset,
                                 UINT32 size)
{
	std::scoped_lock web(s_web_lock);
	auto clip = s_web_clip;
	if (!clip || !clip->_ctx || !clip->_ctx->ClientFileContentsRequest)
		return false;

	CLIPRDR_FILE_CONTENTS_REQUEST request = {};
	request.common.msgType = CB_FILECONTENTS_REQUEST;
	request.streamId = streamId;
	request.listIndex = listIndex;
	request.dwFlags = flags;
	request.nPositionLow = static_cast<UINT32>(offset & UINT32_MAX);
	request.nPositionHigh = static_cast<UINT32>(offset >> 32);
	request.cbRequested = size;
	return clip->_ctx->ClientFileContentsRequest(clip->_ctx, &request) == CHANNEL_RC_OK;
}

bool sdlClip::webSendFileResponse(UINT32 streamId, const BYTE* data, UINT32 size, bool ok)
{
	std::scoped_lock web(s_web_lock);
	auto clip = s_web_clip;
	if (!clip || !clip->_ctx || !clip->_ctx->ClientFileContentsResponse)
		return false;

	CLIPRDR_FILE_CONTENTS_RESPONSE response = {};
	response.common.msgType = CB_FILECONTENTS_RESPONSE;
	response.common.msgFlags = ok ? CB_RESPONSE_OK : CB_RESPONSE_FAIL;
	response.streamId = streamId;
	response.cbRequested = ok ? size : 0;
	response.requestedData = ok ? data : nullptr;
	return clip->_ctx->ClientFileContentsResponse(clip->_ctx, &response) == CHANNEL_RC_OK;
}

typedef struct
{
	UINT32 streamId;
	UINT32 listIndex;
	UINT32 flags;
	UINT32 offsetLow;
	UINT32 offsetHigh;
	UINT32 size;
} web_file_request_job;

static void web_file_request_on_main(void* arg)
{
	auto job = static_cast<web_file_request_job*>(arg);
	freerdp_web_clipboard_file_request_js(job->streamId, job->listIndex, job->flags, job->offsetLow,
	                                      job->offsetHigh, job->size);
	free(job);
}

UINT sdlClip::webReceiveFileRequest(WINPR_ATTR_UNUSED CliprdrClientContext* context,
                                    const CLIPRDR_FILE_CONTENTS_REQUEST* fileContentsRequest)
{
	WINPR_ASSERT(fileContentsRequest);

	auto job = static_cast<web_file_request_job*>(calloc(1, sizeof(web_file_request_job)));
	if (!job)
		return CHANNEL_RC_NO_MEMORY;
	job->streamId = fileContentsRequest->streamId;
	job->listIndex = fileContentsRequest->listIndex;
	job->flags = fileContentsRequest->dwFlags;
	job->offsetLow = fileContentsRequest->nPositionLow;
	job->offsetHigh = fileContentsRequest->nPositionHigh;
	job->size = fileContentsRequest->cbRequested;
	if (!web_on_main(web_file_request_on_main, job))
	{
		free(job);
		return ERROR_INTERNAL_ERROR;
	}
	return CHANNEL_RC_OK;
}

typedef struct
{
	UINT32 streamId;
	int ok;
	BYTE* data;
	UINT32 size;
} web_file_data_job;

static void web_file_data_on_main(void* arg)
{
	auto job = static_cast<web_file_data_job*>(arg);
	freerdp_web_clipboard_file_data_js(job->streamId, job->ok, job->data, job->size);
	free(job->data);
	free(job);
}

UINT sdlClip::webReceiveFileResponse(WINPR_ATTR_UNUSED CliprdrClientContext* context,
                                     const CLIPRDR_FILE_CONTENTS_RESPONSE* fileContentsResponse)
{
	WINPR_ASSERT(fileContentsResponse);

	auto job = static_cast<web_file_data_job*>(calloc(1, sizeof(web_file_data_job)));
	if (!job)
		return CHANNEL_RC_NO_MEMORY;
	job->streamId = fileContentsResponse->streamId;
	job->ok = (fileContentsResponse->common.msgFlags & CB_RESPONSE_OK) != 0;
	if (job->ok && fileContentsResponse->requestedData && fileContentsResponse->cbRequested)
	{
		job->data = static_cast<BYTE*>(malloc(fileContentsResponse->cbRequested));
		if (!job->data)
		{
			free(job);
			return CHANNEL_RC_NO_MEMORY;
		}
		memcpy(job->data, fileContentsResponse->requestedData, fileContentsResponse->cbRequested);
		job->size = fileContentsResponse->cbRequested;
	}
	if (!web_on_main(web_file_data_on_main, job))
	{
		free(job->data);
		free(job);
		return ERROR_INTERNAL_ERROR;
	}
	return CHANNEL_RC_OK;
}

bool sdlClip::webRequestServerText()
{
	bool has_text = false;
	bool has_dib = false;
	UINT32 png_id = 0;
	UINT32 files_id = 0;
	std::scoped_lock lock(_lock);
	for (const auto& f : _serverFormats)
	{
		if (f.formatName() && (strcmp(f.formatName(), s_type_FileGroupDescriptorW) == 0))
			files_id = f.formatId();
		has_text |= (f.formatId() == CF_UNICODETEXT);
		has_dib |= (f.formatId() == CF_DIB);
		/* GNOME Remote Desktop announces a PNG-only clipboard as "image/png" alone */
		if (f.formatName() && (strcmp(f.formatName(), s_mime_png) == 0))
			png_id = f.formatId();
	}
	/* the files the page last offered to save are gone from the session's clipboard */
	if (!files_id)
		web_files(nullptr, 0);
	if (!has_text && !has_dib && !png_id && !files_id)
		return false;
	/* Keep the browser data for now: servers often announce our own offer back (an echo, e.g.
	 * GNOME's clipboard handling). Clearing it here left nothing to answer the following data
	 * request with. webTakeDataResponse() compares and only then hands over ownership. */
	bool ok = true;
	if (has_text)
		ok &= (SendDataRequest(CF_UNICODETEXT, s_web_mime_text) == CHANNEL_RC_OK);
	if (has_dib)
		ok &= (SendDataRequest(CF_DIB, s_web_mime_dib) == CHANNEL_RC_OK);
	else if (png_id) /* browsers write PNG anyway: take it as it is */
		ok &= (SendDataRequest(png_id, s_web_mime_png) == CHANNEL_RC_OK);
	if (files_id) /* only the list: the page fetches the contents when it saves them */
		ok &= (SendDataRequest(files_id, s_web_mime_files) == CHANNEL_RC_OK);
	return ok;
}

bool sdlClip::webTakeDataResponse(const CLIPRDR_FORMAT_DATA_RESPONSE* response)
{
	std::string kind;
	{
		std::scoped_lock lock(_lock);
		if (_request_queue.empty())
			return false;
		kind = _request_queue.front().mime();
		if ((kind != s_web_mime_text) && (kind != s_web_mime_dib) && (kind != s_web_mime_png) &&
		    (kind != s_web_mime_files))
			return false;
		_request_queue.pop();
	}

	if (!(response->common.msgFlags & CB_RESPONSE_OK) || !response->requestedFormatData)
		return true;
	const BYTE* data = response->requestedFormatData;
	const size_t size = response->common.dataLen;
	if (kind == s_web_mime_files)
	{
		{
			std::scoped_lock lock(_lock);
			_web_local_files.clear();
		}
		web_files(data, size);
	}
	else if (kind == s_web_mime_text)
	{
		char* utf8 = ConvertWCharNToUtf8Alloc(reinterpret_cast<const WCHAR*>(data),
		                                      size / sizeof(WCHAR), nullptr);
		if (!utf8)
			return true;
		{
			std::scoped_lock lock(_lock);
			const auto hv = std::hash<std::string>{}(std::string(utf8));
			if (std::find(_web_recent.begin(), _web_recent.end(), hv) != _web_recent.end())
			{
				free(utf8); /* one of our own offers announced back: keep serving ours */
				return true;
			}
			_web_local.clear(); /* new content from the server: it owns the clipboard now */
			_web_local_dib.clear();
			_web_offers.serverSentText(utf8);
			_web_local_files.clear();
		}
		web_write(utf8, nullptr, 0);
	}
	else if ((kind == s_web_mime_png) ? (size > 8)
	                                  : (size > 40)) /* PNG signature, BITMAPINFOHEADER */
	{
		{
			std::scoped_lock lock(_lock);
			const auto hv = std::hash<std::string_view>{}(
			    std::string_view(reinterpret_cast<const char*>(data), size));
			if (std::find(_web_recent.begin(), _web_recent.end(), hv) != _web_recent.end())
				return true; /* one of our own images announced back */
			_web_local.clear();
			_web_local_dib.clear();
			_web_offers.serverSentImage();
			_web_local_files.clear();
		}
		auto copy = static_cast<BYTE*>(malloc(size));
		if (copy)
		{
			memcpy(copy, data, size);
			web_write(nullptr, copy, size, kind == s_web_mime_png);
		}
	}
	return true;
}

bool sdlClip::webAnswerDataRequest(const CLIPRDR_FORMAT_DATA_REQUEST* request)
{
	std::string text;
	std::vector<BYTE> dib;
	std::vector<BYTE> files;
	UINT32 fileId = 0;
	{
		ClipboardLockGuard systemlock(_system);
		std::scoped_lock lock(_lock);
		if (_web_local.empty() && _web_local_dib.empty() && _web_local_files.empty())
			return false;
		text = _web_local;
		dib = _web_local_dib;
		files = _web_local_files;
		fileId = ClipboardRegisterFormat(_system, s_type_FileGroupDescriptorW);
	}
	if (!files.empty() && (request->requestedFormatId == fileId))
	{
		std::ignore = SendDataResponse(files.data(), files.size());
		return true;
	}
	switch (request->requestedFormatId)
	{
		case CF_UNICODETEXT:
		{
			if (text.empty())
				return false;
			WCHAR* wstr = ConvertUtf8NToWCharAlloc(text.c_str(), text.size() + 1, nullptr);
			if (!wstr)
				return false;
			/* UTF-16 including the terminating NUL, as CF_UNICODETEXT requires */
			std::ignore = SendDataResponse(reinterpret_cast<const BYTE*>(wstr),
			                               (_wcslen(wstr) + 1) * sizeof(WCHAR));
			free(wstr);
			return true;
		}
		case CF_TEXT:
			if (text.empty())
				return false;
			std::ignore =
			    SendDataResponse(reinterpret_cast<const BYTE*>(text.c_str()), text.size() + 1);
			return true;
		case CF_DIB:
			if (dib.empty())
				return false;
			std::ignore = SendDataResponse(dib.data(), dib.size());
			return true;
		default:
			return false;
	}
}

/* Called by the page on the main browser thread. That thread also runs FreeRDP's main loop
 * under Asyncify: when it is suspended in the middle of a transport write (e.g. waiting inside
 * a TLS write), calling into the channel from here would re-enter the same TLS connection on the
 * same thread; the transport lock does not stop that (same owner), the records interleave and
 * the server fails the connection with "bad record mac". So copy the data and send the format
 * list from a separate thread. */
typedef struct
{
	char* text;
	BYTE* dib;
	size_t size;
} web_offer_job;

static void* web_offer_thread(void* arg)
{
	auto job = static_cast<web_offer_job*>(arg);
	std::ignore = sdlClip::webOffer(job->text, job->dib, job->size);
	free(job->text);
	free(job->dib);
	free(job);
	return nullptr;
}

/* As freerdp_web_clipboard_offer(): each of these leaves the main browser thread first */
typedef struct
{
	int kind;
	UINT32 streamId;
	UINT32 listIndex;
	UINT32 flags;
	UINT64 offset;
	UINT32 requested;
	int ok;
	BYTE* data;
	size_t size;
} web_file_job;

enum
{
	WEB_FILE_OFFER,
	WEB_FILE_REQUEST,
	WEB_FILE_RESPONSE
};

static void* web_file_thread(void* arg)
{
	auto job = static_cast<web_file_job*>(arg);
	switch (job->kind)
	{
		case WEB_FILE_OFFER:
			std::ignore = sdlClip::webOfferFiles(job->data, job->size);
			break;
		case WEB_FILE_REQUEST:
			std::ignore = sdlClip::webSendFileRequest(job->streamId, job->listIndex, job->flags,
			                                          job->offset, job->requested);
			break;
		default:
			std::ignore = sdlClip::webSendFileResponse(
			    job->streamId, job->data, static_cast<UINT32>(job->size), job->ok != 0);
			break;
	}
	free(job->data);
	free(job);
	return nullptr;
}

static int web_file_start(web_file_job* job, const BYTE* data, size_t size)
{
	{
		std::scoped_lock web(s_web_lock);
		if (!s_web_clip)
		{
			free(job);
			return 0;
		}
	}
	if (data && size)
	{
		job->data = static_cast<BYTE*>(malloc(size));
		if (!job->data)
		{
			free(job);
			return 0;
		}
		memcpy(job->data, data, size);
		job->size = size;
	}
	pthread_t tid = {};
	if (pthread_create(&tid, nullptr, web_file_thread, job) != 0)
	{
		free(job->data);
		free(job);
		return 0;
	}
	pthread_detach(tid);
	return 1;
}

/* 1 the server takes files, 0 it does not, -1 not known yet. A server that sent no
 * capabilities before it was ready has none to offer. */
extern "C" EMSCRIPTEN_KEEPALIVE int freerdp_web_clipboard_server_files(void)
{
	return s_web_server_files.load();
}

extern "C" EMSCRIPTEN_KEEPALIVE int freerdp_web_clipboard_offer_files(const BYTE* list, size_t size)
{
	auto job = static_cast<web_file_job*>(calloc(1, sizeof(web_file_job)));
	if (!job)
		return 0;
	job->kind = WEB_FILE_OFFER;
	return web_file_start(job, list, size);
}

extern "C" EMSCRIPTEN_KEEPALIVE int freerdp_web_clipboard_file_answer(UINT32 streamId, int ok,
                                                                      const BYTE* data, size_t size)
{
	auto job = static_cast<web_file_job*>(calloc(1, sizeof(web_file_job)));
	if (!job)
		return 0;
	job->kind = WEB_FILE_RESPONSE;
	job->streamId = streamId;
	job->ok = ok;
	return web_file_start(job, data, size);
}

extern "C" EMSCRIPTEN_KEEPALIVE int freerdp_web_clipboard_file_fetch(UINT32 streamId,
                                                                     UINT32 listIndex, UINT32 flags,
                                                                     UINT32 offsetLow,
                                                                     UINT32 offsetHigh, UINT32 size)
{
	auto job = static_cast<web_file_job*>(calloc(1, sizeof(web_file_job)));
	if (!job)
		return 0;
	job->kind = WEB_FILE_REQUEST;
	job->streamId = streamId;
	job->listIndex = listIndex;
	job->flags = flags;
	job->offset = (static_cast<UINT64>(offsetHigh) << 32) | offsetLow;
	job->requested = size;
	return web_file_start(job, nullptr, 0);
}

extern "C" EMSCRIPTEN_KEEPALIVE int freerdp_web_clipboard_offer(const char* utf8, const BYTE* dib,
                                                                size_t dibSize)
{
	{
		std::scoped_lock web(s_web_lock);
		if (!s_web_clip)
			return 0;
	}
	auto job = static_cast<web_offer_job*>(calloc(1, sizeof(web_offer_job)));
	if (!job)
		return 0;
	job->text = utf8 ? _strdup(utf8) : nullptr;
	if (dib && dibSize)
	{
		job->dib = static_cast<BYTE*>(malloc(dibSize));
		if (job->dib)
		{
			memcpy(job->dib, dib, dibSize);
			job->size = dibSize;
		}
	}
	pthread_t tid = {};
	if (pthread_create(&tid, nullptr, web_offer_thread, job) != 0)
	{
		free(job->text);
		free(job->dib);
		free(job);
		return 0;
	}
	pthread_detach(tid);
	return 1;
}
#endif
