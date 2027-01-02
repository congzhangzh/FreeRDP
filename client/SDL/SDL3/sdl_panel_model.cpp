/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the round button and its panel: what they show and do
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

#include "sdl_panel_model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <sstream>
#include <tuple>

namespace sdl::panel
{
	namespace
	{
		/* points */
		constexpr float buttonSize = 36.0F;
		constexpr float buttonTouch = 44.0F;
		constexpr float edgeGap = 6.0F;
		constexpr float buttonGap = 10.0F;
		constexpr float cornerFree = 60.0F; /**< a remote window's own buttons are there */
		constexpr float nearby = 60.0F;
		constexpr float dragFrom = 6.0F;
		constexpr float panelWidth = 320.0F;
		constexpr float panelTouch = 360.0F;
		constexpr float panelLeast = 200.0F;
		constexpr float sheetBelow = 600.0F; /**< a narrower touch screen: from the lower edge */
		constexpr float pad = 12.0F;
		constexpr float gap = 6.0F;
		constexpr float cellPad = 10.0F;
		constexpr float rowHeight = 30.0F;
		constexpr float rowTouch = 44.0F;
		constexpr float lineHeight = 19.0F;
		constexpr float wheelStep = 40.0F;

		using Words = std::array<const char*, 3>; /* zh, ja, fr; English is the key */

		const std::map<std::string, Words>& table()
		{
			static const std::map<std::string, Words> words = {
				{ "Keyboard", { "键盘", "キーボード", "Clavier" } },
				{ "Touch", { "触摸", "タッチ", "Tactile" } },
				{ "Pointer", { "指针", "ポインター", "Pointeur" } },
				{ "Full screen", { "全屏", "全画面", "Plein écran" } },
				{ "Window", { "窗口", "ウィンドウ", "Fenêtre" } },
				{ "Disconnect", { "断开连接", "切断", "Déconnecter" } },
				{ "Disconnect? Press again",
				  { "确定断开？再按一次", "切断しますか？もう一度押す",
				    "Déconnecter ? Appuyez encore" } },
				{ "Disconnect? Eject {device} on the remote computer first, or press again",
				  { "确定断开？请先在远程计算机上弹出 {device}，或再按一次",
				    "切断しますか？先にリモートコンピューターで {device} "
				    "を取り出すか、もう一度押す",
				    "Déconnecter ? Éjectez d'abord {device} sur l'ordinateur distant, ou appuyez "
				    "encore" } },
				{ "Eject {device} on the remote computer first. Disconnect now?",
				  { "请先在远程计算机上弹出 {device}。现在断开吗？",
				    "先にリモートコンピューターで {device} "
				    "を取り出してください。今すぐ切断しますか？",
				    "Éjectez d'abord {device} sur l'ordinateur distant. Déconnecter maintenant "
				    "?" } },
				{ "Eject {device} on the remote computer first, then press again",
				  { "请先在远程计算机上弹出 {device}，然后再按一次",
				    "先にリモートコンピューターで {device} を取り出してから、もう一度押す",
				    "Éjectez d'abord {device} sur l'ordinateur distant, puis appuyez encore" } },
				{ "Computers", { "计算机", "コンピューター", "Ordinateurs" } },
				{ "Files", { "文件", "ファイル", "Fichiers" } },
				{ "Files are still being copied. Press again to disconnect",
				  { "文件仍在复制。再按一次断开连接",
				    "ファイルをコピー中です。切断するにはもう一度押す",
				    "Des fichiers sont en cours de copie. Appuyez encore pour déconnecter" } },
				{ "You can only watch in this connection.",
				  { "此连接只能观看。", "この接続では見ることしかできません。",
				    "Cette connexion permet seulement de regarder." } },
				{ "Screen", { "屏幕", "画面", "Écran" } },
				{ "Show", { "显示", "表示", "Afficher" } },
				{ "All screens", { "所有屏幕", "すべての画面", "Tous les écrans" } },
				{ "Screen {n}", { "屏幕 {n}", "画面 {n}", "Écran {n}" } },
				{ "Picture", { "画面", "表示サイズ", "Image" } },
				{ "Fit", { "适应窗口", "合わせる", "Ajuster" } },
				{ "Actual size", { "实际大小", "原寸", "Taille réelle" } },
				{ "Connection", { "连接", "接続", "Connexion" } },
				{ "Live statistics", { "实时统计", "リアルタイム統計", "Statistiques en direct" } },
				{ "Sound", { "声音", "サウンド", "Son" } },
				{ "Remote sound", { "远程声音", "リモートの音声", "Son distant" } },
				{ "Microphone", { "麦克风", "マイク", "Microphone" } },
				{ "From the next connection",
				  { "下次连接时生效", "次回の接続から", "À la prochaine connexion" } },
				{ "This server takes no USB devices.",
				  { "此服务器不接受 USB 设备。", "このサーバーは USB デバイスを受け付けません。",
				    "Ce serveur n'accepte pas les appareils USB." } },
				{ "The microphone can't be opened.",
				  { "无法打开麦克风。", "マイクを開けません。",
				    "Impossible d'ouvrir le microphone." } },
				{ "Devices", { "设备", "デバイス", "Appareils" } },
				{ "Camera", { "摄像头", "カメラ", "Caméra" } },
				{ "{device} is plugged in. Use it on the remote desktop?",
				  { "已插入 {device}。要在远程桌面中使用吗？",
				    "{device} が接続されました。リモートデスクトップで使いますか？",
				    "{device} est branché. L'utiliser sur le bureau distant ?" } },
				{ "{device} is still being written to. Take it away anyway?",
				  { "{device} 仍在写入数据。仍要移除吗？",
				    "{device} に書き込み中です。それでも取り外しますか？",
				    "Écriture en cours sur {device}. Le retirer quand même ?" } },
				{ "Take it away", { "移除", "取り外す", "Retirer" } },
				{ "{device} can't be opened.",
				  { "无法打开 {device}。", "{device} を開けません。",
				    "Impossible d'ouvrir {device}." } },
				{ "The remote computer doesn't take {device}.",
				  { "远程计算机不接受 {device}。",
				    "リモートコンピューターは {device} を受け付けません。",
				    "L'ordinateur distant n'accepte pas {device}." } },
				{ "USB: this program may not open {n} of this computer's devices.",
				  { "USB：此程序无权打开本机的 {n} 个设备。",
				    "USB：このプログラムには、このコンピューターのデバイス {n} "
				    "台を開く権限がありません。",
				    "USB : ce programme n'a pas le droit d'ouvrir {n} appareil(s) de cet "
				    "ordinateur." } },
				{ "Codec", { "编解码器", "コーデック", "Codec" } },
				{ "Colour", { "色彩", "色", "Couleur" } },
				{ "Depth", { "位深", "ビット数", "Profondeur" } },
				{ "Automatic", { "自动", "自動", "Automatique" } },
				{ "In use", { "正在使用", "使用中", "Utilisé" } },
				{ "there", { "远程", "リモート", "à distance" } },
				{ "here", { "本机", "このコンピューター", "ici" } },
				{ "graphics card", { "显卡", "グラフィックカード", "carte graphique" } },
				{ "processor", { "处理器", "プロセッサー", "processeur" } },
				{ "The server can't send {form}. Still {old}.",
				  { "服务器无法发送 {form}，仍使用 {old}。",
				    "サーバーは {form} を送れません。{old} のままです。",
				    "Le serveur ne peut pas envoyer {form}. Toujours {old}." } },
				{ "The server stopped sending {form}. Now {new}.",
				  { "服务器已停止发送 {form}，现在使用 {new}。",
				    "サーバーは {form} の送信をやめました。現在は {new} です。",
				    "Le serveur n'envoie plus {form}. Maintenant : {new}." } },
				{ "Keep for this computer",
				  { "为此计算机保留", "このコンピューターで保存",
				    "Conserver pour cet ordinateur" } },
				{ "Kept for this computer.",
				  { "已为此计算机保留。", "このコンピューター用に保存しました。",
				    "Conservé pour cet ordinateur." } },
				{ "It could not be kept.",
				  { "无法保留。", "保存できませんでした。", "Impossible de le conserver." } },
				{ "Use", { "使用", "使う", "Utiliser" } },
				{ "Not now", { "暂不", "今はしない", "Pas maintenant" } },
				{ "On", { "开", "オン", "Activé" } },
				{ "Off", { "关", "オフ", "Désactivé" } },
				{ "This button", { "此按钮", "このボタン", "Ce bouton" } },
				{ "Side", { "位置", "位置", "Côté" } },
				{ "Right", { "右侧", "右", "Droite" } },
				{ "Left", { "左侧", "左", "Gauche" } },
				{ "Hide the button", { "隐藏圆形按钮", "ボタンを隠す", "Masquer le bouton" } },
				{ "Key: {key}", { "快捷键：{key}", "キー：{key}", "Raccourci : {key}" } },
				{ "The button is hidden. {key} opens this panel.",
				  { "按钮已隐藏。按 {key} 可打开此面板。",
				    "ボタンを隠しました。{key} でこのパネルを開けます。",
				    "Le bouton est masqué. {key} ouvre ce panneau." } },
			};
			return words;
		}

