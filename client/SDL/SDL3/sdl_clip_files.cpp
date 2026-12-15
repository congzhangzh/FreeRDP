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

#include "sdl_clip_files.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>

#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/string.h>

#include <freerdp/utils/cliprdr_utils.h>

namespace sdl::files
{
	namespace
	{
		/* a file name's limit on the file systems here, in bytes of UTF-8 */
		constexpr size_t nameMax = 255;
		/* FILEDESCRIPTORW::cFileName without its end, in UTF-16 units */
		constexpr size_t remoteNameMax = 259;
		constexpr unsigned numbersMax = 10000;

		constexpr uint64_t lineTime = 8000;
		constexpr uint64_t readyTime = 12000;
		constexpr uint64_t offerTime = 15000;
		/* the server reads one piece after the other: without one for this long it stopped */
		constexpr uint64_t askedTime = 30000;
		/* left free on the device: full to the last byte, iOS closes apps */
		constexpr uint64_t spareSpace = 50ULL * 1000ULL * 1000ULL;

		std::string lower(std::string text)
		{
			for (auto& c : text)
			{
				if ((c >= 'A') && (c <= 'Z'))
					c = static_cast<char>(c - 'A' + 'a');
			}
			return text;
		}

		/* where the extension starts (its dot), the end when there is none */
		size_t extensionOf(const std::string& name)
		{
			const auto dot = name.rfind('.');
			if ((dot == std::string::npos) || (dot == 0) || (name.size() - dot > 20))
				return name.size();
			return dot;
		}

		/* the longest start of text of at most size bytes that ends between two characters */
		std::string shortened(const std::string& text, size_t size)
		{
			if (text.size() <= size)
				return text;
			while ((size > 0) && ((static_cast<unsigned char>(text[size]) & 0xC0) == 0x80))
				size--;
			return text.substr(0, size);
		}

		size_t utf16Size(const std::string& text)
		{
			size_t size = 0;
			for (const auto c : text)
			{
				const auto u = static_cast<unsigned char>(c);
				if ((u & 0xC0) != 0x80)
					size += (u >= 0xF0) ? 2 : 1;
			}
			return size;
		}

		bool isDirectory(const FILEDESCRIPTORW& file)
		{
			return (file.dwFlags & FD_ATTRIBUTES) &&
			       (file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
		}

		/* names Windows keeps for its devices */
		bool isDevice(const std::string& name)
		{
			const auto stem = lower(name.substr(0, name.find('.')));
			if ((stem == "con") || (stem == "prn") || (stem == "aux") || (stem == "nul"))
				return true;
			return (stem.size() == 4) &&
			       ((stem.compare(0, 3, "com") == 0) || (stem.compare(0, 3, "lpt") == 0)) &&
			       (stem[3] >= '0') && (stem[3] <= '9');
		}

		std::string replaced(std::string text, const std::string& what, const std::string& with)
		{
			const auto at = text.find(what);
			if (at != std::string::npos)
				text.replace(at, what.size(), with);
			return text;
		}

		End endOf(CLIPRDR_FILE_DOWNLOAD_RESULT result)
		{
			switch (result)
			{
				case CLIPRDR_FILE_DOWNLOAD_OK:
					return End::Done;
				case CLIPRDR_FILE_DOWNLOAD_CANCELLED:
					return End::Cancelled;
				case CLIPRDR_FILE_DOWNLOAD_CHANGED:
					return End::Changed;
				case CLIPRDR_FILE_DOWNLOAD_LOST:
					return End::Lost;
				case CLIPRDR_FILE_DOWNLOAD_NOT_WRITTEN:
					return End::NotWritten;
				case CLIPRDR_FILE_DOWNLOAD_REFUSED:
				case CLIPRDR_FILE_DOWNLOAD_UNSUPPORTED:
				default:
					return End::Refused;
			}
		}

		std::vector<std::pair<std::string, uint64_t>> namesAndSizes(const std::vector<Entry>& files)
		{
			std::vector<std::pair<std::string, uint64_t>> out;
			out.reserve(files.size());
			for (const auto& file : files)
				out.emplace_back(file.name, file.size);
			std::sort(out.begin(), out.end());
			return out;
		}

		/* the text of the bar's end lines */
		const char* stoppedKey(End end)
		{
			switch (end)
			{
				case End::Done:
					return "Saved";
				case End::Cancelled:
					return "The copy stopped.";
				case End::Changed:
					return "The copy stopped: something else was copied in the session.";
				case End::Lost:
					return "The copy stopped: the connection ended.";
				case End::NoSpace:
					return "Not enough free space on this device.";
				case End::Refused:
				case End::NotWritten:
				default:
					return "Not saved. Copy again in the session.";
			}
		}
	} // namespace

