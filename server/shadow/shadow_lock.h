/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Whose lock the desktop has: this server's, or another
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

#ifndef FREERDP_SERVER_SHADOW_LOCK_H
#define FREERDP_SERVER_SHADOW_LOCK_H

#include <winpr/wtypes.h>

/* Whose lock the desktop has. An automatic reconnect ([MS-RDPBCGR] 5.5) takes the session as it
 * was when the connection ended: it undoes this server's own lock, and leaves any other. */
typedef enum
{
	SHADOW_LOCK_OTHERS = 0, /* another one, or not known */
	SHADOW_LOCK_ASKED,      /* this server asked for the lock, and it did not show yet */
	SHADOW_LOCK_OURS        /* this server's lock, and nobody changed it since */
} SHADOW_LOCK_OWNER;

/* the desktop's lock changed (each change must be heard: one missed means SHADOW_LOCK_OTHERS) */
WINPR_ATTR_NODISCARD
static inline SHADOW_LOCK_OWNER shadow_lock_changed(SHADOW_LOCK_OWNER owner, BOOL locked)
{
	/* an unlock before the lock asked for: the one of the login before it, heard late */
	if (owner == SHADOW_LOCK_ASKED)
		return locked ? SHADOW_LOCK_OURS : SHADOW_LOCK_ASKED;
	return SHADOW_LOCK_OTHERS;
}

/* does this login unlock the desktop? cameBack: an automatic reconnect */
WINPR_ATTR_NODISCARD
static inline BOOL shadow_lock_opens(SHADOW_LOCK_OWNER owner, BOOL cameBack)
{
	return !cameBack || (owner == SHADOW_LOCK_OURS);
}

#endif /* FREERDP_SERVER_SHADOW_LOCK_H */