		std::string with(std::string text, const std::string& what, const std::string& value)
		{
			const auto at = text.find(what);
			if (at != std::string::npos)
				text.replace(at, what.size(), value);
			return text;
		}

		std::string named(const std::string& name, const std::string& value, shell::Lang lang)
		{
			switch (lang)
			{
				case shell::Lang::Zh:
				case shell::Lang::Ja:
					return name + "：" + value;
				case shell::Lang::Fr:
					return name + " : " + value;
				default:
					return name + ": " + value;
			}
		}

		bool reached(const std::optional<uint64_t>& since, uint64_t now, uint64_t wait)
		{
			return since && (now >= *since) && (now - *since >= wait);
		}
	} // namespace

	shell::Lang languageOf(const std::string& code)
	{
		if (code == "zh")
			return shell::Lang::Zh;
		if (code == "ja")
			return shell::Lang::Ja;
		return (code == "fr") ? shell::Lang::Fr : shell::Lang::En;
	}

	std::string panelWord(const std::string& english, shell::Lang lang)
	{
		const auto it = table().find(english);
		if (it == table().end())
			return english;
		switch (lang)
		{
			case shell::Lang::Zh:
				return it->second.at(0);
			case shell::Lang::Ja:
				return it->second.at(1);
			case shell::Lang::Fr:
				return it->second.at(2);
			default:
				return english;
		}
	}

	bool Form::takes(const Form& form) const
	{
		return ((codec == 0) || (codec == form.codec)) &&
		       ((chroma == 0) || (chroma == form.chroma)) &&
		       ((depth == 0) || (depth == form.depth));
	}

	static const char* codecName(uint32_t codec)
	{
		constexpr std::array<const char*, 5> names = { "", "H.264", "HEVC", "AV1", "AV2" };
		return (codec < names.size()) ? names.at(codec) : "";
	}

	static const char* chromaName(uint32_t chroma)
	{
		return (chroma == 444) ? "4:4:4" : ((chroma == 420) ? "4:2:0" : "");
	}

	static std::string depthName(uint32_t depth)
	{
		return (depth == 0) ? "" : (std::to_string(depth) + "-bit");
	}

	std::string formText(const Form& form, shell::Lang lang)
	{
		std::string text;
		for (const std::string part :
		     { std::string(codecName(form.codec)), std::string(chromaName(form.chroma)),
		       depthName(form.depth) })
		{
			if (!part.empty())
				text += (text.empty() ? "" : " ") + part;
		}
		return text.empty() ? panelWord("Automatic", lang) : text;
	}

	Form Codecs::with(Action row, uint32_t value) const
	{
		Form form = chosen;
		if (row == Action::Codec)
			form.codec = value;
		else if (row == Action::Colour)
			form.chroma = value;
		else if (row == Action::Depth)
			form.depth = value;
		return form;
	}

	bool Codecs::offers(Action row, uint32_t value) const
	{
		const auto form = with(row, value);
		return (form == Form{}) || std::any_of(can.begin(), can.end(),
		                                       [&](const Form& one) { return form.takes(one); });
	}

	std::string toText(const Kept& kept)
	{
		return std::string("side=") + (kept.side == Side::Left ? "left" : "right") +
		       "\nheight=" + std::to_string(kept.height) +
		       "\nhidden=" + (kept.hidden ? "yes" : "no") + "\n";
	}