	std::string localName(const std::string& name)
	{
		if (name.empty() || (name == ".") || (name == ".."))
			return {};
		for (const auto c : name)
		{
			const auto u = static_cast<unsigned char>(c);
			if ((c == '/') || (c == '\\') || (u < 0x20) || (u == 0x7F))
				return {};
		}
		if (name.size() <= nameMax)
			return name;
		const auto dot = extensionOf(name);
		const auto extension = name.substr(dot);
		return shortened(name.substr(0, dot), nameMax - extension.size()) + extension;
	}

	std::string numbered(const std::string& name, unsigned number)
	{
		const auto dot = extensionOf(name);
		const auto end = " (" + std::to_string(number) + ")" + name.substr(dot);
		return shortened(name.substr(0, dot), nameMax - end.size()) + end;
	}

	Offer parseOffer(const BYTE* data, size_t size)
	{
		Offer out;
		if (!data || (size > UINT32_MAX))
			return out;

		FILEDESCRIPTORW* list = nullptr;
		UINT32 count = 0;
		if (cliprdr_parse_file_list(data, static_cast<UINT32>(size), &list, &count) != 0)
		{
			/* broken, or a name in it leads to a parent folder */
			out.unusable = 1;
			return out;
		}
		const std::unique_ptr<FILEDESCRIPTORW, decltype(&free)> files(list, free);

		for (UINT32 x = 0; x < count; x++)
		{
			const auto& file = list[x];
			const std::unique_ptr<char, decltype(&free)> utf8(
			    ConvertWCharNToUtf8Alloc(file.cFileName, ARRAYSIZE(file.cFileName), nullptr), free);
			const std::string name = utf8 ? utf8.get() : "";
			/* "folder\file" comes with a "folder" of its own, which is the one that counts */
			const bool inside = name.find('\\') != std::string::npos;
			if (isDirectory(file))
			{
				if (!inside)
					out.folders++;
				continue;
			}
			const auto local = localName(name);
			if (local.empty())
			{
				const auto top = name.find('\\');
				const bool path = inside && !localName(name.substr(0, top)).empty();
				if (!path)
					out.unusable++;
				else if (out.folders == 0)
					out.folders = 1; /* a server that lists the files alone */
				continue;
			}
			Entry entry;
			entry.index = x;
			entry.name = local;
			if (file.dwFlags & FD_FILESIZE)
				entry.size = (static_cast<uint64_t>(file.nFileSizeHigh) << 32) | file.nFileSizeLow;
			entry.descriptor = file;
			out.total += entry.size;
			out.files.push_back(std::move(entry));
		}
		return out;
	}

	std::vector<std::string> remoteNames(const std::vector<std::string>& names)
	{
		std::vector<std::string> out;
		std::set<std::string> taken;
		for (auto name : names)
		{
			for (auto& c : name)
			{
				const auto u = static_cast<unsigned char>(c);
				if ((u < 0x20) || (std::string("<>:\"/\\|?*").find(c) != std::string::npos))
					c = '_';
			}
			while (!name.empty() && ((name.back() == '.') || (name.back() == ' ')))
				name.pop_back();
			if (name.empty() || isDevice(name))
				name.insert(0, "_");
			name = localName(name);

			const auto fits = [](std::string text)
			{
				while (utf16Size(text) > remoteNameMax)
				{
					const auto dot = extensionOf(text);
					if (dot == 0)
						break;
					text = shortened(text.substr(0, dot), dot - 1) + text.substr(dot);
				}
				return text;
			};
			name = fits(name);
			auto free = name;
			for (unsigned x = 1; !taken.insert(lower(free)).second; x++)
				free = fits(numbered(name, x));
			out.push_back(free);
		}
		return out;
	}

	std::string uriList(const std::vector<std::string>& paths)
	{
		static const char hex[] = "0123456789ABCDEF";
		std::string out;
		for (const auto& path : paths)
		{
			out += "file://";
			for (const auto c : path)
			{
				const auto u = static_cast<unsigned char>(c);
				const bool plain = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) ||
				                   ((c >= '0') && (c <= '9')) || (c == '/') || (c == '-') ||
				                   (c == '_') || (c == '.') || (c == '~');
				if (plain)
					out += c;
				else
				{
					out += '%';
					out += hex[u >> 4];
					out += hex[u & 0x0F];
				}
			}
			out += "\r\n";
		}
		return out;
	}

