/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Whose lock the desktop has, and which login unlocks it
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

#include "../shadow_lock.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

int TestShadowLockOwner(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	/* a login, whoever locked it */
	CHECK(shadow_lock_opens(SHADOW_LOCK_OTHERS, FALSE));
	CHECK(shadow_lock_opens(SHADOW_LOCK_ASKED, FALSE));
	CHECK(shadow_lock_opens(SHADOW_LOCK_OURS, FALSE));

	/* an automatic reconnect: nothing known (the server just started) */
	SHADOW_LOCK_OWNER owner = SHADOW_LOCK_OTHERS;
	CHECK(!shadow_lock_opens(owner, TRUE));

	/* this server's lock */
	owner = SHADOW_LOCK_ASKED;
	CHECK(!shadow_lock_opens(owner, TRUE));
	owner = shadow_lock_changed(owner, TRUE);
	CHECK(shadow_lock_opens(owner, TRUE));

	/* changed since: another's */
	owner = shadow_lock_changed(owner, FALSE);
	CHECK(!shadow_lock_opens(owner, TRUE));
	owner = shadow_lock_changed(owner, TRUE);
	CHECK(!shadow_lock_opens(owner, TRUE));

	/* the unlock of the login before, heard only now, is no change */
	owner = shadow_lock_changed(SHADOW_LOCK_ASKED, FALSE);
	CHECK(!shadow_lock_opens(owner, TRUE));
	owner = shadow_lock_changed(owner, TRUE);
	CHECK(shadow_lock_opens(owner, TRUE));

	/* a lock that was not asked for */
	owner = shadow_lock_changed(SHADOW_LOCK_OTHERS, TRUE);
	CHECK(!shadow_lock_opens(owner, TRUE));
	return 0;
}
