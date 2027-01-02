/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the round button and its panel, drawn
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

#include "sdl_panel.hpp"
#include "dialogs/res/sdl3_resource_manager.hpp"
#if defined(SDL_PLATFORM_IOS)
#include "sdl_ios.hpp"
#endif

#define TAG CLIENT_TAG("SDL.panel")

using sdl::panel::Cell;
using sdl::panel::Kind;
using sdl::panel::Rect;

namespace
{
	/* points */
#if defined(SDL_PLATFORM_IOS)
	constexpr float phoneText = 15.0F; /**< the system's font is drawn smaller than ours */
#else
	constexpr float textSize = 13.0F;
#endif
	constexpr float lineHeight = 19.0F;
	constexpr float corner = 12.0F;
	constexpr float cellCorner = 7.0F;
	constexpr float cellPad = 10.0F;
	/* the texts kept: the panel's words in one language and a few live lines */
	constexpr size_t keptTexts = 128;
} // namespace

struct SdlPanelPainter::Colours
{
	SDL_Color back;
	SDL_Color text;
	SDL_Color heading;
	SDL_Color grey;
	SDL_Color cell;
	SDL_Color hover;
	SDL_Color chosen;
	SDL_Color danger;
	SDL_Color onColour; /**< text on chosen and danger */
	SDL_Color focus;
	SDL_Color edge;
	SDL_Color recording;
	SDL_Color filming;
};

const SdlPanelPainter::Colours SdlPanelPainter::colours = {
	{ 0x1C, 0x1F, 0x24, 0xF4 }, { 0xF2, 0xF2, 0xF4, 0xFF }, { 0x9D, 0xA6, 0xB4, 0xFF },
	{ 0x80, 0x86, 0x90, 0xFF }, { 0xFF, 0xFF, 0xFF, 0x18 }, { 0xFF, 0xFF, 0xFF, 0x22 },
	{ 0x1F, 0x5F, 0xB0, 0xFF }, { 0xB3, 0x26, 0x26, 0xFF }, { 0xFF, 0xFF, 0xFF, 0xFF },
	{ 0x6A, 0xB8, 0xFF, 0xFF }, { 0xFF, 0xFF, 0xFF, 0x50 }, { 0xFF, 0x3B, 0x30, 0xFF },
	{ 0x34, 0xC7, 0x59, 0xFF }
};

SdlPanelPainter::SdlPanelPainter(SDL_Renderer* renderer)
    : _renderer(renderer), _engine(TTF_CreateRendererTextEngine(renderer))
{
	if (!_engine)
		WLog_WARN(TAG, "TTF_CreateRendererTextEngine: %s", SDL_GetError());
}

SdlPanelPainter::~SdlPanelPainter()
{
	clear();
	for (auto& entry : _discs)
		SDL_DestroyTexture(entry.second);
	if (_font)
		TTF_CloseFont(_font);
	if (_engine)
		TTF_DestroyRendererTextEngine(_engine);
}

void SdlPanelPainter::clear()
{
	for (auto& entry : _texts)
	{
#if defined(SDL_PLATFORM_IOS)
		SDL_DestroyTexture(entry.second);
#else
		TTF_DestroyText(entry.second);
#endif
	}
	_texts.clear();
	_widths.clear();
}

#if defined(SDL_PLATFORM_IOS)
bool SdlPanelPainter::ready(float scale)
{
	if (std::fabs(scale - _scale) > 0.001F)
		clear();
	_scale = scale;
	return true;
}

SDL_Texture* SdlPanelPainter::picture(const std::string& value)
{
	const auto have = _texts.find(value);
	if (have != _texts.end())
		return have->second;
	if (_texts.size() >= keptTexts)
		clear();
	SDL_Texture* made = nullptr;
	if (auto* surface = sdl::ios::textPicture(value, phoneText * _scale))
	{
		made = SDL_CreateTextureFromSurface(_renderer, surface);
		SDL_DestroySurface(surface);
	}
	if (made)
		std::ignore = SDL_SetTextureBlendMode(made, SDL_BLENDMODE_BLEND);
	/* one that cannot be made is not tried at every picture */
	_texts.emplace(value, made);
	return made;
}

