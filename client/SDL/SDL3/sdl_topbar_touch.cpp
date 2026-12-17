/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the top bar of a phone or a tablet, what it shows and what a finger on it does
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

#include "sdl_topbar_model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>

namespace sdl::topbar
{
	namespace
	{
		/* points; 44 is the least Apple gives a finger */
		constexpr float placeHeight = 44.0F;
		constexpr float placeWidth = 92.0F;
		constexpr float listGap = 6.0F;
		constexpr float listPad = 16.0F;
		constexpr float tickWidth = 28.0F;
		constexpr float listWidth = 240.0F;
		constexpr float lineHeight = 21.0F;
		constexpr float leastRow = 30.0F;
		constexpr float handleWidth = 72.0F;
		constexpr float handleHeight = 24.0F;

		using Words = std::array<const char*, 3>; /* zh, ja, fr; English is the key */

		/* the owner's product words (phone build 2) */
		const std::map<std::string, Words>& table()
		{
			static const std::map<std::string, Words> words = {
				{ "Keyboard", { "键盘", "キーボード", "Clavier" } },
				{ "Touch", { "触摸", "タッチ", "Tactile" } },
				{ "Pointer", { "指针", "ポインター", "Pointeur" } },
				{ "Screens", { "屏幕", "画面", "Écrans" } },
				{ "Files", { "文件", "ファイル", "Fichiers" } },
				{ "More", { "更多", "その他", "Plus" } },
				{ "Slide to move the pointer, tap to click. To drag: tap, then touch again and "
				  "slide.",
				  { "滑动可移动指针，轻点即单击。拖动：轻点后立即再次按住并滑动。",
				    "スライドでポインターを移動、タップでクリックします。ドラッグするには、タップ"
				    "してすぐにもう一度触れ、そのままスライドします。",
				    "Glissez pour déplacer le pointeur, touchez pour cliquer. Pour faire glisser "
				    "un "
				    "objet : touchez, puis touchez de nouveau et glissez." } },
				{ "Tap where you want to click.",
				  { "轻点要单击的位置。", "クリックしたい場所をタップしてください。",
				    "Touchez l'endroit où vous voulez cliquer." } },
				{ "All screens", { "所有屏幕", "すべての画面", "Tous les écrans" } },
				{ "Screen {n} · {w} × {h}",
				  { "屏幕 {n} · {w} × {h}", "画面 {n} · {w} × {h}", "Écran {n} · {w} × {h}" } },
				{ "main", { "主屏幕", "メイン", "principal" } },
				{ "not shared by the server",
				  { "服务器未共享", "サーバーが共有していません", "non partagé par le serveur" } },
				{ "Fit to the screen", { "适合屏幕", "画面に合わせる", "Adapter à l'écran" } },
				{ "Actual size (1:1)",
				  { "实际大小（1:1）", "実際のサイズ（1:1）", "Taille réelle (1:1)" } },
				{ "Camera", { "摄像头", "カメラ", "Caméra" } },
				{ "Camera: {name}", { "摄像头：{name}", "カメラ：{name}", "Caméra : {name}" } },
				{ "Info", { "信息", "情報", "Infos" } },
				{ "Keep the bar visible",
				  { "始终显示工具栏", "バーを常に表示", "Garder la barre affichée" } },
				{ "Disconnect", { "断开", "切断", "Déconnecter" } },
				{ "Files are still being copied. Disconnect anyway?",
				  { "文件仍在复制。仍要断开吗？", "ファイルをコピー中です。それでも切断しますか？",
				    "Des fichiers sont en cours de copie. Déconnecter quand même ?" } },
			};
			return words;
		}

		void replace(std::string& text, const std::string& what, const std::string& with)
		{
			const auto at = text.find(what);
			if (at != std::string::npos)
				text.replace(at, what.size(), with);
		}

