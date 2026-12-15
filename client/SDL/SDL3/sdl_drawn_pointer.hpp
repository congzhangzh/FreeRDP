/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the pointer the client draws itself (a finger as a touchpad)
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
#include <optional>
#include <string>
#include <vector>

#include "sdl_view_zoom.hpp"

/** A phone has no pointer of its own to show: in Pointer mode the client draws the server's, where
 * the finger slid it. No SDL: plain numbers, tested without a screen. */
namespace sdl::view
{
	/** What one finger is (/sdl-finger): a touch where it is, or a laptop's touchpad */
	enum class Finger
	{
		Touch,
		Pointer
	};

	/** @return nothing for a word that is neither "touch" nor "pointer" */
	[[nodiscard]] std::optional<Finger> parseFinger(const std::string& value);
	[[nodiscard]] std::string fingerWord(Finger finger);

	/** The pointer's picture, 4 bytes a pixel: the server's, or ours for its default one */
	struct PointerImage
	{
		uint64_t serial = 0; /**< another number, another picture */
		Size size;
		Point spot;
		std::vector<uint8_t> pixels;
	};

	/** An arrow for a server that says "the default pointer" without a picture: B, G, R, A */
	[[nodiscard]] PointerImage arrow();

	class DrawnPointer
	{
	  public:
		/** The session's pixel it is at */
		[[nodiscard]] Point at() const;
		void place(Point p);
		/** The server says where the pointer is. Its answer to our own moves comes late, with
		 * the place they left already: while the finger moves the pointer, and a moment after, the
		 * finger says where it is.
		 * @return true when it is taken */
		bool tell(Point p, uint64_t now);
		/** Nobody said yet where it is */
		[[nodiscard]] bool placed() const;

		/** It moves by `by` window pixels, inside the shown part of the session. One that was
		 * left outside the window (two fingers moved the picture) comes to its edge first, so the
		 * picture does not jump back to it.
		 * @param fit the session's place in the window, as it is drawn now; the pointer starts
		 * in the middle of it when nobody said yet where it is */
		void slide(Point by, const sdl::hidpi::Fit& fit, const Part& part, Size window,
		           uint64_t now);

		/** @return where it is, or the middle of what the window shows */
		[[nodiscard]] Point atOr(const sdl::hidpi::Fit& fit, Size window) const;

	  private:
		std::optional<Point> _at;
		std::optional<uint64_t> _slidMs;
	};

	struct Rect
	{
		float x = 0.0F;
		float y = 0.0F;
		float width = 0.0F;
		float height = 0.0F;
	};

	/** Where the picture is drawn: as large as the session is shown, but never so small that it is
	 * lost on a phone
	 * @param at the window's pixel it points to
	 * @param scale the window's pixels per session pixel
	 * @param density the window's pixels per point */
	[[nodiscard]] Rect pointerRect(Point at, Point spot, Size image, float scale, float density);
} // namespace sdl::view