	Kept fromText(const std::string& text, bool* whole)
	{
		Kept kept;
		bool side = false;
		bool height = false;
		bool hidden = false;
		std::istringstream in(text);
		std::string line;
		while (std::getline(in, line))
		{
			if ((line == "side=left") || (line == "side=right"))
			{
				kept.side = (line == "side=left") ? Side::Left : Side::Right;
				side = true;
			}
			else if ((line == "hidden=yes") || (line == "hidden=no"))
			{
				kept.hidden = (line == "hidden=yes");
				hidden = true;
			}
			else if (line.rfind("height=", 0) == 0)
			{
				const auto digits = line.substr(7);
				if (!digits.empty() && (digits.size() <= 4) &&
				    (digits.find_first_not_of("0123456789") == std::string::npos))
				{
					kept.height =
					    std::min<uint32_t>(static_cast<uint32_t>(std::stoul(digits)), 1000);
					height = true;
				}
			}
		}
		if (whole)
			*whole = side && height && hidden;
		return kept;
	}

	Kept startWith(Kept kept, const std::optional<topbar::Option>& option, bool key)
	{
		if (!option)
		{
			kept.hidden = kept.hidden && key;
			return kept;
		}
		kept.hidden = !option->on;
		if (option->place == topbar::Place::Left)
			kept.side = Side::Left;
		else if (option->place == topbar::Place::Right)
			kept.side = Side::Right;
		return kept;
	}

	Kept changed(Kept kept, const Kept& now, Change change)
	{
		if (change == Change::Place)
		{
			kept.side = now.side;
			kept.height = now.height;
		}
		else if (change == Change::Hidden)
			kept.hidden = now.hidden;
		return kept;
	}

	Panel::Panel(const Kept& kept, bool pinned) : _kept(kept), _pinned(pinned)
	{
	}

	float Panel::points(float value) const
	{
		return std::round(value * _frame.scale);
	}

	void Panel::setFrame(const Frame& frame)
	{
		_frame = frame;
		if (!(_frame.scale > 0.0F))
			_frame.scale = 1.0F;
	}

	bool Panel::setState(State state)
	{
		const auto values = [](const State& s)
		{
			return std::tie(s.lang, s.fullscreen, s.watchOnly, s.allScreens, s.fit, s.canView,
			                s.live, s.statistics, s.usb, s.usbState, s.usbClosed, s.camera, s.key,
			                s.keyboard, s.pointer, s.between, s.canActual, s.typing, s.covered,
			                s.files, s.copying, s.lenses, s.lens);
		};
		const auto sameDevice = [](const std::optional<Device>& a, const std::optional<Device>& b)
		{
			return (a.has_value() == b.has_value()) &&
			       (!a || ((a->on == b->on) && (a->live == b->live) && (a->used == b->used)));
		};
		const auto sameCodecs = [](const std::optional<Codecs>& a, const std::optional<Codecs>& b)
		{
			return (a.has_value() == b.has_value()) &&
			       (!a ||
			        ((a->live == b->live) && (a->waiting == b->waiting) &&
			         (a->chosen == b->chosen) && (a->can == b->can) && (a->inUse == b->inUse) &&
			         (a->keeps == b->keeps) && (a->keepable == b->keepable)));
		};
		const bool same =
		    (values(state) == values(_state)) && sameDevice(state.sound, _state.sound) &&
		    sameCodecs(state.codecs, _state.codecs) &&
		    sameDevice(state.microphone, _state.microphone) &&
		    std::equal(state.cameras.begin(), state.cameras.end(), _state.cameras.begin(),
		               _state.cameras.end(),
		               [](const Camera& a, const Camera& b)
		               {
			               return (a.name == b.name) && (a.here == b.here) && (a.on == b.on) &&
			                      (a.used == b.used);
		               }) &&
		    std::equal(state.usbDevices.begin(), state.usbDevices.end(), _state.usbDevices.begin(),
		               _state.usbDevices.end(),
		               [](const UsbDevice& a, const UsbDevice& b)
		               {
			               return (a.name == b.name) && (a.here == b.here) && (a.on == b.on) &&
			                      (a.disk == b.disk);
		               }) &&
		    std::equal(state.screens.begin(), state.screens.end(), _state.screens.begin(),
		               _state.screens.end(),
		               [](const Screen& a, const Screen& b)
		               {
			               return (a.number == b.number) && (a.shown == b.shown) &&
			                      (a.enabled == b.enabled);
		               });
		_state = std::move(state);
		/* pulled out again, or switched on in the panel: nothing to ask */
		if (_noteAsks && !stillAsks())
			note({}, 0);
		return !same;
	}

	std::string Panel::disks() const
	{
		std::string names;
		for (const auto& device : _state.usbDevices)
		{
			if (device.here && device.on && device.disk)
				names += (names.empty() ? "" : ", ") + device.name;
		}
		return names;
	}

	uint64_t Panel::confirmFor() const
	{
		return disks().empty() ? confirmMs : askMs; /* more words to read */
	}

	bool Panel::stillAsks() const
	{
		const auto [action, place] = *_noteAsks;
		if (action == Action::Disconnect)
			return !disks().empty();
		if (action == Action::Camera)
			return (place < _state.cameras.size()) && _state.cameras.at(place).here &&
			       !_state.cameras.at(place).on;
		if (place >= _state.usbDevices.size())
			return false;
		const auto& device = _state.usbDevices.at(place);
		return device.here && ((action == Action::UsbAnyway) || !device.on);
	}

	void Panel::placeButton()
	{
		const float size = points(_frame.touch ? buttonTouch : buttonSize);
		const float free = points(cornerFree);
		const bool keyboard = _frame.touch && !_state.typing;
		const float all = keyboard ? ((2.0F * size) + points(buttonGap)) : size;
		const float least = _frame.top + free;
		const float most = _frame.height - low() - free - all;
		float y = (_frame.height * static_cast<float>(_kept.height) / 1000.0F) - (size / 2.0F);
		/* a window too low for free corners: the middle */
		y = (most < least) ? ((_frame.top + _frame.height - low() - all) / 2.0F)
		                   : std::clamp(y, least, most);
		const float x = (_kept.side == Side::Left)
		                    ? (_frame.left + points(edgeGap))
		                    : (_frame.width - _frame.right - points(edgeGap) - size);
		_button = { std::round(x), std::round(y), size, size };
		_keyboard = {};
		if (keyboard)
			_keyboard = { _button.x, _button.y + size + points(buttonGap), size, size };
	}