float SdlPanelPainter::measure(const std::string& value)
{
	const auto have = _widths.find(value);
	if (have != _widths.end())
		return have->second;
	if (_widths.size() >= 1024)
		_widths.clear();
	const float w = sdl::ios::textWidth(value, phoneText * _scale);
	_widths.emplace(value, w);
	return w;
}
#else
bool SdlPanelPainter::ready(float scale)
{
	if (!_engine)
		return false;
	if (!_font)
	{
		auto* ops = SDL3ResourceManager::get(SDLResourceManager::typeFonts(),
		                                     "OpenSans-VariableFont_wdth,wght.ttf");
		if (!ops)
			return false;
		_font = TTF_OpenFontIO(ops, true, textSize * scale);
		if (!_font)
		{
			WLog_WARN(TAG, "TTF_OpenFontIO: %s", SDL_GetError());
			return false;
		}
		_scale = scale;
	}
	if (std::fabs(scale - _scale) > 0.001F)
	{
		clear();
		std::ignore = TTF_SetFontSize(_font, textSize * scale);
		_scale = scale;
	}
	return true;
}

TTF_Text* SdlPanelPainter::text(const std::string& value)
{
	const auto have = _texts.find(value);
	if (have != _texts.end())
		return have->second;
	if (_texts.size() >= keptTexts)
		clear();
	auto* made = TTF_CreateText(_engine, _font, value.c_str(), 0);
	if (made)
		_texts.emplace(value, made);
	return made;
}

float SdlPanelPainter::measure(const std::string& value)
{
	const auto have = _widths.find(value);
	if (have != _widths.end())
		return have->second;
	if (_widths.size() >= 1024)
		_widths.clear();
	int w = 0;
	int h = 0;
	if (!TTF_GetStringSize(_font, value.c_str(), 0, &w, &h))
		w = 0;
	_widths.emplace(value, static_cast<float>(w));
	return static_cast<float>(w);
}
#endif

SDL_Texture* SdlPanelPainter::disc(int radius, int thick)
{
	const auto key = std::make_pair(radius, thick);
	const auto have = _discs.find(key);
	if (have != _discs.end())
		return have->second;
	const int size = radius * 2;
	SDL_Texture* made = nullptr;
	if (auto* surface = SDL_CreateSurface(size, size, SDL_PIXELFORMAT_RGBA32))
	{
		const auto r = static_cast<float>(radius);
		for (int y = 0; y < size; y++)
		{
			auto* row =
			    static_cast<Uint8*>(surface->pixels) + (static_cast<ptrdiff_t>(y) * surface->pitch);
			for (int x = 0; x < size; x++)
			{
				const float distance =
				    std::hypot(static_cast<float>(x) + 0.5F - r, static_cast<float>(y) + 0.5F - r);
				float cover = std::clamp(r - distance + 0.5F, 0.0F, 1.0F);
				if (thick > 0)
					cover *=
					    std::clamp(distance - (r - static_cast<float>(thick)) + 0.5F, 0.0F, 1.0F);
				auto* pixel = row + (static_cast<ptrdiff_t>(x) * 4);
				pixel[0] = pixel[1] = pixel[2] = 0xFF;
				pixel[3] = static_cast<Uint8>(std::lround(cover * 255.0F));
			}
		}
		made = SDL_CreateTextureFromSurface(_renderer, surface);
		SDL_DestroySurface(surface);
	}
	if (made)
		std::ignore = SDL_SetTextureBlendMode(made, SDL_BLENDMODE_BLEND);
	_discs.emplace(key, made);
	return made;
}

/* a rectangle with round corners, filled or as an outline: four quarters of a disc, and what is
 * between them, nothing twice (the colours are not opaque) */
void SdlPanelPainter::round(const Rect& r, float radius, SDL_Color c, float thick)
{
	const float k = std::floor(std::min({ radius, r.w / 2.0F, r.h / 2.0F }));
	if ((k < 1.0F) || (c.a == 0))
		return;
	const float t = (thick > 0.0F) ? std::clamp(std::round(thick), 1.0F, k) : k;
	auto* texture = disc(static_cast<int>(k), (thick > 0.0F) ? static_cast<int>(t) : 0);
	if (!texture)
		return;
	std::ignore = SDL_SetTextureColorMod(texture, c.r, c.g, c.b);
	std::ignore = SDL_SetTextureAlphaMod(texture, c.a);
	const float right = r.x + r.w - k;
	const float low = r.y + r.h - k;
	for (const auto& [sx, sy, x, y] :
	     { std::make_tuple(0.0F, 0.0F, r.x, r.y), std::make_tuple(k, 0.0F, right, r.y),
	       std::make_tuple(0.0F, k, r.x, low), std::make_tuple(k, k, right, low) })
	{
		const SDL_FRect from = { sx, sy, k, k };
		const SDL_FRect to = { x, y, k, k };
		std::ignore = SDL_RenderTexture(_renderer, texture, &from, &to);
	}
	const float across = r.w - (2.0F * k);
	const float down = r.h - (2.0F * k);
	std::vector<SDL_FRect> rest = { { r.x + k, r.y, across, t },
		                            { r.x + k, r.y + r.h - t, across, t },
		                            { r.x, r.y + k, t, down },
		                            { r.x + r.w - t, r.y + k, t, down } };
	if (thick <= 0.0F)
		rest.push_back({ r.x + k, r.y + k, across, down });
	std::ignore = SDL_SetRenderDrawColor(_renderer, c.r, c.g, c.b, c.a);
	for (const auto& part : rest)
	{
		if ((part.w > 0.0F) && (part.h > 0.0F))
			std::ignore = SDL_RenderFillRect(_renderer, &part);
	}
}

