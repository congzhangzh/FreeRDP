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
#include <utility>
#include <limits>
#include <sstream>
#include <cmath>

#include "sdl_fullscreen_ask.hpp"
#include "sdl_window.hpp"
#include "sdl_utils.hpp"
#include "sdl_overlay.hpp"
#include "sdl_topbar.hpp"
#include "sdl_panel.hpp"
#include "sdl_probe_events.hpp"
#include "sdl_stall.hpp"
#include "sdl_win32_ime.hpp"

#include <freerdp/utils/string.h>

/* /sdl-hidpi: points unless the user asks for pixels; set while the command line is parsed */
static sdl::hidpi::Policy hiDpi;

void SdlWindow::setHiDpi(const sdl::hidpi::Policy& policy)
{
	hiDpi = policy;
}

sdl::hidpi::Setting SdlWindow::hiDpiSetting(SDL_DisplayID id)
{
	return hiDpi.forDisplay(id);
}

/* every pixel of a high density display unless in points mode: without it SDL gives the window one
 * pixel per point and reports its size, scale and mouse in points, which the system scales;
 * scale:N draws its session scaled into every pixel */
[[nodiscard]] static bool syncWindow(SDL_Window* window)
{
	const sdl::stall::Step step("settling the window");
	return SDL_SyncWindow(window);
}

[[nodiscard]] static SDL_Renderer* createRenderer(SDL_Window* window)
{
	const sdl::stall::Step step("creating the renderer");
	return SDL_CreateRenderer(window, nullptr);
}

static bool highPixelDensity(SDL_DisplayID id)
{
	return hiDpi.forDisplay(id).mode != sdl::hidpi::Mode::Points;
}

/* The mode is chosen when a window is created (SDL_WINDOW_HIGH_PIXEL_DENSITY cannot change later),
 * so a window keeps it when it moves to a display of another mode: it is kept on the window. */
static constexpr auto hiDpiProperty = "FreeRDP.sdl-hidpi";

static void setWindowHiDpi(SDL_Window* window, const sdl::hidpi::Setting& setting)
{
	const auto value = static_cast<Sint64>(setting.mode) * 1000 + setting.percent;
	std::ignore = SDL_SetNumberProperty(SDL_GetWindowProperties(window), hiDpiProperty, value);
}

sdl::hidpi::Setting SdlWindow::hiDpiSetting(SDL_Window* window)
{
	const auto props = SDL_GetWindowProperties(window);
	if (!SDL_HasProperty(props, hiDpiProperty))
		return hiDpi.forDisplay(SDL_GetDisplayForWindow(window));
	const auto value = SDL_GetNumberProperty(props, hiDpiProperty, 0);
	const auto mode = static_cast<sdl::hidpi::Mode>(value / 1000);
	return { mode, static_cast<uint32_t>(value % 1000) };
}

sdl::hidpi::Setting SdlWindow::hiDpiSetting() const
{
	return hiDpiSetting(_window);
}

SDL_DisplayID SdlWindow::displayId() const
{
	return _displayID;
}

const rdpMonitor& SdlWindow::assignedMonitor() const
{
	return _monitor;
}

SdlWindow::SdlWindow(SDL_DisplayID id, const std::string& title, const SDL_Rect& rect,
                     [[maybe_unused]] Uint32 flags)
    : _initialW(rect.w), _initialH(rect.h), _displayID(id)
{
	/* a window that does not ask for every pixel is in points whatever the display's mode */
	const auto setting = (flags & SDL_WINDOW_HIGH_PIXEL_DENSITY)
	                         ? hiDpi.forDisplay(id)
	                         : sdl::hidpi::Setting{ sdl::hidpi::Mode::Points };
	float pd = SDL_GetDisplayContentScale(id);
	if (pd <= 0.0f)
		pd = 1.0f;
	/* scale:N: the size asked for is the session's, N/100 of the window's points */
	if (setting.mode == sdl::hidpi::Mode::Scale)
		pd = static_cast<float>(setting.percent) / 100.0f;
	const int createW = static_cast<int>(std::ceil(static_cast<float>(rect.w) / pd));
	const int createH = static_cast<int>(std::ceil(static_cast<float>(rect.h) / pd));

	auto props = SDL_CreateProperties();
	SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title.c_str());
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, rect.x);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, rect.y);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, createW);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, createH);
	SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);

	if (setting.mode != sdl::hidpi::Mode::Points)
		SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);

	if (flags & SDL_WINDOW_FULLSCREEN)
		SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);

	if (flags & SDL_WINDOW_BORDERLESS)
		SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, true);

	if (flags & SDL_WINDOW_TRANSPARENT)
		SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_TRANSPARENT_BOOLEAN, true);

	/* RAIL windows are created hidden until first paint to avoid black flash. */
	if (flags & SDL_WINDOW_HIDDEN)
		SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);

	_window = SDL_CreateWindowWithProperties(props);
	SDL_DestroyProperties(props);
	if (_window)
	{
		setWindowHiDpi(_window, setting);
		/* the keys go to the remote's input method, not to a local one (Windows) */
		if (!sdl_win32_disable_ime(_window))
			SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "the local input method stays on");
	}
	SDL_SetHint(SDL_HINT_APP_NAME, "");
	std::ignore = syncWindow(_window);

	_renderer = createRenderer(_window);

	std::ignore = resizeToScale();

	_monitor = query(_window, id, true);
}

SdlWindow::SdlWindow(SdlWindow&& other) noexcept
    : _window(other._window), _videoOverlays(std::move(other._videoOverlays)),
      _pointer(std::exchange(other._pointer, {})), _renderer(other._renderer),
      _renderTarget(other._renderTarget), _gdiTexture(other._gdiTexture),
      _overlayPainter(std::move(other._overlayPainter)), _topBar(other._topBar),
      _panel(other._panel), _barsWindow(other._barsWindow), _lost(other._lost),
      _lostPointer(other._lostPointer), _topBarPainter(std::move(other._topBarPainter)),
      _panelPainter(std::move(other._panelPainter)), _gdiTextureW(other._gdiTextureW),
      _gdiTextureH(other._gdiTextureH), _initialW(other._initialW), _initialH(other._initialH),
      _displayID(other._displayID), _offset_x(other._offset_x), _offset_y(other._offset_y),
      _monitor(other._monitor), _serverSource(other._serverSource), _ownSource(other._ownSource),
      _serverClear(other._serverClear), _parked(other._parked), _closed(other._closed),
      _presented(other._presented), _hadWindowedSize(other._hadWindowedSize)
{
	other._videoOverlays.clear();
	other._window = nullptr;
	other._renderer = nullptr;
	other._renderTarget = nullptr;
	other._gdiTexture = nullptr;
}

SdlWindow::~SdlWindow()
{
	for (auto& o : _videoOverlays)
		SDL_DestroyTexture(o.second.texture);
	if (_pointer.texture)
		SDL_DestroyTexture(_pointer.texture);
	/* its text lives in the renderer */
	_overlayPainter.reset();
	_topBarPainter.reset();
	_panelPainter.reset();
	if (_gdiTexture)
		SDL_DestroyTexture(_gdiTexture);
	if (_renderTarget)
		SDL_DestroyTexture(_renderTarget);
	if (_renderer)
		SDL_DestroyRenderer(_renderer);
	if (_window)
		SDL_DestroyWindow(_window);
}

