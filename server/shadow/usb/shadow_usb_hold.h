/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * USB from clients: a device is plugged in for one session at a time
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

#ifndef FREERDP_SERVER_SHADOW_USB_HOLD_H
#define FREERDP_SERVER_SHADOW_USB_HOLD_H

#include <stdlib.h>

#include <winpr/collections.h>
#include <winpr/wtypes.h>

/* A client that comes back after a lost connection shares its devices again while this server
 * still has its old session, with the same device plugged in. The same disk twice, one of them
 * dead, can cost data: the new session waits until the old one has let go. */

/* a device plugged in (or about to be): whose, and which. The caller holds the list's lock. */
typedef struct
{
	const void* owner; /* the session */
	UINT16 vid;
	UINT16 pid;
} ShadowUsbHold;

/* TRUE: owner may plug vid:pid in, and holds it until the drop. FALSE: another session holds a
 * device of that kind (two of one kind can't be told apart), or no memory. One session's own
 * devices never wait for each other. */
static inline BOOL shadow_usb_hold_take(wArrayList* holds, const void* owner, UINT16 vid,
                                        UINT16 pid)
{
	const size_t count = ArrayList_Count(holds);
	for (size_t i = 0; i < count; i++)
	{
		const ShadowUsbHold* hold = ArrayList_GetItem(holds, i);
		if ((hold->owner != owner) && (hold->vid == vid) && (hold->pid == pid))
			return FALSE;
	}
	ShadowUsbHold* hold = calloc(1, sizeof(ShadowUsbHold));
	if (!hold)
		return FALSE;
	hold->owner = owner;
	hold->vid = vid;
	hold->pid = pid;
	if (ArrayList_Append(holds, hold))
		return TRUE;
	free(hold);
	return FALSE;
}

/* one device of owner's is unplugged: its hold goes */
static inline void shadow_usb_hold_drop(wArrayList* holds, const void* owner, UINT16 vid,
                                        UINT16 pid)
{
	const size_t count = ArrayList_Count(holds);
	for (size_t i = 0; i < count; i++)
	{
		ShadowUsbHold* hold = ArrayList_GetItem(holds, i);
		if ((hold->owner == owner) && (hold->vid == vid) && (hold->pid == pid))
		{
			ArrayList_RemoveAt(holds, i);
			free(hold);
			return;
		}
	}
}

/* the user is told after TOLD ms; the wait ends after MAX ms (a silent session is gone long
 * before: both sessions are alive then) */
#define SHADOW_USB_WAIT_TOLD_MS 3000u
#define SHADOW_USB_WAIT_MAX_MS 60000u
#define SHADOW_USB_WAIT_POLL_MS 250u

/* no session has the device any more, but the kernel isn't done with the old one (its driver is
 * resetting it): wait this long for that, then take another port */
#define SHADOW_USB_LEFT_MAX_MS 10000u

typedef enum
{
	SHADOW_USB_WAIT_ON,   /* go on waiting */
	SHADOW_USB_WAIT_TELL, /* and tell the user, once */
	SHADOW_USB_WAIT_END   /* the device goes back to the client */
} ShadowUsbWait;

static inline ShadowUsbWait shadow_usb_wait(UINT64 waitedMS, BOOL told)
{
	if (waitedMS >= SHADOW_USB_WAIT_MAX_MS)
		return SHADOW_USB_WAIT_END;
	return (!told && (waitedMS >= SHADOW_USB_WAIT_TOLD_MS)) ? SHADOW_USB_WAIT_TELL
	                                                        : SHADOW_USB_WAIT_ON;
}

#endif /* FREERDP_SERVER_SHADOW_USB_HOLD_H */
