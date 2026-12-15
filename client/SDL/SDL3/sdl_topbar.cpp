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
#include <vector>

#include <freerdp/log.h>

#include "sdl_topbar.hpp"
#include "dialogs/res/sdl3_resource_manager.hpp"
#if defined(SDL_PLATFORM_IOS)
#include "sdl_ios.hpp"
#endif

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

	/* the same with round corners: its rows near the top and the bottom are shorter */
	void fillRound(SDL_Renderer* renderer, const sdl::topbar::Rect& r, float radius, SDL_Color c)
	{
		const float round = std::floor(std::min({ radius, r.w / 2.0F, r.h / 2.0F }));
		std::vector<SDL_FRect> rows;
		rows.reserve((static_cast<size_t>(round) * 2) + 1);
		for (float y = 0.0F; y < round; y += 1.0F)
		{
			const float up = round - y - 0.5F;
			const float in = std::round(round - std::sqrt((round * round) - (up * up)));
			rows.push_back({ r.x + in, r.y + y, r.w - (2.0F * in), 1.0F });
			rows.push_back({ r.x + in, r.y + r.h - y - 1.0F, r.w - (2.0F * in), 1.0F });
		}
		rows.push_back({ r.x, r.y + round, r.w, r.h - (2.0F * round) });
		std::ignore = SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);
		std::ignore = SDL_RenderFillRects(renderer, rows.data(), static_cast<int>(rows.size()));
	}

	/* the touch bar, in points */
	constexpr float rowText = 16.0F;
	constexpr float placeText = 11.0F;
	constexpr float placeSymbol = 19.0F;
	constexpr float rowLine = 21.0F;
	constexpr float rowPad = 16.0F;
	constexpr float corner = 14.0F;
	constexpr SDL_Color back = { 0x1C, 0x1F, 0x24, 0xF2 };
	constexpr SDL_Color plain = { 0xF2, 0xF2, 0xF4, 0xFF };
	constexpr SDL_Color lit = { 0x5A, 0xB0, 0xFF, 0xFF };
	constexpr SDL_Color grey = { 0x90, 0x96, 0xA0, 0xFF };
	constexpr SDL_Color red = { 0xFF, 0x6B, 0x62, 0xFF };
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
	clearTouch();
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

void SdlTopBarPainter::clearTouch()
{
	for (auto& entry : _pictures)
		SDL_DestroyTexture(entry.second.texture);
	_pictures.clear();
}

const SdlTopBarPainter::Picture* SdlTopBarPainter::picture(Kind kind, const std::string& what,
                                                           float pixels)
{
	const auto key = std::to_string(static_cast<int>(kind)) + ":" +
	                 std::to_string(static_cast<int>(std::lround(pixels))) + ":" + what;
	const auto have = _pictures.find(key);
	if (have != _pictures.end())
		return have->second.texture ? &have->second : nullptr;
	if (_pictures.size() >= keptTexts)
		clearTouch();
	SDL_Surface* surface = nullptr;
#if defined(SDL_PLATFORM_IOS)
	surface = (kind == Kind::Symbol) ? sdl::ios::symbolPicture(what, pixels)
	                                 : sdl::ios::textPicture(what, pixels);
#else
	if ((kind == Kind::Text) && ready(pixels / points))
		surface = TTF_RenderText_Blended(_font, what.c_str(), 0, { 0xFF, 0xFF, 0xFF, 0xFF });
#endif
	Picture made;
	if (surface)
	{
		made.texture = SDL_CreateTextureFromSurface(_renderer, surface);
		made.w = static_cast<float>(surface->w);
		made.h = static_cast<float>(surface->h);
		SDL_DestroySurface(surface);
	}
	/* one that cannot be made is not tried at every picture */
	const auto& kept = _pictures.emplace(key, made).first->second;
	return kept.texture ? &kept : nullptr;
}

float SdlTopBarPainter::touchMeasure(const std::string& value, float pixels)
{
	const auto key = std::to_string(static_cast<int>(std::lround(pixels))) + ":" + value;
	const auto have = _widths.find(key);
	if (have != _widths.end())
		return have->second;
	if (_widths.size() >= 1024)
		_widths.clear();
	float w = 0.0F;
#if defined(SDL_PLATFORM_IOS)
	w = sdl::ios::textWidth(value, pixels);
#else
	if (ready(pixels / points))
		w = measure(value);
#endif
	_widths.emplace(key, w);
	return w;
}

