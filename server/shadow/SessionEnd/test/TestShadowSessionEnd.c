/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow Server: test of the decision "the user logged off"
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

/* The rows are what GNOME 51 and KDE Plasma 6 said, in this order, when their sessions ended
 * (times rounded). Only a logout is a reason; everything else, and all that can't be told, is not.
 */
#include <freerdp/config.h>

#include <stdio.h>

#include <winpr/crt.h>

#include "../session_end.h"

typedef enum
{
	NONE,
	OVER,
	GONE,
	RESTART,
	CONFIRMED,
	BACK
} WHAT;

typedef struct
{
	const char* name;
	struct
	{
		WHAT what;
		UINT64 at;
	} heard[4];
	UINT64 end; /* when the server asks */
	BOOL logoff;
} ROW;

static const ROW rows[] = {
	{ "GNOME, logout", { { OVER, 2300 }, { GONE, 3850 } }, 3900, TRUE },
	{ "GNOME, logout with the question",
	  { { CONFIRMED, 90 }, { OVER, 100 }, { GONE, 1750 } },
	  1800,
	  TRUE },
	{ "GNOME, logout, a server stopped with the session", { { OVER, 2300 } }, 2700, TRUE },
	{ "GNOME Shell crashed", { { GONE, 2340 }, { OVER, 6160 } }, 2350, FALSE },
	{ "GNOME Shell crashed, asked late", { { GONE, 2340 }, { OVER, 6160 } }, 6200, FALSE },
	{ "GNOME, restart from its menu",
	  { { RESTART, 50 }, { OVER, 60 }, { GONE, 1500 } },
	  1550,
	  FALSE },
	{ "GNOME, a restart given up, then a logout",
	  { { RESTART, 50 }, { CONFIRMED, 9000 }, { OVER, 9010 }, { GONE, 10500 } },
	  10550,
	  TRUE },
	{ "KDE, logout", { { OVER, 2657 }, { GONE, 2809 } }, 2850, TRUE },
	{ "KWin crashed", { { GONE, 2383 } }, 2700, FALSE },
	{ "ksmserver crashed at noon, KWin at six",
	  { { OVER, 1000 }, { GONE, 21601000 } },
	  21601100,
	  FALSE },
	{ "ksmserver crashed and came back, then KWin crashed",
	  { { OVER, 1000 }, { BACK, 1500 }, { GONE, 3000 } },
	  3100,
	  FALSE },
	{ "a new desktop after a logout, then it crashed",
	  { { OVER, 1000 }, { GONE, 1200 }, { BACK, 2000 }, { GONE, 3000 } },
	  3100,
	  FALSE },
	{ "a new desktop after a logout, the server stopped by hand",
	  { { OVER, 1000 }, { GONE, 1200 }, { BACK, 2000 } },
	  2500,
	  FALSE },
	{ "just fresh", { { OVER, 1000 }, { GONE, 1000 + SESSION_END_FRESH_MS } }, 9000, TRUE },
	{ "just too old", { { OVER, 1000 }, { GONE, 1001 + SESSION_END_FRESH_MS } }, 9000, FALSE },
	{ "said long ago, still there, the server stopped by hand", { { OVER, 1000 } }, 60000, FALSE },
	{ "nothing heard, stopped by systemd or by hand", { { NONE, 0 } }, 5000, FALSE },
};

int TestShadowSessionEnd(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	int rc = 0;
	for (size_t x = 0; x < ARRAYSIZE(rows); x++)
	{
		const ROW* row = &rows[x];
		SESSION_END end = WINPR_C_ARRAY_INIT;
		for (size_t y = 0; y < ARRAYSIZE(row->heard); y++)
		{
			const UINT64 at = row->heard[y].at;
			/* what comes after the question was asked isn't known then */
			if (at > row->end)
				continue;
			switch (row->heard[y].what)
			{
				case OVER:
					session_end_heard_over(&end, at);
					break;
				case GONE:
					session_end_heard_gone(&end, at);
					break;
				case RESTART:
					session_end_heard_restart(&end, TRUE);
					break;
				case CONFIRMED:
					session_end_heard_restart(&end, FALSE);
					break;
				case BACK:
					session_end_reset(&end);
					break;
				default:
					break;
			}
		}
		const BOOL logoff = session_end_is_logoff(&end, row->end);
		(void)printf("%s: %s: %s\n", (logoff == row->logoff) ? "ok" : "FAILED", row->name,
		             logoff ? "logged off" : "no reason");
		if (logoff != row->logoff)
			rc = -1;
	}
	return rc;
}
