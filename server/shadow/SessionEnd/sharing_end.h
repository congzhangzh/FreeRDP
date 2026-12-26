/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow Server: did GNOME close the sharing because its user stopped it?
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

#ifndef FREERDP_SERVER_SHADOW_SHARING_END_H
#define FREERDP_SERVER_SHADOW_SHARING_END_H

#include <sys/types.h>

#include <winpr/wtypes.h>
#include <winpr/platform.h>

#include "session_end.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* GNOME closes the sharing without a reason: its user stopped it (the button in the top bar), a
 * lock or a program forbids remote access, or GNOME itself is about to end. Only the first one is
 * meant to last. They are told apart by asking GNOME for a new session, which is given back at
 * once: while remote access is forbidden it refuses. A GNOME that ends may still give one right
 * after it closed the sharing (seen once in nine times, 250 ms after it), so it is asked again
 * SHARING_END_AGAIN_MS after the close.
 *
 * Only for a desktop without a screen of its own, and whenever anything is in doubt the user did
 * not stop it: a client that comes back by itself is the smaller fault. */
#define SHARING_END_ASK_MS 1000   /* for an answer */
#define SHARING_END_AGAIN_MS 2000 /* since the close */
#define SHARING_END_LIMIT_MS                                            \
	3300 /* since the close: no answer comes later, whatever GNOME does \
	      */

	/** @return nullptr if the desktop of this GNOME surely has no screen of its own, else why it is
	 *  not sure */
	typedef const char* (*sharingEndScreen)(pid_t pid);

	typedef struct
	{
		const char* gnome;       /* the name on the bus (":1.23") of the GNOME that closed it */
		UINT64 closedAt;         /* GetTickCount64() */
		sessionEndBus* session;  /* hears of a logout and of GNOME's end */
		sharingEndScreen screen; /* nullptr: sharing_end_screen() */
	} SHARING_END;

	/** Takes up to SHARING_END_LIMIT_MS since the close
	 *  @return nullptr if the user stopped the sharing, else why that is not sure, for the log */
	WINPR_ATTR_NODISCARD const char* sharing_end_doubt(const SHARING_END* end);

	/** GNOME runs without a screen for good when it was started with --headless, or when its login
	 *  had no seat (it decides once, at its start) */
	WINPR_ATTR_NODISCARD const char* sharing_end_screen(pid_t pid);

	/** a program's arguments as in /proc/<pid>/cmdline, each with its '\0' */
	WINPR_ATTR_NODISCARD BOOL sharing_end_is_headless(const char* args, size_t length);

	/** what logind knows about one login of the user */
	typedef struct
	{
		BOOL graphical;
		BOOL seat; /* has one, or that can't be told */
	} SHARING_END_LOGIN;

	/** there is a graphical login and none of the logins has a seat */
	WINPR_ATTR_NODISCARD BOOL sharing_end_no_seat(const SHARING_END_LOGIN* logins, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SHARING_END_H */
