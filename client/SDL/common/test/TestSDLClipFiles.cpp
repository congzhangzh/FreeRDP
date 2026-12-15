/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Unit test for the files the SDL client copies by itself (iOS)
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

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>

#include <winpr/string.h>

#include <freerdp/channels/cliprdr.h>
#include <freerdp/utils/cliprdr_utils.h>

#include "../../SDL3/sdl_clip_files.hpp"

using namespace sdl::files;
using sdl::shell::Lang;
namespace fs = std::filesystem;

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return false;                                                    \
		}                                                                    \
	} while (0)

struct Remote
{
	const char* name;
	uint64_t size;
	bool directory;
};

static Offer offerOf(const std::vector<Remote>& files)
{
	std::vector<FILEDESCRIPTORW> list;
	for (const auto& file : files)
	{
		FILEDESCRIPTORW d = {};
		d.dwFlags = FD_ATTRIBUTES | FD_FILESIZE;
		d.dwFileAttributes = file.directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
		d.nFileSizeLow = static_cast<DWORD>(file.size & UINT32_MAX);
		d.nFileSizeHigh = static_cast<DWORD>(file.size >> 32);
		(void)ConvertUtf8ToWChar(file.name, d.cFileName, ARRAYSIZE(d.cFileName));
		list.push_back(d);
	}
	BYTE* data = nullptr;
	UINT32 size = 0;
	Offer out;
	if (cliprdr_serialize_file_list_ex(CB_STREAM_FILECLIP_ENABLED | CB_HUGE_FILE_SUPPORT_ENABLED,
	                                   list.data(), static_cast<UINT32>(list.size()), &data,
	                                   &size) == 0)
		out = parseOffer(data, size);
	free(data);
	return out;
}

static bool testNames()
{
	/* unchanged: other scripts, emoji, spaces, what only Windows minds */
	for (const std::string name :
	     { "report.pdf", "照片 一.jpg", "写真（春）.heic", "été à Noël.txt", "😀 party.mov",
	       ".profile", "C:", "a:b.txt", "...", "a..b", "name." })
		CHECK(localName(name) == name);

	/* never a path, whatever the server writes */
	for (const std::string name :
	     { "", ".", "..", "../x", "..\\x", "/etc/passwd", "\\\\host\\share", "C:\\x", "C:/x", "a/b",
	       "a\\b", "a\\..\\..\\b", "a/../../b", "x\ny", "x\x01y", "x\x7Fy", "./x", "..\\" })
		CHECK(localName(name).empty());

	/* a long name keeps its extension and whole characters */
	std::string name;
	for (size_t x = 0; x < 200; x++)
		name += "照";
	const auto local = localName(name + ".jpeg");
	CHECK(local.size() <= 255);
	CHECK(local.size() > 245);
	CHECK(local.substr(local.size() - 5) == ".jpeg");
	CHECK((local.size() - 5) % 3 == 0);
	CHECK(numbered(local, 12).size() <= 255);

	CHECK(numbered("report.pdf", 1) == "report (1).pdf");
	CHECK(numbered("README", 2) == "README (2)");
	CHECK(numbered(".profile", 1) == ".profile (1)");
	return true;
}

static bool testRemoteNames()
{
	using Names = std::vector<std::string>;
	CHECK(remoteNames({ "照片.jpg", "été.txt", "😀.png" }) ==
	      (Names{ "照片.jpg", "été.txt", "😀.png" }));
	CHECK(remoteNames({ "a.txt", "a.txt", "A.TXT" }) ==
	      (Names{ "a.txt", "a (1).txt", "A (2).TXT" }));
	/* the numbered name is taken already */
	CHECK(remoteNames({ "a (1).txt", "a.txt", "a.txt" }) ==
	      (Names{ "a (1).txt", "a.txt", "a (2).txt" }));
	CHECK(remoteNames({ "10:30?.png", "CON", "nul.txt", "com1", "end. " }) ==
	      (Names{ "10_30_.png", "_CON", "_nul.txt", "_com1", "end" }));
	CHECK(remoteNames({ "console.log", "" }) == (Names{ "console.log", "_" }));
	return true;
}