static void drawPicture(SDL_Renderer* renderer, SDL_Texture* texture, const SDL_FRect& at,
                        SDL_Color c)
{
	std::ignore = SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
	std::ignore = SDL_SetTextureColorMod(texture, c.r, c.g, c.b);
	std::ignore = SDL_RenderTexture(renderer, texture, nullptr, &at);
}

/* a symbol and its word under it, both in the middle */
void SdlTopBarPainter::drawPlace(const sdl::topbar::Item& item, float scale, bool held)
{
	const auto& r = item.rect;
	if (held)
		fillRound(_renderer, r, corner * scale, { 0xFF, 0xFF, 0xFF, 0x30 });
	const auto colour = item.on ? lit : plain;
	const auto* symbol = picture(Kind::Symbol, item.icon, placeSymbol * scale);
	if (symbol)
		drawPicture(_renderer, symbol->texture,
		            { std::round(r.x + ((r.w - symbol->w) / 2.0F)),
		              std::round(r.y + (15.0F * scale) - (symbol->h / 2.0F)), symbol->w,
		              symbol->h },
		            colour);
	if (const auto* word = picture(Kind::Text, item.text, placeText * scale))
		drawPicture(_renderer, word->texture,
		            { std::round(r.x + ((r.w - word->w) / 2.0F)),
		              std::round(r.y + ((symbol ? 34.5F : 22.0F) * scale) - (word->h / 2.0F)),
		              word->w, word->h },
		            colour);
}

/* a tick for what is on, then the text in its lines */
void SdlTopBarPainter::drawRow(const sdl::topbar::Item& item, float scale, bool held)
{
	const auto& r = item.rect;
	if (held && item.enabled)
		fillRound(_renderer, r, corner * scale, { 0xFF, 0xFF, 0xFF, 0x30 });
	const bool words = item.action == sdl::topbar::Action::Text;
	const auto colour = (item.danger || words) ? red : (item.enabled ? plain : grey);
	float x = r.x + (rowPad * scale);
	if (item.on)
	{
		if (const auto* tick = picture(Kind::Symbol, "checkmark", 14.0F * scale))
			drawPicture(
			    _renderer, tick->texture,
			    { std::round(x), std::round(r.y + ((r.h - tick->h) / 2.0F)), tick->w, tick->h },
			    lit);
	}
	x += 28.0F * scale;
	const auto count = static_cast<float>(item.lines.size());
	float y = r.y + ((r.h - (count * rowLine * scale)) / 2.0F);
	for (const auto& line : item.lines)
	{
		if (const auto* text = picture(Kind::Text, line, rowText * scale))
			drawPicture(_renderer, text->texture,
			            { std::round(x), std::round(y + (((rowLine * scale) - text->h) / 2.0F)),
			              text->w, text->h },
			            colour);
		y += rowLine * scale;
	}
}

