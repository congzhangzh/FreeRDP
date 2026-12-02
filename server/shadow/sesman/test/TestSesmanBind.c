/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The session manager's listen addresses and --missing-address (sesman_bind.c)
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
#include <string.h>

#include "../sesman_bind.h"

static int failures = 0;

static void expect_ok(const char* value, size_t count, const char* firstShown,
                      const char* lastShown, const char* lastHost)
{
	SesmanBindList list;
	char why[512];
	if (!sesman_bind_parse(value, &list, why, sizeof(why)))
	{
		(void)fprintf(stderr, "'%s': refused (%s), expected %zu address(es)\n",
		              value ? value : "(none)", why, count);
		failures++;
		return;
	}
	const SesmanBind* last = &list.entries[list.count - 1];
	if ((list.count != count) || (strcmp(list.entries[0].shown, firstShown) != 0) ||
	    (strcmp(last->shown, lastShown) != 0) || (strcmp(last->host, lastHost) != 0))
	{
		(void)fprintf(stderr, "'%s': %zu address(es), first '%s', last '%s' host '%s'\n",
		              value ? value : "(none)", list.count, list.entries[0].shown, last->shown,
		              last->host);
		failures++;
	}
}

/* refused, and the reason names the entry (or the list) */
static void expect_refused(const char* value, const char* named)
{
	SesmanBindList list;
	char why[512];
	if (sesman_bind_parse(value, &list, why, sizeof(why)))
	{
		(void)fprintf(stderr, "'%s': accepted (%zu), expected a refusal\n", value, list.count);
		failures++;
	}
	else if (!strstr(why, named))
	{
		(void)fprintf(stderr, "'%s': refused, but '%s' does not name '%s'\n", value, why, named);
		failures++;
	}
}

static void expect_missing(const char* word, int expected)
{
	SesmanMissing missing = SESMAN_MISSING_RETRY;
	const bool ok = sesman_missing_parse(word, &missing);
	if ((expected < 0) ? ok : (!ok || ((int)missing != expected)))
	{
		(void)fprintf(stderr, "--missing-address '%s': %s\n", word ? word : "(null)",
		              ok ? "accepted" : "refused");
		failures++;
	}
}

int TestSesmanBind(int argc, char* argv[])
{
	(void)argc;
	(void)argv;

	/* no --bind: any address */
	expect_ok(NULL, 1, "*", "*", "");
	expect_ok("127.0.0.1", 1, "127.0.0.1", "127.0.0.1", "127.0.0.1");
	/* his mesh: IPv4 and IPv6, brackets or not */
	expect_ok("127.0.0.1,[::1],192.0.2.2", 3, "127.0.0.1", "192.0.2.2", "192.0.2.2");
	expect_ok("127.0.0.1,[2001:db8::2]", 2, "127.0.0.1", "[2001:db8::2]",
	          "2001:db8::2");
	expect_ok("::1", 1, "[::1]", "[::1]", "::1");
	expect_ok("[127.0.0.2]", 1, "127.0.0.2", "127.0.0.2", "127.0.0.2");
	/* a host name is resolved when bound, not refused here */
	expect_ok("localhost,my-host.example", 2, "localhost", "my-host.example", "my-host.example");
	expect_ok("127.0.0.1,127.0.0.2,127.0.0.3,[::1],192.0.2.2", 5, "127.0.0.1", "192.0.2.2",
	          "192.0.2.2");

	expect_refused("", "empty");
	expect_refused("127.0.0.1,,[::1]", "empty");
	expect_refused("127.0.0.1,", "empty");
	expect_refused("[::1", "[::1");
	expect_refused("[::1]x", "[::1]x");
	expect_refused("127.0.0.1,[]", "[]");
	expect_refused("192.0.2.300", "192.0.2.300");
	expect_refused("2001:db8::zz", "2001:db8::zz");
	expect_refused("127.0.0.1,[::1],127.0.0.1", "twice");
	expect_refused("127.0.0.1,127.0.0.2,127.0.0.3,127.0.0.4,127.0.0.5,127.0.0.6", "at most 5");
	char longName[400];
	memset(longName, 'a', sizeof(longName) - 1);
	longName[sizeof(longName) - 1] = '\0';
	expect_refused(longName, "longer than");

	expect_missing("retry", SESMAN_MISSING_RETRY);
	expect_missing("error", SESMAN_MISSING_ERROR);
	expect_missing("Retry", -1);
	expect_missing("", -1);
	expect_missing(NULL, -1);

	return failures ? -1 : 0;
}