void SdlPanelPainter::write(const std::string& value, float x, float y, SDL_Color c)
{
#if defined(SDL_PLATFORM_IOS)
	auto* t = picture(value);
	if (!t)
		return;
	std::ignore = SDL_SetTextureColorMod(t, c.r, c.g, c.b);
	std::ignore = SDL_SetTextureAlphaMod(t, c.a);
	const auto w = static_cast<float>(t->w);
	const auto h = static_cast<float>(t->h);
	const SDL_FRect to = { std::round(x), std::round(y + (((lineHeight * _scale) - h) / 2.0F)), w,
		                   h };
	std::ignore = SDL_RenderTexture(_renderer, t, nullptr, &to);
#else
	auto* t = text(value);
	if (!t)
		return;
	std::ignore = TTF_SetTextColor(t, c.r, c.g, c.b, c.a);
	const auto high = static_cast<float>(TTF_GetFontHeight(_font));
	/* whole pixels: text between two of them blurs */
	std::ignore = TTF_DrawRendererText(t, std::round(x),
	                                   std::round(y + (((lineHeight * _scale) - high) / 2.0F)));
#endif
}

void SdlPanelPainter::drawButton(const sdl::panel::Panel& panel, const Colours& colours)
{
	const auto r = panel.button();
	const auto dim = [&](SDL_Color c)
	{
		if (panel.faded())
			c.a = static_cast<Uint8>(c.a / 3);
		return c;
	};
	const float radius = r.w / 2.0F;
	round(r, radius, dim(colours.back));
	round(r, radius, dim(colours.edge), 1.5F * _scale);
	/* three lines: a list to open */
	const float w = std::round(r.w * 0.40F);
	const float h = std::max(1.0F, std::round(2.0F * _scale));
	const float step = std::round(r.h * 0.14F);
	const auto c = dim(colours.text);
	std::ignore = SDL_SetRenderDrawColor(_renderer, c.r, c.g, c.b, c.a);
	for (const float at : { -step, 0.0F, step })
	{
		const SDL_FRect line = { std::round(r.x + ((r.w - w) / 2.0F)),
			                     std::round(r.y + ((r.h - h) / 2.0F) + at), w, h };
		std::ignore = SDL_RenderFillRect(_renderer, &line);
	}
	/* this computer's microphone or camera is open: never drawn faint */
	const float dot = std::round(r.w * 0.30F);
	if (panel.recording())
		round({ r.x + r.w - dot, r.y, dot, dot }, dot / 2.0F, colours.recording);
	if (panel.filming())
		round({ r.x + r.w - dot, r.y + r.h - dot, dot, dot }, dot / 2.0F, colours.filming);
}

/* a keyboard: its edge, two rows of keys, the space bar; blue while the on-screen one is shown */
void SdlPanelPainter::drawKeyboard(const sdl::panel::Panel& panel, const Colours& colours)
{
	const auto r = panel.keyboardButton();
	if (r.w <= 0.0F)
		return;
	const auto dim = [&](SDL_Color c)
	{
		if (panel.faded())
			c.a = static_cast<Uint8>(c.a / 3);
		return c;
	};
	const float radius = r.w / 2.0F;
	round(r, radius, dim(panel.state().keyboard ? colours.chosen : colours.back));
	round(r, radius, dim(colours.edge), 1.5F * _scale);

	const float unit = r.w / 44.0F;
	const float w = std::round(24.0F * unit);
	const float h = std::round(16.0F * unit);
	const Rect body = { std::round(r.x + ((r.w - w) / 2.0F)), std::round(r.y + ((r.h - h) / 2.0F)),
		                w, h };
	const auto c = dim(colours.text);
	round(body, 3.0F * unit, c, 1.5F * unit);
	std::ignore = SDL_SetRenderDrawColor(_renderer, c.r, c.g, c.b, c.a);
	const float key = std::max(1.0F, std::round(2.0F * unit));
	const auto put = [&](float x, float y, float wide)
	{
		const SDL_FRect at = { std::round(body.x + (x * unit)), std::round(body.y + (y * unit)),
			                   wide, key };
		std::ignore = SDL_RenderFillRect(_renderer, &at);
	};
	for (const float row : { 4.0F, 7.5F })
	{
		for (int i = 0; i < 5; i++)
			put(4.0F + (3.5F * static_cast<float>(i)), row, key);
	}
	put(7.5F, 11.0F, std::round(9.0F * unit));
}