	float Panel::low() const
	{
		return std::max(_frame.bottom, points(_state.covered));
	}

	void Panel::placeNote(const Measure& measure)
	{
		_noteLines.clear();
		_noteCells.clear();
		_noteRect = {};
		if (_note.empty())
			return;
		float room = _frame.width - _frame.left - _frame.right - (2.0F * points(gap));
		if (_noteAsks)
			room = std::min(room, points(_frame.touch ? panelTouch : panelWidth));
		const float inner = room - (2.0F * points(cellPad));
		_noteLines = topbar::wrapped(_note, inner, measure);
		float widest = 0.0F;
		for (const auto& line : _noteLines)
			widest = std::max(widest, std::ceil(measure(line)));
		const float w = std::min(room, widest + (2.0F * points(cellPad)));
		const float h = (static_cast<float>(_noteLines.size()) * points(lineHeight)) + points(gap);
		_noteRect = { _frame.left + points(gap) + std::floor((room - w) / 2.0F),
			          _frame.top + points(gap), w, h };
		if (!_noteAsks)
			return;

		/* beside the button, its two answers under the words */
		const float row = points(_frame.touch ? rowTouch : rowHeight);
		const float between = points(gap);
		const float high = h + row + between;
		const float x = (_kept.side == Side::Left) ? (_button.x + _button.w + between)
		                                           : (_button.x - between - room);
		_noteRect = {
			std::clamp(x, _frame.left, std::max(_frame.left, _frame.width - _frame.right - room)),
			std::clamp(_button.y, _frame.top, std::max(_frame.top, _frame.height - low() - high)),
			room, high
		};
		const float part = std::floor((room - (3.0F * between)) / 2.0F);
		float at = _noteRect.x + between;
		const auto [yes, place] = *_noteAsks;
		for (const auto& [action, text] :
		     { std::make_pair(yes, (yes == Action::UsbAnyway)    ? "Take it away"
		                           : (yes == Action::Disconnect) ? "Disconnect"
		                                                         : "Use"),
		       std::make_pair(Action::NotNow, "Not now") })
		{
			Cell cell;
			cell.kind = Kind::Press;
			cell.action = action;
			cell.value = place;
			cell.on = action == yes;
			cell.lines = { panelWord(text, _state.lang) };
			cell.rect = { at, _noteRect.y + h, part, row };
			_noteCells.push_back(std::move(cell));
			at += part + between;
		}
	}

