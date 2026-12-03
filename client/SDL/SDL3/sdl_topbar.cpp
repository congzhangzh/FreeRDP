/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the top bar, drawn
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

#include <algorithm>
#include <cmath>
#include <tuple>

#include <freerdp/log.h>

#include "sdl_topbar.hpp"
#include "dialogs/res/sdl3_resource_manager.hpp"

#define TAG CLIENT_TAG("SDL.topbar")

namespace
{
	constexpr float points = 13.0F;
	/* the texts kept: the bar's own words, screens and a few live pairs */
	constexpr size_t keptTexts = 64;

	void fill(SDL_Renderer* renderer, const sdl::topbar::Rect& r, Uint8 red, Uint8 green,
	          Uint8 blue, Uint8 alpha)
	{
		const SDL_FRect box = { r.x, r.y, r.w, r.h };
		std::ignore = SDL_SetRenderDrawColor(renderer, red, green, blue, alpha);
		std::ignore = SDL_RenderFillRect(renderer, &box);
	}
} // namespace

SdlTopBarPainter::SdlTopBarPainter(SDL_Renderer* renderer)
    : _renderer(renderer), _engine(TTF_CreateRendererTextEngine(renderer))
{
	if (!_engine)
		WLog_WARN(TAG, "TTF_CreateRendererTextEngine: %s", SDL_GetError());
}

SdlTopBarPainter::~SdlTopBarPainter()
{
	clear();
	if (_font)
		TTF_CloseFont(_font);
	if (_engine)
		TTF_DestroyRendererTextEngine(_engine);
}

void SdlTopBarPainter::clear()
{
	for (auto& entry : _texts)
		TTF_DestroyText(entry.second);
	_texts.clear();
}

bool SdlTopBarPainter::ready(float scale)
{
	if (!_engine)
		return false;
	if (!_font)
	{
		auto ops = SDL3ResourceManager::get(SDLResourceManager::typeFonts(),
		                                    "OpenSans-VariableFont_wdth,wght.ttf");
		if (!ops)
			return false;
		_font = TTF_OpenFontIO(ops, true, points * scale);
		if (!_font)
		{
			WLog_WARN(TAG, "TTF_OpenFontIO: %s", SDL_GetError());
			return false;
		}
		_scale = scale;
	}
	else if (std::fabs(scale - _scale) > 0.001F)
	{
		clear();
		std::ignore = TTF_SetFontSize(_font, points * scale);
		_scale = scale;
	}
	return true;
}

TTF_Text* SdlTopBarPainter::text(const std::string& value)
{
	auto it = _texts.find(value);
	if (it != _texts.end())
		return it->second;
	if (_texts.size() >= keptTexts)
		clear();
	auto* made = TTF_CreateText(_engine, _font, value.c_str(), 0);
	if (!made)
		return nullptr;
	_texts.emplace(value, made);
	return made;
}

float SdlTopBarPainter::measure(const std::string& value)
{
	int w = 0;
	int h = 0;
	if (!TTF_GetStringSize(_font, value.c_str(), 0, &w, &h))
		return 0.0F;
	return static_cast<float>(w);
}

void SdlTopBarPainter::drawItems(const std::vector<sdl::topbar::Item>& items,
                                 const std::optional<size_t>& hovered, bool asking)
{
	const float pad = std::round(10.0F * _scale);
	const auto skip = static_cast<float>(TTF_GetFontHeight(_font));
	for (size_t i = 0; i < items.size(); i++)
	{
		const auto& item = items.at(i);
		const bool question = asking && (item.action == sdl::topbar::Action::Disconnect);
		if (question)
			fill(_renderer, item.rect, 0xA8, 0x24, 0x24, 0xF0);
		else if (item.on)
			fill(_renderer, item.rect, 0x1E, 0x5A, 0x9A, 0xE0);
		if (hovered && (*hovered == i) && item.enabled)
			fill(_renderer, item.rect, 0xFF, 0xFF, 0xFF, 0x30);

		auto* t = text(item.text);
		if (!t)
			continue;
		if (item.enabled)
			std::ignore = TTF_SetTextColor(t, 0xF0, 0xF0, 0xF0, 0xFF);
		else
			std::ignore = TTF_SetTextColor(t, 0xA0, 0xA8, 0xB0, 0xFF);
		std::ignore = TTF_DrawRendererText(t, std::round(item.rect.x + pad),
		                                   std::round(item.rect.y + (item.rect.h - skip) / 2.0F));
	}
}