SDL_WindowID SdlWindow::id() const
{
	if (!_window)
		return 0;
	return SDL_GetWindowID(_window);
}

SDL_DisplayID SdlWindow::displayIndex() const
{
	if (!_window)
		return 0;
	return SDL_GetDisplayForWindow(_window);
}

SDL_Rect SdlWindow::rect() const
{
	return rect(_window);
}

SDL_Rect SdlWindow::bounds() const
{
	SDL_Rect rect = {};
	if (_window)
	{
		if (!SDL_GetWindowPosition(_window, &rect.x, &rect.y))
			return {};
		if (!SDL_GetWindowSize(_window, &rect.w, &rect.h))
			return {};
	}
	return rect;
}

SDL_Window* SdlWindow::window() const
{
	return _window;
}

SDL_Renderer* SdlWindow::renderer() const
{
	return _renderer;
}

SDL_Texture* SdlWindow::renderTarget() const
{
	return _renderTarget;
}

Sint32 SdlWindow::offsetX() const
{
	return _offset_x;
}

void SdlWindow::setOffsetX(Sint32 x)
{
	_offset_x = x;
}

void SdlWindow::setOffsetY(Sint32 y)
{
	_offset_y = y;
}

Sint32 SdlWindow::offsetY() const
{
	return _offset_y;
}

rdpMonitor SdlWindow::monitor(bool isPrimary) const
{
	auto m = _monitor;
	if (isPrimary)
	{
		m.x = 0;
		m.y = 0;
	}
	return m;
}

void SdlWindow::setMonitor(rdpMonitor monitor)
{
	_monitor = monitor;
}

float SdlWindow::scale() const
{
	return SDL_GetWindowDisplayScale(_window);
}

SDL_DisplayOrientation SdlWindow::orientation() const
{
	const auto did = displayIndex();
	return SDL_GetCurrentDisplayOrientation(did);
}

bool SdlWindow::grabKeyboard(bool enable)
{
	if (!_window)
		return false;
	return SDL_SetWindowKeyboardGrab(_window, enable);
}

bool SdlWindow::grabMouse(bool enable)
{
	if (!_window)
		return false;
	return SDL_SetWindowMouseGrab(_window, enable);
}

void SdlWindow::setBordered(bool bordered)
{
	if (_window)
		SDL_SetWindowBordered(_window, bordered);
	/* No SDL_SyncWindow: this runs for every window event, and on macOS each one waited for SDL's
	 * sync timeout (2.5 s) while a full screen change was pending. SDL ignores an unchanged border
	 * anyway. */
}

void SdlWindow::raise()
{
	SDL_RaiseWindow(_window);
	std::ignore = syncWindow(_window);
}

void SdlWindow::resizeable(bool use)
{
	SDL_SetWindowResizable(_window, sdl::hidpi::draggable(use, _hadWindowedSize));
	std::ignore = syncWindow(_window);
}

void SdlWindow::fullscreen(bool enter, bool forceOriginalDisplay)
{
	if (!sdl::fullscreen::ask(enter, { sdl::utils::isWaylandDriver(),
	                                   (SDL_GetWindowFlags(_window) & SDL_WINDOW_FULLSCREEN) != 0,
	                                   _presented }))
	{
		SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
		             "[%u] in full screen already, not asked again before its first picture",
		             SDL_GetWindowID(_window));
		return;
	}
	if (enter && forceOriginalDisplay && _displayID != 0)
	{
		/* Move the window to the desired display. We should not wait
		 * for the window to be moved, because some backends can refuse
		 * the move. The intent of moving the window is enough for SDL
		 * to decide which display will be used for fullscreen. */
		SDL_Rect rect = {};
		std::ignore = SDL_GetDisplayBounds(_displayID, &rect);
		std::ignore = SDL_SetWindowPosition(_window, rect.x, rect.y);
		/* Wayland places windows itself and ignores the move: a window shown again (the
		 * /multimon windows back from one window) would go full screen where the compositor put
		 * it. The display's desktop mode names the output, as keepFullscreenDisplay does. */
		if (sdl::utils::isWaylandDriver())
		{
			const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(_displayID);
			if (mode)
				std::ignore = SDL_SetWindowFullscreenMode(_window, mode);
		}
	}
	{
		const sdl::stall::Step step("changing full screen");
		std::ignore = SDL_SetWindowFullscreen(_window, enter);
	}
	std::ignore = syncWindow(_window);
}

void SdlWindow::minimize()
{
	SDL_MinimizeWindow(_window);
	std::ignore = syncWindow(_window);
}

bool SdlWindow::resizeToScale()
{
	if (!_window || _initialW <= 0 || _initialH <= 0)
		return false;
	if ((SDL_GetWindowFlags(_window) & SDL_WINDOW_FULLSCREEN) != 0)
		return true;

	float pd = SDL_GetWindowPixelDensity(_window);
	if (pd <= 0.0f)
		pd = 1.0f;
	/* scale:N: the session keeps the size asked, the window N/100 of it in points on any display */
	const auto setting = hiDpiSetting();
	if (setting.mode == sdl::hidpi::Mode::Scale)
		pd = static_cast<float>(setting.percent) / 100.0f;

	/* On macOS window sizes are in points, and a HighDPI display has more than one pixel
	 * per point. Keep the requested size in points, like the native mac client did, and let
	 * local scaling fill the window. Dividing by the pixel density would make the window a
	 * quarter of the expected area on a Retina display. */
	/* In a browser SDL's Emscripten backend has content scale 1 with devicePixelRatio as the
	 * density, which isHighDPIWindowsMode() takes for a Mac, but its window size is in CSS
	 * pixels and the canvas's backing store is that size times the density. The page connects
	 * with /size in device pixels, each made even: divided by the density the backing store is
	 * the session's size. Kept "in points" it was /size times devicePixelRatio (5444x3156 for a
	 * canvas of 1361x789 CSS pixels at 2) and each layout asked for twice the canvas; not set at
	 * all, it stayed the page's own size, one pixel more than the session when that is odd (kit
	 * xrdp-xorg: canvas 1241x789, desktop 1240x789). */
	if (!sdl::hidpi::inBrowser && (isHighDPIWindowsMode(_window) == MODE_MACOS))
		pd = 1.0f;

	const int targetW = static_cast<int>(std::ceil(static_cast<float>(_initialW) / pd));
	const int targetH = static_cast<int>(std::ceil(static_cast<float>(_initialH) / pd));

	int curW = 0;
	int curH = 0;
	if (!SDL_GetWindowSize(_window, &curW, &curH))
		return false;

	if (curW == targetW && curH == targetH)
		return true;

	return resize({ targetW, targetH });
}

bool SdlWindow::resizeToPixels(int width, int height)
{
	_initialW = width;
	_initialH = height;
	return resizeToScale();
}

bool SdlWindow::resize(const SDL_Point& size)
{
	SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "[%u] the app sets its window to %dx%d",
	             SDL_GetWindowID(_window), size.x, size.y);
	return SDL_SetWindowSize(_window, size.x, size.y);
}

