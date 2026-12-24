/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what a high pixel density display asks of the server (/sdl-hidpi)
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

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

/* On a display with more than one pixel per point (a Retina Mac, a 2x Wayland output) a window can
 * draw every pixel or one pixel per point that the system scales up. "points" asks the server for
 * the session in points at the display's own scale: a quarter of the pixels at 2x, the system
 * scales the picture. "pixels" asks for every pixel at the scale times the density, as before. A
 * display with one pixel per point is the same in both. "scale:N" asks for the points times N/100
 * at scale 100 and the client draws that session scaled to the window's pixels. Each display goes
 * by its own density, and a display can have a mode of its own (by its id in /monitor-list).
 * Nothing here touches SDL, so it is tested without a display. */
namespace sdl::hidpi
{
	enum class Mode
	{
		Points,
		Pixels,
		Scale
	};

	/** The mode of a display no setting names. Points on a desktop: the system scales the
	 * picture. Pixels in a browser: the page sizes the canvas and connects in device pixels at
	 * devicePixelRatio (/size, /scale-desktop), and points there sent every later layout at half
	 * that size with the page's scale (1446x730 at 200 % after a 2892x1460 start), which GNOME
	 * cannot take (a 723x365 desktop): it used scale 1.00, and the desktop changed size between
	 * the two on every window change. Pixels on an iPhone or iPad too: the session is fitted to
	 * the screen, and in points a 3x screen got a third of its pixels, the picture stretched soft
	 * (874x402 for 2622x1206). */
	[[nodiscard]] constexpr Mode defaultMode(bool browser, bool mobile = false)
	{
		return (browser || mobile) ? Mode::Pixels : Mode::Points;
	}

#if defined(__EMSCRIPTEN__)
	constexpr bool inBrowser = true;
#else
	constexpr bool inBrowser = false;
#endif

#if defined(__APPLE__) && TARGET_OS_IPHONE
	constexpr bool onMobile = true;
#else
	constexpr bool onMobile = false;
#endif

	/** A display's mode; percent only for Scale */
	struct Setting
	{
		Mode mode = defaultMode(inBrowser, onMobile);
		uint32_t percent = 100;

		Setting() = default;
		Setting(Mode m, uint32_t p = 100) : mode(m), percent(p) // NOLINT: a mode is a setting
		{
		}
		[[nodiscard]] bool operator==(const Setting& other) const
		{
			return (mode == other.mode) && ((mode != Mode::Scale) || (percent == other.percent));
		}
	};

	/** scale:N, N from 50 to 400 */
	constexpr uint32_t minPercent = 50;
	constexpr uint32_t maxPercent = 400;

	/** The setting of each display: a default and settings of their own by display id. */
	struct Policy
	{
		Setting fallback;
		std::map<uint32_t, Setting> displays;

		[[nodiscard]] Setting forDisplay(uint32_t id) const;
	};

	/** @return the setting of its name (points, pixels, scale:N), nothing for an unknown one */
	[[nodiscard]] std::optional<Setting> parse(const std::string& value);

	/** @return the policy of an /sdl-hidpi value: "<setting>[,<display id>:<setting>...]", the
	 * overrides alone keep the default (points); nothing when a part is not understood */
	[[nodiscard]] std::optional<Policy> parsePolicy(const std::string& value);

	[[nodiscard]] const char* name(Mode mode);

	/** @return "points", "pixels" or "scale:150" */
	[[nodiscard]] std::string describe(const Setting& setting);

	/** @return v rounded to the nearest even number (a session size) */
	[[nodiscard]] int32_t evenRound(double v);

	struct MonitorSize
	{
		int32_t width = 0;
		int32_t height = 0;
		uint32_t scale = 100; /**< the desktop scale factor, percent */
	};

	/** What a monitor of pointsWidth x pointsHeight points asks of the server.
	 * @param density the display's pixels per point (2 on a Retina Mac)
	 * @param contentScale the display's own scale, beside the density (1.5 for 150 % on Windows) */
	[[nodiscard]] MonitorSize monitorSize(int32_t pointsWidth, int32_t pointsHeight, float density,
	                                      float contentScale, const Setting& setting);

	/** Where a part of the session is drawn in a window: (session + offset) x scale, the offset
	 * being minus the window's monitor position in the session (/multimon), the scale the window's
	 * pixels per session pixel (1 except with scale:N). */
	struct Mapping
	{
		float scaleX = 1.0f;
		float scaleY = 1.0f;
		int32_t offsetX = 0;
		int32_t offsetY = 0;
	};

	/** Where the whole session goes in a window that shows it scaled (/smart-sizing, or a
	 * session that keeps its size in a window of another size): the scale per axis, and the
	 * session's top left corner in window pixels. */
	struct Fit
	{
		float scaleX = 1.0f;
		float scaleY = 1.0f;
		float offsetX = 0.0f;
		float offsetY = 0.0f;
	};

	/** @return the session fitted to the window. keepAspect: one scale, the smaller of the two,
	 * the session centred on whole pixels with bars beside it, nothing cut; else stretched to
	 * the window. The browser keeps the aspect: there the page gives the canvas its shape, not
	 * the user, and a desktop drawn stretched to it was distorted. Sizes of 0 or less: 1:1. */
	[[nodiscard]] Fit fit(int32_t sessionWidth, int32_t sessionHeight, int32_t windowWidth,
	                      int32_t windowHeight, bool keepAspect);

	/** @return the size of a window that leaves full screen and has none of its own yet: the
	 * session's shape in most (0.8) of the display's usable area, so its frame and the whole
	 * picture have room. In the area's units; 0,0 when a size is not known. */
	[[nodiscard]] std::pair<int32_t, int32_t> windowedSize(int32_t areaWidth, int32_t areaHeight,
	                                                       int32_t sessionWidth,
	                                                       int32_t sessionHeight);

