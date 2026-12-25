/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow Server: did the desktop end because its user logged off?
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

#include <freerdp/config.h>

#include <winpr/assert.h>

#include "session_end.h"

void session_end_reset(SESSION_END* end)
{
	const SESSION_END nothing = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(end);
	*end = nothing;
}

void session_end_heard_over(SESSION_END* end, UINT64 now)
{
	WINPR_ASSERT(end);
	if (end->gone)
		return;
	end->over = TRUE;
	end->overAt = now;
}

void session_end_heard_restart(SESSION_END* end, BOOL restart)
{
	WINPR_ASSERT(end);
	end->restart = restart;
}

void session_end_heard_gone(SESSION_END* end, UINT64 now)
{
	WINPR_ASSERT(end);
	if (end->gone)
		return;
	end->gone = TRUE;
	end->goneAt = now;
}

BOOL session_end_is_ending(const SESSION_END* end, UINT64 now)
{
	WINPR_ASSERT(end);
	if (end->gone)
		return TRUE;
	return end->over && (now >= end->overAt) && (now - end->overAt <= SESSION_END_FRESH_MS);
}

BOOL session_end_is_logoff(const SESSION_END* end, UINT64 now)
{
	WINPR_ASSERT(end);
	if (!end->over || end->restart)
		return FALSE;
	/* still there: the server is stopped with the session, a little before the desktop goes */
	const UINT64 until = end->gone ? end->goneAt : now;
	return (until >= end->overAt) && (until - end->overAt <= SESSION_END_FRESH_MS);
}
