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

#ifndef FREERDP_SERVER_SHADOW_SESSION_END_H
#define FREERDP_SERVER_SHADOW_SESSION_END_H

#include <winpr/wtypes.h>
#include <winpr/platform.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The desktop says that the session is over BEFORE it goes when its user logged off. After a
 * crash, a kill or a stop from outside it says so afterwards, or never. So the order decides, and
 * the word must be fresh: one that is older than this when the desktop goes belongs to something
 * else. Measured from the word to the desktop's end: GNOME 51 1.3 to 1.7 s, KDE Plasma 6 0.15 s;
 * three times the longest, for a busy computer. */
#define SESSION_END_FRESH_MS 5000

	/* What was heard, in the order it came. All zero: nothing yet. Times are GetTickCount64()'s */
	typedef struct
	{
		BOOL over; /* the desktop said that the session is over */
		UINT64 overAt;
		BOOL gone; /* the desktop left; what it says from then on doesn't count */
		UINT64 goneAt;
		BOOL restart; /* its user confirmed a restart or a power-off: not a logout */
	} SESSION_END;

	/** a desktop started, or the part of it that says so is back: forget what was heard */
	void session_end_reset(SESSION_END* end);

	void session_end_heard_over(SESSION_END* end, UINT64 now);
	void session_end_heard_restart(SESSION_END* end, BOOL restart);
	void session_end_heard_gone(SESSION_END* end, UINT64 now);

	/** @return TRUE only when the user logged off; FALSE also when it can't be told */
	WINPR_ATTR_NODISCARD BOOL session_end_is_logoff(const SESSION_END* end, UINT64 now);

	/** @return TRUE while the desktop is about to go: from its word on, for SESSION_END_FRESH_MS,
	 *  and once it left. One that is still there after that time got stuck, or stays */
	WINPR_ATTR_NODISCARD BOOL session_end_is_ending(const SESSION_END* end, UINT64 now);

	typedef enum
	{
		SESSION_END_GNOME,
		SESSION_END_KDE
	} SESSION_END_DESKTOP;

	/* What the desktop says on the user's D-Bus, on a connection of its own. Any thread. */
	typedef struct session_end_bus sessionEndBus;

	void session_end_bus_free(sessionEndBus* bus);

	/** @return nullptr if the user's bus can't be watched: then no end is a logoff */
	WINPR_ATTR_MALLOC(session_end_bus_free, 1)
	WINPR_ATTR_NODISCARD
	sessionEndBus* session_end_bus_new(SESSION_END_DESKTOP desktop);

	/** ends: session_end_is_ending() changed. On a thread of its own, which nothing else holds up:
	 *  not the desktop, when it does not answer a call, either */
	typedef void (*sessionEndCallback)(void* context, BOOL ends);

	/** once, right after session_end_bus_new(); until session_end_bus_free()
	 *  @return FALSE if there is no such thread: then ends is never called */
	WINPR_ATTR_NODISCARD
	BOOL session_end_bus_watch(sessionEndBus* bus, sessionEndCallback ends, void* context);

	/** @return session_end_is_ending() now; FALSE for nullptr */
	WINPR_ATTR_NODISCARD BOOL session_end_bus_ends(sessionEndBus* bus);

	/** take what came, at least once a second: the time it is taken is the time it counts from */
	void session_end_bus_process(sessionEndBus* bus);

	/** the desktop broke its other connections: wait until it left the bus too, so that all it
	 *  said before is here. At most @p ms */
	void session_end_bus_wait_gone(sessionEndBus* bus, UINT32 ms);

	/** the server ends: did the user log off? Without a word from the desktop it answers at once,
	 *  with one it asks whether the computer restarts */
	WINPR_ATTR_NODISCARD BOOL session_end_bus_is_logoff(sessionEndBus* bus);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESSION_END_H */
