/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client
 *
 * Copyright 2023 Armin Novak <armin.novak@thincast.com>
 * Copyright 2023 Thincast Technologies GmbH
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

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include <freerdp/settings_types.h>

#include "sdl_drawn_pointer.hpp"
#include "sdl_hidpi.hpp"
#include "sdl_server_layout.hpp"

class SdlOverlay;
class SdlOverlayPainter;
class SdlPanelPainter;
class SdlTopBarPainter;
namespace sdl::panel
{
	class Panel;
	struct Frame;
}

namespace sdl::lost
{
	class Line;
}
namespace sdl::topbar
{
	class TopBar;
}

class SdlWindow
{
  public:
	[[nodiscard]] static SdlWindow create(SDL_DisplayID id, const std::string& title, Uint32 flags,
	                                      Uint32 width = 0, Uint32 height = 0);
	/* Create at an explicit position+size (RAIL windows: server-driven geometry). */
	[[nodiscard]] static SdlWindow create(SDL_DisplayID id, const std::string& title, Uint32 flags,
	                                      const SDL_Rect& rect);
	/* Popup: no taskbar entry, no keyboard focus, Wayland-positionable (xdg_popup). */
	[[nodiscard]] static SdlWindow createPopup(SDL_Window* parent, const SDL_Rect& rect,
	                                           bool transparent, bool tooltip = false);
	[[nodiscard]] static rdpMonitor query(SDL_DisplayID id, bool forceAsPrimary = false);
	/** A display's monitor from its mode and bounds alone. Unlike query() it never creates a
	 * window, so it does not take the events queued meanwhile: for a session that runs. */
	[[nodiscard]] static rdpMonitor measureDisplay(SDL_DisplayID id);

	/** /sdl-hidpi for the windows created from now on and the displays queried, each by its
	 * display: points (one pixel per point, the system scales; the default), pixels or scale:N.
	 * Set once, while the command line is parsed, before any window exists. */
	static void setHiDpi(const sdl::hidpi::Policy& policy);
	[[nodiscard]] static sdl::hidpi::Setting hiDpiSetting(SDL_DisplayID id);
	/** @return the setting of a window: the one of the display it was created on, kept when it
	 * moves (SDL_WINDOW_HIGH_PIXEL_DENSITY is chosen at creation) */
	[[nodiscard]] static sdl::hidpi::Setting hiDpiSetting(SDL_Window* window);
	[[nodiscard]] sdl::hidpi::Setting hiDpiSetting() const;

	/** @return the display the window was created on */
	[[nodiscard]] SDL_DisplayID displayId() const;
	/** @return the monitor of the layout the window shows (set by setMonitor) */
	[[nodiscard]] const rdpMonitor& assignedMonitor() const;

	/** Draw rects of the session: each at (rect + offset) x scale in the window (scale:N) */
	[[nodiscard]] bool drawMappedRects(SDL_Surface* surface, const sdl::hidpi::Mapping& mapping,
	                                   const std::vector<SDL_Rect>& rects);

	/** /multimon following the server's monitors: the part of the session the window shows
	 * (session pixels), letterboxed in it; none shows as before. A new source clears the
	 * window's bars once. */
	void setServerSource(const std::optional<sdl_server_layout::Rect>& source);
	/** The user's pick for this window (/sdl-screen with /multimon): shown in place of the
	 * server source or the window's own part until it is none again
	 * @return true when it changed */
	[[nodiscard]] bool setOwnSource(const std::optional<sdl_server_layout::Rect>& source);
	[[nodiscard]] const std::optional<sdl_server_layout::Rect>& ownSource() const;
	/** @return the part shown as a source: the user's pick, else the server's */
	[[nodiscard]] const std::optional<sdl_server_layout::Rect>& serverSource() const;
	/** @return where the source is drawn now (window pixels) and its scale: from the window's
	 * size at the time, which may change after it was placed */
	[[nodiscard]] std::pair<sdl_server_layout::Rect, float> serverTarget() const;
	/** Draw rects of the session that fall in the window's source */
	[[nodiscard]] bool drawServerSource(SDL_Surface* surface, const std::vector<SDL_Rect>& rects);
	/** What is drawn from now on stays inside clip (window pixels); none: the whole window. It
	 * bounds neither fill() nor updateSurface() */
	[[nodiscard]] bool setClip(const std::optional<SDL_Rect>& clip);
	/** A window with no server monitor: hidden while the client follows the server */
	void park(bool parked);
	[[nodiscard]] bool parked() const;
	/** It has shown a picture: updateSurface() shows that one again */
	[[nodiscard]] bool shown() const;
	/** Closed by the user, one window of a window per screen: hidden and parked until its screen
	 * is brought back */
	void setClosed(bool closed);
	[[nodiscard]] bool closed() const;