static bool testUriList()
{
	CHECK(uriList({ "/tmp/a b%#?.txt", "/tmp/照" }) ==
	      "file:///tmp/a%20b%25%23%3F.txt\r\nfile:///tmp/%E7%85%A7\r\n");
	CHECK(sizeText(0) == "0 KB");
	CHECK(sizeText(1) == "1 KB");
	CHECK(sizeText(120ULL * 1000 * 1000) == "120.0 MB");
	CHECK(sizeText(1200ULL * 1000 * 1000) == "1.2 GB");
	return true;
}

static bool testOffer()
{
	const auto offer = offerOf({ { "a.txt", 5, false },
	                             { "dir", 0, true },
	                             { "dir\\b.txt", 7, false },
	                             { "dir\\sub", 0, true },
	                             { "C:/evil.txt", 1, false },
	                             { "\\evil.txt", 1, false },
	                             { "/etc/passwd", 1, false },
	                             { "照片.jpg", 5000000000ULL, false } });
	CHECK(offer.files.size() == 2);
	CHECK((offer.files[0].index == 0) && (offer.files[0].name == "a.txt"));
	CHECK((offer.files[1].index == 7) && (offer.files[1].name == "照片.jpg"));
	CHECK(offer.files[1].size == 5000000000ULL);
	CHECK(offer.total == 5000000005ULL);
	CHECK(offer.folders == 1);
	CHECK(offer.unusable == 3);

	/* a way out of the folder: the list is refused as a whole, and that is said */
	for (const char* name : { "..", "..\\evil.txt", "dir\\..\\..\\evil.txt", "../evil.txt" })
	{
		const auto bad = offerOf({ { "a.txt", 5, false }, { name, 1, false } });
		CHECK(bad.files.empty() && (bad.unusable > 0));
	}

	/* a server that lists the files in a folder without the folder */
	CHECK(offerOf({ { "dir\\b.txt", 7, false } }).folders == 1);

	const BYTE garbage[7] = { 0xFF, 0xFF, 0xFF, 0xFF, 1, 2, 3 };
	CHECK(parseOffer(garbage, sizeof(garbage)).files.empty());
	CHECK(parseOffer(garbage, sizeof(garbage)).unusable > 0);
	CHECK(parseOffer(nullptr, 0).files.empty());
	return true;
}

/* The platform of the tests: folders below a temporary one */
struct Folders
{
	fs::path work;
	fs::path user;
	std::optional<uint64_t> space;
	std::map<uint32_t, CLIPRDR_FILE_DOWNLOAD_RESULT> fail; /* by index */

	Folders()
	{
		const auto top = fs::temp_directory_path() / "TestSDLClipFiles";
		fs::remove_all(top);
		work = top / "work";
		user = top / "user";
		fs::create_directories(work);
		fs::create_directories(user);
	}

	~Folders()
	{
		std::error_code ec;
		fs::remove_all(work.parent_path(), ec);
	}

	Folders(const Folders&) = delete;
	Folders& operator=(const Folders&) = delete;

	[[nodiscard]] static std::string contents(const Entry& file)
	{
		return std::to_string(file.index) + std::string(file.size, 'x');
	}

	[[nodiscard]] Platform platform()
	{
		Platform out;
		out.fetch =
		    [this](const Entry& file, const std::string& path, const Platform::Progress& progress)
		{
			/* even a bad download that forgot its part must leave nothing behind */
			std::ofstream(path, std::ios::binary) << contents(file);
			progress(file.size);
			const auto it = fail.find(file.index);
			return (it == fail.end()) ? CLIPRDR_FILE_DOWNLOAD_OK : it->second;
		};
		out.space = [this] { return space; };
		out.place = [this](const std::string& path, const std::string& name)
		{
			const auto to = user / fs::u8path(name);
			if (to.parent_path() != user)
				return Place::Failed;
			if (fs::exists(to))
				return Place::Taken;
			fs::rename(path, to);
			return Place::Ok;
		};
		return out;
	}

	[[nodiscard]] std::string read(const std::string& name) const
	{
		std::ifstream file(user / fs::u8path(name), std::ios::binary);
		return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
	}