void SdlWindow::ensureRenderTarget()
{
	if (!_renderer)
		return;

	int w = 0;
	int h = 0;
	SDL_GetWindowSizeInPixels(_window, &w, &h);
	if (w <= 0 || h <= 0)
		return;

	/* Recreate if missing or if window size changed */
	if (_renderTarget)
	{
		float tw = 0;
		float th = 0;
		if (!SDL_GetTextureSize(_renderTarget, &tw, &th))
			return;
		if (static_cast<int>(tw) == w && static_cast<int>(th) == h)
			return;
		SDL_DestroyTexture(_renderTarget);
	}

	_renderTarget =
	    SDL_CreateTexture(_renderer, SDL_PIXELFORMAT_BGRA32, SDL_TEXTUREACCESS_TARGET, w, h);
	if (!_renderTarget)
	{
		SDL_LogError(SDL_LOG_CATEGORY_RENDER, "SDL_CreateTexture (render target): %s",
		             SDL_GetError());
		return;
	}
	/* Verbatim, never blended: a transparent window's alpha<0xFF regions would render black. */
	std::ignore = SDL_SetTextureBlendMode(_renderTarget, SDL_BLENDMODE_NONE);

	/* Clear once: transparent so windows never flash black before painting. */
	if (SDL_SetRenderTarget(_renderer, _renderTarget))
	{
		std::ignore = SDL_SetRenderDrawColor(_renderer, 0x00, 0x00, 0x00, 0x00);
		std::ignore = SDL_RenderClear(_renderer);
	}
}

bool SdlWindow::drawRect(SDL_Surface* surface, SDL_Point offset, const SDL_Rect& srcRect)
{
	WINPR_ASSERT(surface);
	SDL_Rect dstRect = { offset.x + srcRect.x, offset.y + srcRect.y, srcRect.w, srcRect.h };
	return blit(surface, srcRect, dstRect);
}

bool SdlWindow::drawRects(SDL_Surface* surface, SDL_Point offset,
                          const std::vector<SDL_Rect>& rects)
{
	if (rects.empty())
	{
		return drawRect(surface, offset, { 0, 0, surface->w, surface->h });
	}
	for (auto& srcRect : rects)
	{
		if (!drawRect(surface, offset, srcRect))
			return false;
	}
	return true;
}

static SDL_Rect scaledDstRect(const SDL_FPoint& scale, const SDL_FPoint& offset,
                              const SDL_Rect& srcRect)
{
	SDL_Rect dstRect = {};
	float ix = 0.0f;
	float iy = 0.0f;
	const auto modx = std::modf(static_cast<float>(srcRect.x) * scale.x, &ix);
	const auto mody = std::modf(static_cast<float>(srcRect.y) * scale.y, &iy);
	auto sw = std::ceil(static_cast<float>(srcRect.w) * scale.x) + std::ceil(modx);
	auto sh = std::ceil(static_cast<float>(srcRect.h) * scale.y) + std::ceil(mody);
	dstRect.x = static_cast<Sint32>(ix);
	dstRect.w = static_cast<Sint32>(sw);
	dstRect.y = static_cast<Sint32>(iy);
	dstRect.h = static_cast<Sint32>(sh);
	/* the session's place in the window (sdl::hidpi::fit: whole pixels) */
	dstRect.x += static_cast<Sint32>(offset.x);
	dstRect.y += static_cast<Sint32>(offset.y);
	return dstRect;
}

bool SdlWindow::drawMappedRects(SDL_Surface* surface, const sdl::hidpi::Mapping& mapping,
                                const std::vector<SDL_Rect>& rects)
{
	WINPR_ASSERT(surface);
	const SDL_FPoint scale{ mapping.scaleX, mapping.scaleY };
	const auto one = [&](const SDL_Rect& srcRect)
	{
		const SDL_Rect moved{ srcRect.x + mapping.offsetX, srcRect.y + mapping.offsetY, srcRect.w,
			                  srcRect.h };
		auto dstRect = scaledDstRect(scale, SDL_FPoint{ 0.0f, 0.0f }, moved);
		return blit(surface, srcRect, dstRect);
	};
	if (rects.empty())
		return one({ 0, 0, surface->w, surface->h });
	for (const auto& srcRect : rects)
	{
		if (!one(srcRect))
			return false;
	}
	return true;
}

void SdlWindow::setServerSource(const std::optional<sdl_server_layout::Rect>& source)
{
	if (source == _serverSource)
		return;
	_serverSource = source;
	_serverClear = serverSource().has_value();
}

bool SdlWindow::setOwnSource(const std::optional<sdl_server_layout::Rect>& source)
{
	if (source == _ownSource)
		return false;
	_ownSource = source;
	_serverClear = serverSource().has_value();
	return true;
}

const std::optional<sdl_server_layout::Rect>& SdlWindow::ownSource() const
{
	return _ownSource;
}

const std::optional<sdl_server_layout::Rect>& SdlWindow::serverSource() const
{
	return _ownSource ? _ownSource : _serverSource;
}

std::pair<sdl_server_layout::Rect, float> SdlWindow::serverTarget() const
{
	const auto& source = serverSource();
	if (!source || !_window)
		return { {}, 1.0f };
	/* the window's real pixels, which its render target has: rect() is in the session's pixels
	 * under /sdl-hidpi:scale:N */
	int w = 0;
	int h = 0;
	if (!SDL_GetWindowSizeInPixels(_window, &w, &h))
		return { {}, 1.0f };
	return sdl_server_layout::letterbox(*source, { 0, 0, w, h });
}

bool SdlWindow::drawServerSource(SDL_Surface* surface, const std::vector<SDL_Rect>& rects)
{
	WINPR_ASSERT(surface);
	if (!serverSource() || !_renderer)
		return true;
	const auto& source = *serverSource();
	const auto [target, scale] = serverTarget();
	if ((target.w <= 0) || (target.h <= 0))
		return true;

	std::vector<sdl_server_layout::Rect> damage;
	if (_serverClear || rects.empty())
	{
		/* a new source: the bars black, then all of it */
		if (_serverClear && !fill())
			return false;
		_serverClear = false;
		damage.push_back(source);
	}
	else
	{
		for (const auto& r : rects)
			damage.push_back({ r.x, r.y, r.w, r.h });
	}

	/* a rounded edge never reaches the bars */
	const SDL_Rect clip{ target.x, target.y, target.w, target.h };
	if (!SDL_SetRenderTarget(_renderer, _renderTarget) || !SDL_SetRenderClipRect(_renderer, &clip))
		return false;
	bool rc = true;
	for (const auto& d : damage)
	{
		const auto draw = sdl_server_layout::toWindow(d, source, target, scale);
		if (!draw)
			continue;
		const SDL_Rect src{ draw->source.x, draw->source.y, draw->source.w, draw->source.h };
		SDL_Rect dst{ draw->target.x, draw->target.y, draw->target.w, draw->target.h };
		if (!blit(surface, src, dst))
		{
			rc = false;
			break;
		}
	}
	std::ignore = SDL_SetRenderTarget(_renderer, _renderTarget);
	std::ignore = SDL_SetRenderClipRect(_renderer, nullptr);
	return rc;
}

bool SdlWindow::setClip(const std::optional<SDL_Rect>& clip)
{
	if (!_renderer)
		return true;
	ensureRenderTarget();
	/* a clip belongs to its render target: the window's own, where updateSurface() draws, has
	 * none */
	return SDL_SetRenderTarget(_renderer, _renderTarget) &&
	       SDL_SetRenderClipRect(_renderer, clip ? &*clip : nullptr);
}

void SdlWindow::park(bool parked)
{
	if (parked == _parked)
		return;
	_parked = parked;
	if (!_window)
		return;
	if (parked)
		std::ignore = SDL_HideWindow(_window);
	else
		std::ignore = SDL_ShowWindow(_window);
}

