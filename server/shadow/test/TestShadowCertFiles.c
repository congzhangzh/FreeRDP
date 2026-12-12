/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The server's own TLS key and its folder are its user's only, whatever the umask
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
#include <string.h>

#include <winpr/wtypes.h>
#include <winpr/path.h>
#include <winpr/file.h>

#include "../shadow_cert_files.h"

#if !defined(_WIN32)
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures = 0;

static void check(const char* what, BOOL ok)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

static mode_t mode_of(const char* path)
{
	struct stat st = { 0 };
	if (lstat(path, &st) != 0)
		return (mode_t)-1;
	return st.st_mode & 07777;
}

static BOOL write_file(const char* path, mode_t mode)
{
	FILE* fp = fopen(path, "w");
	if (!fp)
		return FALSE;
	(void)fputs("key\n", fp);
	(void)fclose(fp);
	return chmod(path, mode) == 0;
}

int TestShadowCertFiles(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	char base[] = "/tmp/TestShadowCertFiles.XXXXXX";
	char* tmp = getenv("TMPDIR");
	char buf[512] = { 0 };
	if (tmp && tmp[0])
		(void)snprintf(buf, sizeof(buf), "%s/TestShadowCertFiles.XXXXXX", tmp);
	else
		(void)snprintf(buf, sizeof(buf), "%s", base);
	if (!mkdtemp(buf))
	{
		(void)fprintf(stderr, "cannot make a temporary folder\n");
		return -1;
	}

	char dir[600] = { 0 };
	char key[700] = { 0 };
	char link[700] = { 0 };
	char other[700] = { 0 };
	(void)snprintf(dir, sizeof(dir), "%s/shadow", buf);
	(void)snprintf(key, sizeof(key), "%s/shadow.key", dir);
	(void)snprintf(link, sizeof(link), "%s/link.key", dir);
	(void)snprintf(other, sizeof(other), "%s/other.key", buf);

	/* the folder as a 0022 or 0002 umask leaves it, the key as fopen and that umask make it */
	check("make the folder", mkdir(dir, 0755) == 0);
	check("write the key", write_file(key, 0644));

	check("the folder is tightened",
	      shadow_cert_file_private(dir, TRUE) == SHADOW_CERT_FILE_TIGHTENED);
	check("the folder is 0700", mode_of(dir) == 0700);
	check("the key is tightened",
	      shadow_cert_file_private(key, FALSE) == SHADOW_CERT_FILE_TIGHTENED);
	check("the key is 0600", mode_of(key) == 0600);

	/* again: nothing to do */
	check("a private folder is kept", shadow_cert_file_private(dir, TRUE) == SHADOW_CERT_FILE_KEPT);
	check("a private key is kept", shadow_cert_file_private(key, FALSE) == SHADOW_CERT_FILE_KEPT);
	check("the key stays 0600", mode_of(key) == 0600);

	/* a key 0664 (umask 0002, the default of a user's systemd units here) */
	check("loosen the key", chmod(key, 0664) == 0);
	check("a 0664 key is tightened",
	      shadow_cert_file_private(key, FALSE) == SHADOW_CERT_FILE_TIGHTENED);
	check("the key is 0600 again", mode_of(key) == 0600);

	/* a missing key (the first start, before makecert): nothing done, no error */
	char missing[720] = { 0 };
	(void)snprintf(missing, sizeof(missing), "%s/missing.key", dir);
	check("a missing key is kept",
	      shadow_cert_file_private(missing, FALSE) == SHADOW_CERT_FILE_KEPT);
	check("no path is kept", shadow_cert_file_private(nullptr, FALSE) == SHADOW_CERT_FILE_KEPT);

	/* never through a link: the file it points to keeps its mode */
	check("write a file outside", write_file(other, 0644));
	check("make a link", symlink(other, link) == 0);
	check("a link is kept", shadow_cert_file_private(link, FALSE) == SHADOW_CERT_FILE_KEPT);
	check("the link's target is untouched", mode_of(other) == 0644);

	/* the kind must match: a folder asked as a key, a key asked as a folder */
	check("loosen the folder", chmod(dir, 0755) == 0);
	check("a folder is no key", shadow_cert_file_private(dir, FALSE) == SHADOW_CERT_FILE_KEPT);
	check("the folder is still 0755", mode_of(dir) == 0755);
	check("a key is no folder", shadow_cert_file_private(key, TRUE) == SHADOW_CERT_FILE_KEPT);
	check("the folder made private",
	      shadow_cert_file_private(dir, TRUE) == SHADOW_CERT_FILE_TIGHTENED);

	(void)unlink(link);
	(void)unlink(key);
	(void)unlink(other);
	(void)rmdir(dir);
	(void)rmdir(buf);

	if (failures)
		return -1;
	printf("TestShadowCertFiles: all checks passed\n");
	return 0;
}
#else
int TestShadowCertFiles(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	return 0;
}
#endif