	void Panel::layout(const Measure& measure)
	{
		placeButton();
		placeNote(measure);
		_cells.clear();
		_box = {};
		if (!_open)
			return;

		const auto lang = _state.lang;
		const bool sheet = _frame.touch && (_frame.width < points(sheetBelow));
		const float margin = points(gap);
		const float room = std::max(0.0F, _frame.width - _frame.left - _frame.right);
		float w = room;
		if (!sheet)
		{
			const float beside = room - _button.w - points(edgeGap) - (2.0F * margin);
			w = std::min(points(_frame.touch ? panelTouch : panelWidth),
			             std::max(beside, std::min(room, points(panelLeast))));
		}
		const float inner = w - (2.0F * points(pad));
		const float row = points(_frame.touch ? rowTouch : rowHeight);
		const float line = points(lineHeight);
		const float between = points(gap);
		const float side = points(cellPad);
		float y = points(pad);

		/* places a cell at x,y in the panel's own numbers; its height follows its text */
		const auto place = [&](Cell cell, const std::string& text, float x, float width)
		{
			const bool press = cell.kind == Kind::Press;
			const float end = cell.state.empty() ? 0.0F : (std::ceil(measure(cell.state)) + side);
			cell.lines =
			    topbar::wrapped(text, width - (press ? (2.0F * side) : 0.0F) - end, measure);
			const float tall = static_cast<float>(cell.lines.size()) * line;
			cell.rect = { x, y, width, press ? std::max(row, tall + between) : tall };
			_cells.push_back(std::move(cell));
			return _cells.back().rect.h;
		};
		const auto whole = [&](Cell cell, const std::string& text)
		{ y += place(std::move(cell), text, points(pad), inner) + between; };
		const auto heading = [&](const char* text)
		{
			y += between;
			Cell cell;
			cell.kind = Kind::Heading;
			whole(std::move(cell), panelWord(text, lang));
		};
		const auto words = [&](const std::string& text) { whole(Cell{}, text); };
		/* what this server or computer can't do */
		const auto grey = [&](const std::string& text)
		{
			Cell cell;
			cell.enabled = false;
			whole(std::move(cell), text);
		};
		using Choice = std::pair<Cell, std::string>;
		/* side by side in equal parts, under each other when a text does not fit its part */
		const auto pairOf = [&](const std::vector<Choice>& list)
		{
			const auto count = static_cast<float>(list.size());
			const float part = std::floor((inner - (between * (count - 1.0F))) / count);
			const bool fits = std::all_of(list.begin(), list.end(), [&](const Choice& c)
			                              { return measure(c.second) + (2.0F * side) <= part; });
			float x = points(pad);
			float tallest = 0.0F;
			for (const auto& [cell, text] : list)
			{
				if (!fits)
				{
					whole(cell, text);
					continue;
				}
				tallest = std::max(tallest, place(cell, text, x, part));
				x += part + between;
			}
			if (fits)
				y += tallest + between;
		};
		/* a name, then its choices, as many on a line as fit */
		const auto choices = [&](const char* name, const std::vector<Choice>& list)
		{
			const auto text = panelWord(name, lang);
			const float start = points(pad);
			const float width = std::min(inner, std::ceil(measure(text)));
			Cell label;
			label.kind = Kind::Label;
			std::ignore = place(std::move(label), text, start, width);
			_cells.back().rect.h = row; /* the painter puts it in the middle of the row */
			float x = start + width + side;
			float tallest = row;
			for (const auto& [cell, choice] : list)
			{
				const float need = std::min(inner, std::ceil(measure(choice)) + (2.0F * side));
				if ((x > start) && (x + need > start + inner))
				{
					y += tallest + between;
					x = start;
					tallest = row;
				}
				tallest = std::max(tallest, place(cell, choice, x, need));
				x += need + between;
			}
			y += tallest + between;
		};
		const auto pressed =
		    [](Action action, uint32_t value = 0, bool on = false, bool enabled = true)
		{
			Cell cell;
			cell.kind = Kind::Press;
			cell.action = action;
			cell.value = value;
			cell.on = on;
			cell.enabled = enabled;
			return cell;
		};
		const auto onOff = [&](bool on) { return panelWord(on ? "On" : "Off", lang); };

		/* the top */
		std::vector<Choice> top;
		if (_state.computers)
			whole(pressed(Action::Computers), panelWord("Computers", lang));
		if (_frame.touch)
		{
			top.emplace_back(pressed(Action::Keyboard, 0, _state.keyboard),
			                 panelWord("Keyboard", lang));
			top.emplace_back(pressed(Action::Finger),
			                 panelWord(_state.pointer ? "Pointer" : "Touch", lang));
			pairOf(top);
			top.clear();
			if (_state.files)
				top.emplace_back(pressed(Action::Files), panelWord("Files", lang));
		}
		else
			top.emplace_back(pressed(Action::Fullscreen),
			                 panelWord(_state.fullscreen ? "Window" : "Full screen", lang));
		top.emplace_back(pressed(Action::CtrlAltDel, 0, false, !_state.watchOnly), "Ctrl+Alt+Del");
		pairOf(top);
		if (_state.watchOnly)
			words(panelWord("You can only watch in this connection.", lang));
		auto leave = pressed(Action::Disconnect);
		leave.danger = _asked == Id{ Action::Disconnect, 0 };
		std::string text = "Disconnect";
		if (leave.danger)
			text = _state.copying ? "Files are still being copied. Press again to disconnect"
			       : disks().empty()
			           ? "Disconnect? Press again"
			           : "Disconnect? Eject {device} on the remote computer first, or press again";
		whole(std::move(leave), with(panelWord(text, lang), "{device}", disks()));

		heading("Screen");
		if (_state.screens.size() > 1)
		{
			std::vector<Choice> list;
			list.emplace_back(pressed(Action::Screen, 0, _state.allScreens),
			                  panelWord("All screens", lang));
			for (const auto& screen : _state.screens)
				list.emplace_back(
				    pressed(Action::Screen, screen.number, screen.shown && !_state.allScreens,
				            screen.enabled),
				    with(panelWord("Screen {n}", lang), "{n}", std::to_string(screen.number)));
			choices("Show", list);
		}
		choices("Picture",
		        { { pressed(Action::View, 1, _state.fit, _state.canView), panelWord("Fit", lang) },
		          { pressed(Action::View, 0, !_state.fit && !_state.between,
		                    _state.canView && (_state.canActual || !_state.fit)),
		            panelWord("Actual size", lang) } });

		heading("Connection");
		if (!_state.live.empty())
			words(_state.live);
		auto statistics = pressed(Action::Statistics, 0, _state.statistics);
		statistics.state = onOff(_state.statistics);
		whole(std::move(statistics), panelWord("Live statistics", lang));

		const auto device = [&](Action action, const char* name, const std::optional<Device>& what)
		{
			if (!what)
				return;
			auto cell = pressed(action, 0, what->on, what->live);
			cell.state = onOff(what->on);
			whole(std::move(cell), panelWord(name, lang));
			if (!what->live && !what->on)
				grey(panelWord("From the next connection", lang));
		};
		if (_state.codecs)
		{
			const auto& codecs = *_state.codecs;
			heading("Codec");
			const auto rowOf = [&](Action action, const char* name, uint32_t chosen,
			                       const std::vector<std::pair<uint32_t, std::string>>& values)
			{
				std::vector<Choice> list;
				for (const auto& [value, words] : values)
					list.emplace_back(
					    pressed(action, value, value == chosen,
					            codecs.live && !codecs.waiting && codecs.offers(action, value)),
					    words);
				choices(name, list);
			};
			const auto automatic = panelWord("Automatic", lang);
			rowOf(Action::Codec, "Codec", codecs.chosen.codec,
			      { { 0, automatic },
			        { 2, codecName(2) },
			        { 3, codecName(3) },
			        { 4, codecName(4) },
			        { 1, codecName(1) } });
			rowOf(Action::Colour, "Colour", codecs.chosen.chroma,
			      { { 0, automatic }, { 420, chromaName(420) }, { 444, chromaName(444) } });
			rowOf(Action::Depth, "Depth", codecs.chosen.depth,
			      { { 0, automatic }, { 8, depthName(8) }, { 10, depthName(10) } });
			if (!codecs.inUse.empty())
				words(named(panelWord("In use", lang), codecs.inUse, lang));
			if (!codecs.live)
				grey(panelWord("From the next connection", lang));
			if (codecs.keeps)
				whole(pressed(Action::Keep, 0, false,
				              codecs.live && !codecs.waiting && codecs.keepable),
				      panelWord("Keep for this computer", lang));
		}
		if (_state.sound || _state.microphone)
		{
			heading("Sound");
			device(Action::Sound, "Remote sound", _state.sound);
			device(Action::Microphone, "Microphone", _state.microphone);
		}

		heading("Devices");
		bool usb = false;
		for (uint32_t i = 0; (_state.usbState == Usb::Listed) && (i < _state.usbDevices.size());
		     i++)
		{
			const auto& what = _state.usbDevices.at(i);
			if (!what.here)
				continue;
			usb = true;
			auto cell = pressed(Action::Usb, i, what.on);
			if ((_asked == Id{ Action::Usb, i }) && what.on && what.disk)
			{
				cell.danger = true;
				whole(
				    std::move(cell),
				    with(panelWord("Eject {device} on the remote computer first, then press again",
				                   lang),
				         "{device}", what.name));
				continue;
			}
			cell.state = onOff(what.on);
			/* many are called "USB …" themselves */
			whole(std::move(cell),
			      (what.name.rfind("USB", 0) == 0) ? what.name : ("USB: " + what.name));
		}
		if (!usb && (_state.usbState != Usb::None))
			words(named("USB", onOff(_state.usb), lang));
		if (_state.usbState == Usb::Refused)
			grey(panelWord("This server takes no USB devices.", lang));
		else if ((_state.usbState == Usb::Listed) && (_state.usbClosed > 0))
			grey(with(
			    panelWord("USB: this program may not open {n} of this computer's devices.", lang),
			    "{n}", std::to_string(_state.usbClosed)));
		bool camera = false;
		for (uint32_t i = 0; i < _state.cameras.size(); i++)
		{
			const auto& what = _state.cameras.at(i);
			if (!what.here)
				continue;
			camera = true;
			auto cell = pressed(Action::Camera, i, what.on);
			cell.state = onOff(what.on);
			whole(std::move(cell), what.name);
		}
		if (!camera && (_state.lenses.size() > 1))
		{
			std::vector<Choice> list;
			for (uint32_t i = 0; i < _state.lenses.size(); i++)
				list.emplace_back(pressed(Action::Lens, i, _state.lens == i), _state.lenses.at(i));
			choices("Camera", list);
		}
		else if (!camera)
			words(named(panelWord("Camera", lang), onOff(_state.camera), lang));

		heading("This button");
		choices(
		    "Side",
		    { { pressed(Action::Side, 0, _kept.side == Side::Right), panelWord("Right", lang) },
		      { pressed(Action::Side, 1, _kept.side == Side::Left), panelWord("Left", lang) } });
		if (!_frame.touch)
		{
			/* without the key nothing else would open the panel; a hidden one can come back */
			auto hide = pressed(Action::Hide, 0, _kept.hidden, !_state.key.empty() || _kept.hidden);
			hide.state = onOff(_kept.hidden);
			whole(std::move(hide), panelWord("Hide the button", lang));
		}
		if (!_frame.touch || _state.typing)
			words(with(panelWord("Key: {key}", lang), "{key}",
			           _state.key.empty() ? panelWord("Off", lang) : _state.key));

		_content = y - between + points(pad);
		float highest = std::max(0.0F, _frame.height - _frame.top - low() - (2.0F * margin));
		/* as wide as the window: on the larger side of the buttons, which stay free, as nothing
		 * else would close it */
		const float last =
		    (_keyboard.h > 0.0F) ? (_keyboard.y + _keyboard.h) : (_button.y + _button.h);
		const float over = _button.y - margin - _frame.top;
		const float under = _frame.height - low() - last - margin;
		if (sheet)
			highest = std::max({ 0.0F, over, under });
		const float h = std::min(_content, highest);
		if (sheet)
			_box = { _frame.left, (over > under) ? _frame.top : (_frame.height - low() - h), w, h };
		else
		{
			const float x = (_kept.side == Side::Left) ? (_button.x + _button.w + margin)
			                                           : (_button.x - margin - w);
			const float low = _frame.left;
			const float high = std::max(low, _frame.width - _frame.right - w);
			const float up = _frame.top + margin;
			_box = { std::clamp(x, low, high),
				     std::clamp(_button.y, up, std::max(up, up + highest - h)), w, h };
		}

		const auto focus = focused();
		if (_showFocus && focus)
		{
			const auto& r = _cells.at(*focus).rect;
			_scroll = std::min(_scroll, r.y - points(pad));
			_scroll = std::max(_scroll, r.y + r.h + points(pad) - h);
		}
		_showFocus = false;
		_scroll = std::clamp(_scroll, 0.0F, std::max(0.0F, _content - h));
		for (auto& cell : _cells)
		{
			cell.rect.x += _box.x;
			cell.rect.y += _box.y - _scroll;
		}
		if (_hover && (*_hover >= _cells.size()))
			_hover.reset();
	}