bool SdlWindow::parked() const
{
	return _parked;
}

bool SdlWindow::shown() const
{
	return _presented;
}

void SdlWindow::setClosed(bool closed)
{
	_closed = closed;
	park(closed);
}

bool SdlWindow::closed() const
{
	return _closed;
}

bool SdlWindow::drawScaledRect(SDL_Surface* surface, const SDL_FPoint& scale,
                               const SDL_FPoint& offset, const SDL_Rect& srcRect)
{
	auto dstRect = scaledDstRect(scale, offset, srcRect);
	return blit(surface, srcRect, dstRect);
}

bool SdlWindow::drawScaledRects(SDL_Surface* surface, const SDL_FPoint& scale,
                                const SDL_FPoint& offset, const std::vector<SDL_Rect>& rects)
{
	if (rects.empty())
	{
		return drawScaledRect(surface, scale, offset, { 0, 0, surface->w, surface->h });
	}

	/* Upload every dirty rect before drawing any of them: scaling filters linearly, so the
	 * edge of each drawn rect also samples the texels just outside it. Drawn one by one,
	 * those can be a neighbouring dirty rect that is not uploaded yet, and the old picture
	 * stays behind as a faint line along the edge until that area changes again. */
	for (const auto& srcRect : rects)
	{
		if (!upload(surface, srcRect))
			return false;
	}
	for (const auto& srcRect : rects)
	{
		if (!render(srcRect, scaledDstRect(scale, offset, srcRect)))
			return false;
	}
	return true;
}

bool SdlWindow::drawWhole(SDL_Surface* surface, const SDL_FPoint& scale, const SDL_FPoint& offset,
                          const std::vector<SDL_Rect>& rects, bool viewOnly)
{
	WINPR_ASSERT(surface);
	const SDL_Rect all{ 0, 0, surface->w, surface->h };
	/* a new texture is empty: all of it, whatever changed */
	const bool fresh = !_gdiTexture || (_gdiTextureW != surface->w) || (_gdiTextureH != surface->h);
	if (fresh || (rects.empty() && !viewOnly))
	{
		if (!upload(surface, all))
			return false;
	}
	else
	{
		for (const auto& rect : rects)
		{
			if (!upload(surface, rect))
				return false;
		}
	}
	const SDL_FRect src{ 0.0f, 0.0f, static_cast<float>(surface->w),
		                 static_cast<float>(surface->h) };
	return render(src, SDL_FRect{ offset.x, offset.y, src.w * scale.x, src.h * scale.y });
}

bool SdlWindow::fill(Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
	if (_renderer)
	{
		ensureRenderTarget();
		if (!SDL_SetRenderTarget(_renderer, _renderTarget))
			return false;
		if (!SDL_SetRenderDrawColor(_renderer, r, g, b, a))
			return false;
		return SDL_RenderClear(_renderer);
	}
	return fill(_window, r, g, b, a);
}

bool SdlWindow::fill(SDL_Window* window, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
	auto surface = SDL_GetWindowSurface(window);
	if (!surface)
		return false;
	SDL_Rect rect = { 0, 0, surface->w, surface->h };
	auto color = SDL_MapSurfaceRGBA(surface, r, g, b, a);

	return SDL_FillSurfaceRect(surface, &rect, color);
}

static rdpMonitor makeMonitor(SDL_DisplayID id, const SDL_Rect& r, float factor,
                              bool forceAsPrimary)
{
	const float dpi = std::roundf(factor * 100.0f);

	/* A compositor without an output can report a display of 0x0 (Xwayland in a headless
	 * mutter), the caller skips such a display. */
	if ((r.w <= 0) || (r.h <= 0))
	{
		SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "display %" PRIu32 ": invalid size %dx%d", id, r.w,
		            r.h);
		return {};
	}

	const auto primary = SDL_GetPrimaryDisplay();
	const auto orientation = SDL_GetCurrentDisplayOrientation(id);
	const auto rdp_orientation = sdl::utils::orientaion_to_rdp(orientation);

	rdpMonitor monitor{};
	monitor.orig_screen = id;
	monitor.x = r.x;
	monitor.y = r.y;
	monitor.width = r.w;
	monitor.height = r.h;
	monitor.is_primary = forceAsPrimary || (id == primary);
	monitor.attributes.desktopScaleFactor = static_cast<UINT32>(dpi);
	monitor.attributes.deviceScaleFactor =
	    sdl::hidpi::deviceScaleFactor(monitor.attributes.desktopScaleFactor);
	monitor.attributes.orientation = rdp_orientation;
	/* The physical size is in millimetres and ignored outside 10 to 10000 ([MS-RDPBCGR]
	 * 2.2.1.3.9.1, [MS-RDPEDISP] 2.2.2.2.1). SDL3 does not know a display's physical size, so
	 * leave it at 0 (not given) instead of sending the size in pixels as millimetres. */
	monitor.attributes.physicalWidth = 0;
	monitor.attributes.physicalHeight = 0;

	const auto cat = SDL_LOG_CATEGORY_APPLICATION;
	SDL_LogDebug(cat, "monitor.orig_screen                   %" PRIu32, monitor.orig_screen);
	SDL_LogDebug(cat, "monitor.x                             %" PRId32, monitor.x);
	SDL_LogDebug(cat, "monitor.y                             %" PRId32, monitor.y);
	SDL_LogDebug(cat, "monitor.width                         %" PRId32, monitor.width);
	SDL_LogDebug(cat, "monitor.height                        %" PRId32, monitor.height);
	SDL_LogDebug(cat, "monitor.is_primary                    %" PRIu32, monitor.is_primary);
	SDL_LogDebug(cat, "monitor.attributes.desktopScaleFactor %" PRIu32,
	             monitor.attributes.desktopScaleFactor);
	SDL_LogDebug(cat, "monitor.attributes.deviceScaleFactor  %" PRIu32,
	             monitor.attributes.deviceScaleFactor);
	SDL_LogDebug(cat, "monitor.attributes.orientation        %s",
	             freerdp_desktop_rotation_flags_to_string(monitor.attributes.orientation));
	SDL_LogDebug(cat, "monitor.attributes.physicalWidth      %" PRIu32,
	             monitor.attributes.physicalWidth);
	SDL_LogDebug(cat, "monitor.attributes.physicalHeight     %" PRIu32,
	             monitor.attributes.physicalHeight);
	return monitor;
}

rdpMonitor SdlWindow::query(SDL_Window* window, SDL_DisplayID id, bool forceAsPrimary)
{
	if (!window)
		return {};
	/* scale:N: the session at scale 100, drawn scaled */
	const bool scaled = hiDpiSetting(window).mode == sdl::hidpi::Mode::Scale;
	return makeMonitor(id, rect(window, forceAsPrimary),
	                   scaled ? 1.0f : SDL_GetWindowDisplayScale(window), forceAsPrimary);
}

/* Dummy windows report wrong sizes on Wayland and X11, use the display. */
static rdpMonitor queryDisplay(SDL_DisplayID id, bool forceAsPrimary)
{
	SDL_Rect r = {};
	const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(id);
	if (!mode || !SDL_GetDisplayBounds(id, &r))
	{
		SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "display %" PRIu32 ": %s", id, SDL_GetError());
		return {};
	}
	if (forceAsPrimary)
	{
		r.x = 0;
		r.y = 0;
	}
	/* the bounds are in points */
	const auto size = sdl::hidpi::monitorSize(r.w, r.h, mode->pixel_density,
	                                          SDL_GetDisplayContentScale(id), hiDpi.forDisplay(id));
	r.w = size.width;
	r.h = size.height;
	return makeMonitor(id, r, static_cast<float>(size.scale) / 100.0f, forceAsPrimary);
}

