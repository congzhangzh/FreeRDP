/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client clipboard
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

#pragma once

#include <memory>
#include <utility>
#include <vector>
#include <atomic>
#include <queue>
#include <deque>
#include <map>

#include <winpr/wtypes.h>
#include <freerdp/freerdp.h>
#include <freerdp/client/client_cliprdr_file.h>
#include <SDL3/SDL.h>

#include "sdl_types.hpp"
#include "sdl_utils.hpp"
#include "sdl_web_clip_offers.hpp"
#include "sdl_clip_requests.hpp"
#if defined(SDL_PLATFORM_MACOS)
#include "sdl_clip_mac.hpp"
#endif
#include "sdl_clip_phone.hpp"
#if defined(_WIN32)
#include "sdl_win32_clip.hpp"
#endif
#if defined(WITH_SDL_CLIP_FILES)
#include <thread>

#include "sdl_clip_files.hpp"
#endif

/** @brief a clipboard format request */
class ClipRequest
{
  public:
	ClipRequest(UINT32 format, const std::string& mime);
	ClipRequest(const ClipRequest& other) = default;
	ClipRequest(ClipRequest&& other) = default;
	~ClipRequest() = default;

	ClipRequest& operator=(const ClipRequest& other) = delete;
	ClipRequest& operator=(ClipRequest&& other) = delete;

	[[nodiscard]] uint32_t format() const;
	[[nodiscard]] std::string formatstr() const;
	[[nodiscard]] std::string mime() const;
	[[nodiscard]] ClipRequestTypes& types();
	[[nodiscard]] bool success() const;
	void setSuccess(bool status);

  private:
	uint32_t _format;
	ClipRequestTypes _types;
	bool _success;
};

class CliprdrFormat
{
  public:
	CliprdrFormat(uint32_t formatID, const char* formatName);

	[[nodiscard]] uint32_t formatId() const;
	[[nodiscard]] const char* formatName() const;

  private:
	uint32_t _formatID;
	std::string _formatName;
};

/** @brief object that handles clipboard context for the SDL3 client */
class sdlClip
{
  public:
	explicit sdlClip(SdlContext* sdl);
	virtual ~sdlClip();

	sdlClip(const sdlClip&) = delete;
	sdlClip(sdlClip&&) = delete;

	sdlClip& operator=(const sdlClip&) = delete;
	sdlClip& operator=(sdlClip&&) = delete;

	[[nodiscard]] bool init(CliprdrClientContext* clip);
	[[nodiscard]] bool uninit(CliprdrClientContext* clip);

	[[nodiscard]] bool handleEvent(const SDL_ClipboardEvent& ev);

	/* Answers the queued server CB_FORMAT_DATA_REQUESTs. Runs on the SDL main thread: the SDL
	 * clipboard API is main-thread only, and ReceiveFormatDataRequest only queues them. */
	void handleDataRequests();
#if defined(SDL_PLATFORM_MACOS)
	/** Data that came too late for the paste that asked for it goes into the offer it belongs to,
	 *  for the next paste. Main thread. */
	void giveLate();
#endif
#if defined(__EMSCRIPTEN__)
	/* SDL3 has no clipboard driver for the browser: the page exchanges text with the
	 * browser clipboard and these functions connect it to the cliprdr channel. */
	[[nodiscard]] static bool webOffer(const char* utf8, const BYTE* dib, size_t dibSize);
	/* The page owns the files: it builds the CLIPRDR_FILELIST and serves each FileContents
	 * request itself, as only the main browser thread can read a File. */
	[[nodiscard]] static bool webOfferFiles(const BYTE* list, size_t size);
	[[nodiscard]] static bool webSendFileRequest(UINT32 streamId, UINT32 listIndex, UINT32 flags,
	                                             UINT64 offset, UINT32 size);
	[[nodiscard]] static bool webSendFileResponse(UINT32 streamId, const BYTE* data, UINT32 size,
	                                              bool ok);