	[[nodiscard]] static size_t count(const fs::path& dir)
	{
		return static_cast<size_t>(
		    std::distance(fs::directory_iterator(dir), fs::directory_iterator()));
	}
};

static bool testSave()
{
	/* two files of one name and one the user has already: all are there afterwards */
	{
		Folders folders;
		std::ofstream(folders.user / "a.txt") << "mine";
		const auto offer =
		    offerOf({ { "a.txt", 3, false }, { "a.txt", 4, false }, { "照片 😀.jpg", 5, false } });
		uint64_t last = 0;
		const auto result = save(offer, folders.work.string(), folders.platform(),
		                         [&](uint64_t done) { last = done; });
		CHECK((result.end == End::Done) && (result.saved == 3));
		CHECK(last == offer.total);
		CHECK(folders.read("a.txt") == "mine");
		CHECK(folders.read("a (1).txt") == "0xxx");
		CHECK(folders.read("a (2).txt") == "1xxxx");
		CHECK(folders.read("照片 😀.jpg") == "2xxxxx");
		CHECK(Folders::count(folders.work) == 0);
	}

	/* what stops a copy leaves whole files only */
	const std::map<CLIPRDR_FILE_DOWNLOAD_RESULT, End> ends = {
		{ CLIPRDR_FILE_DOWNLOAD_CANCELLED, End::Cancelled },
		{ CLIPRDR_FILE_DOWNLOAD_CHANGED, End::Changed },
		{ CLIPRDR_FILE_DOWNLOAD_REFUSED, End::Refused },
		{ CLIPRDR_FILE_DOWNLOAD_LOST, End::Lost },
		{ CLIPRDR_FILE_DOWNLOAD_NOT_WRITTEN, End::NotWritten }
	};
	const auto three =
	    offerOf({ { "a.txt", 3, false }, { "b.txt", 4, false }, { "c.txt", 5, false } });
	for (const auto& [fail, end] : ends)
	{
		Folders folders;
		folders.fail[1] = fail;
		const auto result = save(three, folders.work.string(), folders.platform(), [](uint64_t) {});
		CHECK((result.end == end) && (result.saved == 1));
		CHECK(Folders::count(folders.user) == 1);
		CHECK(folders.read("a.txt") == "0xxx");
		CHECK(Folders::count(folders.work) == 0);
	}

	/* no space: nothing is even asked for */
	{
		Folders folders;
		folders.space = 1000;
		auto platform = folders.platform();
		bool fetched = false;
		platform.fetch = [&](const Entry&, const std::string&, const Platform::Progress&)
		{
			fetched = true;
			return CLIPRDR_FILE_DOWNLOAD_OK;
		};
		const auto result = save(three, folders.work.string(), platform, [](uint64_t) {});
		CHECK((result.end == End::NoSpace) && (result.saved == 0) && !fetched);
		CHECK(Folders::count(folders.user) == 0);
	}

	/* the device gets full meanwhile */
	{
		Folders folders;
		folders.space = 1ULL << 40;
		folders.fail[1] = CLIPRDR_FILE_DOWNLOAD_NOT_WRITTEN;
		auto platform = folders.platform();
		const auto fetch = platform.fetch;
		platform.fetch =
		    [&](const Entry& file, const std::string& path, const Platform::Progress& progress)
		{
			folders.space = 10;
			return fetch(file, path, progress);
		};
		const auto result = save(three, folders.work.string(), platform, [](uint64_t) {});
		CHECK((result.end == End::NoSpace) && (result.saved == 1));
		CHECK(Folders::count(folders.work) == 0);
	}

	/* the folder takes nothing */
	{
		Folders folders;
		auto platform = folders.platform();
		platform.place = [](const std::string&, const std::string&) { return Place::Failed; };
		const auto result = save(three, folders.work.string(), platform, [](uint64_t) {});
		CHECK((result.end == End::NotWritten) && (result.saved == 0));
		CHECK(Folders::count(folders.work) == 0);
	}
	return true;
}

static Entry entry(const std::string& name, uint64_t size)
{
	Entry out;
	out.name = name;
	out.size = size;
	return out;
}