rdpMonitor SdlWindow::measureDisplay(SDL_DisplayID id)
{
	return queryDisplay(id, false);
}

SDL_Rect SdlWindow::rect(SDL_Window* window, bool forceAsPrimary)
{
	SDL_Rect rect = {};
	if (!window)
		return {};

	if (!forceAsPrimary)
	{
		if (!SDL_GetWindowPosition(window, &rect.x, &rect.y))
			return {};
	}

	if (!SDL_GetWindowSizeInPixels(window, &rect.w, &rect.h))
		return {};
	/* the window in points, for scale:N */
	int pointsW = 0;
	int pointsH = 0;
	if (!SDL_GetWindowSize(window, &pointsW, &pointsH))
		return {};

	const bool placeholder = (rect.w < 200) || (rect.h < 200);
	if (placeholder && tryFallback(true))
	{
		/* On wlroots compositors (Sway, river, etc.), windows that are hidden/unmapped
		 * don't get their actual display dimensions. The dummy window returns its creation size
		 * (64x64) instead of the display size. This causes validation errors since we require >=
		 * 200px. Workaround: If we got dimensions that are too small, query the display directly.
		 */

		const auto displayID = SDL_GetDisplayForWindow(window);
		SDL_Rect displayBounds = {};
		if (SDL_GetDisplayBounds(displayID, &displayBounds))
		{
			if (forceAsPrimary)
			{
				rect.x = 0;
				rect.y = 0;
			}
			else
			{
				/* The dummy window is centered on the display by the compositor, so its
				 * position is not the display origin. Use the display bounds as for w/h. */
				rect.x = displayBounds.x;
				rect.y = displayBounds.y;
			}
			rect.w = displayBounds.w;
			rect.h = displayBounds.h;
			pointsW = displayBounds.w;
			pointsH = displayBounds.h;

			float factor = 1.0f;
			const auto mode = SDL_GetCurrentDisplayMode(displayID);
			if (mode && (mode->pixel_density > 1.0f))
				factor = (hiDpiSetting(window).mode != sdl::hidpi::Mode::Points)
				             ? mode->pixel_density
				             : 1.0f; /* points: as is */
			else
			{
				const float contentScale = SDL_GetDisplayContentScale(displayID);
				if (contentScale > 1.0f)
					factor = contentScale;
			}
			if (factor > 1.0f)
			{
				const auto fw = static_cast<float>(rect.w);
				const auto fh = static_cast<float>(rect.h);
				rect.w = static_cast<int>(std::roundf(fw * factor));
				rect.h = static_cast<int>(std::roundf(fh * factor));
			}
		}
	}

	const auto setting = hiDpiSetting(window);
	if (setting.mode == sdl::hidpi::Mode::Scale)
	{
		const auto size = sdl::hidpi::monitorSize(pointsW, pointsH, 1.0f, 1.0f, setting);
		rect.w = size.width;
		rect.h = size.height;
	}
	return rect;
}

SdlWindow::HighDPIMode SdlWindow::isHighDPIWindowsMode(SDL_Window* window)
{
	if (!window)
		return MODE_INVALID;

	const auto id = SDL_GetDisplayForWindow(window);
	if (id == 0)
		return MODE_INVALID;

	const auto cs = SDL_GetDisplayContentScale(id);
	const auto ds = SDL_GetWindowDisplayScale(window);
	const auto pd = SDL_GetWindowPixelDensity(window);

	/* mac os x style, but no HighDPI display */
	if ((cs == 1.0f) && (ds == 1.0f) && (pd == 1.0f))
		return MODE_NONE;

	/* mac os x style HighDPI */
	if ((cs == 1.0f) && (ds > 1.0f) && (pd > 1.0f))
		return MODE_MACOS;

	/* rest is windows style */
	return MODE_WINDOWS;
}

/* Lazily create or recreate the persistent streaming GDI texture to match `surface`. */
bool SdlWindow::ensureGdiTexture(SDL_Surface* surface)
{
	if (_gdiTexture && (_gdiTextureW == surface->w) && (_gdiTextureH == surface->h))
		return true;
	if (_gdiTexture)
		SDL_DestroyTexture(_gdiTexture);
	_gdiTexture = SDL_CreateTexture(_renderer, surface->format, SDL_TEXTUREACCESS_STREAMING,
	                                surface->w, surface->h);
	if (!_gdiTexture)
	{
		SDL_LogError(SDL_LOG_CATEGORY_RENDER, "SDL_CreateTexture: %s", SDL_GetError());
		return false;
	}
	std::ignore = SDL_SetTextureBlendMode(_gdiTexture, SDL_BLENDMODE_NONE);
	_gdiTextureW = surface->w;
	_gdiTextureH = surface->h;
	return true;
}

bool SdlWindow::blit(SDL_Surface* surface, const SDL_Rect& srcRect, SDL_Rect& dstRect)
{
	return upload(surface, srcRect) && render(srcRect, dstRect);
}

bool SdlWindow::upload(SDL_Surface* surface, const SDL_Rect& srcRect)
{
	if (!_renderer || !surface)
		return false;

	ensureRenderTarget();

	if (!ensureGdiTexture(surface))
		return false;

	/* Upload only the dirty region */
	const auto* details = SDL_GetPixelFormatDetails(surface->format);
	const int bpp = details ? details->bytes_per_pixel : 4;
	const auto* pixels = static_cast<const uint8_t*>(surface->pixels) +
	                     (1ll * srcRect.y * surface->pitch) + (1ll * srcRect.x * bpp);
	const sdl::stall::Step step("uploading the picture");
	if (!SDL_UpdateTexture(_gdiTexture, &srcRect, pixels, surface->pitch))
	{
		SDL_LogError(SDL_LOG_CATEGORY_RENDER, "SDL_UpdateTexture: %s", SDL_GetError());
		return false;
	}
	return true;
}

bool SdlWindow::render(const SDL_Rect& srcRect, const SDL_Rect& dstRect)
{
	const SDL_FRect fsrc = { static_cast<float>(srcRect.x), static_cast<float>(srcRect.y),
		                     static_cast<float>(srcRect.w), static_cast<float>(srcRect.h) };
	const SDL_FRect fdst = { static_cast<float>(dstRect.x), static_cast<float>(dstRect.y),
		                     static_cast<float>(dstRect.w), static_cast<float>(dstRect.h) };
	return render(fsrc, fdst);
}

bool SdlWindow::render(const SDL_FRect& fsrc, const SDL_FRect& fdst)
{
	if (!_renderer || !_gdiTexture)
		return false;

	/* Render onto persistent render target to accumulate dirty rects */
	if (!SDL_SetRenderTarget(_renderer, _renderTarget))
		return false;

	if (!SDL_RenderTexture(_renderer, _gdiTexture, &fsrc, &fdst))
	{
		SDL_LogError(SDL_LOG_CATEGORY_RENDER, "SDL_RenderTexture: %s", SDL_GetError());
		return false;
	}
	return true;
}

