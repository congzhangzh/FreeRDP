/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The names of files copied from a client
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

#ifndef FREERDP_SERVER_SHADOW_WIN_CLIPRDR_NAME_H
#define FREERDP_SERVER_SHADOW_WIN_CLIPRDR_NAME_H

#include <winpr/wtypes.h>

/* CON, NUL, COM1 ...: a device in every directory, with any extension */
WINPR_ATTR_NODISCARD
static inline BOOL win_shadow_clip_part_is_device(const WCHAR* part, size_t length)
{
	static const char* const devices[] = { "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$" };
	size_t base = 0;
	while ((base < length) && (part[base] != '.'))
		base++;
	while ((base > 0) && (part[base - 1] == ' '))
		base--;

	WCHAR up[8] = { 0 };
	if (base >= ARRAYSIZE(up))
		return FALSE;
	for (size_t x = 0; x < base; x++)
		up[x] = ((part[x] >= 'a') && (part[x] <= 'z')) ? (WCHAR)(part[x] - 'a' + 'A') : part[x];

	for (size_t d = 0; d < ARRAYSIZE(devices); d++)
	{
		size_t x = 0;
		while (devices[d][x] && (up[x] == (WCHAR)devices[d][x]))
			x++;
		if (!devices[d][x] && !up[x])
			return TRUE;
	}

	/* COM and LPT with a digit, the superscript 1 to 3 count as digits */
	const BOOL port = ((up[0] == 'C') && (up[1] == 'O') && (up[2] == 'M')) ||
	                  ((up[0] == 'L') && (up[1] == 'P') && (up[2] == 'T'));
	return port && (base == 4) &&
	       (((up[3] >= '0') && (up[3] <= '9')) || (up[3] == 0xB9) || (up[3] == 0xB2) ||
	        (up[3] == 0xB3));
}

/* A name from a client's file list: a path below the directory of the copy, its parts separated by
 * backslashes, each one a name Windows keeps as it is.
 * @param size the characters the name may take with its end, a longer one is refused, not cut */
WINPR_ATTR_NODISCARD
static inline BOOL win_shadow_clip_name_is_plain(const WCHAR* name, size_t size)
{
	static const char refused[] = "/:*?\"<>|";
	size_t start = 0;
	for (size_t x = 0; x < size; x++)
	{
		const WCHAR c = name[x];
		if (c && (c != '\\'))
		{
			if ((c < 0x20) || (c == 0x7f))
				return FALSE;
			for (const char* r = refused; *r; r++)
			{
				if (c == (WCHAR)*r)
					return FALSE;
			}
			continue;
		}

		/* the end of a part: an empty one, or one Windows would shorten (".." too) */
		if ((x == start) || (name[x - 1] == '.') || (name[x - 1] == ' ') ||
		    win_shadow_clip_part_is_device(&name[start], x - start))
			return FALSE;
		if (!c)
			return TRUE;
		start = x + 1;
	}
	return FALSE;
}

#endif /* FREERDP_SERVER_SHADOW_WIN_CLIPRDR_NAME_H */
