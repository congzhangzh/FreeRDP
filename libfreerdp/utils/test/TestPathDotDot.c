/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * TestPathDotDot: a name chosen by the server never names a parent directory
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
#include <stdio.h>

#include <winpr/crt.h>

#include <freerdp/utils/helpers.h>

#include "../path_dotdot.h"

/* refused: on Windows, elsewhere. Both are checked on every system. */
typedef struct
{
	const char* path;
	BOOL onWindows;
	BOOL elsewhere;
} testcase;

static const testcase cases[] = {
	/* the parent itself */
	{ "..", TRUE, TRUE },
	{ "\\..", TRUE, TRUE },
	{ "/..", TRUE, TRUE },
	{ "\\..\\", TRUE, TRUE },
	{ "\\a\\..\\..\\b", TRUE, TRUE },
	{ "\\a/../b", TRUE, TRUE },
	/* dots and blanks Windows drops */
	{ "\\.. ", TRUE, FALSE },
	{ "\\..  ", TRUE, FALSE },
	{ "\\.. .", TRUE, FALSE },
	{ "\\. .", TRUE, FALSE },
	{ "\\...", TRUE, FALSE },
	{ "\\... ", TRUE, FALSE },
	{ "\\a\\.. ", TRUE, FALSE },
	{ "\\a\\.. \\b", TRUE, FALSE },
	{ "\\a\\... \\b", TRUE, FALSE },
	/* a stream's name behind it */
	{ "\\..::$INDEX_ALLOCATION", TRUE, FALSE },
	{ "\\.. ::$INDEX_ALLOCATION", TRUE, FALSE },
	{ "\\..:$I30:$INDEX_ALLOCATION\\b", TRUE, FALSE },
	/* ordinary names */
	{ "", FALSE, FALSE },
	{ "\\", FALSE, FALSE },
	{ ".", FALSE, FALSE },
	{ "\\.", FALSE, FALSE },
	{ "\\a", FALSE, FALSE },
	{ "\\a..b", FALSE, FALSE },
	{ "\\a..", FALSE, FALSE },
	{ "\\..a", FALSE, FALSE },
	{ "\\.. a", FALSE, FALSE },
	{ "\\ ..a", FALSE, FALSE },
	{ "\\.config\\a.b.c", FALSE, FALSE },
	{ "\\a b\\c d.txt", FALSE, FALSE },
	{ "\\ends in a dot.", FALSE, FALSE },
	{ "\\ends in a blank ", FALSE, FALSE },
	{ "\\a.txt:stream", FALSE, FALSE },
	{ "\\\xe4\xb8\xad\xe6\x96\x87\\\xe6\x96\x87\xe4\xbb\xb6..txt", FALSE, FALSE },
};

WINPR_ATTR_NODISCARD
static BOOL check(const char* path, const WCHAR* wpath, size_t length, const char* how,
                  BOOL onWindows, BOOL elsewhere)
{
#if defined(_WIN32)
	const BOOL here = onWindows;
#else
	const BOOL here = elsewhere;
#endif
	const BOOL w = path_contains_dotdot(wpath, length, TRUE);
	const BOOL e = path_contains_dotdot(wpath, length, FALSE);
	const BOOL f = freerdp_path_contains_dotdot(wpath, length);
	if ((w == onWindows) && (e == elsewhere) && (f == here))
		return TRUE;

	(void)fprintf(stderr,
	              "'%s' %s: refused on Windows %d (expected %d), elsewhere %d (expected %d), "
	              "by the library %d (expected %d)\n",
	              path, how, w, onWindows, e, elsewhere, f, here);
	return FALSE;
}

int TestPathDotDot(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	int rc = 0;

	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		const testcase* cur = &cases[x];
		WCHAR buffer[64] = WINPR_C_ARRAY_INIT;
		const SSIZE_T length = ConvertUtf8ToWChar(cur->path, buffer, ARRAYSIZE(buffer));
		if (length < 0)
			return -1;

		/* a drive request's length counts the '\0' or not, a clipboard name has a fixed size */
		const size_t len = (size_t)length;
		if (!check(cur->path, buffer, len, "without its end", cur->onWindows, cur->elsewhere))
			rc = -1;
		if (!check(cur->path, buffer, len + 1, "with its end", cur->onWindows, cur->elsewhere))
			rc = -1;
		if (!check(cur->path, buffer, ARRAYSIZE(buffer), "in a longer buffer", cur->onWindows,
		           cur->elsewhere))
			rc = -1;
	}

	/* what stands behind the end is not part of the name */
	{
		const WCHAR behind[] = { '\\', 'a', '\0', '\\', '.', '.', '\0' };
		WCHAR le[ARRAYSIZE(behind)] = WINPR_C_ARRAY_INIT;
		for (size_t x = 0; x < ARRAYSIZE(behind); x++)
			le[x] = winpr_wchar_ToLE(behind[x]);
		if (!check("\\a", le, ARRAYSIZE(le), "with '..' behind its end", FALSE, FALSE))
			rc = -1;
	}
	return rc;
}
