/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Which of PAM's services checks a login, in the folders PAM has on different systems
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

#include "../shadow_pam.h"

#if !defined(_WIN32)
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static const char* const hints[] = { "lightdm", "gdm", "xdm", "login", "sshd" };
static char root[] = "/tmp/TestShadowPam.XXXXXX";
static int failures = 0;

static void check(const char* what, const char* got, const char* expected)
{
	if ((got && expected) ? (strcmp(got, expected) != 0) : (got != expected))
	{
		(void)fprintf(stderr, "FAIL: %s: %s\n", what, got ? got : "none");
		failures++;
	}
}

static void folder(const char* name)
{
	char path[MAX_PATH] = WINPR_C_ARRAY_INIT;
	(void)snprintf(path, sizeof(path), "%s%s", root, name);
	if (mkdir(path, 0700) != 0)
		failures++;
}

static void file(const char* name, BOOL there)
{
	char path[MAX_PATH] = WINPR_C_ARRAY_INIT;
	(void)snprintf(path, sizeof(path), "%s%s", root, name);
	FILE* fp = there ? fopen(path, "w") : nullptr;
	if (there ? (!fp || (fclose(fp) != 0)) : (unlink(path) != 0))
		failures++;
}

int TestShadowPam(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	if (!mkdtemp(root))
		return -1;
	const char* const folders[] = { "/etc", "/etc/pam.d", "/usr", "/usr/lib", "/usr/lib/pam.d" };
	for (size_t x = 0; x < ARRAYSIZE(folders); x++)
		folder(folders[x]);

	check("no service at all", shadow_pam_find(root, hints, ARRAYSIZE(hints)), nullptr);
	check("no service of our own", shadow_pam_service(root), "login");

	file("/usr/lib/pam.d/login", TRUE);
	check("openSUSE: login is the distribution's", shadow_pam_find(root, hints, ARRAYSIZE(hints)),
	      "login");
	file("/usr/lib/pam.d/gdm", TRUE);
	file("/etc/pam.d/sshd", TRUE);
	check("a service in /etc wins", shadow_pam_find(root, hints, ARRAYSIZE(hints)), "sshd");
	file("/etc/pam.d/xdm", TRUE);
	check("there in the order of the names", shadow_pam_find(root, hints, ARRAYSIZE(hints)), "xdm");

	file("/usr/lib/pam.d/freerdp-shadow", TRUE);
	check("our own, a package's", shadow_pam_service(root), "freerdp-shadow");
	file("/usr/lib/pam.d/freerdp-shadow", FALSE);
	file("/etc/pam.d/freerdp-shadow", TRUE);
	check("our own, the administrator's", shadow_pam_service(root), "freerdp-shadow");

	const char* const files[] = { "/etc/pam.d/freerdp-shadow", "/etc/pam.d/sshd", "/etc/pam.d/xdm",
		                          "/usr/lib/pam.d/gdm", "/usr/lib/pam.d/login" };
	for (size_t x = 0; x < ARRAYSIZE(files); x++)
		file(files[x], FALSE);
	for (size_t x = ARRAYSIZE(folders); x > 0; x--)
	{
		char path[MAX_PATH] = WINPR_C_ARRAY_INIT;
		(void)snprintf(path, sizeof(path), "%s%s", root, folders[x - 1]);
		(void)rmdir(path);
	}
	(void)rmdir(root);
	return (failures == 0) ? 0 : -1;
}
#else
int TestShadowPam(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	return 0;
}
#endif