static bool testSending()
{
	Copies copies;
	CHECK(!copies.bar(Lang::En, 0).visible);
	CHECK(!copies.asked(0, 0, 10, 1));

	copies.picked({ entry("a", 1000), entry("b", 3000) }, 1000);
	auto bar = copies.bar(Lang::En, 1500);
	CHECK(bar.visible && !bar.progress && (bar.button == Bar::Button::None));
	CHECK(bar.text.find("2 files ready: paste in the session.") == 0);
	CHECK(!copies.bar(Lang::En, 60000).visible);

	CHECK(copies.asked(0, 0, 4096, 70000));
	bar = copies.bar(Lang::En, 70001);
	CHECK(bar.progress && (*bar.progress == 0.25F) && (bar.button == Bar::Button::Cancel));
	CHECK(bar.text == "Copying to the session: 25%");
	CHECK(copies.bar(Lang::Zh, 70001).text == "正在复制到会话：25%");
	/* the same piece twice, a piece past the end, a file that is not in the list */
	CHECK(copies.asked(0, 0, 4096, 70002));
	CHECK(copies.asked(0, UINT64_MAX - 1, UINT64_MAX, 70003));
	CHECK(!copies.asked(2, 0, 1, 70004));
	CHECK(*copies.bar(Lang::En, 70005).progress == 0.25F);
	CHECK(copies.busy(70005));
	/* the server stopped reading: nothing is claimed */
	CHECK(!copies.bar(Lang::En, 200000).visible);
	CHECK(!copies.busy(200000));

	CHECK(copies.asked(1, 0, 3000, 200001));
	bar = copies.bar(Lang::En, 200002);
	CHECK(bar.visible && !bar.progress && (bar.text == "Copied to the session"));
	CHECK(!copies.busy(200002));

	/* pasted a second time */
	CHECK(copies.asked(0, 0, 500, 300000));
	CHECK(copies.bar(Lang::En, 300001).text == "Copying to the session: 12%");

	/* cancelled: every later piece is refused, and the line says no more than that */
	CHECK(copies.busy(300001));
	CHECK(!copies.cancel(300002));
	CHECK(!copies.busy(300002));
	CHECK(!copies.asked(0, 500, 500, 300003));
	CHECK(copies.bar(Lang::En, 300004).text.find("The copy stopped. Check the session") == 0);
	copies.picked({ entry("c", 10) }, 300005);
	CHECK(copies.asked(0, 0, 5, 300006));
	copies.connectionLost(300007);
	CHECK(copies.bar(Lang::En, 300008).text.find("The connection ended during the copy.") == 0);
	CHECK(copies.lastWord(Lang::En, 300008).find("The connection ended during the copy.") == 0);
	CHECK(copies.lastWord(Lang::En, 900000).empty());
	CHECK(!copies.asked(0, 5, 5, 300009));
	copies.picked({ entry("c", 10) }, 300010);
	copies.connectionLost(300011);
	CHECK(copies.bar(Lang::En, 300012).text == "The connection ended: choose the files again.");

	/* that photos are JPEG is said once */
	Copies photos;
	photos.picked({ entry("a.jpeg", 10) }, 1, true);
	CHECK(photos.bar(Lang::En, 2).text.find("JPEG") != std::string::npos);
	photos.picked({ entry("b.jpeg", 10) }, 3, true);
	CHECK(photos.bar(Lang::En, 4).text.find("JPEG") == std::string::npos);
	photos.connectionLost(5);
	CHECK(photos.lastWord(Lang::En, 6).empty());
	return true;
}