void SdlTopBarPainter::drawTouch(sdl::topbar::TopBar& bar, int width, int height, float scale)
{
	const auto measureRow = [this, scale](const std::string& value)
	{ return touchMeasure(value, rowText * scale); };
	bar.setFrame(static_cast<float>(width), scale);
	bar.setHeight(static_cast<float>(height));
	bar.layout(measureRow);
	logLayout(bar);

	const auto& items = bar.items();
	if (bar.open())
	{
		fillRound(_renderer, bar.bar(), corner * scale, back);
		for (size_t i = 0; i < items.size(); i++)
			drawPlace(items.at(i), scale, bar.hovered() == i);
	}
	else
	{
		/* the handle: seen on a bright picture and on a dark one */
		const auto r = bar.bar();
		const float w = 40.0F * scale;
		const float h = 5.0F * scale;
		const sdl::topbar::Rect pill = { std::round(r.x + ((r.w - w) / 2.0F)),
			                             std::round(r.y + (6.0F * scale)), std::round(w),
			                             std::round(h) };
		const float edge = std::round(scale);
		fillRound(_renderer,
		          { pill.x - edge, pill.y - edge, pill.w + (2.0F * edge), pill.h + (2.0F * edge) },
		          pill.h, { 0x00, 0x00, 0x00, 0x70 });
		fillRound(_renderer, pill, pill.h, { 0xFF, 0xFF, 0xFF, 0xB0 });
	}
	/* the note under the bar; an open list lies over it */
	if (!bar.noteText().empty() && !bar.menuOpen())
	{
		const auto r = bar.noteRect();
		const float pad = rowPad * scale;
		fillRound(_renderer, r, corner * scale, back);
		float y = r.y + (pad / 2.0F);
		for (const auto& line :
		     sdl::topbar::wrapped(bar.noteText(), r.w - (2.0F * pad), measureRow))
		{
			if (const auto* text = picture(Kind::Text, line, rowText * scale))
				drawPicture(_renderer, text->texture,
				            { std::round(r.x + pad),
				              std::round(y + (((rowLine * scale) - text->h) / 2.0F)), text->w,
				              text->h },
				            plain);
			y += rowLine * scale;
		}
	}
	if (bar.menuOpen())
	{
		fillRound(_renderer, bar.menu(), corner * scale, back);
		const auto& rows = bar.menuItems();
		for (size_t i = 0; i < rows.size(); i++)
		{
			const auto& r = rows.at(i).rect;
			if (i > 0)
				fill(_renderer,
				     { r.x + (rowPad * scale), r.y, r.w - (2.0F * rowPad * scale), 1.0F }, 0xFF,
				     0xFF, 0xFF, 0x24);
			drawRow(rows.at(i), scale, bar.menuHovered() == i);
		}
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

void SdlTopBarPainter::draw(sdl::topbar::TopBar& bar, int width, int height, float scale,
                            float safeLeft, float safeTop, float safeRight)
{
	if ((scale <= 0.0F) || (width <= 0) || (height <= 0) || !bar.drawsBar(true))
		return;
	if (bar.touch())
	{
		SDL_BlendMode before = SDL_BLENDMODE_NONE;
		std::ignore = SDL_GetRenderDrawBlendMode(_renderer, &before);
		std::ignore = SDL_SetRenderDrawBlendMode(_renderer, SDL_BLENDMODE_BLEND);
		bar.setSafe(safeLeft, safeTop, safeRight);
		drawTouch(bar, width, height, scale);
		std::ignore = SDL_SetRenderDrawBlendMode(_renderer, before);
		return;
	}
	if (!ready(scale * _fit))
		return;

	const auto lay = [&]()
	{
		bar.setFrame(static_cast<float>(width), scale * _fit);
		bar.setSafe(safeLeft, safeTop, safeRight);
		bar.layout([this](const std::string& value) { return measure(value); });
	};
	lay();
	/* too wide: smaller until it fits; plenty of room again (turned back): as large as it
	 * fits, never above the display's scale */
	const float wide = bar.tooWide();
	float fit = _fit;
	if (wide > 1.0F)
		fit = _fit * 0.98F / wide;
	else if ((_fit < 1.0F) && (wide < 0.9F))
		fit = std::min(1.0F, _fit * 0.98F / std::max(wide, 0.01F));
	if ((std::fabs(fit - _fit) > 0.001F) && ready(scale * fit))
	{
		_fit = fit;
		lay();
	}

	SDL_BlendMode mode = SDL_BLENDMODE_NONE;
	Uint8 r = 0;
	Uint8 g = 0;
	Uint8 b = 0;
	Uint8 a = 0;
	std::ignore = SDL_GetRenderDrawBlendMode(_renderer, &mode);
	std::ignore = SDL_GetRenderDrawColor(_renderer, &r, &g, &b, &a);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, SDL_BLENDMODE_BLEND);

	if (bar.open())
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
	/* the note, the bar shown or not */
	if (!bar.noteText().empty())
	{
		sdl::topbar::Item note;
		note.text = bar.noteText();
		note.rect = bar.noteRect();
		fill(_renderer, note.rect, 0x10, 0x14, 0x18, 0xF0);
		drawItems({ note }, std::nullopt, false);
	}

	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, mode);
	std::ignore = SDL_SetRenderDrawColor(_renderer, r, g, b, a);
}
