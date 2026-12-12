/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Which user an X.224 cookie names (another user's QUIC on a shared port)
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

#include "../nego.h"

typedef struct
{
	const char* cookie;
	const char* user;
	BOOL other;
} cookieCase;

int TestNegoCookie(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	static const cookieCase cases[] = {
		{ "alice", "alice", FALSE },
		{ "bob", "alice", TRUE },
		{ "WORKGROUP\\alice", "alice", FALSE },
		{ "WORKGROUP\\bob", "alice", TRUE },
		{ "alice@example.org", "alice", FALSE },
		{ "bob@example.org", "alice", TRUE },
		{ "alic", "alice", TRUE },               /* shorter than a cut cookie: another name */
		{ "averylong", "averylongname", FALSE }, /* cut to 9 characters (mstsc) */
		{ "averylonx", "averylongname", TRUE },
		{ "Alice", "alice", TRUE }, /* POSIX names are case-sensitive, as the login is */
		{ "", "alice", FALSE },     /* names nobody: the login decides */
		{ "DOMAIN\\", "alice", FALSE },
		{ nullptr, "alice", FALSE },
		/* as a server's nego keeps it: the whole line (the e2e found the bare-name test blind) */
		{ "Cookie: mstshash=alice", "alice", FALSE },
		{ "Cookie: mstshash=bob", "alice", TRUE },
		{ "Cookie: mstshash=WORKGROUP\\alice", "alice", FALSE },
		{ "Cookie: mstshash=", "alice", FALSE },
	};
	int rc = 0;
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		const BOOL other = nego_cookie_names_other_user(cases[x].cookie, cases[x].user);
		if (other != cases[x].other)
		{
			(void)fprintf(stderr, "cookie '%s' for '%s': other %d, expected %d\n",
			              cases[x].cookie ? cases[x].cookie : "(none)", cases[x].user, other,
			              cases[x].other);
			rc = -1;
		}
	}
	return rc;
}