		/* one character of UTF-8 text from `at` on: its bytes, and its number */
		std::pair<size_t, uint32_t> character(const std::string& text, size_t at)
		{
			const auto first = static_cast<uint8_t>(text.at(at));
			size_t bytes = 1;
			uint32_t code = first;
			if (first >= 0xF0)
			{
				bytes = 4;
				code = first & 0x07U;
			}
			else if (first >= 0xE0)
			{
				bytes = 3;
				code = first & 0x0FU;
			}
			else if (first >= 0xC0)
			{
				bytes = 2;
				code = first & 0x1FU;
			}
			bytes = std::min(bytes, text.size() - at);
			for (size_t i = 1; i < bytes; i++)
				code = (code << 6U) | (static_cast<uint8_t>(text.at(at + i)) & 0x3FU);
			return { bytes, code };
		}

		bool wide(uint32_t code)
		{
			return (code >= 0x2E80) && (code < 0xFFF0);
		}

		/* never the first of a line: 、。」』】〕ー！），．：；？ and small kana */
		bool closing(uint32_t code)
		{
			static const std::array<uint32_t, 25> marks = {
				0x3001, 0x3002, 0x300D, 0x300F, 0x3011, 0x3015, 0x30FC, 0xFF01, 0xFF09,
				0xFF0C, 0xFF0E, 0xFF1A, 0xFF1B, 0xFF1F, 0x3063, 0x3083, 0x3085, 0x3087,
				0x30C3, 0x30E3, 0x30E5, 0x30E7, 0x30A1, 0x30A3, 0x30A7
			};
			return std::find(marks.begin(), marks.end(), code) != marks.end();
		}
	} // namespace

	std::string barWord(const std::string& english, shell::Lang lang)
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

	std::string fingerNote(bool pointer, shell::Lang lang)
	{
		return barWord(pointer ? "Slide to move the pointer, tap to click. To drag: tap, then "
		                         "touch again and slide."
		                       : "Tap where you want to click.",
		               lang);
	}

	std::string touchScreenText(const overlay::ServerScreen& screen, shell::Lang lang)
	{
		auto text = barWord("Screen {n} · {w} × {h}", lang);
		replace(text, "{n}", std::to_string(screen.number));
		replace(text, "{w}", std::to_string(screen.width));
		replace(text, "{h}", std::to_string(screen.height));
		if (screen.primary)
			text += " · " + barWord("main", lang);
		if (!screen.shared)
			text += " · " + barWord("not shared by the server", lang);
		return text;
	}

	std::vector<std::string> wrapped(const std::string& text, float width, const Measure& measure)
	{
		std::vector<std::string> lines;
		std::string line;  /* what fits so far, up to the last place to break */
		std::string piece; /* what must stay together after it */
		const auto flush = [&]()
		{
			if (!line.empty() && (measure(line + piece) > width))
			{
				while (!line.empty() && (line.back() == ' '))
					line.pop_back();
				lines.push_back(std::exchange(line, {}));
			}
			line += std::exchange(piece, {});
		};
		for (size_t at = 0; at < text.size();)
		{
			const auto [bytes, code] = character(text, at);
			const auto one = text.substr(at, bytes);
			at += bytes;
			if (wide(code) && !closing(code))
				flush();
			piece += one;
			if (code == ' ')
				flush();
			else if (wide(code))
			{
				const auto next = (at < text.size()) ? character(text, at).second : 0U;
				if (!closing(next))
					flush();
			}
		}
		flush();
		if (!line.empty())
			lines.push_back(line);
		return lines;
	}

	std::vector<Item> TopBar::touchPlaces() const
	{
		const auto lang = _state.lang;
		std::vector<Item> list;
		const auto add = [&](Action action, const char* text, const char* icon, bool on)
		{
			Item item{ action, barWord(text, lang), {}, on, true };
			item.icon = icon;
			list.push_back(std::move(item));
		};
		add(Action::Keyboard, "Keyboard", "keyboard", _state.keyboard);
		/* the mode that is on now, not the one a tap brings */
		if (_state.pointer)
			add(Action::Finger, "Pointer", "cursorarrow", false);
		else
			add(Action::Finger, "Touch", "hand.tap", false);
		if (_state.screensTold && (_state.screens.size() > 1))
			add(Action::Screens, "Screens", "display.2", _menu && (_list == List::Screens));
		if (_state.files)
			add(Action::Files, "Files", "folder", false);
		add(Action::More, "More", "ellipsis.circle", _menu && (_list != List::Screens));
		return list;
	}