	bool Panel::onButton(float x, float y) const
	{
		if (_kept.hidden || (_button.w <= 0.0F))
			return false;
		const float r = _button.w / 2.0F;
		return std::hypot(x - (_button.x + r), y - (_button.y + r)) <= r;
	}

	bool Panel::onKeyboard(float x, float y) const
	{
		if (_kept.hidden || (_keyboard.w <= 0.0F))
			return false;
		const float r = _keyboard.w / 2.0F;
		return std::hypot(x - (_keyboard.x + r), y - (_keyboard.y + r)) <= r;
	}

	bool Panel::nearButton(float x, float y) const
	{
		const float r = _button.w / 2.0F;
		return !_kept.hidden &&
		       (std::hypot(x - (_button.x + r), y - (_button.y + r)) <= r + points(nearby));
	}

	bool Panel::covers(float x, float y) const
	{
		return _open || _grip || onButton(x, y) || onKeyboard(x, y) ||
		       (_noteAsks && _noteRect.contains(x, y));
	}

	std::optional<size_t> Panel::hit(float x, float y) const
	{
		if (!_open || !_box.contains(x, y))
			return std::nullopt;
		for (size_t i = 0; i < _cells.size(); i++)
		{
			if ((_cells.at(i).kind == Kind::Press) && _cells.at(i).rect.contains(x, y))
				return i;
		}
		return std::nullopt;
	}

	void Panel::bright(uint64_t now)
	{
		_brightAt = now;
	}

	bool Panel::wake(uint64_t now)
	{
		const bool redraw = faded();
		bright(now);
		return redraw && !_kept.hidden;
	}

	void Panel::open(uint64_t now, bool byKey)
	{
		_open = true;
		if (_noteAsks)
			note({}, now);
		_scroll = 0.0F;
		_hover.reset();
		_focus.reset();
		if (byKey)
			_focus = Id{ _frame.touch ? Action::Keyboard : Action::Fullscreen, 0 };
		bright(now);
	}

	void Panel::close(uint64_t now)
	{
		if (!_open)
			return;
		_open = false;
		_hold.reset();
		_askedAt.reset();
		_asked.reset();
		_focus.reset();
		_hover.reset();
		bright(now);
	}

	void Panel::toggle(uint64_t now)
	{
		_grip.reset();
		if (_open)
			close(now);
		else
			open(now, true);
	}