void SdlPanelPainter::drawCells(const sdl::panel::Panel& panel, const Colours& colours)
{
	const auto box = panel.box();
	round(box, corner * _scale, colours.back);
	round(box, corner * _scale, colours.edge, _scale);

	const float line = std::round(lineHeight * _scale);
	const float pad = std::round(cellPad * _scale);
	const auto edge = static_cast<int>(std::ceil(_scale));
	const SDL_Rect clip = { static_cast<int>(box.x), static_cast<int>(box.y) + edge,
		                    static_cast<int>(box.w), static_cast<int>(box.h) - (2 * edge) };
	std::ignore = SDL_SetRenderClipRect(_renderer, &clip);
	for (size_t i = 0; i < panel.cells().size(); i++)
	{
		const Cell& cell = panel.cells().at(i);
		const auto& r = cell.rect;
		if ((r.y + r.h < box.y) || (r.y > box.y + box.h))
			continue;
		auto colour = colours.text;
		const bool press = cell.kind == Kind::Press;
		if (press)
		{
			round(r, cellCorner * _scale,
			      cell.danger ? colours.danger : (cell.on ? colours.chosen : colours.cell));
			if (cell.danger || cell.on)
				colour = colours.onColour;
			if (!cell.enabled)
				colour = colours.grey;
			else if (panel.hovered() == i)
				round(r, cellCorner * _scale, colours.hover);
			if (panel.focused() == i)
				round(r, cellCorner * _scale, colours.focus, 2.0F * _scale);
		}
		else if (cell.kind != Kind::Words)
			colour = colours.heading;
		else if (!cell.enabled)
			colour = colours.grey;

		float y = r.y + std::floor((r.h - (static_cast<float>(cell.lines.size()) * line)) / 2.0F);
		if (!cell.state.empty())
			write(cell.state, r.x + r.w - pad - measure(cell.state),
			      r.y + std::floor((r.h - line) / 2.0F), colour);
		for (const auto& value : cell.lines)
		{
			float x = r.x;
			if (press)
				x += cell.state.empty() ? ((r.w - measure(value)) / 2.0F) : pad;
			write(value, x, y, colour);
			y += line;
		}
	}
	std::ignore = SDL_SetRenderClipRect(_renderer, nullptr);
	const auto mark = panel.scrollMark();
	if (mark.h > 0.0F)
		round(mark, mark.w / 2.0F, colours.grey);
}

void SdlPanelPainter::drawNote(const sdl::panel::Panel& panel, const Colours& colours)
{
	if (panel.noteLines().empty())
		return;
	const auto r = panel.noteRect();
	round(r, cellCorner * _scale, colours.back);
	round(r, cellCorner * _scale, colours.edge, _scale);
	const float line = std::round(lineHeight * _scale);
	const float words = panel.noteCells().empty() ? r.h : (panel.noteCells().front().rect.y - r.y);
	float y =
	    r.y + std::floor((words - (static_cast<float>(panel.noteLines().size()) * line)) / 2.0F);
	for (const auto& value : panel.noteLines())
	{
		write(value, r.x + ((r.w - measure(value)) / 2.0F), y, colours.text);
		y += line;
	}
	for (const auto& cell : panel.noteCells())
	{
		const auto& at = cell.rect;
		round(at, cellCorner * _scale, cell.on ? colours.chosen : colours.cell);
		write(cell.lines.front(), at.x + ((at.w - measure(cell.lines.front())) / 2.0F),
		      at.y + ((at.h - line) / 2.0F), cell.on ? colours.onColour : colours.text);
	}
}

