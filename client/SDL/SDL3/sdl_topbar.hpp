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

#pragma once

#include <optional>
#include <string>
#include <unordered_map>

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include "sdl_topbar_model.hpp"

/** Draws the top bar with one window's renderer; the window owns it and frees it before its
 * renderer. Drawing lays the bar out first, with this font, so a press finds what was drawn. */
class SdlTopBarPainter
{
  public:
	explicit SdlTopBarPainter(SDL_Renderer* renderer);
	SdlTopBarPainter(const SdlTopBarPainter& other) = delete;
	SdlTopBarPainter(SdlTopBarPainter&& other) = delete;
	~SdlTopBarPainter();
	SdlTopBarPainter& operator=(const SdlTopBarPainter& other) = delete;
	SdlTopBarPainter& operator=(SdlTopBarPainter&& other) = delete;

	/** Draw onto the renderer's current target, whose size is width x height pixels, inside
	 * the window's safe insets (pixels). */
	void draw(sdl::topbar::TopBar& bar, int width, int height, float scale, float safeLeft = 0.0F,
	          float safeTop = 0.0F, float safeRight = 0.0F);

  private:
	[[nodiscard]] bool ready(float scale);
	[[nodiscard]] TTF_Text* text(const std::string& value);
	[[nodiscard]] float measure(const std::string& value);
	void clear();
	void logLayout(const sdl::topbar::TopBar& bar);
	/** The bar of a phone or a tablet: pictures of the system's font and symbols */
	struct Picture
	{
		SDL_Texture* texture = nullptr;
		float w = 0.0F;
		float h = 0.0F;
	};
	enum class Kind
	{
		Text,
		Symbol
	};
	void drawTouch(sdl::topbar::TopBar& bar, int width, int height, float scale);
	void drawPlace(const sdl::topbar::Item& item, float scale, bool held);
	void drawRow(const sdl::topbar::Item& item, float scale, bool held);
	[[nodiscard]] const Picture* picture(Kind kind, const std::string& what, float pixels);
	[[nodiscard]] float touchMeasure(const std::string& value, float pixels);
	void clearTouch();
	std::unordered_map<std::string, Picture> _pictures;
	std::unordered_map<std::string, float> _widths;

	void drawItems(const std::vector<sdl::topbar::Item>& items,
	               const std::optional<size_t>& hovered, bool asking);

	SDL_Renderer* _renderer;
	TTF_TextEngine* _engine = nullptr;
	TTF_Font* _font = nullptr;
	float _scale = 0.0F;
	/* below 1 while the bar is drawn smaller to fit (a phone held upright): kept between
	 * frames, so the font changes size only when the room does */
	float _fit = 1.0F;
	std::unordered_map<std::string, TTF_Text*> _texts;
	std::string _logged;
};