  private:
	[[nodiscard]] static UINT
	webReceiveFileRequest(CliprdrClientContext* context,
	                      const CLIPRDR_FILE_CONTENTS_REQUEST* fileContentsRequest);
	[[nodiscard]] static UINT
	webReceiveFileResponse(CliprdrClientContext* context,
	                       const CLIPRDR_FILE_CONTENTS_RESPONSE* fileContentsResponse);
	[[nodiscard]] bool webRequestServerText();
	[[nodiscard]] bool webAnswerDataRequest(const CLIPRDR_FORMAT_DATA_REQUEST* request);
	[[nodiscard]] bool webTakeDataResponse(const CLIPRDR_FORMAT_DATA_RESPONSE* response);
	std::string _web_local;             /* text from the browser clipboard, offered to the server */
	std::vector<BYTE> _web_local_dib;   /* image from the browser clipboard as CF_DIB */
	std::vector<BYTE> _web_local_files; /* CLIPRDR_FILELIST of the files dropped on the page */
	std::deque<size_t> _web_recent;     /* hashes of recent offers, to recognise late echoes */
	SdlWebClipOffers _web_offers;
#endif

  private:
	[[nodiscard]] UINT SendClientCapabilities();
	void clearServerFormats();
	[[nodiscard]] UINT SendFormatListResponse(BOOL status);
	[[nodiscard]] UINT SendDataResponse(const BYTE* data, size_t size);
	[[nodiscard]] UINT SendDataRequest(uint32_t formatID, const std::string& mime,
	                                   ClipRequestQueue<ClipRequest>::Id* id = nullptr);

	[[nodiscard]] std::string getServerFormat(uint32_t id);
	[[nodiscard]] uint32_t serverIdForMime(const std::string& mime);

	[[nodiscard]] bool contains(const char** mime_types, Sint32 count);
	[[nodiscard]] bool ownsClipboard() const;
	/** The mime types on the local clipboard, this session's own (the server's copy) included */
	[[nodiscard]] std::vector<std::string> localTypes() const;

	[[nodiscard]] static UINT MonitorReady(CliprdrClientContext* context,
	                                       const CLIPRDR_MONITOR_READY* monitorReady);

	[[nodiscard]] static UINT ReceiveServerCapabilities(CliprdrClientContext* context,
	                                                    const CLIPRDR_CAPABILITIES* capabilities);
	[[nodiscard]] static UINT ReceiveServerFormatList(CliprdrClientContext* context,
	                                                  const CLIPRDR_FORMAT_LIST* formatList);
	[[nodiscard]] static UINT
	ReceiveFormatListResponse(CliprdrClientContext* context,
	                          const CLIPRDR_FORMAT_LIST_RESPONSE* formatListResponse);
	[[nodiscard]] std::shared_ptr<BYTE> getLocalData(uint32_t formatId, uint32_t& len);
	[[nodiscard]] static UINT
	ReceiveFormatDataRequest(CliprdrClientContext* context,
	                         const CLIPRDR_FORMAT_DATA_REQUEST* formatDataRequest);
	[[nodiscard]] static UINT
	ReceiveFormatDataResponse(CliprdrClientContext* context,
	                          const CLIPRDR_FORMAT_DATA_RESPONSE* formatDataResponse);

	[[nodiscard]] static const void* SDLCALL ClipDataCb(void* userdata, const char* mime_type,
	                                                    size_t* size);
	static void SDLCALL ClipCleanCb(void* userdata);

	enum class How
	{
		Here, /* only what has arrived */
		Ask,  /* asks the server, does not wait: the answer is kept, see answerArrived() */
		Wait  /* asks the server and waits for the answer */
	};
	enum class Fetched
	{
		Data,
		None,
		Later /* not yet, the answer may still come */
	};
	[[nodiscard]] Fetched fetch(const char* mime_type, How how, std::shared_ptr<void>& data,
	                            size_t& size);
	void answerArrived(const std::string& mime);
	/* these four are called with the locks held */
	/** the paste that asked for \p asked gets nothing now, its data may still come */
	[[nodiscard]] Fetched later(const std::string& asked);
	[[nodiscard]] bool cacheFromSystem(const std::string& mime);
	void tellWaiting();
	void endWaiting();
	/** Until there is news (tellWaiting()), at most @p ms
	 *  @return false when the session ends */
	[[nodiscard]] bool waitForNews(uint64_t seen, uint64_t ms);

	[[nodiscard]] static bool mime_is_file(const std::string& mime);
	[[nodiscard]] static bool mime_is_text(const std::string& mime);
	[[nodiscard]] static bool mime_is_utf8(const std::string& mime);
	[[nodiscard]] static bool mime_is_image(const std::string& mime);
	[[nodiscard]] static bool mime_is_bmp(const std::string& mime);
	[[nodiscard]] static bool mime_is_html(const std::string& mime);

