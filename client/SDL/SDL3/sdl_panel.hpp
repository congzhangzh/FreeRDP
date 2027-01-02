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

#pragma once

#include <map>
#include <string>
#include <unordered_map>
#include <utility>

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include "sdl_lost_model.hpp"
#include "sdl_panel_model.hpp"

/** Draws the round button and its panel with one window's renderer; the window owns it and frees
 * it before its renderer. Drawing places everything first, with this font, so a press finds what
 * was drawn. */
class SdlPanelPainter
{
  public:
	explicit SdlPanelPainter(SDL_Renderer* renderer);
	SdlPanelPainter(const SdlPanelPainter& other) = delete;
	SdlPanelPainter(SdlPanelPainter&& other) = delete;
	~SdlPanelPainter();
	SdlPanelPainter& operator=(const SdlPanelPainter& other) = delete;
	SdlPanelPainter& operator=(SdlPanelPainter&& other) = delete;

	/** Draw onto the renderer's current target, of the frame's size in pixels */
	void draw(sdl::panel::Panel& panel, const sdl::panel::Frame& frame);
	/** The box of a lost connection, in the panel's look. Every window of the session has one:
	 * @param pointerHere the pointer is in this one */
	void draw(sdl::lost::Line& line, const sdl::panel::Frame& frame, bool pointerHere);
	/** Place the box without drawing it, before a press in a window of another size */
	bool place(sdl::lost::Line& line, const sdl::panel::Frame& frame);

  private:
	struct Colours;
	static const Colours colours;

	[[nodiscard]] bool ready(float scale);
#if defined(SDL_PLATFORM_IOS)
	/** A line in the system's font, which has every language's letters */
	[[nodiscard]] SDL_Texture* picture(const std::string& value);
#else
	[[nodiscard]] TTF_Text* text(const std::string& value);
#endif
	[[nodiscard]] float measure(const std::string& value);
	void clear();
	/** A white disc of a radius, or a ring as thick as given, with smooth edges */
	[[nodiscard]] SDL_Texture* disc(int radius, int thick);
	void round(const sdl::panel::Rect& r, float radius, SDL_Color c, float thick = 0.0F);
	void write(const std::string& value, float x, float y, SDL_Color c);
	void drawButton(const sdl::panel::Panel& panel, const Colours& colours);
	void drawKeyboard(const sdl::panel::Panel& panel, const Colours& colours);
	void drawCells(const sdl::panel::Panel& panel, const Colours& colours);
	void drawNote(const sdl::panel::Panel& panel, const Colours& colours);
	void logPlaces(const sdl::panel::Panel& panel);

	SDL_Renderer* _renderer;
	TTF_TextEngine* _engine = nullptr;
	TTF_Font* _font = nullptr;
	float _scale = 0.0F;
#if defined(SDL_PLATFORM_IOS)
	std::unordered_map<std::string, SDL_Texture*> _texts;
#else
	std::unordered_map<std::string, TTF_Text*> _texts;
#endif
	std::unordered_map<std::string, float> _widths;
	std::map<std::pair<int, int>, SDL_Texture*> _discs;
	std::string _logged;
};
