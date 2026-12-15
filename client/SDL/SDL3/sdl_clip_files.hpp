/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: files copied through the clipboard where the platform has no file clipboard (iOS)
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
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <winpr/shell.h>
#include <winpr/wtypes.h>

#include <freerdp/client/client_cliprdr_file.h>

#include "sdl_shell_model.hpp"

/* The app picks files to send and a folder to save to, all else is here: the names, what was
 * copied, what the bar says. No SDL and no UIKit, so it is tested anywhere. Times are
 * milliseconds of any steady clock. */
namespace sdl::files
{
	/** A file of the server's list */
	struct Entry
	{
		uint32_t index = 0; /* its place in the server's list */
		std::string name;   /* safe to use here: one name, never a path */
		uint64_t size = 0;  /* 0 when the server did not say */
		FILEDESCRIPTORW descriptor = {};
	};

	struct Offer
	{
		UINT32 generation = 0; /* cliprdr_file_context_download_generation() of the list */
		std::vector<Entry> files;
		size_t folders = 0;  /* left out: folders at the top, with all that is in them */
		size_t unusable = 0; /* left out: no name a file can have here */
		uint64_t total = 0;
	};

	/** The server's FileGroupDescriptorW */
	[[nodiscard]] Offer parseOffer(const BYTE* data, size_t size);

	/** A name from the server for a file here. The server is not trusted: anything that is not one
	 * plain name (a path, a parent folder, a drive with a path, control characters) is refused,
	 * "". A name too long for the file system keeps its end (".pdf"). */
	[[nodiscard]] std::string localName(const std::string& name);

	/** "report.pdf", 2 -> "report (2).pdf" */
	[[nodiscard]] std::string numbered(const std::string& name, unsigned number);

	/** The names the server gets for these files: what Windows refuses in a name becomes "_" (one
	 * such name would fail the whole list), the same name twice gets a number */
	[[nodiscard]] std::vector<std::string> remoteNames(const std::vector<std::string>& names);

	/** text/uri-list of these absolute paths */
	[[nodiscard]] std::string uriList(const std::vector<std::string>& paths);

	/** "0 KB", "12 KB", "3.4 MB", "1.2 GB" */
	[[nodiscard]] std::string sizeText(uint64_t size);

	enum class End
	{
		Done,
		Cancelled,
		Changed, /* something else was copied on the server */
		Refused, /* the server did not give the contents */
		Lost,    /* the connection */
		NoSpace,
		NotWritten
	};

	struct Result
	{
		End end = End::Done;
		size_t saved = 0; /* whole files in the folder */
	};

	enum class Place
	{
		Ok,
		Taken, /* a file of that name is there */
		Failed
	};

	/** What saving needs from the platform */
	struct Platform
	{
		using Progress = std::function<void(uint64_t done)>;
		/** download a file to a path in the app's own folder */
		std::function<CLIPRDR_FILE_DOWNLOAD_RESULT(const Entry& file, const std::string& path,
		                                           const Progress& progress)>
		    fetch;
		/** bytes the app may still write, nothing when unknown */
		std::function<std::optional<uint64_t>()> space;
		/** move a whole file into the user's folder under this name, never over another one */
		std::function<Place(const std::string& path, const std::string& name)> place;
	};

	/** Saves the files, each one first whole in \p workDir, then moved: the user's folder never
	 * has a part of a file. It blocks. */
	[[nodiscard]] Result save(const Offer& offer, const std::string& workDir,
	                          const Platform& platform,
	                          const std::function<void(uint64_t done)>& progress);

	/** The bar over the session */
	struct Bar
	{
		enum class Button
		{
			None,
			Cancel,
			Save
		};
		bool visible = false;
		std::string text;
		Button button = Button::None;
		std::string buttonText;
		std::optional<float> progress; /* 0 ... 1 */

		[[nodiscard]] bool operator==(const Bar& other) const;
	};

	/** What is being copied, in both directions, and what the bar says of it. Any thread. */
	class Copies
	{
	  public:
		/* phone -> server */

		/** these files were offered to the server, in the order of its list; \p jpeg: photos that
		 * iOS made JPEG files of, which is said once */
		void picked(const std::vector<Entry>& files, uint64_t now, bool jpeg = false);
		/** the server asks for a piece: false to refuse it (after a cancel) */
		[[nodiscard]] bool asked(uint32_t index, uint64_t offset, uint64_t size, uint64_t now);

		/* server -> phone */

		/** false when it is the list of the files picked here: servers announce what they got
		 * from us as their own, which is nothing to save */
		[[nodiscard]] bool offered(Offer offer, uint64_t now);
		/** the server's clipboard changed: the earlier offer is worth nothing */
		void offerGone();
		/** the files that can be saved now */
		[[nodiscard]] std::optional<Offer> offer() const;
		/** the user chose to save: false when something is being saved or nothing can be */
		[[nodiscard]] bool startSaving(uint64_t now);
		void progress(uint64_t done);
		void saved(const Result& result, uint64_t now);

		/* both */

		/** stops what the bar shows the progress of; true when that is the saving (the caller ends
		 * the download) */
		[[nodiscard]] bool cancel(uint64_t now);
		/** files are being copied, either way: what the bar shows the progress of */
		[[nodiscard]] bool busy(uint64_t now) const;
		void connectionLost(uint64_t now);
		/** a line of its own, e.g. "This host doesn't take files" (a text() key),
		 * until the next one when \p stay */
		void say(const std::string& key, const std::string& name, uint64_t now, bool stay = false);
		/** the line say() left goes */
		void quiet();
		[[nodiscard]] Bar bar(shell::Lang lang, uint64_t now) const;
		/** what the end of the session left unfinished, for where the bar is no more */
		[[nodiscard]] std::string lastWord(shell::Lang lang, uint64_t now) const;

	  private:
		struct Line
		{
			std::string key;
			size_t files = 0;
			size_t of = 0;
			std::string name;
			uint64_t until = 0;
			bool jpeg = false;
		};
		[[nodiscard]] static std::string lineText(const Line& line, shell::Lang lang);
		void sayLocked(Line line, uint64_t now);

		mutable std::mutex _lock;
		/* to the server */
		std::vector<std::pair<std::string, uint64_t>> _picked; /* names and sizes, sorted */
		std::vector<uint64_t> _sizes;
		std::vector<uint64_t> _given; /* of each file, up to where the server read */
		bool _refuse = false;
		bool _sent = false;
		uint64_t _lastAsked = 0; /* 0: nothing asked yet, or long ago */
		/* from the server */
		std::optional<Offer> _offer;
		uint64_t _offerUntil = 0;
		bool _saving = false;
		bool _replaced = false; /* by files picked here, while saving */
		size_t _savingCount = 0;
		uint64_t _savingTotal = 0;
		uint64_t _savingDone = 0;

		Line _line;
		bool _jpegSaid = false;
		Line _lost; /* what the end of the connection stopped, until its time */
	};

	/** The words of the bar and the menu; English is the key */
	[[nodiscard]] std::string text(const std::string& english, shell::Lang lang);
	/** "1 file", "3 files" */
	[[nodiscard]] std::string filesText(size_t count, shell::Lang lang);
} // namespace sdl::files