void SdlWindow::updateSurface(const SdlOverlay* overlay)
{
	if (!_renderer)
		return;

	ensureRenderTarget();

	/* Copy accumulated render target to screen and present */
	if (!SDL_SetRenderTarget(_renderer, nullptr))
		return;
	if (!SDL_RenderTexture(_renderer, _renderTarget, nullptr, nullptr))
		return;
	drawVideoOverlays();
	if (_pointer.visible)
		std::ignore = SDL_RenderTexture(_renderer, _pointer.texture, nullptr, &_pointer.dst);
	if (_lost && _lost->darker())
		darken();
	/* over the picture, never into it */
	if (overlay && overlay->visible())
		drawOverlay(*overlay);
	/* the bar over the overlay: it is what the user reaches for */
	if (_topBar || _panel)
		drawTopBar();
	if (_lost && _lost->visible() && placeLost())
	{
		sdl::panel::Frame frame;
		if (panelFrame(frame))
			_panelPainter->draw(*_lost, frame, _lostPointer);
	}
	const sdl::stall::Step step("presenting");
	if (!SDL_RenderPresent(_renderer))
		return;
	_presented = true;
}

void SdlWindow::drawVideoOverlays()
{
	for (const auto& entry : _videoOverlays)
	{
		const auto& o = entry.second;
		if (!o.visible || !o.texture || (o.dst.w <= 0) || (o.dst.h <= 0))
			continue;
		if (o.clip.empty())
		{
			std::ignore = SDL_RenderTexture(_renderer, o.texture, nullptr, &o.dst);
			continue;
		}
		/* each visible part, with the part of the texture it shows */
		const float sx = static_cast<float>(o.w) / o.dst.w;
		const float sy = static_cast<float>(o.h) / o.dst.h;
		for (const auto& c : o.clip)
		{
			SDL_FRect part{};
			if (!SDL_GetRectIntersectionFloat(&c, &o.dst, &part))
				continue;
			const SDL_FRect src{ (part.x - o.dst.x) * sx, (part.y - o.dst.y) * sy, part.w * sx,
				                 part.h * sy };
			std::ignore = SDL_RenderTexture(_renderer, o.texture, &src, &part);
		}
	}
}

bool SdlWindow::setVideoOverlay(Uint64 id, const void* pixels, int pitch, int w, int h,
                                const SDL_FRect& dst, const std::vector<SDL_FRect>& clip,
                                bool visible)
{
	if (!_renderer || (w <= 0) || (h <= 0))
		return false;
	auto& o = _videoOverlays[id];
	if (!o.texture || (o.w != w) || (o.h != h))
	{
		if (o.texture)
			SDL_DestroyTexture(o.texture);
		o.texture =
		    SDL_CreateTexture(_renderer, SDL_PIXELFORMAT_BGRA32, SDL_TEXTUREACCESS_STREAMING, w, h);
		if (!o.texture)
		{
			SDL_LogError(SDL_LOG_CATEGORY_RENDER, "SDL_CreateTexture: %s", SDL_GetError());
			_videoOverlays.erase(id);
			return false;
		}
		/* the video is opaque: its alpha is not for us to blend */
		std::ignore = SDL_SetTextureBlendMode(o.texture, SDL_BLENDMODE_NONE);
		o.w = w;
		o.h = h;
	}
	if (pixels && !SDL_UpdateTexture(o.texture, nullptr, pixels, pitch))
	{
		SDL_LogError(SDL_LOG_CATEGORY_RENDER, "SDL_UpdateTexture: %s", SDL_GetError());
		return false;
	}
	o.dst = dst;
	o.clip = clip;
	o.visible = visible;
	return true;
}

void SdlWindow::setPointer(const sdl::view::PointerImage* image, SDL_PixelFormat format,
                           const sdl::view::Rect& dst)
{
	_pointer.visible = false;
	if (!image || !_renderer || (image->size.width <= 0) || (image->size.height <= 0))
		return;
	if (!_pointer.texture || (_pointer.serial != image->serial))
	{
		if (_pointer.texture)
			SDL_DestroyTexture(_pointer.texture);
		_pointer.texture = SDL_CreateTexture(_renderer, format, SDL_TEXTUREACCESS_STATIC,
		                                     image->size.width, image->size.height);
		if (!_pointer.texture || !SDL_UpdateTexture(_pointer.texture, nullptr, image->pixels.data(),
		                                            image->size.width * 4))
		{
			SDL_LogError(SDL_LOG_CATEGORY_RENDER, "the pointer's picture: %s", SDL_GetError());
			return;
		}
		std::ignore = SDL_SetTextureBlendMode(_pointer.texture, SDL_BLENDMODE_BLEND);
		_pointer.serial = image->serial;
	}
	_pointer.dst = { dst.x, dst.y, dst.width, dst.height };
	_pointer.visible = true;
}

void SdlWindow::pruneVideoOverlays(const std::function<bool(Uint64)>& keep)
{
	for (auto it = _videoOverlays.begin(); it != _videoOverlays.end();)
	{
		if (keep(it->first))
			++it;
		else
		{
			SDL_DestroyTexture(it->second.texture);
			it = _videoOverlays.erase(it);
		}
	}
}

const char* SdlWindow::rendererName() const
{
	return _renderer ? SDL_GetRendererName(_renderer) : nullptr;
}

void SdlWindow::setTopBar(sdl::topbar::TopBar* bar, bool barsWindow)
{
	_topBar = bar;
	_barsWindow = barsWindow && bar;
}

void SdlWindow::setPanel(sdl::panel::Panel* panel, bool panelsWindow)
{
	_panel = panel;
	_barsWindow = panelsWindow && panel;
}

void SdlWindow::setLost(sdl::lost::Line* line, bool pointerHere)
{
	_lost = line;
	_lostPointer = pointerHere;
}

bool SdlWindow::placeLost()
{
	sdl::panel::Frame frame;
	if (!_renderer || !_lost || !panelFrame(frame))
		return false;
	if (!_panelPainter)
		_panelPainter = std::make_unique<SdlPanelPainter>(_renderer);
	return _panelPainter->place(*_lost, frame);
}

void SdlWindow::darken()
{
	SDL_BlendMode mode = SDL_BLENDMODE_NONE;
	Uint8 r = 0;
	Uint8 g = 0;
	Uint8 b = 0;
	Uint8 a = 0;
	std::ignore = SDL_GetRenderDrawBlendMode(_renderer, &mode);
	std::ignore = SDL_GetRenderDrawColor(_renderer, &r, &g, &b, &a);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, SDL_BLENDMODE_BLEND);
	std::ignore = SDL_SetRenderDrawColor(_renderer, 0, 0, 0, 0x55); /* a third */
	std::ignore = SDL_RenderFillRect(_renderer, nullptr);
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, mode);
	std::ignore = SDL_SetRenderDrawColor(_renderer, r, g, b, a);
}

bool SdlWindow::hasTopBar() const
{
	return (_topBar != nullptr) || (_panel != nullptr);
}

bool SdlWindow::barsWindow() const
{
	return _barsWindow;
}