	/** @return true when the user may drag the window's edges. asked: a session or a view that
	 * takes any size (/dynamic-resolution, /smart-sizing, /multimon's one window, a RemoteApp).
	 * Else a window has a fixed size, but one that got its size when it left full screen
	 * (windowedSize()) is the user's: the session is fitted to it, whole and in its shape. */
	[[nodiscard]] constexpr bool draggable(bool asked, bool hadWindowedSize)
	{
		return asked || hadWindowedSize;
	}

	/** @return true when a fit draws the session pixel for pixel: the window has the session's
	 * size (a fixed-size window, /size without /dynamic-resolution, fits the session but at its
	 * own size scales nothing), offsets or not */
	[[nodiscard]] bool isOneToOne(const Fit& f);

	/** How a session that is not the size the client asked for is shown (/sdl-view): a
	 * server that keeps its own size (a Windows or Mac shadow server, one without Display
	 * Control), or the moment between a layout sent and the server's answer. */
	enum class View
	{
		Fit,   /**< the whole session, scaled with the aspect kept, bars beside it (default) */
		Actual /**< 1:1; a session larger than the window pans with the pointer */
	};

	/** @return the view of "fit" or "actual", nothing for anything else */
	[[nodiscard]] std::optional<View> parseView(const std::string& value);

	/** @return "fit" or "actual" */
	[[nodiscard]] const char* describe(View view);

	/** How the one window of a session draws it */
	enum class Draw
	{
		Mapped, /**< 1:1, or scale:N, or each monitor at its place (/multimon) */
		Fit,    /**< scaled with the aspect kept, centred (fit()) */
		Stretch /**< scaled to the window on both axes (/smart-sizing) */
	};

	struct DrawInput
	{
		bool smartSizing = false;
		bool inBrowser = false;
		bool multimon = false;
		bool remoteApp = false;
		bool dynamicResolution = false;
		bool fullscreen = false; /**< the session was started in full screen (/f) */
		/** started in full screen, and the user has left it: the window is smaller than the
		 * display the session was asked for */
		bool leftFullscreen = false;
		/** the server takes a new size (the display control channel is up); without it nothing
		 * is asked, whatever /dynamic-resolution says */
		bool displayControl = true;
		View view = View::Fit;
		int32_t sessionWidth = 0; /**< the session the server gave */
		int32_t sessionHeight = 0;
		int32_t askedWidth = 0; /**< what the client asked for last (core data, a layout) */
		int32_t askedHeight = 0;
	};

	/** a session at most this many pixels smaller than asked for is shown 1:1 (draw()) */
	constexpr int32_t roundingSlack = 16;

	/** @return how the session is drawn. /smart-sizing stretches it; in a browser it is
	 * fitted always; /multimon and RemoteApp map it as before. Otherwise the view decides:
	 * fit in a window of a fixed size (one that does not ask the server to follow it), in one
	 * out of full screen whose server does not follow it, and when the session is not the size
	 * asked for; 1:1 (Mapped) else. */
	[[nodiscard]] Draw draw(const DrawInput& in);

	/** @return true for a window that keeps the size it was asked for: nobody resizes it, and
	 * no other size is asked of the server. The client sets it back to that size when the
	 * display's scale changes. Not the same as draw() == Fit: a window the user resizes is
	 * fitted too while the server's answer is on its way, or when the server keeps its size,
	 * and set back then it would jump to its first size under the user's hand. */
	[[nodiscard]] bool fixedSize(const DrawInput& in);

	/** @return the session pixel at a window's left (or top) edge when a session of
	 * sessionSize is shown 1:1 in a window of windowSize with the pointer at pointer: the
	 * pointer on the window's first pixel shows the session's first, on its last the
	 * session's last; 0 when the session is not larger than the window */
	[[nodiscard]] int32_t pan(float pointer, int32_t windowSize, int32_t sessionSize);

	/** @return the window pixel of a session pixel */
	[[nodiscard]] std::pair<float, float> toWindow(float x, float y, const Mapping& m);

	/** @return the session pixel of a window pixel (the inverse of toWindow) */
	[[nodiscard]] std::pair<float, float> toSession(float x, float y, const Mapping& m);

	/** @return a scale as a percentage (1.5 is 150), 100 for none */
	[[nodiscard]] uint32_t percent(float scale);

	/** @return the fields /list:monitor ends a display's line with: a tab, the OS scale in
	 * percent, a tab, the pixel density ("\t150%\t1x", "\t100%\t2x" on a Retina Mac). Keep it
	 * stable, freerdp-tk parses it. */
	[[nodiscard]] std::string listMonitorFields(float contentScale, float density);

	/** The device scale factor that goes with a desktop scale factor (percent): 100, 140 or 180.
	 * [MS-RDPBCGR] 2.2.1.3.2 and 2.2.1.3.10.1 allow only these and drop both factors for any other
	 * value; they give no mapping, so take the step at or below the desktop scale (125 is 100, 150
	 * is 140, 200 is 180). */
	[[nodiscard]] uint32_t deviceScaleFactor(uint32_t desktopScaleFactor);

	/** @return the line logged (INFO) for each monitor of a layout sent, for tools that show a
	 * session's mode: "HiDPI: 2 points (display 2x, 1280x832 -> desktop 200/180)". Keep it
	 * stable, freerdp-tk parses it. */
	[[nodiscard]] std::string layoutText(uint32_t displayId, const Setting& setting, float density,
	                                     int32_t width, int32_t height, uint32_t desktopScale,
	                                     uint32_t deviceScale);

	/** @return the overlay's line for the setting on a display of that density */
	[[nodiscard]] std::string overlayText(const Setting& setting, float density);
} // namespace sdl::hidpi