	Panel::Result Panel::run(const Cell& cell, uint64_t now)
	{
		Result result;
		result.taken = true;
		if (!cell.enabled)
			return result;
		result.redraw = true;
		const Id id{ cell.action, cell.value };
		const bool again = std::exchange(_asked, std::nullopt) == id;
		_askedAt.reset();
		const bool ejects =
		    (cell.action == Action::Usb) && (cell.value < _state.usbDevices.size()) &&
		    _state.usbDevices.at(cell.value).on && _state.usbDevices.at(cell.value).disk;
		if (!again && (ejects || (cell.action == Action::Disconnect)))
		{
			_asked = id;
			_askedAt = now;
			return result;
		}
		if (ejects)
		{
			result.action = Action::UsbAnyway;
			result.value = cell.value;
			return result;
		}
		switch (cell.action)
		{
			case Action::Disconnect:
				close(now);
				break;
			case Action::Fullscreen:
			case Action::CtrlAltDel:
			case Action::Keyboard: /* to type, and to see where */
			case Action::Finger:
			case Action::Files:
			case Action::Computers:
				close(now);
				break;
			case Action::Screen:
			case Action::View:
			case Action::Lens:
			case Action::Codec:
			case Action::Colour:
			case Action::Depth:
				if (cell.on)
					return result; /* it is so already */
				break;
			case Action::Side:
				_kept.side = (cell.value == 1) ? Side::Left : Side::Right;
				result.change = Change::Place;
				return result;
			case Action::Hide:
				_kept.hidden = !_kept.hidden;
				if (_kept.hidden)
					note(with(panelWord("The button is hidden. {key} opens this panel.",
					                    _state.lang),
					          "{key}", _state.key),
					     now, hiddenNoteMs);
				result.change = Change::Hidden;
				return result;
			default:
				break;
		}
		result.action = cell.action;
		result.value = cell.value;
		return result;
	}

	Panel::Result Panel::press(float x, float y, uint64_t now)
	{
		Result result;
		if (const bool keyboard = onKeyboard(x, y); keyboard || onButton(x, y))
		{
			_grip = Grip{ x, y, false, keyboard };
			result.taken = true;
			result.redraw = faded();
			bright(now);
			return result;
		}
		if (!_open && _noteAsks && _noteRect.contains(x, y))
		{
			result.taken = true;
			const auto pressed =
			    std::find_if(_noteCells.begin(), _noteCells.end(),
			                 [&](const Cell& cell) { return cell.rect.contains(x, y); });
			if (pressed == _noteCells.end())
				return result;
			result.redraw = true;
			if (pressed->action != Action::NotNow)
			{
				result.action = pressed->action;
				result.value = pressed->value;
			}
			note({}, now);
			return result;
		}
		if (!_open)
			return result;
		if (!_box.contains(x, y))
		{
			close(now);
			result.taken = true;
			result.redraw = true;
			return result;
		}
		result.taken = true;
		const auto index = hit(x, y);
		if (_frame.touch)
		{
			_hold = Hold{ x, y, _scroll, false, std::nullopt };
			if (index)
				_hold->row = Id{ _cells.at(*index).action, _cells.at(*index).value };
			_hover = index;
			result.redraw = index.has_value();
			return result;
		}
		if (!index)
			return result;
		const Cell cell = _cells.at(*index);
		_focus.reset();
		return run(cell, now);
	}

	/* a finger in the open panel went far enough to scroll it, or is still a press */
	bool Panel::scrolls(float x, float y)
	{
		if (!_hold->drag && (std::hypot(x - _hold->x, y - _hold->y) <= points(dragFrom)))
			return false;
		_hold->drag = true;
		_hover.reset();
		_scroll = std::clamp(_hold->scroll + _hold->y - y, 0.0F, std::max(0.0F, _content - _box.h));
		return true;
	}

	Panel::Result Panel::motion(float x, float y, uint64_t now)
	{
		Result result;
		const bool was = faded();
		if (_grip)
		{
			result.taken = true;
			if (!_grip->drag && (std::hypot(x - _grip->x, y - _grip->y) > points(dragFrom)))
				_grip->drag = true;
			if (_grip->drag && (_frame.height > 0.0F))
			{
				_kept.side = (x < _frame.width / 2.0F) ? Side::Left : Side::Right;
				/* kept where it can stand, not where the pointer went */
				const float middle = _grip->keyboard ? (y - (_keyboard.y - _button.y)) : y;
				_kept.height = static_cast<uint32_t>(
				    std::lround(std::clamp(middle / _frame.height, 0.0F, 1.0F) * 1000.0F));
				placeButton();
				_kept.height = static_cast<uint32_t>(
				    std::lround((_button.y + (_button.h / 2.0F)) / _frame.height * 1000.0F));
				result.redraw = true;
			}
			return result;
		}
		if (_hold)
		{
			result.taken = true;
			result.redraw = scrolls(x, y);
			return result;
		}
		const bool close = nearButton(x, y);
		if (close || _near)
			bright(now);
		_near = close;
		const auto hover = hit(x, y);
		result.redraw = (hover != _hover) || (was != faded());
		_hover = hover;
		result.taken = covers(x, y);
		return result;
	}

	Panel::Result Panel::release(float x, float y, uint64_t now)
	{
		Result result;
		if (const auto hold = std::exchange(_hold, std::nullopt))
		{
			result.taken = true;
			result.redraw = true;
			_hover.reset();
			const auto index = hit(x, y);
			if (hold->drag || !index ||
			    (Id{ _cells.at(*index).action, _cells.at(*index).value } != hold->row))
				return result;
			_focus.reset();
			return run(Cell(_cells.at(*index)), now);
		}
		if (!_grip)
			return result;
		const bool drag = _grip->drag;
		const bool keyboard = _grip->keyboard;
		/* a finger that the system took (it slid over the app's edge) presses nothing */
		const bool lost = _frame.touch && !drag && !onButton(x, y) && !onKeyboard(x, y);
		_grip.reset();
		bright(now);
		result.taken = true;
		result.redraw = true;
		if (drag)
		{
			result.change = Change::Place;
			return result;
		}
		if (lost)
			return result;
		if (keyboard)
		{
			close(now);
			result.action = Action::Keyboard;
			return result;
		}
		if (_open)
			close(now);
		else
			open(now, false);
		return result;
	}

	Panel::Result Panel::wheel(float x, float y, float down)
	{
		Result result;
		result.taken = covers(x, y);
		if (!_open)
			return result;
		const float before = _scroll;
		_scroll = std::clamp(_scroll + (down * points(wheelStep)), 0.0F,
		                     std::max(0.0F, _content - _box.h));
		_hover.reset();
		result.redraw = std::fabs(before - _scroll) > 0.0F;
		return result;
	}