	std::vector<Item> TopBar::touchList() const
	{
		const auto lang = _state.lang;
		std::vector<Item> list;
		if (_list == List::Screens)
		{
			const bool all = _state.ownView
			                     ? (_state.ownScreen == 0)
			                     : std::all_of(_state.screens.begin(), _state.screens.end(),
			                                   [](const auto& screen) { return screen.shared; });
			list.push_back({ Action::Screen, barWord("All screens", lang), {}, all, true, 0 });
			for (const auto& screen : _state.screens)
				list.push_back(
				    { Action::Screen,
				      touchScreenText(screen, lang),
				      {},
				      _state.ownView ? (screen.number == _state.ownScreen) : screen.shared,
				      !_state.ownView || screen.shared,
				      screen.number });
			return list;
		}
		if (_list == List::Cameras)
		{
			for (uint32_t x = 0; x < _state.lenses.size(); x++)
				list.push_back(
				    { Action::Lens, _state.lenses.at(x), {}, _state.lens == x, true, x });
			return list;
		}
		Item fit{ Action::View, barWord("Fit to the screen", lang), {}, _state.fit, true };
		list.push_back(std::move(fit));
		list.push_back({ Action::View,
		                 barWord("Actual size (1:1)", lang),
		                 {},
		                 _state.actual,
		                 _state.canActual });
		if (_state.lenses.size() > 1)
		{
			const bool known = _state.lens && (*_state.lens < _state.lenses.size());
			auto text = barWord(known ? "Camera: {name}" : "Camera", lang);
			if (known)
				replace(text, "{name}", _state.lenses.at(*_state.lens));
			list.push_back({ Action::Cameras, std::move(text), {}, false, true });
		}
		list.push_back({ Action::Info, barWord("Info", lang), {}, _state.info, true });
		list.push_back({ Action::CtrlAltDel, "Ctrl+Alt+Del", {}, false, true });
		list.push_back({ Action::Pin, barWord("Keep the bar visible", lang), {}, _pinned, true });
		if (_askedAt)
			list.push_back({ Action::Text,
			                 barWord("Files are still being copied. Disconnect anyway?", lang),
			                 {},
			                 false,
			                 false });
		Item end{ Action::Disconnect, barWord("Disconnect", lang), {}, false, true };
		end.danger = true;
		list.push_back(std::move(end));
		return list;
	}

	void TopBar::layoutTouch(const Measure& measure)
	{
		const auto px = [this](float points) { return std::round(points * _scale); };
		const float top = std::round(_safeTop);
		const float left = std::round(_safeLeft);
		const float room = std::max(0.0F, _width - _safeLeft - _safeRight);
		const float h = px(placeHeight);
		_tooWide = 1.0F;
		_items.clear();
		_menuItems.clear();
		_menuRect = {};
		_noteRect = {};

		if (_open)
		{
			_items = touchPlaces();
			const auto count = static_cast<float>(_items.size());
			const float w = std::floor(std::min(px(placeWidth), room / count));
			float x = left + std::floor((room - (w * count)) / 2.0F);
			_bar = { x, top, w * count, h };
			for (auto& item : _items)
			{
				item.rect = { x, top, w, h };
				item.lines = { item.text };
				x += w;
			}
		}
		else
		{
			const float w = px(handleWidth);
			_bar = { left + std::floor((room - w) / 2.0F), top, w, px(handleHeight) };
			Item handle{ Action::Handle, {}, _bar, false, true };
			_items.push_back(std::move(handle));
		}

		const float under = top + h + px(listGap);
		if (!_note.empty())
		{
			const float pad = px(listPad);
			const float most = std::min(room - (2.0F * px(listGap)), px(480.0F)) - (2.0F * pad);
			const auto lines = wrapped(_note, most, measure);
			float widest = 0.0F;
			for (const auto& line : lines)
				widest = std::max(widest, std::ceil(measure(line)));
			const float w = widest + (2.0F * pad);
			_noteRect = { left + std::floor((room - w) / 2.0F), under, w,
				          (static_cast<float>(lines.size()) * px(lineHeight)) + pad };
		}

		if (!_menu || !_open)
		{
			_menu = false;
			return;
		}
		const auto anchor = std::find_if(
		    _items.begin(), _items.end(), [this](const Item& item)
		    { return item.action == ((_list == List::Screens) ? Action::Screens : Action::More); });
		if (anchor == _items.end())
		{
			_menu = false;
			return;
		}
		auto list = touchList();
		if (list.empty())
		{
			_menu = false;
			return;
		}
		const float sides = px(tickWidth) + (2.0F * px(listPad));
		float w = px(listWidth);
		for (auto& item : list)
			w = std::max(w, std::ceil(measure(item.text)) + sides);
		w = std::min(w, room);
		float total = 0.0F;
		for (auto& item : list)
		{
			item.lines = wrapped(item.text, w - sides, measure);
			const auto extra = static_cast<float>(std::max<size_t>(item.lines.size(), 1) - 1);
			item.rect.h = h + (extra * px(lineHeight));
			total += item.rect.h;
		}
		/* many screens on a phone held on its side: lower rows, all of them there */
		const float most = _height - under - px(listGap);
		if ((_height > 0.0F) && (total > most))
		{
			const float less = std::max(most / total, leastRow / placeHeight);
			total = 0.0F;
			for (auto& item : list)
			{
				item.rect.h = std::floor(item.rect.h * less);
				total += item.rect.h;
			}
		}
		const float x = std::clamp(anchor->rect.x + std::floor((anchor->rect.w - w) / 2.0F), left,
		                           left + std::max(0.0F, room - w));
		float y = under;
		for (auto& item : list)
		{
			item.rect = { x, y, w, item.rect.h };
			y += item.rect.h;
		}
		_menuRect = { x, under, w, total };
		_menuItems = std::move(list);
	}