	std::string sizeText(uint64_t size)
	{
		std::array<char, 32> text = {};
		const auto value = static_cast<double>(size);
		if (size < 1000ULL * 1000ULL)
			(void)snprintf(text.data(), text.size(), "%.0f KB", (size + 999ULL) / 1000ULL * 1.0);
		else if (size < 1000ULL * 1000ULL * 1000ULL)
			(void)snprintf(text.data(), text.size(), "%.1f MB", value / 1e6);
		else
			(void)snprintf(text.data(), text.size(), "%.1f GB", value / 1e9);
		return text.data();
	}

	Result save(const Offer& offer, const std::string& workDir, const Platform& platform,
	            const std::function<void(uint64_t)>& progress)
	{
		Result out;
		const auto lacksSpace = [&](uint64_t size)
		{
			const auto space = platform.space();
			return space && (*space < size + spareSpace);
		};
		if (lacksSpace(offer.total))
		{
			out.end = End::NoSpace;
			return out;
		}

		uint64_t before = 0;
		for (const auto& file : offer.files)
		{
			/* a name of ours: the server's one only counts in the user's folder */
			const auto path = workDir + "/" + std::to_string(file.index) + ".part";
			out.end =
			    endOf(platform.fetch(file, path, [&](uint64_t done) { progress(before + done); }));
			if (out.end != End::Done)
			{
				(void)winpr_DeleteFile(path.c_str());
				if ((out.end == End::NotWritten) && lacksSpace(file.size))
					out.end = End::NoSpace;
				return out;
			}

			auto place = platform.place(path, file.name);
			for (unsigned x = 1; (place == Place::Taken) && (x < numbersMax); x++)
				place = platform.place(path, numbered(file.name, x));
			if (place != Place::Ok)
			{
				(void)winpr_DeleteFile(path.c_str());
				out.end = End::NotWritten;
				return out;
			}
			out.saved++;
			before += file.size;
			progress(before);
		}
		return out;
	}

	bool Bar::operator==(const Bar& other) const
	{
		return (visible == other.visible) && (text == other.text) && (button == other.button) &&
		       (buttonText == other.buttonText) && (progress == other.progress);
	}

	void Copies::sayLocked(Line line, uint64_t now)
	{
		_line = std::move(line);
		if (_line.until == 0)
			_line.until = now + lineTime;
	}

	void Copies::say(const std::string& key, const std::string& name, uint64_t now, bool stay)
	{
		const std::scoped_lock lock(_lock);
		sayLocked({ key, 0, 0, name, stay ? UINT64_MAX : 0 }, now);
	}

	void Copies::quiet()
	{
		const std::scoped_lock lock(_lock);
		_line = {};
	}

	void Copies::picked(const std::vector<Entry>& files, uint64_t now, bool jpeg)
	{
		const std::scoped_lock lock(_lock);
		_picked = namesAndSizes(files);
		_replaced = _saving;
		_sizes.clear();
		for (const auto& file : files)
			_sizes.push_back(file.size);
		_given.assign(files.size(), 0);
		_refuse = false;
		_sent = false;
		_lastAsked = 0;
		sayLocked({ "{files} ready: paste in the session. If nothing arrives, this host may not "
		            "take files.",
		            files.size(), 0, "", now + readyTime, jpeg && !_jpegSaid },
		          now);
		_jpegSaid = _jpegSaid || jpeg;
	}

	bool Copies::asked(uint32_t index, uint64_t offset, uint64_t size, uint64_t now)
	{
		const std::scoped_lock lock(_lock);
		if (_refuse || (index >= _sizes.size()))
			return false;
		const auto whole = _sizes[index];
		const auto end = (offset >= whole) ? whole : offset + std::min(size, whole - offset);
		_given[index] = std::max(_given[index], end);
		if (_sent)
		{
			/* pasted once more: from the start */
			if (offset != 0)
				return true;
			_sent = false;
			_given.assign(_sizes.size(), 0);
			_given[index] = end;
		}
		_line = {};
		_lastAsked = now;
		if (_given == _sizes)
		{
			_sent = true;
			_lastAsked = 0;
			sayLocked({ "Copied to the session", 0, 0, "", 0 }, now);
		}
		return true;
	}

