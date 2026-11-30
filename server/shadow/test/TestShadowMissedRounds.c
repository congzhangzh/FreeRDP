/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The update rounds a client missed: the subsystem drops a round a client did not take within a
 * second (DiscardRound), and the client learns how many it missed (shadow_multiclient_take_missed)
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

#include <winpr/synch.h>
#include <winpr/thread.h>

#include "../shadow_mcevent.h"

static int failures = 0;

static void check(const char* what, BOOL ok)
{
	(void)printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

/* a client that takes its share of the round as soon as it is published */
static DWORD WINAPI taker(LPVOID arg)
{
	void* subscriber = arg;
	HANDLE event = shadow_multiclient_getevent(subscriber);
	if (WaitForSingleObject(event, 5000) == WAIT_OBJECT_0)
		(void)shadow_multiclient_consume(subscriber);
	return 0;
}

int TestShadowMissedRounds(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	rdpShadowMultiClientEvent* event = shadow_multiclient_new();
	if (!event)
		return -1;

	/* one client that never takes the round: the subsystem gives up after a second and the
	 * client is told it missed one, once */
	{
		void* slow = shadow_multiclient_get_subscriber(event);
		if (!slow)
			return -1;
		shadow_multiclient_publish_and_wait(event);
		check("a round not taken: 1 missed", shadow_multiclient_take_missed(slow) == 1);
		check("told once: 0 the next time", shadow_multiclient_take_missed(slow) == 0);
		shadow_multiclient_publish_and_wait(event);
		shadow_multiclient_publish_and_wait(event);
		check("two rounds not taken: 2 missed", shadow_multiclient_take_missed(slow) == 2);
		shadow_multiclient_release_subscriber(slow);
	}

	/* a client that takes the round: nothing missed */
	{
		void* quick = shadow_multiclient_get_subscriber(event);
		if (!quick)
			return -1;
		HANDLE thread = CreateThread(nullptr, 0, taker, quick, 0, nullptr);
		if (!thread)
			return -1;
		shadow_multiclient_publish_and_wait(event);
		(void)WaitForSingleObject(thread, INFINITE);
		(void)CloseHandle(thread);
		check("a round taken: 0 missed", shadow_multiclient_take_missed(quick) == 0);
		shadow_multiclient_release_subscriber(quick);
	}

	check("no subscriber: 0", shadow_multiclient_take_missed(nullptr) == 0);
	shadow_multiclient_free(event);

	(void)printf("TestShadowMissedRounds: %s\n", (failures == 0) ? "all passed" : "FAILED");
	return (failures == 0) ? 0 : -1;
}