	SdlContext* _sdl = nullptr;
	CliprdrFileContext* _file = nullptr;
	CliprdrClientContext* _ctx = nullptr;
	wLog* _log = nullptr;
	wClipboard* _system = nullptr;
	std::atomic<bool> _sync = false;
	HANDLE _event = nullptr;         /* news for who waits in fetch(): look again */
	std::atomic<uint64_t> _news = 0; /* the same, counted */
	/* counts what ends a wait for data nobody can give any more: a newer copy, the connection is
	 * gone. Guarded by _lock */
	uint64_t _ends = 0;
	bool _closing = false; /* guarded by _lock */
#if defined(_WIN32)
	std::unique_ptr<SdlWin32Clip> _win32;
#endif
	Uint64 _last_timestamp = 0;
#if defined(SDL_PLATFORM_IOS)
	PhoneClipboard _phone; /* main thread */
#endif
#if defined(SDL_PLATFORM_MACOS)
	ClipUnpasted _unpasted; /* guarded by _lock */
	int64_t _offered = -1;  /* the pasteboard's number of SDL's offer, main thread */
#endif

	std::vector<CliprdrFormat> _serverFormats;
	CriticalSection _lock;

	ClipRequestQueue<ClipRequest> _request_queue;

	struct cache_entry
	{
		cache_entry(size_t len, std::shared_ptr<void> p) : size(len), ptr(std::move(p))
		{
		}

		size_t size;
		std::shared_ptr<void> ptr;
	};
	std::map<std::string, cache_entry> _cache_data;
	/* what ClipDataCb gave last: SDL still copies it when a newer offer clears the cache */
	std::shared_ptr<void> _given;
	/* mime types of the latest server format list, not yet handed to SDL (guarded by _lock) */
	std::vector<std::string> _current_mimetypes;
	/* guarded by _lock: server data requests not answered yet, and how many local applications
	 * are reading our offer of server data and wait for the server in fetch() */
	std::deque<uint32_t> _server_requests;
	size_t _reading_server = 0;
	std::string _uuid;
	std::string _mime_uuid;

#if defined(WITH_SDL_CLIP_FILES)
	/* The platform has no file clipboard (iOS): the app picks the files to send and the folder
	 * to save to. All of it is called on the main thread. */
  public:
	/** The running session's, nullptr without one */
	[[nodiscard]] static sdlClip* current();
	/** the user sees this session now: the files are its */
	void makeCurrent();

	[[nodiscard]] sdl::files::Copies& copies();
	/** the server said that it takes part in copying files */
	[[nodiscard]] bool takesFiles();
	/** and files of 2 GB and more */
	[[nodiscard]] bool takesHugeFiles();
	/** the channel is there: the user's "Clipboard" switch is on */
	[[nodiscard]] bool isConnected();
	/** Offer files to the server, whose name in \p paths is the one the server gets. They must
	 *  stay until the next offer or the end of the session.
	 *  @return false when the channel is not ready */
	[[nodiscard]] bool offerFiles(const std::vector<sdl::files::Entry>& files,
	                              const std::vector<std::string>& paths, bool jpeg);
	/** Save what the server offers, on a thread of its own: \p space and \p place are called
	 *  there and must not wait for the main thread. \p done is called last, there too.
	 *  @return false when there is nothing to save, or a save is running: then nothing is called */
	[[nodiscard]] bool saveFiles(
	    const std::string& workDir, std::function<std::optional<uint64_t>()> space,
	    std::function<sdl::files::Place(const std::string& path, const std::string& name)> place,
	    std::function<void()> done);
	/** The bar's Cancel */
	void cancelFiles();

  private:
	void requestFileList();
	[[nodiscard]] bool takeFileList(const CLIPRDR_FORMAT_DATA_RESPONSE* response);

	sdl::files::Copies _copies;
	std::string _local_files;     /* text/uri-list of the files offered, guarded by _lock */
	UINT32 _files_generation = 0; /* of the list that was asked for, guarded by _lock */
	HANDLE _save_cancel = nullptr;
	std::thread _save;
#endif
};
