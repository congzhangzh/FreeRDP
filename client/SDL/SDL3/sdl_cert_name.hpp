/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a name out of a server's certificate, as the question shows it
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

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sdl::cert_name
{
	/** columns a name may take: about one line of the box */
	constexpr std::size_t COLUMNS = 100;

	/** The next character of UTF-8 text, 0xFFFD for a byte that is none */
	[[nodiscard]] inline std::uint32_t next(std::string_view text, std::size_t& at)
	{
		const auto byte = [&](std::size_t i)
		{ return (i < text.size()) ? static_cast<std::uint8_t>(text[i]) : 0U; };
		const std::uint32_t first = byte(at++);
		if (first < 0x80)
			return first;
		const std::size_t more = ((first & 0xE0) == 0xC0)   ? 1
		                         : ((first & 0xF0) == 0xE0) ? 2
		                         : ((first & 0xF8) == 0xF0) ? 3
		                                                    : 0;
		if (more == 0)
			return 0xFFFD;
		std::uint32_t code = first & (0x3FU >> more);
		for (std::size_t i = 0; i < more; i++)
		{
			if ((byte(at + i) & 0xC0) != 0x80)
				return 0xFFFD;
			code = (code << 6) | (byte(at + i) & 0x3FU);
		}
		at += more;
		return code;
	}

	/** Moves, hides or turns round the text beside it: a new line, a direction mark, ... */
	[[nodiscard]] constexpr bool unseen(std::uint32_t code)
	{
		return (code < 0x20) || ((code >= 0x7F) && (code < 0xA0)) || (code == 0xAD) ||
		       (code == 0x61C) || ((code >= 0x200B) && (code <= 0x200F)) ||
		       ((code >= 0x2028) && (code <= 0x202E)) || ((code >= 0x2060) && (code <= 0x206F)) ||
		       (code == 0xFEFF) || (code == 0xFFFD);
	}

	/** The name is the other side's text, the question around it is ours. So the name is one line:
	 *  what isn't seen becomes a "?", and of a long one the middle is left out; the end of a host's
	 *  name tells the most. */
	[[nodiscard]] inline std::string line(const char* name, std::size_t columns = COLUMNS)
	{
		if (!name || (*name == '\0'))
			return "(none)";
		struct Piece
		{
			std::string text;
			std::size_t width;
		};
		const std::string_view all(name);
		std::vector<Piece> pieces;
		std::size_t width = 0;
		for (std::size_t at = 0; at < all.size();)
		{
			const auto from = at;
			const auto code = next(all, at);
			if (unseen(code))
				pieces.push_back({ "?", 1 });
			else /* from here on most characters are twice as wide */
				pieces.push_back({ std::string(all.substr(from, at - from)),
				                   (code >= 0x1100) ? std::size_t{ 2 } : std::size_t{ 1 } });
			width += pieces.back().width;
		}

		std::string start;
		std::string end;
		if (width <= columns)
		{
			for (const auto& piece : pieces)
				start += piece.text;
			return start;
		}
		const std::string gap = " [...] ";
		const std::size_t half = (columns > gap.size()) ? ((columns - gap.size()) / 2) : 0;
		std::size_t used = 0;
		for (auto it = pieces.begin(); (it != pieces.end()) && (used + it->width <= half); ++it)
		{
			start += it->text;
			used += it->width;
		}
		used = 0;
		for (auto it = pieces.rbegin(); (it != pieces.rend()) && (used + it->width <= half); ++it)
		{
			end.insert(0, it->text);
			used += it->width;
		}
		return start + gap + end;
	}

	/** Which server the question is about, as the user knows it: the title they gave the connection
	 *  (a hub's computer: its name and ID), else the address */
	[[nodiscard]] inline std::string server(const char* title, const char* host, std::uint16_t port)
	{
		if (title && (*title != '\0'))
			return line(title);
		return line(host) + ":" + std::to_string(port);
	}
} // namespace sdl::cert_name