void SdlPanelPainter::logPlaces(const sdl::panel::Panel& panel)
{
	/* DEBUG, once per change: where everything is, for tests that press it */
	if (!WLog_IsLevelActive(WLog_Get(TAG), WLOG_DEBUG))
		return;
	const auto middle = [](const Rect& r)
	{
		return std::to_string(static_cast<int>(r.x + (r.w / 2.0F))) + "," +
		       std::to_string(static_cast<int>(r.y + (r.h / 2.0F)));
	};
	std::string now = "button " + std::string(panel.hidden() ? "hidden" : "at ") +
	                  (panel.hidden() ? "" : middle(panel.button())) +
	                  (panel.recording() ? " recording" : "") +
	                  (panel.filming() ? " filming" : "") + "\n";
	if (panel.keyboardButton().w > 0.0F)
		now += "keyboard button at " + middle(panel.keyboardButton()) +
		       (panel.state().keyboard ? " on" : "") + "\n";
	auto cells = panel.cells();
	cells.insert(cells.end(), panel.noteCells().begin(), panel.noteCells().end());
	for (const auto& cell : cells)
	{
		if (cell.kind != Kind::Press)
			continue;
		now += "row \"";
		for (const auto& line : cell.lines)
			now += line;
		now += "\" at " + middle(cell.rect) + (cell.on ? " on" : "") +
		       (cell.enabled ? "" : " grey") + "\n";
	}
	if (now == _logged)
		return;
	_logged = now;
	size_t start = 0;
	for (auto end = now.find('\n'); end != std::string::npos; end = now.find('\n', start))
	{
		WLog_DBG(TAG, "panel %s", now.substr(start, end - start).c_str());
		start = end + 1;
	}
}

void SdlPanelPainter::draw(sdl::panel::Panel& panel, const sdl::panel::Frame& frame)
{
	if ((frame.scale <= 0.0F) || (frame.width <= 0.0F) || (frame.height <= 0.0F) ||
	    !ready(frame.scale))
		return;
	panel.setFrame(frame);
	panel.layout([this](const std::string& value) { return measure(value); });
	logPlaces(panel);

	SDL_BlendMode mode = SDL_BLENDMODE_NONE;
	Uint8 r = 0;
	Uint8 g = 0;
	Uint8 b = 0;
	Uint8 a = 0;
	std::ignore = SDL_GetRenderDrawBlendMode(_renderer, &mode);
	std::ignore = SDL_GetRenderDrawColor(_renderer, &r, &g, &b, &a);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, SDL_BLENDMODE_BLEND);
	if (!panel.hidden())
	{
		drawButton(panel, colours);
		drawKeyboard(panel, colours);
	}
	drawNote(panel, colours);
	if (panel.open())
		drawCells(panel, colours);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, mode);
	std::ignore = SDL_SetRenderDrawColor(_renderer, r, g, b, a);
}

bool SdlPanelPainter::place(sdl::lost::Line& line, const sdl::panel::Frame& frame)
{
	if ((frame.scale <= 0.0F) || (frame.width <= 0.0F) || (frame.height <= 0.0F) ||
	    !ready(frame.scale))
		return false;
	line.layout(frame, [this](const std::string& value) { return measure(value); });
	return true;
}

void SdlPanelPainter::draw(sdl::lost::Line& line, const sdl::panel::Frame& frame, bool pointerHere)
{
	if (!line.visible() || !place(line, frame))
		return;
	SDL_BlendMode mode = SDL_BLENDMODE_NONE;
	Uint8 r = 0;
	Uint8 g = 0;
	Uint8 b = 0;
	Uint8 a = 0;
	std::ignore = SDL_GetRenderDrawBlendMode(_renderer, &mode);
	std::ignore = SDL_GetRenderDrawColor(_renderer, &r, &g, &b, &a);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, SDL_BLENDMODE_BLEND);
	round(line.box(), corner * _scale, colours.back);
	round(line.box(), corner * _scale, colours.edge, _scale);
	float y = line.wordsPlace().y;
	for (const auto& words : line.words())
	{
		write(words, line.wordsPlace().x, y, colours.text);
		y += line.lineHeight();
	}
	for (size_t i = 0; i < line.buttons().size(); i++)
	{
		const auto& button = line.buttons()[i];
		const auto& at = button.rect;
		round(at, cellCorner * _scale, colours.cell);
		if (pointerHere && line.hovered(i))
			round(at, cellCorner * _scale, colours.hover);
		if (line.chosen(i))
			round(at, cellCorner * _scale, colours.focus, 2.0F * _scale);
		write(button.text, at.x + ((at.w - measure(button.text)) / 2.0F),
		      at.y + ((at.h - line.lineHeight()) / 2.0F), colours.text);
	}
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, mode);
	std::ignore = SDL_SetRenderDrawColor(_renderer, r, g, b, a);
}