void SdlTopBarPainter::logLayout(const sdl::topbar::TopBar& bar)
{
	/* DEBUG, once per change: where each item is, for tests that press them */
	if (!WLog_IsLevelActive(WLog_Get(TAG), WLOG_DEBUG))
		return;
	std::string now;
	const auto add = [&](const char* what, const std::vector<sdl::topbar::Item>& items)
	{
		for (const auto& item : items)
			now += std::string(what) + " \"" + item.text + "\" at " +
			       std::to_string(static_cast<int>(item.rect.x + item.rect.w / 2.0F)) + "," +
			       std::to_string(static_cast<int>(item.rect.y + item.rect.h / 2.0F)) + "\n";
	};
	add("item", bar.items());
	if (bar.menuOpen())
		add("menu", bar.menuItems());
	if (now == _logged)
		return;
	_logged = now;
	size_t start = 0;
	for (auto end = now.find('\n'); end != std::string::npos; end = now.find('\n', start))
	{
		WLog_DBG(TAG, "top bar %s", now.substr(start, end - start).c_str());
		start = end + 1;
	}
}

/* the handle: a small tab, a light line in it */
void SdlTopBarPainter::handle(const sdl::topbar::Rect& h, float scale)
{
	fill(_renderer, h, 0x10, 0x14, 0x18, 0xC8);
	const float line = std::max(1.0F, std::round(scale));
	fill(_renderer, { h.x + h.w / 4.0F, h.y + (h.h - line) / 2.0F, h.w / 2.0F, line }, 0xE0, 0xE0,
	     0xE0, 0xE0);
}

void SdlTopBarPainter::drawHandle(int width, int height, float scale, sdl::topbar::Place place)
{
	if ((scale <= 0.0F) || (width <= 0) || (height <= 0))
		return;
	SDL_BlendMode mode = SDL_BLENDMODE_NONE;
	Uint8 r = 0;
	Uint8 g = 0;
	Uint8 b = 0;
	Uint8 a = 0;
	std::ignore = SDL_GetRenderDrawBlendMode(_renderer, &mode);
	std::ignore = SDL_GetRenderDrawColor(_renderer, &r, &g, &b, &a);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, SDL_BLENDMODE_BLEND);
	handle(sdl::topbar::TopBar::handleRect(static_cast<float>(width), scale, place), scale);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, mode);
	std::ignore = SDL_SetRenderDrawColor(_renderer, r, g, b, a);
}

void SdlTopBarPainter::draw(sdl::topbar::TopBar& bar, int width, int height, float scale)
{
	if ((scale <= 0.0F) || (width <= 0) || (height <= 0) || !ready(scale))
		return;

	bar.setFrame(static_cast<float>(width), scale);
	bar.layout([this](const std::string& value) { return measure(value); });

	SDL_BlendMode mode = SDL_BLENDMODE_NONE;
	Uint8 r = 0;
	Uint8 g = 0;
	Uint8 b = 0;
	Uint8 a = 0;
	std::ignore = SDL_GetRenderDrawBlendMode(_renderer, &mode);
	std::ignore = SDL_GetRenderDrawColor(_renderer, &r, &g, &b, &a);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, SDL_BLENDMODE_BLEND);

	if (bar.drawFor(true) == sdl::topbar::TopBar::Draw::Handle)
		handle(bar.handle(), scale);
	else
	{
		logLayout(bar);
		fill(_renderer, bar.bar(), 0x10, 0x14, 0x18, 0xE8);
		drawItems(bar.items(), bar.hovered(), bar.asking());
		if (bar.menuOpen())
		{
			fill(_renderer, bar.menu(), 0x10, 0x14, 0x18, 0xF0);
			drawItems(bar.menuItems(), bar.menuHovered(), false);
		}
	}

	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, mode);
	std::ignore = SDL_SetRenderDrawColor(_renderer, r, g, b, a);
}
