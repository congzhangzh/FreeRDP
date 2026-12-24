/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Deleting folders and files of a shared folder, on the disk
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

#if !defined(_WIN32)
#include <unistd.h>
#endif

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

static void make_file(const char* name)
{
	WCHAR* path = full_path(name);
	HANDLE file = path ? CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
	                                 FILE_ATTRIBUTE_NORMAL, nullptr)
	                   : INVALID_HANDLE_VALUE;
	EXPECT(name, file != INVALID_HANDLE_VALUE);
	if (file != INVALID_HANDLE_VALUE)
		(void)CloseHandle(file);
	free(path);
}

static void make_full_folder(const char* name)
{
	char path[256] = WINPR_C_ARRAY_INIT;
	make_folder(name);
	(void)_snprintf(path, sizeof(path), "%s/a.txt", name);
	make_file(path);
	(void)_snprintf(path, sizeof(path), "%s/sub", name);
	make_folder(path);
	(void)_snprintf(path, sizeof(path), "%s/sub/b.txt", name);
	make_file(path);
}

static BOOL still_full(const char* name)
{
	char path[256] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path), "%s/a.txt", name);
	if (!there(path))
		return FALSE;
	(void)_snprintf(path, sizeof(path), "%s/sub/b.txt", name);
	return there(path);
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

static void test_full_folder(void)
{
	const char* what = "delete on close, a folder with files in it";
	make_full_folder("full");
	EXPECT(what, delete_on_close(g_shareW, "\\full", FILE_DIRECTORY_FILE) == ERROR_DIR_NOT_EMPTY);
	EXPECT(what, still_full("full"));

	what = "disposition, a folder with files in it";
	make_full_folder("full2");
	DRIVE_FILE* file = open_with(g_shareW, "\\full2", FILE_DIRECTORY_FILE);
	EXPECT(what, file && !set_disposition(file) && (GetLastError() == ERROR_DIR_NOT_EMPTY));
	EXPECT(what, drive_file_free(file));
	EXPECT(what, still_full("full2"));

	/* the person puts a file into it between the server's two requests */
	what = "disposition, a folder that gets a file before the close";
	make_folder("late");
	file = open_with(g_shareW, "\\late", FILE_DIRECTORY_FILE);
	EXPECT(what, file && set_disposition(file));
	make_file("late/new.txt");
	SetLastError(ERROR_SUCCESS);
	EXPECT(what, !drive_file_free(file) && (GetLastError() == ERROR_DIR_NOT_EMPTY));
	EXPECT(what, there("late/new.txt"));
}

static void test_empty_folders(void)
{
	/* Chinese, Japanese, French, as UTF-8 */
	const char* names[] = { "empty", "\xE6\x96\xB0\xE5\xBB\xBA\xE6\x96\x87\xE4\xBB\xB6\xE5\xA4\xB9",
		                    "\xE3\x83\x95\xE3\x82\xA9\xE3\x83\xAB\xE3\x83\x80\xE3\x83\xBC",
		                    "\xC3\x89t\xC3\xA9 \xC3\xA0 No\xC3\xABl" };
	for (size_t x = 0; x < ARRAYSIZE(names); x++)
	{
		char path[128] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(path, sizeof(path), "\\%s", names[x]);

		make_folder(names[x]);
		EXPECT(names[x], delete_on_close(g_shareW, path, FILE_DIRECTORY_FILE) == ERROR_SUCCESS);
		EXPECT(names[x], !there(names[x]));

		make_folder(names[x]);
		DRIVE_FILE* file = open_with(g_shareW, path, FILE_DIRECTORY_FILE);
		EXPECT(names[x], file && set_disposition(file));
		EXPECT(names[x], drive_file_free(file));
		EXPECT(names[x], !there(names[x]));
	}
}