static bool testSaving()
{
	Copies copies;
	CHECK(!copies.startSaving(0));
	const std::vector<Remote> three = { { "a", 1000, false },
		                                { "b", 0, false },
		                                { "c", 3000, false } };
	CHECK(copies.offered(offerOf(three), 1000));
	auto bar = copies.bar(Lang::En, 1001);
	CHECK(bar.visible && (bar.button == Bar::Button::Save) && (bar.buttonText == "Save 3 files"));
	CHECK(bar.text == "4 KB");
	CHECK(copies.bar(Lang::Fr, 1001).buttonText == "Enregistrer 3 fichiers");
	/* the bar goes, the menu still has them */
	CHECK(!copies.bar(Lang::En, 60000).visible);
	CHECK(copies.offer() && (copies.offer()->files.size() == 3));

	CHECK(!copies.busy(60000));
	CHECK(copies.startSaving(60001));
	CHECK(copies.busy(60001));
	CHECK(!copies.startSaving(60002));
	copies.progress(2000);
	bar = copies.bar(Lang::En, 60003);
	CHECK((bar.text == "Saving: 50%") && (bar.button == Bar::Button::Cancel));
	CHECK(copies.cancel(60004));
	copies.saved({ End::Cancelled, 1 }, 60005);
	CHECK(copies.bar(Lang::En, 60006).text == "Saved 1 of 3. The copy stopped.");
	CHECK(!copies.busy(60006));
	CHECK(!copies.cancel(60007));

	CHECK(copies.startSaving(70000));
	copies.saved({ End::Done, 3 }, 70001);
	CHECK(copies.bar(Lang::En, 70002).text == "Saved");
	CHECK(copies.bar(Lang::Ja, 70002).text == "保存しました");
	CHECK(copies.startSaving(80000));
	copies.saved({ End::NoSpace, 0 }, 80001);
	CHECK(copies.bar(Lang::En, 80002).text == "Not enough free space on this device.");

	/* files picked here while saving end it: nothing was copied in the session */
	CHECK(copies.startSaving(85000));
	copies.picked({ entry("x", 1) }, 85001);
	copies.saved({ End::Changed, 1 }, 85002);
	CHECK(copies.bar(Lang::En, 85003).text == "Saved 1 of 3. The copy stopped.");
	CHECK(copies.bar(Lang::Zh, 85003).text == "已保存 1 个，共 3 个。复制已停止。");
	CHECK(copies.startSaving(86000));
	copies.saved({ End::Changed, 0 }, 86001);
	CHECK(copies.bar(Lang::En, 86002).text.find("something else was copied") != std::string::npos);

	/* what is left out is said */
	CHECK(copies.offered(offerOf({ { "a", 1, false }, { "d", 0, true } }), 90000));
	CHECK(copies.startSaving(90001));
	copies.saved({ End::Done, 1 }, 90002);
	CHECK(copies.bar(Lang::En, 90003).text ==
	      "Saved, but not the folders: copy the files in them.");
	CHECK(copies.offered(offerOf({ { "d", 0, true } }), 100000));
	CHECK(copies.bar(Lang::En, 100001).text ==
	      "Folders can't be saved yet: copy the files in them.");
	CHECK(!copies.offer());

	/* our own files, announced by the server as its own */
	copies.picked({ entry("a", 1000), entry("c", 3000), entry("b", 0) }, 110000);
	CHECK(!copies.offered(offerOf(three), 110001));
	CHECK(!copies.offer());
	CHECK(copies.offered(offerOf({ { "a", 1001, false } }), 110002));
	copies.offerGone();
	CHECK(!copies.offer());
	return true;
}

static bool testWords()
{
	/* each line has its place holders in every language */
	for (const std::string key :
	     { "{files} ready: paste in the session. If nothing arrives, this host may not take files.",
	       "Copying to the session: {percent}%", "Saving: {percent}%", "Save {files}",
	       "Saved {files} of {all}.", "Can't read {name}",
	       "This host takes files up to 2 GB: {name} is larger." })
	{
		for (const auto lang : { Lang::Zh, Lang::Ja, Lang::Fr })
		{
			const auto line = text(key, lang);
			CHECK(line != key);
			for (const std::string mark : { "{files}", "{percent}", "{all}", "{name}" })
				CHECK((key.find(mark) == std::string::npos) ==
				      (line.find(mark) == std::string::npos));
		}
	}
	CHECK(filesText(1, Lang::En) == "1 file");
	CHECK(filesText(1, Lang::Fr) == "1 fichier");
	return true;
}

int TestSDLClipFiles([[maybe_unused]] int argc, [[maybe_unused]] char* argv[])
{
	return (testNames() && testRemoteNames() && testUriList() && testOffer() && testSave() &&
	        testSending() && testSaving() && testWords())
	           ? 0
	           : -1;
}