	bool TopBar::hold(float x, float y)
	{
		_menuHover = _menu ? hit(_menuItems, x, y) : std::nullopt;
		_hover = _menuHover ? std::nullopt : hit(_items, x, y);
		_leftAt.reset(); /* a finger is on it: it does not hide */
		return _hover || _menuHover;
	}

	TopBar::Click TopBar::release(float x, float y, uint64_t now)
	{
		const auto hover = std::exchange(_hover, std::nullopt);
		const auto menuHover = std::exchange(_menuHover, std::nullopt);
		const auto nowMenu = _menu ? hit(_menuItems, x, y) : std::nullopt;
		const auto nowItem = nowMenu ? std::nullopt : hit(_items, x, y);
		Click click;
		if ((hover == nowItem) && (menuHover == nowMenu))
			click = pressTouch(x, y, now);
		click.taken = true;
		click.redraw = true;
		if (_open && !_pinned && !_menu)
			_leftAt = now;
		return click;
	}

	TopBar::Click TopBar::pressTouch(float x, float y, uint64_t now)
	{
		Click click;
		if (!covers(x, y))
			return click;
		click.taken = true;
		click.redraw = true;
		if (!_open)
		{
			show(now);
			return click;
		}
		const auto row = _menu ? hit(_menuItems, x, y) : std::nullopt;
		if (row)
		{
			const auto item = _menuItems.at(*row);
			if (!item.enabled)
				return click;
			if ((item.action == Action::Disconnect) && _state.copying && !_askedAt)
			{
				_askedAt = now;
				return click;
			}
			_askedAt.reset();
			if (item.action == Action::Cameras)
			{
				_list = List::Cameras;
				return click;
			}
			_menu = false;
			/* the view that is on already */
			if ((item.action == Action::View) && item.on)
				return click;
			if (item.action == Action::Pin)
				_pinned = !_pinned;
			click.action = item.action;
			click.screen = item.screen;
			click.fit = *row == 0;
			return click;
		}
		const auto place = hit(_items, x, y);
		const bool was = std::exchange(_menu, false);
		_askedAt.reset();
		if (!place)
			return click;
		const auto action = _items.at(*place).action;
		if ((action == Action::Screens) || (action == Action::More))
		{
			const auto list = (action == Action::Screens) ? List::Screens : List::More;
			_menu = !was || (_list != list);
			_list = list;
			return click;
		}
		click.action = action;
		return click;
	}
} // namespace sdl::topbar