	bool Copies::offered(Offer offer, uint64_t now)
	{
		const std::scoped_lock lock(_lock);
		if (!offer.files.empty() && (namesAndSizes(offer.files) == _picked))
		{
			_offer.reset();
			return false;
		}
		if (offer.files.empty())
		{
			_offer.reset();
			if ((offer.folders > 0) || (offer.unusable > 0))
				sayLocked({ offer.folders > 0
				                ? "Folders can't be saved yet: copy the files in them."
				                : "These files can't be saved: this device can't use their names.",
				            0, 0, "", 0 },
				          now);
			return true;
		}
		_offer = std::move(offer);
		_offerUntil = now + offerTime;
		return true;
	}

	void Copies::offerGone()
	{
		const std::scoped_lock lock(_lock);
		_offer.reset();
	}

	std::optional<Offer> Copies::offer() const
	{
		const std::scoped_lock lock(_lock);
		return _offer;
	}

	bool Copies::startSaving(uint64_t now)
	{
		const std::scoped_lock lock(_lock);
		if (_saving || !_offer)
			return false;
		_saving = true;
		_replaced = false;
		_savingCount = _offer->files.size();
		_savingTotal = _offer->total;
		_savingDone = 0;
		_offerUntil = now;
		_line = {};
		return true;
	}

	void Copies::progress(uint64_t done)
	{
		const std::scoped_lock lock(_lock);
		_savingDone = done;
	}

	void Copies::saved(const Result& result, uint64_t now)
	{
		const std::scoped_lock lock(_lock);
		_saving = false;
		Line line;
		/* a new copy ends the saving: whose it was is said */
		line.key =
		    stoppedKey(((result.end == End::Changed) && _replaced) ? End::Cancelled : result.end);
		if ((result.end != End::Done) && (result.saved > 0))
		{
			line.files = result.saved;
			line.of = _savingCount;
		}
		else if ((result.end == End::Done) && _offer && (_offer->folders > 0))
			line.key = "Saved, but not the folders: copy the files in them.";
		else if ((result.end == End::Done) && _offer && (_offer->unusable > 0))
		{
			line.files = result.saved;
			line.of = result.saved + _offer->unusable;
		}
		sayLocked(std::move(line), now);
		if (result.end == End::Lost)
			_lost = _line;
	}

	bool Copies::cancel(uint64_t now)
	{
		const std::scoped_lock lock(_lock);
		if (_saving)
			return true;
		if (_lastAsked != 0)
		{
			_refuse = true;
			_lastAsked = 0;
			/* the server's program has what it read so far */
			sayLocked({ "The copy stopped. Check the session: an incomplete file may be there.", 0,
			            0, "", 0 },
			          now);
		}
		return false;
	}

	bool Copies::busy(uint64_t now) const
	{
		const std::scoped_lock lock(_lock);
		return _saving || ((_lastAsked != 0) && (now < _lastAsked + askedTime));
	}

	void Copies::connectionLost(uint64_t now)
	{
		const std::scoped_lock lock(_lock);
		_offer.reset();
		const bool sending = _lastAsked != 0;
		const bool ready = !_sizes.empty() && !_sent && !_refuse;
		_sizes.clear();
		_given.clear();
		_lastAsked = 0;
		if (sending)
		{
			sayLocked({ "The connection ended during the copy. An incomplete file may be in the "
			            "session.",
			            0, 0, "", 0 },
			          now);
			_lost = _line;
		}
		else if (ready)
			sayLocked({ "The connection ended: choose the files again.", 0, 0, "", 0 }, now);
	}

	std::string Copies::lineText(const Line& line, shell::Lang lang)
	{
		auto out = replaced(text(line.key, lang), "{files}", filesText(line.files, lang));
		out = replaced(out, "{name}", line.name);
		if (line.of > 0)
		{
			auto part = replaced(text("Saved {files} of {all}.", lang), "{files}",
			                     std::to_string(line.files));
			part = replaced(part, "{all}", std::to_string(line.of));
			/* the full width stop brings its own space */
			const bool wide = (lang == shell::Lang::Zh) || (lang == shell::Lang::Ja);
			out = (line.key == "Saved") ? part : part + (wide ? "" : " ") + out;
		}
		if (line.jpeg)
			out += "\n" + text("Photos are sent as JPEG. For the original, save it to Files first, "
			                   "then choose it there.",
			                   lang);
		return out;
	}

	std::string Copies::lastWord(shell::Lang lang, uint64_t now) const
	{
		const std::scoped_lock lock(_lock);
		return (!_lost.key.empty() && (now < _lost.until)) ? lineText(_lost, lang) : "";
	}