	SdlWindow(SdlWindow&& other) noexcept;
	SdlWindow(const SdlWindow& other) = delete;
	virtual ~SdlWindow();

	SdlWindow& operator=(const SdlWindow& other) = delete;
	SdlWindow& operator=(SdlWindow&& other) = delete;

	[[nodiscard]] SDL_WindowID id() const;
	[[nodiscard]] SDL_DisplayID displayIndex() const;
	[[nodiscard]] SDL_Rect rect() const;
	[[nodiscard]] SDL_Rect bounds() const;
	[[nodiscard]] SDL_Window* window() const;
	[[nodiscard]] SDL_Renderer* renderer() const;
	/** what the window's draws accumulate in, shown by updateSurface() */
	[[nodiscard]] SDL_Texture* renderTarget() const;

	[[nodiscard]] Sint32 offsetX() const;
	void setOffsetX(Sint32 x);

	void setOffsetY(Sint32 y);
	[[nodiscard]] Sint32 offsetY() const;

	[[nodiscard]] rdpMonitor monitor(bool isPrimary) const;
	void setMonitor(rdpMonitor monitor);

	[[nodiscard]] float scale() const;
	[[nodiscard]] SDL_DisplayOrientation orientation() const;

	[[nodiscard]] bool grabKeyboard(bool enable);
	[[nodiscard]] bool grabMouse(bool enable);
	void setBordered(bool bordered);
	void raise();
	/** the user may drag its edges, or not; a window with hadWindowedSize() always may */
	void resizeable(bool use);
	void fullscreen(bool enter, bool forceOriginalDisplay);
	/** @return true once a window created in full screen was given a size out of it: from then on
	 * its size is the user's */
	[[nodiscard]] bool hadWindowedSize() const
	{
		return _hadWindowedSize;
	}
	void setHadWindowedSize()
	{
		_hadWindowedSize = true;
	}
	void minimize();

	[[nodiscard]] bool resizeToScale();
	[[nodiscard]] bool resize(const SDL_Point& size);
	/** The window's size for @a width x @a height session pixels, the way it was created
	 * (its display's density, scale:N) */
	[[nodiscard]] bool resizeToPixels(int width, int height);

	[[nodiscard]] bool drawRect(SDL_Surface* surface, SDL_Point offset, const SDL_Rect& srcRect);
	[[nodiscard]] bool drawRects(SDL_Surface* surface, SDL_Point offset,
	                             const std::vector<SDL_Rect>& rects = {});
	[[nodiscard]] bool drawScaledRect(SDL_Surface* surface, const SDL_FPoint& scale,
	                                  const SDL_FPoint& offset, const SDL_Rect& srcRect);

	/** the session scaled by @a scale, its top left corner at @a offset (window pixels) */
	[[nodiscard]] bool drawScaledRects(SDL_Surface* surface, const SDL_FPoint& scale,
	                                   const SDL_FPoint& offset,
	                                   const std::vector<SDL_Rect>& rects = {});

	/** the session scaled as drawScaledRects() does, but the whole of it in one piece, exact at
	 * any enlargement: only @a rects (empty: all of it) are uploaded, nothing when @a viewOnly
	 * says the picture is the one uploaded last */
	[[nodiscard]] bool drawWhole(SDL_Surface* surface, const SDL_FPoint& scale,
	                             const SDL_FPoint& offset, const std::vector<SDL_Rect>& rects,
	                             bool viewOnly);

	[[nodiscard]] bool fill(Uint8 r = 0x00, Uint8 g = 0x00, Uint8 b = 0x00, Uint8 a = 0xff);

	[[nodiscard]] bool blit(SDL_Surface* surface, const SDL_Rect& src, SDL_Rect& dst);
	[[nodiscard]] bool upload(SDL_Surface* surface, const SDL_Rect& src);
	[[nodiscard]] bool render(const SDL_Rect& src, const SDL_Rect& dst);
	[[nodiscard]] bool render(const SDL_FRect& src, const SDL_FRect& dst);
	/* Render interactive resize feedback overlay. */
	bool paintResizeFrame(SDL_Surface* surface, SDL_Point off, bool contentChanged,
	                      const SDL_Rect& inset = { 0, 0, 0, 0 }, bool fillRevealed = true,
	                      bool dashedBorder = true);
	/** Present the picture, with the overlay over it when one is given and shown. */
	void updateSurface(const SdlOverlay* overlay = nullptr);
	[[nodiscard]] const char* rendererName() const;
	/** The top bar to draw over this window at each present, nullptr for none */
	/** The top bar; barsWindow: the window the pointer is in, which draws the bar itself (every
	 * other window draws its own handle) */
	void setTopBar(sdl::topbar::TopBar* bar, bool barsWindow);
	/** The round button and its panel, which take the bar's place (sdl_panel_model.hpp) */
	void setPanel(sdl::panel::Panel* panel, bool panelsWindow);
	/** What became of a lost connection, drawn over everything, in every window of the session;
	 * nullptr for nothing. pointerHere: the pointer is in this window */
	void setLost(sdl::lost::Line* line, bool pointerHere);
	/** Place its box and buttons as in this window, before a press or a motion in it */
	bool placeLost();
	/** The bar or the panel */
	[[nodiscard]] bool hasTopBar() const;
	[[nodiscard]] bool barsWindow() const;

