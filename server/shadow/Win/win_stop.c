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

#include <windows.h>
#include <sddl.h>
#include <stdio.h>

#include "win_stop.h"

/* "Global\FreeRDP-Shadow-Stop-<process>-<tick>-<count>" */
#define STOP_NAME_MAX 96

HANDLE win_shadow_stop_event_new(void)
{
	static LONG count = 0;
	WCHAR name[STOP_NAME_MAX] = { 0 };
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	HANDLE event = nullptr;

	(void)SetEnvironmentVariableW(WIN_SHADOW_STOP_ENV, nullptr);
	if (_snwprintf_s(name, ARRAYSIZE(name), _TRUNCATE, L"Global\\FreeRDP-Shadow-Stop-%lu-%llu-%ld",
	                 GetCurrentProcessId(), GetTickCount64(), InterlockedIncrement(&count)) < 0)
		return nullptr;

	/* protected (nothing inherited): everything for SYSTEM and the administrators, nothing for
	 * others */
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
	        L"D:P(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1, &descriptor, nullptr))
		return nullptr;

	SECURITY_ATTRIBUTES attributes = { sizeof(attributes), descriptor, FALSE };
	SetLastError(ERROR_SUCCESS);
	event = CreateEventW(&attributes, TRUE, FALSE, name);
	const DWORD error = GetLastError();
	(void)LocalFree(descriptor);

	/* there already: its rights are whoever made it's */
	if (event &&
	    ((error == ERROR_ALREADY_EXISTS) || !SetEnvironmentVariableW(WIN_SHADOW_STOP_ENV, name)))
	{
		(void)CloseHandle(event);
		return nullptr;
	}
	return event;
}

HANDLE win_shadow_stop_event_open(void)
{
	WCHAR name[STOP_NAME_MAX] = { 0 };
	const DWORD length = GetEnvironmentVariableW(WIN_SHADOW_STOP_ENV, name, ARRAYSIZE(name));

	if ((length == 0) || (length >= ARRAYSIZE(name)))
		return nullptr;
	return OpenEventW(SYNCHRONIZE, FALSE, name);
}