	Bar Copies::bar(shell::Lang lang, uint64_t now) const
	{
		const std::scoped_lock lock(_lock);
		Bar out;
		const auto percent = [&](const char* key, uint64_t done, uint64_t total)
		{
			const double part =
			    (total > 0) ? std::min(1.0, static_cast<double>(done) / static_cast<double>(total))
			                : 0.0;
			out.visible = true;
			out.progress = static_cast<float>(part);
			out.text = replaced(text(key, lang), "{percent}",
			                    std::to_string(static_cast<unsigned>(part * 100.0)));
			out.button = Bar::Button::Cancel;
			out.buttonText = shell::word("Cancel", lang);
		};

		if (_saving)
		{
			percent("Saving: {percent}%", _savingDone, _savingTotal);
			return out;
		}
		if (!_line.key.empty() && (now < _line.until))
		{
			out.visible = true;
			out.text = lineText(_line, lang);
			return out;
		}
		if ((_lastAsked != 0) && (now < _lastAsked + askedTime))
		{
			uint64_t done = 0;
			uint64_t total = 0;
			for (size_t x = 0; x < _sizes.size(); x++)
			{
				done += _given[x];
				total += _sizes[x];
			}
			percent("Copying to the session: {percent}%", done, total);
			return out;
		}
		if (_offer && (now < _offerUntil))
		{
			out.visible = true;
			out.text = sizeText(_offer->total);
			out.button = Bar::Button::Save;
			out.buttonText = replaced(text("Save {files}", lang), "{files}",
			                          filesText(_offer->files.size(), lang));
		}
		return out;
	}