	/** @brief redirected video `id`, drawn over the session at each present at `dst`
	 *  (render coordinates), only in `clip` (render coordinates) when not empty: what the page
	 *  draws over the video (player controls) stays visible. `pixels` (BGRA, `w`x`h`) is
	 *  uploaded when not null */
	[[nodiscard]] bool setVideoOverlay(Uint64 id, const void* pixels, int pitch, int w, int h,
	                                   const SDL_FRect& dst, const std::vector<SDL_FRect>& clip,
	                                   bool visible);
	/** The pointer the client draws, over the session and under the bar, from the next present on:
	 * @param image nullptr for none
	 * @param dst render coordinates */
	void setPointer(const sdl::view::PointerImage* image, SDL_PixelFormat format,
	                const sdl::view::Rect& dst);

	/** @brief drops the overlays `keep` returns false for */
	void pruneVideoOverlays(const std::function<bool(Uint64)>& keep);

  protected:
	SdlWindow(SDL_DisplayID id, const std::string& title, const SDL_Rect& rect, Uint32 flags);
	SdlWindow(SDL_Window* parent, const SDL_Rect& rect, bool transparent, bool tooltip);

	[[nodiscard]] static bool fill(SDL_Window* window, Uint8 r = 0x00, Uint8 g = 0x00,
	                               Uint8 b = 0x00, Uint8 a = 0xff);
	[[nodiscard]] static rdpMonitor query(SDL_Window* window, SDL_DisplayID id,
	                                      bool forceAsPrimary = false);
	[[nodiscard]] static SDL_Rect rect(SDL_Window* window, bool forceAsPrimary = false);
	[[nodiscard]] static SDL_Rect rect(SDL_DisplayID id, bool forceAsPrimary = false);

	[[nodiscard]] static bool tryFallback(bool isFullscreen);

	enum HighDPIMode
	{
		MODE_INVALID,
		MODE_NONE,
		MODE_WINDOWS,
		MODE_MACOS
	};

	[[nodiscard]] static enum HighDPIMode isHighDPIWindowsMode(SDL_Window* window);

  private:
	void ensureRenderTarget();
	void drawOverlay(const SdlOverlay& overlay);
	void drawTopBar();
	void darken();
	/** The size of this window, its scale and its safe area, in the renderer's pixels */
	bool panelFrame(sdl::panel::Frame& frame) const;
	bool ensureGdiTexture(SDL_Surface* surface);

	SDL_Window* _window = nullptr;
	/* redirected videos, drawn over the session at each present */
	struct VideoOverlay
	{
		SDL_Texture* texture = nullptr;
		int w = 0;
		int h = 0;
		SDL_FRect dst{};
		std::vector<SDL_FRect> clip;
		bool visible = false;
	};
	std::map<Uint64, VideoOverlay> _videoOverlays;
	void drawVideoOverlays();

	struct Pointer
	{
		SDL_Texture* texture = nullptr;
		uint64_t serial = 0;
		SDL_FRect dst{};
		bool visible = false;
	};
	Pointer _pointer;

	SDL_Renderer* _renderer = nullptr;
	SDL_Texture* _renderTarget = nullptr;
	SDL_Texture* _gdiTexture = nullptr;
	std::unique_ptr<SdlOverlayPainter> _overlayPainter;
	/* the context's, while the pointer is in this window; drawn over everything */
	sdl::topbar::TopBar* _topBar = nullptr;
	sdl::panel::Panel* _panel = nullptr;
	bool _barsWindow = false;
	sdl::lost::Line* _lost = nullptr; /**< the context's */
	bool _lostPointer = false;
	std::unique_ptr<SdlTopBarPainter> _topBarPainter;
	std::unique_ptr<SdlPanelPainter> _panelPainter;
	int _gdiTextureW = 0;
	int _gdiTextureH = 0;
	int _initialW = 0;
	int _initialH = 0;
	SDL_DisplayID _displayID = 0;
	Sint32 _offset_x = 0;
	Sint32 _offset_y = 0;
	rdpMonitor _monitor{};
	std::optional<sdl_server_layout::Rect> _serverSource;
	std::optional<sdl_server_layout::Rect> _ownSource;
	bool _serverClear = false;
	bool _parked = false;
	bool _closed = false;
	bool _presented = false; /* it has shown a picture */
	bool _hadWindowedSize = false;
};
