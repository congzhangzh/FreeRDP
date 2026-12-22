/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2026 Cong Zhang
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

/* The event that ends the service's shadow server (Win/win_stop.h): it reaches the server, a new
 * one each time, and an ordinary user cannot signal it. */

#include <windows.h>
#include <aclapi.h>
#include <stdio.h>

#include "../Win/win_stop.h"

#define CHECK(cond)                                                              \
	do                                                                           \
	{                                                                            \
		if (!(cond))                                                             \
		{                                                                        \
			printf("%d: %s (error 0x%08lX)\n", __LINE__, #cond, GetLastError()); \
			goto fail;                                                           \
		}                                                                        \
	} while (0)

static BOOL sid_is(PSID sid, WELL_KNOWN_SID_TYPE type)
{
	return IsWellKnownSid(sid, type);
}

/* the rights as they are on the event: SYSTEM and the administrators, nobody else */
static BOOL check_rights(HANDLE event)
{
	BOOL rc = FALSE;
	BOOL system = FALSE;
	BOOL administrators = FALSE;
	PACL dacl = nullptr;
	PSECURITY_DESCRIPTOR descriptor = nullptr;

	CHECK(GetSecurityInfo(event, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
	                      &dacl, nullptr, &descriptor) == ERROR_SUCCESS);
	CHECK(dacl && (dacl->AceCount == 2)); /* no list at all would let everybody in */
	for (DWORD i = 0; i < dacl->AceCount; i++)
	{
		ACCESS_ALLOWED_ACE* ace = nullptr;
		CHECK(GetAce(dacl, i, (LPVOID*)&ace));
		CHECK(ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE);
		system |= sid_is(&ace->SidStart, WinLocalSystemSid);
		administrators |= sid_is(&ace->SidStart, WinBuiltinAdministratorsSid);
	}
	CHECK(system && administrators);
	rc = TRUE;
fail:
	if (descriptor)
		(void)LocalFree(descriptor);
	return rc;
}

/* this process's user without its administrator's rights, as a program started normally has it */
static HANDLE ordinary_user(void)
{
	HANDLE process = nullptr;
	HANDLE restricted = nullptr;
	BYTE admins[SECURITY_MAX_SID_SIZE] = { 0 };
	DWORD size = sizeof(admins);
	SID_AND_ATTRIBUTES disable = { admins, 0 };

	if (CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admins, &size) &&
	    OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY,
	                     &process))
	{
		if (!CreateRestrictedToken(process, DISABLE_MAX_PRIVILEGE, 1, &disable, 0, nullptr, 0,
		                           nullptr, &restricted))
			restricted = nullptr;
	}
	if (process)
		(void)CloseHandle(process);
	return restricted;
}

static BOOL check_ordinary_user(const WCHAR* name)
{
	BOOL rc = FALSE;
	BOOL impersonated = FALSE;
	HANDLE event = nullptr;
	HANDLE user = ordinary_user();

	CHECK(user);
	impersonated = ImpersonateLoggedOnUser(user);
	CHECK(impersonated);
	event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
	CHECK(!event && (GetLastError() == ERROR_ACCESS_DENIED));
	rc = TRUE;
fail:
	if (impersonated && !RevertToSelf())
		rc = FALSE;
	if (event)
		(void)CloseHandle(event);
	if (user)
		(void)CloseHandle(user);
	return rc;
}

int TestShadowWinStop(int argc, char* argv[])
{
	int rc = -1;
	WCHAR first[128] = { 0 };
	WCHAR second[128] = { 0 };
	HANDLE event = nullptr;
	HANDLE opened = nullptr;
	HANDLE next = nullptr;

	(void)argc;
	(void)argv;

	/* a server nobody gave an event: none */
	CHECK(SetEnvironmentVariableW(WIN_SHADOW_STOP_ENV, nullptr) ||
	      (GetLastError() == ERROR_ENVVAR_NOT_FOUND));
	CHECK(!win_shadow_stop_event_open());

	event = win_shadow_stop_event_new();
	CHECK(event);
	CHECK(GetEnvironmentVariableW(WIN_SHADOW_STOP_ENV, first, ARRAYSIZE(first)) > 0);
	CHECK(check_rights(event));

	/* only an administrator can open it: this test as an ordinary user stops here */
	opened = win_shadow_stop_event_open();
	if (opened)
	{
		CHECK(check_ordinary_user(first));
		CHECK(WaitForSingleObject(opened, 0) == WAIT_TIMEOUT);
		CHECK(SetEvent(event));
		CHECK(WaitForSingleObject(opened, 0) == WAIT_OBJECT_0);
	}
	else
	{
		CHECK(GetLastError() == ERROR_ACCESS_DENIED);
		printf("not an administrator: the event is closed to this user, as it should be\n");
	}

	/* the next server's is another one, not signalled */
	next = win_shadow_stop_event_new();
	CHECK(next);
	CHECK(GetEnvironmentVariableW(WIN_SHADOW_STOP_ENV, second, ARRAYSIZE(second)) > 0);
	CHECK(wcscmp(first, second) != 0);
	CHECK(WaitForSingleObject(next, 0) == WAIT_TIMEOUT);

	rc = 0;
fail:
	if (next)
		(void)CloseHandle(next);
	if (opened)
		(void)CloseHandle(opened);
	if (event)
		(void)CloseHandle(event);
	return rc;
}
