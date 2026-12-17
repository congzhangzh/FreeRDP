/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the enlarged picture of a small screen (two-finger zoom)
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
#include <functional>
#include <utility>

#include "sdl_hidpi.hpp"

/** The phone's own view of a session fitted to its screen: two fingers enlarge it and move the
 * enlarged picture. The session keeps its size and layout, the server sees nothing of it. The zoom
 * changes the Fit the session is drawn by, and a tap is mapped by the same Fit, so what is under
 * the finger is what is clicked, at every zoom. No SDL: plain numbers, tested without a screen. */
namespace sdl::view
{
	struct Size
	{
		int32_t width = 0;
		int32_t height = 0;

		bool operator==(const Size& other) const;
	};

	struct Point
	{
		float x = 0.0F;
		float y = 0.0F;
	};

	/** A part of the session, in its pixels: one of the server's screens */
	struct Part
	{
		int32_t x = 0;
		int32_t y = 0;
		Size size;

		bool operator==(const Part& other) const;
	};

	/** @param fit the fit of the part alone in the window (sdl::hidpi::fit of its size, Zoom)
	 * @return the same fit for the whole session's pixels: the part is drawn where fit has it */
	[[nodiscard]] sdl::hidpi::Fit ofPart(const sdl::hidpi::Fit& fit, const Part& part);

	/** @param fit the session's fit (ofPart)
	 * @return where the part shows in the window (its pixels, inside the window): what is drawn
	 * beside it is another part of the session */
	[[nodiscard]] Part shownAt(const sdl::hidpi::Fit& fit, const Part& part, Size window);

	/** @return the session's pixel p, or the nearest one inside the part */
	[[nodiscard]] Point inPart(const Part& part, Point p);

	/** How far it enlarges: this many times the whole picture, and at least to this many of the
	 * window's pixels per session pixel (a two-monitor desktop is fitted at a half and less) */
	constexpr double maxZoom = 5.0;
	constexpr double maxPixels = 4.0;

	/** @return the session's pixel under the window's pixel p */
	[[nodiscard]] Point toSession(const sdl::hidpi::Fit& fit, Point p);

	/** @return the window's pixel of the session's pixel p */
	[[nodiscard]] Point toWindow(const sdl::hidpi::Fit& fit, Point p);

	/** A cursor in the window's pixels: its hot spot and its size, from its own corner */
	struct Cursor
	{
		Point spot;
		Point size;
	};

	/** @param toWindow the window's pixel of a session's pixel, however the session is shown
	 * @return the cursor as large as the session is shown. Its hot spot is a length like its
	 * size: where the session starts in the window (bars beside it, a panned view, a screen that
	 * is not the first one) does not count. */
	[[nodiscard]] Cursor cursorIn(const std::function<Point(Point)>& toWindow, Point spot,
	                              Point size);

	/** The system keeps a strip at the window's bottom for itself (an iPhone's home bar)
	 * @return the fit with what the picture has there lifted above it */
	[[nodiscard]] sdl::hidpi::Fit lifted(sdl::hidpi::Fit fit, Size session, Size window,
	                                     float strip);

	class Zoom
	{
	  public:
		/** The whole picture again */
		void reset();

		/** @param whole the fit of the whole session in the window (sdl::hidpi::fit)
		 * @return the fit to draw by: whole itself, or enlarged, the picture never leaving a gap
		 * at an edge it can fill, on whole pixels. A turned phone keeps the text's size and the
		 * middle of the picture; another session size shows the whole. */
		[[nodiscard]] sdl::hidpi::Fit apply(const sdl::hidpi::Fit& whole, Size session,
		                                    Size window) const;

		/** The picture is larger than the whole one */
		[[nodiscard]] bool enlarged(const sdl::hidpi::Fit& whole, Size session) const;

		/** Two fingers moved: what was under from is now under to, factor times as large
		 * @return true when the picture changed */
		bool move(const sdl::hidpi::Fit& whole, Size session, Size window, Point from, Point to,
		          float factor);

		/** The pointer is at the session's pixel p: an enlarged picture moves as far as it must
		 * to show it, margin window pixels from the edge, where the session goes on there
		 * @return true when the picture changed */
		bool follow(const sdl::hidpi::Fit& whole, Size session, Size window, Point p, float margin);

		/** The system's pointer went from was to now, in the window's pixels: in the band along
		 * an edge it brings in what lies beyond, the end of the picture with the edge itself.
		 * On its way back the picture stays.
		 * @return true when the picture changed */
		bool edge(const sdl::hidpi::Fit& whole, Size session, Size window, Point was, Point now,
		          float band);

	  private:
		struct Place
		{
			double scaleX = 1.0;
			double scaleY = 1.0;
			double x = 0.0;
			double y = 0.0;
		};
		[[nodiscard]] Place place(const sdl::hidpi::Fit& whole, Size session, Size window) const;

		bool _on = false;
		double _scale = 1.0;   /**< the window's pixels per session pixel, on the x axis */
		double _centerX = 0.0; /**< the session's pixel in the window's middle */
		double _centerY = 0.0;
		Size _session;
	};
} // namespace sdl::view
