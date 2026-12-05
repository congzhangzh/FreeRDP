/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: fit wrapped text into a box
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

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <string>

#include <winpr/platform.h>

namespace sdl::text_fit
{
	/** Where wrapped text goes: wrap it at @c wrap pixels of the font, draw it @c scale times
	 *  its size */
	struct Fit
	{
		float wrap = 0.0f;
		float scale = 1.0f;
	};

	/** How to wrap and scale text so all of it shows in a box of @p boxW x @p boxH, its aspect
	 *  kept. @p measure(wrap) gives the wrapped text's size at the font's own size
	 *  (TTF_GetStringSizeWrapped): it returns false when it cannot tell. The wrap grows (fewer,
	 *  longer lines) until the text, scaled to the box's width, fits its height; long text is
	 *  then scaled down by the height too. Never scaled up: a short text keeps the font's size.
	 *  The connection dialog's error once showed its first lines only, stretched, the rest under
	 *  its button. */
	template <typename Measure> Fit fit(float boxW, float boxH, Measure measure)
	{
		Fit f;
		if ((boxW <= 0.0f) || (boxH <= 0.0f))
			return f;
		f.wrap = boxW;
		for (int x = 0; x < 24; x++)
		{
			float w = 0.0f;
			float h = 0.0f;
			if (!measure(f.wrap, w, h) || (w <= 0.0f) || (h <= 0.0f))
				return f;
			f.scale = std::min(1.0f, std::min(boxW / std::max(w, f.wrap), boxH / h));
			if ((h * (boxW / f.wrap)) <= boxH)
				return f;
			f.wrap *= 1.25f;
		}
		return f;
	}

	/** printf into a string, all of it: the dialog's own print() sized its buffer to the length
	 *  vsnprintf told, one byte short of the terminating NUL, so a message of 128 bytes or more
	 *  lost its last character (the strict reason's closing parenthesis). */
	inline std::string vformat(const char* fmt, va_list ap)
	{
		if (!fmt)
			return {};
		va_list copy;
		va_copy(copy, ap);
		WINPR_PRAGMA_DIAG_PUSH
		WINPR_PRAGMA_DIAG_IGNORED_FORMAT_NONLITERAL
		const int size = vsnprintf(nullptr, 0, fmt, copy);
		WINPR_PRAGMA_DIAG_POP
		va_end(copy);
		if (size <= 0)
			return {};
		std::string res(static_cast<size_t>(size) + 1, '\0');
		va_copy(copy, ap);
		WINPR_PRAGMA_DIAG_PUSH
		WINPR_PRAGMA_DIAG_IGNORED_FORMAT_NONLITERAL(void)
		vsnprintf(res.data(), res.size(), fmt, copy);
		WINPR_PRAGMA_DIAG_POP
		va_end(copy);
		res.resize(static_cast<size_t>(size));
		return res;
	}
} // namespace sdl::text_fit
