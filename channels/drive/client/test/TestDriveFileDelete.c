/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Deleting folders of a shared folder, on the disk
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
#include <stdlib.h>

#include <winpr/crt.h>
#include <winpr/file.h>
#include <winpr/nt.h>
#include <winpr/path.h>
#include <winpr/string.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include "../drive_file.h"

static int failures = 0;

#define EXPECT(what, cond)                                                           \
	do                                                                               \
	{                                                                                \
		if (!(cond))                                                                 \
		{                                                                            \
			(void)fprintf(stderr, "FAIL %s: %s (line %d)\n", what, #cond, __LINE__); \
			failures++;                                                              \
		}                                                                            \
	} while (0)

/* the folder that is shared */
static char* g_share = nullptr;
static WCHAR* g_shareW = nullptr;

static WCHAR* full_path(const char* name)
{
	char* path = GetCombinedPath(g_share, name);
	WCHAR* wpath = path ? ConvertUtf8ToWCharAlloc(path, nullptr) : nullptr;
	free(path);
	return wpath;
}

static BOOL there(const char* name)
{
	WCHAR* path = full_path(name);
	const BOOL rc = path && (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES);
	free(path);
	return rc;
}

static void make_folder(const char* name)
{
	WCHAR* path = full_path(name);
	EXPECT(name, path && CreateDirectoryW(path, nullptr));
	free(path);
}

/* as a server opens it: @p path is in the share, with '\' */
static DRIVE_FILE* open_with(const WCHAR* base, const char* path, UINT32 options)
{
	size_t length = 0;
	WCHAR* wpath = ConvertUtf8ToWCharAlloc(path, &length);
	if (!wpath)
		return nullptr;
	DRIVE_FILE* file = drive_file_new(base, wpath, (UINT32)length + 1, 1, DELETE | SYNCHRONIZE,
	                                  FILE_OPEN, options, 0, FILE_SHARE_READ | FILE_SHARE_WRITE);
	free(wpath);
	return file;
}

/* FILE_DELETE_ON_CLOSE. @return the error, ERROR_SUCCESS when it was deleted */
static DWORD delete_on_close(const WCHAR* base, const char* path, UINT32 options)
{
	DRIVE_FILE* file = open_with(base, path, options | FILE_DELETE_ON_CLOSE);
	EXPECT(path, file != nullptr);
	if (!file)
		return ERROR_INTERNAL_ERROR;
	SetLastError(ERROR_SUCCESS);
	if (drive_file_free(file))
		return ERROR_SUCCESS;
	return GetLastError();
}

static BOOL set_disposition(DRIVE_FILE* file)
{
	BYTE deletePending[] = { 1 };
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticInit(&sbuffer, deletePending, sizeof(deletePending));
	return drive_file_set_information(file, FileDispositionInformation, sizeof(deletePending), s);
}

/* the shared folder itself, even when it is empty */
static void test_share(void)
{
	const char* paths[] = { "", "\\", "\\.", "\\.\\" };
	make_folder("share");
	WCHAR* base = full_path("share");
	WCHAR* slash = full_path("share/");
	for (size_t x = 0; x < ARRAYSIZE(paths); x++)
	{
		EXPECT(paths[x], delete_on_close(base, paths[x], FILE_DIRECTORY_FILE) != ERROR_SUCCESS);
		EXPECT(paths[x], there("share"));
		EXPECT(paths[x], delete_on_close(slash, paths[x], FILE_DIRECTORY_FILE) != ERROR_SUCCESS);
		EXPECT(paths[x], there("share"));
		DRIVE_FILE* file = open_with(base, paths[x], FILE_DIRECTORY_FILE);
		EXPECT(paths[x], file && !set_disposition(file) && (GetLastError() == ERROR_ACCESS_DENIED));
		EXPECT(paths[x], drive_file_free(file));
		EXPECT(paths[x], there("share"));
		if (!there("share"))
			make_folder("share");
	}
	free(base);
	free(slash);
}

int TestDriveFileDelete(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "TestDriveFileDelete.%" PRIu32 ".%" PRIu64,
	                GetCurrentProcessId(), GetTickCount64());
	g_share = GetKnownSubPath(KNOWN_PATH_TEMP, name);
	g_shareW = g_share ? ConvertUtf8ToWCharAlloc(g_share, nullptr) : nullptr;
	if (!g_shareW || !CreateDirectoryW(g_shareW, nullptr))
	{
		(void)fprintf(stderr, "no folder for the test\n");
		free(g_share);
		free(g_shareW);
		return -1;
	}

	test_share();

	(void)winpr_RemoveDirectory_RecursiveA(g_share);
	free(g_share);
	free(g_shareW);
	(void)fprintf(stderr, "%d failures\n", failures);
	return failures;
}