bool SdlWindow::panelFrame(sdl::panel::Frame& frame) const
{
	int w = 0;
	int h = 0;
	if (!SDL_GetCurrentRenderOutputSize(_renderer, &w, &h))
		return false;
	frame = {};
	frame.width = static_cast<float>(w);
	frame.height = static_cast<float>(h);
	frame.scale = SDL_GetWindowDisplayScale(_window);
	frame.touch = sdl::hidpi::onMobile;
	/* the safe area (an iPhone's camera island, its corners; a desktop window is all safe),
	 * in points: to the renderer's pixels */
	SDL_Rect safe = {};
	int pw = 0;
	int ph = 0;
	if (SDL_GetWindowSafeArea(_window, &safe) && SDL_GetWindowSize(_window, &pw, &ph) && (pw > 0))
	{
		const float k = static_cast<float>(w) / static_cast<float>(pw);
		frame.left = static_cast<float>(safe.x) * k;
		frame.top = static_cast<float>(safe.y) * k;
		frame.right = static_cast<float>(pw - safe.x - safe.w) * k;
		frame.bottom = static_cast<float>(ph - safe.y - safe.h) * k;
	}
	return true;
}

void SdlWindow::drawTopBar()
{
	if (_topBar && !_topBarPainter)
		_topBarPainter = std::make_unique<SdlTopBarPainter>(_renderer);

	sdl::panel::Frame frame;
	if (!panelFrame(frame))
		return;
	/* one bar for the client: shown in the pointer's window only, nothing in the others */
	if (!_barsWindow)
		return;
	if (_panel)
	{
		if (!_panelPainter)
			_panelPainter = std::make_unique<SdlPanelPainter>(_renderer);
		_panelPainter->draw(*_panel, frame);
		return;
	}
	_topBarPainter->draw(*_topBar, static_cast<int>(frame.width), static_cast<int>(frame.height),
	                     frame.scale, frame.left, frame.top, frame.right);
}

void SdlWindow::drawOverlay(const SdlOverlay& overlay)
{
	if (!_overlayPainter)
		_overlayPainter = std::make_unique<SdlOverlayPainter>(_renderer);

	int w = 0;
	int h = 0;
	if (!SDL_GetCurrentRenderOutputSize(_renderer, &w, &h))
		return;
	_overlayPainter->draw(overlay, w, h, SDL_GetWindowDisplayScale(_window));
}

bool SdlWindow::paintResizeFrame(SDL_Surface* surface, SDL_Point off, bool contentChanged,
                                 const SDL_Rect& inset, bool fillRevealed, bool dashedBorder)
{
	if (!_renderer || !surface)
		return false;
	ensureRenderTarget();

	const int prevW = _gdiTextureW;
	const int prevH = _gdiTextureH;
	if (!ensureGdiTexture(surface))
		return false;
	/* A recreated texture is empty, so upload even when the content did not change. */
	const bool recreated = (_gdiTextureW != prevW) || (_gdiTextureH != prevH);
	if ((contentChanged || recreated) &&
	    !SDL_UpdateTexture(_gdiTexture, nullptr, surface->pixels, surface->pitch))
		return false;

	if (!SDL_SetRenderTarget(_renderer, _renderTarget))
		return false;

	int ww = 0;
	int wh = 0;
	SDL_GetWindowSizeInPixels(_window, &ww, &wh);
	/* The visible frame; the ring outside it (the resize band) stays fully transparent. */
	const SDL_FRect frame = { static_cast<float>(inset.x), static_cast<float>(inset.y),
		                      static_cast<float>(ww - inset.x - inset.w),
		                      static_cast<float>(wh - inset.y - inset.h) };

	/* Translucent fill in revealed area awaiting server frame. */
	constexpr Uint8 kFillAlpha = 0x80;
	std::ignore = SDL_SetRenderDrawBlendMode(_renderer, SDL_BLENDMODE_NONE);
	std::ignore = SDL_SetRenderDrawColor(_renderer, 0, 0, 0, 0);
	std::ignore = SDL_RenderClear(_renderer);
	if (fillRevealed)
	{
		std::ignore = SDL_SetRenderDrawColor(_renderer, 0x2B, 0x2B, 0x2B, kFillAlpha);
		std::ignore = SDL_RenderFillRect(_renderer, &frame);
	}
	SDL_FRect fdst = { static_cast<float>(off.x), static_cast<float>(off.y),
		               static_cast<float>(surface->w), static_cast<float>(surface->h) };
	/* Anchored frame clipped to visible bounds. */
	const SDL_Rect clip = { inset.x, inset.y, ww - inset.x - inset.w, wh - inset.y - inset.h };
	std::ignore = SDL_SetRenderClipRect(_renderer, &clip);
	std::ignore = SDL_RenderTexture(_renderer, _gdiTexture, nullptr, &fdst);
	std::ignore = SDL_SetRenderClipRect(_renderer, nullptr);

	/* Dashed border indicating pending resize target. */
	if (dashedBorder)
	{
		std::ignore = SDL_SetRenderDrawColor(_renderer, 0xC8, 0xC8, 0xC8, 0xFF);
		const float dash = 8.0F;
		const float gap = 5.0F;
		const float fx2 = frame.x + frame.w;
		const float fy2 = frame.y + frame.h;
		const float lo = frame.y + 0.5F;
		const float by = fy2 - 0.5F;
		const float lx = frame.x + 0.5F;
		const float rx = fx2 - 0.5F;
		const float step = dash + gap;
		const auto steps = [step](float len)
		{ return (len <= 0.0F) ? 0 : static_cast<int>(std::ceil(len / step)); };
		for (int i = 0; i < steps(fx2 - frame.x); i++)
		{
			const float x = frame.x + (static_cast<float>(i) * step);
			const float x2 = (x + dash < fx2) ? (x + dash) : rx;
			std::ignore = SDL_RenderLine(_renderer, x, lo, x2, lo);
			std::ignore = SDL_RenderLine(_renderer, x, by, x2, by);
		}
		for (int i = 0; i < steps(fy2 - frame.y); i++)
		{
			const float y = frame.y + (static_cast<float>(i) * step);
			const float y2 = (y + dash < fy2) ? (y + dash) : by;
			std::ignore = SDL_RenderLine(_renderer, lx, y, lx, y2);
			std::ignore = SDL_RenderLine(_renderer, rx, y, rx, y2);
		}
	}

	if (!SDL_SetRenderTarget(_renderer, nullptr))
		return false;
	std::ignore = SDL_RenderTexture(_renderer, _renderTarget, nullptr, nullptr);
	drawVideoOverlays();
	const sdl::stall::Step step("presenting");
	if (SDL_RenderPresent(_renderer))
		_presented = true;
	return true;
}

SdlWindow SdlWindow::create(SDL_DisplayID id, const std::string& title, Uint32 flags, Uint32 width,
                            Uint32 height)
{
	flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;

	SDL_Rect rect = { static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(id)),
		              static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(id)), static_cast<int>(width),
		              static_cast<int>(height) };

	if ((flags & SDL_WINDOW_FULLSCREEN) != 0)
	{
		std::ignore = SDL_GetDisplayBounds(id, &rect);
	}

	SdlWindow window{ id, title, rect, flags };

	if ((flags & SDL_WINDOW_FULLSCREEN) != 0)
	{
		window.setOffsetX(rect.x);
		window.setOffsetY(rect.y);
	}

	return window;
}

SdlWindow SdlWindow::create(SDL_DisplayID id, const std::string& title, Uint32 flags,
                            const SDL_Rect& rect)
{
	return SdlWindow{ id, title, rect, flags };
}

