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

#include <stdio.h>

#include <winpr/string.h>

#include "../Win/win_shadow_cliprdr_name.h"

static BOOL expect(const char* name, size_t size, BOOL plain)
{
	WCHAR wide[300] = WINPR_C_ARRAY_INIT;
	if (*name && (ConvertUtf8ToWChar(name, wide, ARRAYSIZE(wide)) <= 0))
		return FALSE;
	if (win_shadow_clip_name_is_plain(wide, size) == plain)
		return TRUE;
	(void)fprintf(stderr, "\"%s\" in %" PRIuz " characters: not %s\n", name, size,
	              plain ? "taken" : "refused");
	return FALSE;
}

int TestShadowClipName(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	static const char* const good[] = { "a",
		                                "a file.txt",
		                                " leading space",
		                                ".hidden",
		                                "..hidden",
		                                "a..b.txt",
		                                "\xC3\x9C"
		                                "bung \xC3\xA4\xC3\xB6.docx",
		                                "\xE4\xB8\xAD\xE6\x96\x87.pdf",
		                                "dir\\sub\\file.tar.gz",
		                                "CONSOLE",
		                                "COM10",
		                                "COM",
		                                "nul2.txt",
		                                "my con.txt",
		                                "100% (1) [2] {3} #$&'+,;=@^`~!" };
	static const char* const bad[] = {
		"",         "\\a",         "a\\",    "a\\\\b", ".",       "..",     "..\\a", "a\\..\\b",
		"a\\.\\b",  "a\\..",       "a/b",    "/a",     "../a",    "C:",     "C:\\a", "a:b",
		"a::$DATA", "a.",          "a ",     "a. .",   "...",     ".. \\a", "a \\b", "a.\\b",
		"a\tb",     "a\nb",        "a\x01",  "a\x7f",  "a*",      "a?",     "a\"",   "a<b",
		"a>b",      "a|b",         "CON",    "con",    "nul.txt", "Aux .c", "PRN",   "COM1",
		"lpt9.a.b", "COM\xC2\xB9", "a\\NUL", "NUL\\a", "conin$",  "CONOUT$"
	};
	BOOL ok = TRUE;
	for (size_t x = 0; x < ARRAYSIZE(good); x++)
		ok = expect(good[x], 260, TRUE) && ok;
	for (size_t x = 0; x < ARRAYSIZE(bad); x++)
		ok = expect(bad[x], 260, FALSE) && ok;

	/* the end counts: a name that just fits, and one that would be cut */
	ok = expect("12345", 6, TRUE) && ok;
	ok = expect("12345", 5, FALSE) && ok;
	ok = expect("12345", 0, FALSE) && ok;
	return ok ? 0 : -1;
}