	std::string text(const std::string& english, shell::Lang lang)
	{
		using Words = std::array<const char*, 3>; /* zh, ja, fr; English is the key */
		/* the browser client's own words where it has the line (freerdp-web i18n.js) */
		static const std::map<std::string, Words> words = {
			{ "{files} ready: paste in the session. If nothing arrives, this host may not take "
			  "files.",
			  { "{files}已就绪：请在会话中粘贴。如果什么都没有出现，这台主机可能不接收文件。",
			    "{files}の準備ができました。セッションで貼り付けてください。何も届かない場合、"
			    "このホストはファイルを受け取れない可能性があります。",
			    "Prêt : {files}. Collez dans la session. Si rien n'arrive, cet hôte n'accepte "
			    "peut-être pas les fichiers." } },
			{ "Copying to the session: {percent}%",
			  { "正在复制到会话：{percent}%", "セッションにコピー中：{percent}%",
			    "Copie vers la session : {percent} %" } },
			{ "Copied to the session",
			  { "已复制到会话", "セッションにコピーしました", "Copié vers la session" } },
			{ "Saving: {percent}%",
			  { "正在保存：{percent}%", "保存中：{percent}%", "Enregistrement : {percent} %" } },
			{ "Saved", { "已保存", "保存しました", "Enregistré" } },
			{ "Not saved. Copy again in the session.",
			  { "未能保存，请在会话中重新复制后再试。",
			    "保存できませんでした。セッションでもう一度コピーしてください。",
			    "Non enregistré. Copiez de nouveau dans la session." } },
			{ "Can't read {name}",
			  { "无法读取 {name}", "{name} を読み取れません", "Lecture impossible : {name}" } },
			{ "The session is not ready for files",
			  { "会话尚未准备好接收文件", "セッションはまだファイルを受け取れません",
			    "La session n'est pas prête pour les fichiers" } },
			{ "Files", { "文件", "ファイル", "Fichiers" } },
			/* new with the phone */
			{ "Save {files}", { "保存 {files}", "{files}を保存", "Enregistrer {files}" } },
			{ "Saved {files} of {all}.",
			  { "已保存 {files} 个，共 {all} 个。", "{all} 個中 {files} 個を保存しました。",
			    "{files} sur {all} : enregistré." } },
			{ "The copy stopped.",
			  { "复制已停止。", "コピーを中止しました。", "La copie s'est arrêtée." } },
			{ "The copy stopped: something else was copied in the session.",
			  { "复制已停止：会话中复制了其他内容。",
			    "コピーが止まりました。セッションで別のものがコピーされました。",
			    "La copie s'est arrêtée : autre chose a été copié dans la session." } },
			{ "The copy stopped: the connection ended.",
			  { "复制已停止：连接已断开。", "コピーが止まりました。接続が切れました。",
			    "La copie s'est arrêtée : la connexion est terminée." } },
			{ "The connection ended: choose the files again.",
			  { "连接已断开：请重新选择文件。",
			    "接続が切れました。もう一度ファイルを選んでください。",
			    "La connexion est terminée : choisissez de nouveau les fichiers." } },
			{ "Not enough free space on this device.",
			  { "此设备的可用空间不足。", "このデバイスの空き容量が足りません。",
			    "Pas assez d'espace libre sur cet appareil." } },
			{ "Folders can't be saved yet: copy the files in them.",
			  { "暂时无法保存文件夹：请复制其中的文件。",
			    "現在、フォルダは保存できません。中のファイルをコピーしてください。",
			    "Les dossiers ne peuvent pas encore être enregistrés : copiez les fichiers qu'ils "
			    "contiennent." } },
			{ "Saved, but not the folders: copy the files in them.",
			  { "已保存，但不包括文件夹：请复制其中的文件。",
			    "保存しました。フォルダは含まれません。中のファイルをコピーしてください。",
			    "Enregistré, sauf les dossiers : copiez les fichiers qu'ils contiennent." } },
			{ "These files can't be saved: this device can't use their names.",
			  { "无法保存这些文件：此设备不支持它们的文件名。",
			    "これらのファイルは保存できません。このデバイスではその名前を使えません。",
			    "Impossible d'enregistrer ces fichiers : cet appareil n'accepte pas leurs "
			    "noms." } },
			{ "The copy stopped. Check the session: an incomplete file may be there.",
			  { "复制已停止。请检查会话：那里可能留有不完整的文件。",
			    "コピーが止まりました。セッションを確認してください。不完全なファイルが残っている"
			    "可能性があります。",
			    "La copie s'est arrêtée. Vérifiez dans la session : un fichier incomplet peut y "
			    "rester." } },
			{ "The connection ended during the copy. An incomplete file may be in the session.",
			  { "复制时连接已断开。会话中可能留有不完整的文件。",
			    "コピー中に接続が切れました。セッションに不完全なファイルが残っている可能性がありま"
			    "す。",
			    "La connexion s'est terminée pendant la copie. Un fichier incomplet peut rester "
			    "dans la session." } },
			{ "Photos are sent as JPEG. For the original, save it to Files first, then choose it "
			  "there.",
			  { "照片以 JPEG 格式发送。如需原件，请先将其存储到“文件”App，再从那里选择。",
			    "写真は JPEG で送信されます。元のファイルを送るには、先に「ファイル」アプリに"
			    "保存してから選んでください。",
			    "Les photos sont envoyées en JPEG. Pour l'original, enregistrez-le d'abord dans "
			    "Fichiers, puis choisissez-le là." } },
			{ "This host doesn't take files",
			  { "这台主机不接收文件", "このホストはファイルを受け取れません",
			    "Cet hôte n'accepte pas les fichiers" } },
			{ "Getting the files…",
			  { "正在获取文件…", "ファイルを取得しています…", "Récupération des fichiers…" } },
			{ "Folders can't be copied yet: choose the files in them.",
			  { "暂时无法复制文件夹：请选择其中的文件。",
			    "現在、フォルダはコピーできません。中のファイルを選んでください。",
			    "Les dossiers ne peuvent pas encore être copiés : choisissez les fichiers qu'ils "
			    "contiennent." } },
			{ "This host takes files up to 2 GB: {name} is larger.",
			  { "这台主机只接收不超过 2 GB 的文件：{name} 太大。",
			    "このホストが受け取れるのは 2 GB までです：{name} はそれより大きいです。",
			    "Cet hôte accepte les fichiers jusqu'à 2 Go : {name} est plus grand." } },
			{ "Choose files", { "选择文件", "ファイルを選択", "Choisir des fichiers" } },
			{ "Choose photos", { "选择照片", "写真を選択", "Choisir des photos" } },
		};
		const auto found = words.find(english);
		if ((found == words.end()) || (lang == shell::Lang::En))
			return english;
		return found->second.at(static_cast<size_t>(lang) - static_cast<size_t>(shell::Lang::Zh));
	}

	std::string filesText(size_t count, shell::Lang lang)
	{
		const auto n = std::to_string(count);
		switch (lang)
		{
			case shell::Lang::Zh:
				return n + " 个文件";
			case shell::Lang::Ja:
				return n + " 個のファイル";
			case shell::Lang::Fr:
				return n + ((count < 2) ? " fichier" : " fichiers");
			case shell::Lang::En:
			default:
				return n + ((count == 1) ? " file" : " files");
		}
	}
} // namespace sdl::files