/* Popup constructor: positioned relative to the parent origin. */
SdlWindow::SdlWindow(SDL_Window* parent, const SDL_Rect& rect, bool transparent, bool tooltip)
    : _initialW(rect.w), _initialH(rect.h)
{
	auto props = SDL_CreateProperties();
	SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_PARENT_POINTER, parent);
	SDL_SetBooleanProperty(props,
	                       tooltip ? SDL_PROP_WINDOW_CREATE_TOOLTIP_BOOLEAN
	                               : SDL_PROP_WINDOW_CREATE_MENU_BOOLEAN,
	                       true);
	SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN, false);
#if defined(SDL_PROP_WINDOW_CREATE_CONSTRAIN_POPUP_BOOLEAN)
	/* The server places RemoteApp popups; a moved one would map clicks to other points. */
	SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_CONSTRAIN_POPUP_BOOLEAN, false);
#endif
	SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, true);
	/* Transparent so menus' genuine per-pixel alpha (corners/shadow) isn't rendered black. */
	if (transparent)
		SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_TRANSPARENT_BOOLEAN, true);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, rect.x);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, rect.y);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, rect.w);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, rect.h);
	/* Hidden until first paint, like the app constructor. */
	SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);

	_window = SDL_CreateWindowWithProperties(props);
	SDL_DestroyProperties(props);
	if (_window)
	{
		if (!sdl_win32_disable_ime(_window))
			SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "the local input method stays on");
		std::ignore = syncWindow(_window);
		_renderer = createRenderer(_window);
		_displayID = SDL_GetDisplayForWindow(_window);
	}
}

SdlWindow SdlWindow::createPopup(SDL_Window* parent, const SDL_Rect& rect, bool transparent,
                                 bool tooltip)
{
	return SdlWindow{ parent, rect, transparent, tooltip };
}

static SDL_Window* createDummy(SDL_DisplayID id)
{
	const auto x = SDL_WINDOWPOS_CENTERED_DISPLAY(id);
	const auto y = SDL_WINDOWPOS_CENTERED_DISPLAY(id);
	const int w = 64;
	const int h = 64;

	auto props = SDL_CreateProperties();
#if !defined(SDL_PLATFORM_EMSCRIPTEN)
	/* In a browser a window's title is the title of the page's tab. No title at all, not an empty
	 * one: SDL leaves the tab as it is then, an empty title would clear it. */
	std::stringstream ss;
	ss << "SdlWindow::query(" << id << ")";
	SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, ss.str().c_str());
#endif
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, x);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h);

	SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN,
	                       highPixelDensity(id));
	SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, false);
	SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, true);
	SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, false);

	auto window = SDL_CreateWindowWithProperties(props);
	SDL_DestroyProperties(props);
	if (window)
		setWindowHiDpi(window, hiDpi.forDisplay(id));

	/* Workaround: we need to properly position the window on the correct monitor
	 * before going fullscreen. Otherwise we will get the primary monitor details.
	 */
	if (window)
	{
		SDL_Rect rect = {};
		std::ignore = SDL_GetDisplayBounds(id, &rect);
		std::ignore = SDL_SetWindowPosition(window, rect.x, rect.y);
		std::ignore = SDL_SetWindowFullscreen(window, true);
	}
	return window;
}

rdpMonitor SdlWindow::query(SDL_DisplayID id, bool forceAsPrimary)
{
	if (sdl::utils::isWaylandDriver() || sdl::utils::isX11Driver())
		return queryDisplay(id, forceAsPrimary);

	const auto start = SDL_GetTicks();
	std::unique_ptr<SDL_Window, void (*)(SDL_Window*)> window(createDummy(id), SDL_DestroyWindow);
	if (!window)
	{
		SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "display %" PRIu32 ": no window to measure it: %s", id,
		            SDL_GetError());
		return {};
	}

	std::unique_ptr<SDL_Renderer, void (*)(SDL_Renderer*)> renderer(
	    SDL_CreateRenderer(window.get(), nullptr), SDL_DestroyRenderer);

	const auto created = SDL_GetTicks();
	if (!SDL_SyncWindow(window.get()))
	{
		/* SDL gives up on a window operation still pending (the fullscreen transition, slow on
		 * a busy macOS): the window's size is not final, so measure the display itself, as on
		 * Wayland and X11. */
		SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
		            "display %" PRIu32
		            ": the window to measure it did not settle (created in %" PRIu64
		            " ms, waited %" PRIu64 " ms), measuring the display",
		            id, created - start, SDL_GetTicks() - created);
		sdl::probe::flushEvents();
		return queryDisplay(id, forceAsPrimary);
	}

	sdl::probe::flushEvents();

	const auto monitor = query(window.get(), id, forceAsPrimary);
	SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
	             "display %" PRIu32 ": measured %" PRId32 "x%" PRId32 " by a window in %" PRIu64
	             " ms (created in %" PRIu64 " ms)",
	             id, monitor.width, monitor.height, SDL_GetTicks() - start, created - start);
	return monitor;
}

SDL_Rect SdlWindow::rect(SDL_DisplayID id, bool forceAsPrimary)
{
	std::unique_ptr<SDL_Window, void (*)(SDL_Window*)> window(createDummy(id), SDL_DestroyWindow);
	if (!window)
		return {};

	std::unique_ptr<SDL_Renderer, void (*)(SDL_Renderer*)> renderer(
	    SDL_CreateRenderer(window.get(), nullptr), SDL_DestroyRenderer);

	if (!SDL_SyncWindow(window.get()))
		return {};

	sdl::probe::flushEvents();

	return rect(window.get(), forceAsPrimary);
}

bool SdlWindow::tryFallback(bool isFullscreen)
{
	/* If we define a custom env variable to use the wlroots hack
	 * then enable/disable according to this setting only.
	 */
	const auto wlroots_hack = SDL_getenv("FREERDP_WLROOTS_HACK");
	if (wlroots_hack != nullptr)
	{
		const auto enabled = strcmp(wlroots_hack, "0") != 0;
		if (strcmp(wlroots_hack, "force") == 0)
			isFullscreen = true;
		return enabled && isFullscreen;
	}

	const auto platform = SDL_GetPlatform();
	if ((platform == nullptr) || (strcmp(platform, "Linux") != 0))
		return false;

	const auto driver = SDL_GetCurrentVideoDriver();
	if ((driver == nullptr) || (strcmp(driver, "wayland") != 0))
		return false;

	/* Check XDG_SESSION_DESKTOP and XDG_CURRENT_DESKTOP for wlroots-based
	 * compositors. The original check only matched Sway, but other wlroots
	 * compositors (Hyprland, river, etc.) have the same dummy-window sizing
	 * behavior where hidden/unmapped windows return 64x64 instead of the
	 * display size. Use strstr for substring matching since XDG_CURRENT_DESKTOP
	 * can be a colon-separated list (e.g. "sway:wlroots", "Hyprland").
	 */
	auto isWlrootsCompositor = [](const char* value) -> bool
	{
		if (!value)
			return false;
		if (strstr(value, "sway") || strstr(value, "Sway") || strstr(value, "Hyprland") ||
		    strstr(value, "hyprland") || strstr(value, "river") || strstr(value, "wlroots"))
			return true;
		return false;
	};

	const auto xdg_session = SDL_getenv("XDG_SESSION_DESKTOP");
	if (isWlrootsCompositor(xdg_session))
		return isFullscreen;

	const auto xdg_desktop = SDL_getenv("XDG_CURRENT_DESKTOP");
	if (isWlrootsCompositor(xdg_desktop))
		return isFullscreen;

	return false;
}