	Panel::Result Panel::key(Key key, uint64_t now)
	{
		Result result;
		if (!_open)
			return result;
		result.taken = true;
		if (key == Key::Close)
		{
			close(now);
			result.redraw = true;
			return result;
		}
		const auto at = focused();
		if (key == Key::Press)
			return at ? run(Cell(_cells.at(*at)), now) : result;

		const auto count = _cells.size();
		if (count == 0)
			return result;
		const bool next = key == Key::Next;
		size_t i = at ? *at : (next ? (count - 1) : 0);
		for (size_t tried = 0; tried < count; tried++)
		{
			i = next ? ((i + 1) % count) : ((i + count - 1) % count);
			const auto& cell = _cells.at(i);
			if ((cell.kind != Kind::Press) || !cell.enabled)
				continue;
			_focus = Id{ cell.action, cell.value };
			_showFocus = true;
			result.redraw = true;
			break;
		}
		return result;
	}

	bool Panel::leave(uint64_t now)
	{
		const bool redraw = _hover.has_value();
		_hover.reset();
		if (_near)
			bright(now);
		_near = false;
		return redraw;
	}

	void Panel::note(std::string text, uint64_t now, uint64_t forMs)
	{
		_note = std::move(text);
		_noteFor = forMs;
		_noteAsks.reset();
		_noteCells.clear();
		_noteAt = now;
		if (_note.empty())
			_noteAt.reset();
	}

	void Panel::askCamera(uint32_t place, uint64_t now)
	{
		if (!_open && (place < _state.cameras.size()))
			ask("{device} is plugged in. Use it on the remote desktop?",
			    _state.cameras.at(place).name, { Action::Camera, place }, now);
	}

	void Panel::askUsb(uint32_t place, uint64_t now)
	{
		if (!_open && (place < _state.usbDevices.size()))
			ask("{device} is plugged in. Use it on the remote desktop?",
			    _state.usbDevices.at(place).name, { Action::Usb, place }, now);
	}

	void Panel::askWriting(uint32_t place, uint64_t now)
	{
		if (place >= _state.usbDevices.size())
			return;
		close(now);
		ask("{device} is still being written to. Take it away anyway?",
		    _state.usbDevices.at(place).name, { Action::UsbAnyway, place }, now);
	}

	void Panel::ask(const char* question, const std::string& device, Id yes, uint64_t now)
	{
		note(with(panelWord(question, _state.lang), "{device}", device), now, askMs);
		_noteAsks = yes;
		bright(now);
		if (!stillAsks()) /* gone again before it was asked */
			note({}, now);
	}

	bool Panel::mayLeave(uint64_t now)
	{
		const auto names = disks();
		if (names.empty())
			return true;
		if (_noteAsks && (_noteAsks->first == Action::Disconnect))
			return now - _noteAt.value_or(now) >= leaveTwiceMs;
		close(now);
		ask("Eject {device} on the remote computer first. Disconnect now?", names,
		    { Action::Disconnect, 0 }, now);
		return false;
	}

	bool Panel::questioned() const
	{
		return _noteAsks.has_value();
	}

	const std::vector<Cell>& Panel::noteCells() const
	{
		return _noteCells;
	}

	bool Panel::tick(uint64_t now)
	{
		bool redraw = false;
		if (!_pinned && !_open && !_near && !_grip && !recording() && !filming() &&
		    reached(_brightAt, now, brightMs))
		{
			_brightAt.reset();
			redraw = !_kept.hidden;
		}
		if (reached(_askedAt, now, confirmFor()))
		{
			_askedAt.reset();
			_asked.reset();
			redraw = true;
		}
		if (reached(_noteAt, now, _noteFor))
		{
			note({}, now);
			redraw = true;
		}
		return redraw;
	}

	std::optional<uint64_t> Panel::deadline() const
	{
		std::optional<uint64_t> next;
		const auto earliest = [&](const std::optional<uint64_t>& since, uint64_t wait)
		{
			if (since && (!next || (*since + wait < *next)))
				next = *since + wait;
		};
		if (!_pinned && !_open && !_near && !_grip && !recording() && !filming() && !_kept.hidden)
			earliest(_brightAt, brightMs);
		earliest(_askedAt, confirmFor());
		earliest(_noteAt, _noteFor);
		return next;
	}

	bool Panel::faded() const
	{
		return _blocked ||
		       (!_pinned && !_open && !_near && !_grip && !recording() && !filming() && !_brightAt);
	}

	bool Panel::recording() const
	{
		return _state.microphone && _state.microphone->used;
	}

	bool Panel::filming() const
	{
		return std::any_of(_state.cameras.begin(), _state.cameras.end(),
		                   [](const Camera& camera) { return camera.used; });
	}

	void Panel::setBlocked(bool blocked)
	{
		_blocked = blocked;
	}

	const std::vector<std::string>& Panel::noteLines() const
	{
		return _noteLines;
	}

	Rect Panel::noteRect() const
	{
		return _noteRect;
	}

	bool Panel::open() const
	{
		return _open;
	}

	bool Panel::asking() const
	{
		return _askedAt.has_value();
	}

	bool Panel::hidden() const
	{
		return _kept.hidden;
	}

	const Kept& Panel::kept() const
	{
		return _kept;
	}

	Rect Panel::button() const
	{
		return _button;
	}

	Rect Panel::keyboardButton() const
	{
		return _keyboard;
	}

	Rect Panel::box() const
	{
		return _box;
	}

	const std::vector<Cell>& Panel::cells() const
	{
		return _cells;
	}

	std::optional<size_t> Panel::focused() const
	{
		if (!_focus)
			return std::nullopt;
		for (size_t i = 0; i < _cells.size(); i++)
		{
			const auto& cell = _cells.at(i);
			if ((cell.kind == Kind::Press) && (Id{ cell.action, cell.value } == *_focus))
				return i;
		}
		return std::nullopt;
	}

	std::optional<size_t> Panel::hovered() const
	{
		return _hover;
	}

	Rect Panel::scrollMark() const
	{
		if (!_open || (_content <= _box.h) || (_content <= 0.0F))
			return {};
		const float h = std::round(_box.h * _box.h / _content);
		const float w = points(3.0F);
		const float y = _box.y + std::round((_box.h - h) * _scroll / (_content - _box.h));
		return { _box.x + _box.w - w - points(3.0F), y, w, h };
	}

	const State& Panel::state() const
	{
		return _state;
	}
} // namespace sdl::panel
