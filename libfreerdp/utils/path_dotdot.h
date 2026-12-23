/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * does a path chosen by the other side name a parent directory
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

#ifndef FREERDP_LIB_UTILS_PATH_DOTDOT_H
#define FREERDP_LIB_UTILS_PATH_DOTDOT_H

#include <winpr/endian.h>
#include <winpr/string.h>
#include <winpr/wtypes.h>

/* One name of a path, without its separators.
 *
 * windows: Windows drops dots and blanks at the end of a name, and ':' starts the name of a
 * stream ("..::$INDEX_ALLOCATION" is the directory itself). A name made only of dots and blanks
 * with two dots or more is therefore never a file's own name there, it is refused whole.
 * Elsewhere ".. " and "..." are ordinary names, only ".." is the parent. */
WINPR_ATTR_NODISCARD
static inline BOOL path_name_is_dotdot(const WCHAR* name, size_t length, BOOL windows)
{
	const WCHAR dot = winpr_wchar_ToLE('.');
	const WCHAR blank = winpr_wchar_ToLE(' ');
	const WCHAR colon = winpr_wchar_ToLE(':');

	if (!windows)
		return (length == 2) && (name[0] == dot) && (name[1] == dot);

	size_t dots = 0;
	for (size_t x = 0; (x < length) && (name[x] != colon); x++)
	{
		if (name[x] == dot)
			dots++;
		else if (name[x] != blank)
			return FALSE;
	}
	return dots >= 2;
}

/* The path ends at the first '\0' or after length characters. Both separators count on every
 * system: the drive channel turns '\\' into '/'. */
WINPR_ATTR_NODISCARD
static inline BOOL path_contains_dotdot(const WCHAR* path, size_t length, BOOL windows)
{
	const WCHAR slash = winpr_wchar_ToLE('/');
	const WCHAR backslash = winpr_wchar_ToLE('\\');

	if (!path || (length < 2))
		return FALSE;

	const size_t end = _wcsnlen(path, length);
	size_t start = 0;
	for (size_t x = 0; x <= end; x++)
	{
		if ((x < end) && (path[x] != slash) && (path[x] != backslash))
			continue;
		if (path_name_is_dotdot(&path[start], x - start, windows))
			return TRUE;
		start = x + 1;
	}
	return FALSE;
}

#endif /* FREERDP_LIB_UTILS_PATH_DOTDOT_H */