static void test_file(void)
{
	const char* what = "delete on close, a file";
	make_file("file.txt");
	EXPECT(what, delete_on_close(g_shareW, "\\file.txt", 0) == ERROR_SUCCESS);
	EXPECT(what, !there("file.txt"));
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

/* @p target and @p name are in the test's folder. A junction on Windows, it needs no privilege.
 * @return FALSE if this system does not let the test make one */
static BOOL make_link(const char* target, const char* name, BOOL folder)
{
	char* from = GetCombinedPath(g_share, name);
	char* to = GetCombinedPath(g_share, target);
	BOOL rc = FALSE;
	if (from && to)
	{
#if defined(_WIN32)
		char command[1024] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(command, sizeof(command), "cmd /c mklink %s \"%s\" \"%s\"",
		                folder ? "/J" : "", from, to);
		for (char* c = strchr(command, '"'); c && *c; c++)
		{
			if (*c == '/')
				*c = '\\';
		}
		rc = (system(command) == 0) && there(name);
#else
		WINPR_UNUSED(folder);
		rc = symlink(to, from) == 0;
#endif
	}
	free(from);
	free(to);
	return rc;
}

/* what a link points to is not part of the folder */
static void test_link(void)
{
	const char* what = "delete on close, a link to a folder";
	make_full_folder("target");
	EXPECT(what, make_link("target", "link", TRUE));
	EXPECT(what, delete_on_close(g_shareW, "\\link", FILE_DIRECTORY_FILE) == ERROR_SUCCESS);
	EXPECT(what, !there("link"));
	EXPECT(what, still_full("target"));

	what = "delete on close, a folder with a link in it";
	make_folder("holder");
	EXPECT(what, make_link("target", "holder/link", TRUE));
	EXPECT(what, delete_on_close(g_shareW, "\\holder", FILE_DIRECTORY_FILE) == ERROR_DIR_NOT_EMPTY);
	EXPECT(what, there("holder/link"));
	EXPECT(what, still_full("target"));
}

static void test_link_to_file(void)
{
	const char* what = "a link to a file";
	make_file("behind.txt");
	if (!make_link("behind.txt", "link.txt", FALSE))
	{
		(void)fprintf(stderr, "SKIPPED %s: this system does not let the test make one\n", what);
		return;
	}
	EXPECT(what, delete_on_close(g_shareW, "\\link.txt", 0) == ERROR_SUCCESS);
	EXPECT(what, !there("link.txt"));
	EXPECT(what, there("behind.txt"));

	EXPECT(what, make_link("behind.txt", "link.txt", FALSE));
	DRIVE_FILE* file = open_with(g_shareW, "\\link.txt", 0);
	EXPECT(what, file && set_disposition(file));
	EXPECT(what, drive_file_free(file));
	EXPECT(what, !there("link.txt"));
	EXPECT(what, there("behind.txt"));
}

/* both ways a server deletes. @p path is in the share @p base, @p name in the test's folder */
static void refused(const WCHAR* base, const char* path, const char* name, UINT32 options)
{
	EXPECT(path, delete_on_close(base, path, options) == ERROR_ACCESS_DENIED);
	EXPECT(path, there(name));
	if (!there(name))
		return;
	DRIVE_FILE* file = open_with(base, path, options);
	EXPECT(path, file && !set_disposition(file) && (GetLastError() == ERROR_ACCESS_DENIED));
	EXPECT(path, drive_file_free(file));
	EXPECT(path, there(name));
}

static void deleted(const WCHAR* base, const char* path, const char* name, BOOL folder)
{
	const UINT32 options = folder ? FILE_DIRECTORY_FILE : 0;
	for (size_t x = 0; x < 2; x++)
	{
		if (folder)
			make_folder(name);
		else
			make_file(name);
		if (x == 0)
			EXPECT(path, delete_on_close(base, path, options) == ERROR_SUCCESS);
		else
		{
			DRIVE_FILE* file = open_with(base, path, options);
			EXPECT(path, file && set_disposition(file));
			EXPECT(path, drive_file_free(file));
		}
		EXPECT(path, !there(name));
	}
}

static BOOL rename_to(DRIVE_FILE* file, const char* path)
{
	BYTE buffer[256] = WINPR_C_ARRAY_INIT;
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	size_t length = 0;
	WCHAR* wpath = ConvertUtf8ToWCharAlloc(path, &length);
	const UINT32 bytes = (UINT32)((length + 1) * sizeof(WCHAR));
	if (!wpath || (bytes + 6 > sizeof(buffer)))
	{
		free(wpath);
		return FALSE;
	}
	wStream* s = Stream_StaticInit(&sbuffer, buffer, sizeof(buffer));
	Stream_Write_UINT8(s, 1); /* ReplaceIfExists */
	Stream_Write_UINT8(s, 0); /* RootDirectory */
	Stream_Write_UINT32(s, bytes);
	Stream_Write(s, wpath, bytes);
	Stream_ResetPosition(s);
	free(wpath);
	return drive_file_set_information(file, FileRenameInformation, bytes + 6, s);
}

/* The server shows a link to a folder as a folder, and deletes what it lists in it */
static void test_through_link(void)
{
	make_folder("shared");
	make_folder("shared/dir");
	make_full_folder("shared/inside");
	make_folder("shared/inside/empty");
	make_full_folder("outside");
	make_folder("outside/empty");
	EXPECT("links", make_link("shared/inside", "shared/in", TRUE));
	EXPECT("links", make_link("outside", "shared/out", TRUE));
	EXPECT("links", make_link("outside", "shared/dir/mid", TRUE));
	EXPECT("links", make_link("shared", "shared-link", TRUE));
	WCHAR* base = full_path("shared");
	WCHAR* slash = full_path("shared/");
	WCHAR* linked = full_path("shared-link");
	WCHAR* linkedSlash = full_path("shared-link/");
	const WCHAR* bases[] = { base, slash, linked, linkedSlash };

	for (size_t x = 0; x < ARRAYSIZE(bases); x++)
	{
		refused(bases[x], "\\in\\a.txt", "shared/inside/a.txt", 0);
		refused(bases[x], "\\in\\sub\\b.txt", "shared/inside/sub/b.txt", 0);
		refused(bases[x], "\\in\\empty", "shared/inside/empty", FILE_DIRECTORY_FILE);
		refused(bases[x], "\\out\\a.txt", "outside/a.txt", 0);
		refused(bases[x], "out\\a.txt", "outside/a.txt", 0);
		refused(bases[x], "\\out\\\\a.txt", "outside/a.txt", 0);
		refused(bases[x], "\\.\\out\\.\\a.txt", "outside/a.txt", 0);
		refused(bases[x], "\\out\\empty", "outside/empty", FILE_DIRECTORY_FILE);
		refused(bases[x], "\\dir\\mid\\sub\\b.txt", "outside/sub/b.txt", 0);
		refused(bases[x], "\\dir\\mid\\empty", "outside/empty", FILE_DIRECTORY_FILE);

		/* the same folder, not through the link */
		deleted(bases[x], "\\inside\\sub\\c.txt", "shared/inside/sub/c.txt", FALSE);
		deleted(bases[x], "\\inside\\sub\\d", "shared/inside/sub/d", TRUE);
		deleted(bases[x], "\\c.txt", "shared/c.txt", FALSE);
		deleted(bases[x], "c.txt", "shared/c.txt", FALSE);
		deleted(bases[x], "\\d", "shared/d", TRUE);
	}

	/* a file that is moved behind a link is there now */
	const char* what = "delete on close, after a rename through a link";
	make_file("shared/e.txt");
	DRIVE_FILE* file = open_with(base, "\\e.txt", FILE_DELETE_ON_CLOSE);
	EXPECT(what, file && rename_to(file, "\\out\\e.txt"));
	EXPECT(what, there("outside/e.txt") && !there("shared/e.txt"));
	SetLastError(ERROR_SUCCESS);
	EXPECT(what, !drive_file_free(file) && (GetLastError() == ERROR_ACCESS_DENIED));
	EXPECT(what, there("outside/e.txt"));

	/* an editor saves so: a new file, written, moved over the old one */
	what = "saving through a link";
	WCHAR* wnew = ConvertUtf8ToWCharAlloc("\\out\\new.tmp", nullptr);
	if (wnew)
		file = drive_file_new(base, wnew, (UINT32)_wcslen(wnew) + 1, 1, GENERIC_WRITE | DELETE,
		                      FILE_CREATE, 0, 0, FILE_SHARE_READ | FILE_SHARE_WRITE);
	else
		file = nullptr;
	free(wnew);
	const BYTE text[] = { 't', 'e', 'x', 't' };
	EXPECT(what, file && drive_file_write(file, text, sizeof(text)));
	EXPECT(what, file && rename_to(file, "\\out\\e.txt"));
	EXPECT(what, drive_file_free(file));
	EXPECT(what, there("outside/e.txt") && !there("outside/new.tmp"));

	/* the link itself goes, what it points to stays */
	what = "delete on close, the link itself";
	EXPECT(what, delete_on_close(base, "\\out", FILE_DIRECTORY_FILE) == ERROR_SUCCESS);
	EXPECT(what, !there("shared/out"));
	EXPECT(what, still_full("outside"));

	free(base);
	free(slash);
	free(linked);
	free(linkedSlash);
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

	test_full_folder();
	test_empty_folders();
	test_file();
	test_share();
	test_link();
	test_link_to_file();
	test_through_link();

	(void)winpr_RemoveDirectory_RecursiveA(g_share);
	free(g_share);
	free(g_shareW);
	(void)fprintf(stderr, "%d failures\n", failures);
	return failures;
}
