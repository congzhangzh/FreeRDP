/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman's test: whether an account has a certificate
 *
 * Copyright 2026 Cong Zhang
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

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../sesman_door_cert.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return false;                                                    \
		}                                                                    \
	} while (0)

static bool put(const char* path, const char* text)
{
	FILE* file = fopen(path, "w");
	if (!file)
		return false;
	const bool ok = fputs(text, file) >= 0;
	return (fclose(file) == 0) && ok;
}

static bool run(const char* home)
{
	static const char* const folders[] = { ".config", ".config/freerdp", ".config/freerdp/shadow" };
	char path[400];
	char crt[400];
	char key[400];
	(void)snprintf(crt, sizeof(crt), "%s/.config/freerdp/shadow/shadow.crt", home);
	(void)snprintf(key, sizeof(key), "%s/.config/freerdp/shadow/shadow.key", home);

	/* no home, no folder, an empty folder */
	CHECK(!sesman_door_cert_possible("/nonexistent") && !sesman_door_cert_usable("/nonexistent"));
	CHECK(!sesman_door_cert_possible("") && !sesman_door_cert_usable(""));
	CHECK(!sesman_door_cert_possible(NULL) && !sesman_door_cert_usable(NULL));
	CHECK(!sesman_door_cert_possible(home) && !sesman_door_cert_usable(home));
	for (size_t x = 0; x < sizeof(folders) / sizeof(folders[0]); x++)
	{
		(void)snprintf(path, sizeof(path), "%s/%s", home, folders[x]);
		CHECK(mkdir(path, 0700) == 0);
	}
	CHECK(!sesman_door_cert_possible(home) && !sesman_door_cert_usable(home));

	/* the certificate alone, an empty key, both */
	CHECK(put(crt, "certificate"));
	CHECK(sesman_door_cert_possible(home) && !sesman_door_cert_usable(home));
	CHECK(put(key, ""));
	CHECK(!sesman_door_cert_usable(home));
	CHECK(put(key, "key"));
	CHECK(sesman_door_cert_possible(home) && sesman_door_cert_usable(home));

	/* a FIFO with no writer is no key, and nobody waits for it */
	CHECK((unlink(key) == 0) && (mkfifo(key, 0600) == 0));
	CHECK(!sesman_door_cert_usable(home));
	CHECK((unlink(key) == 0) && put(key, "key"));

	/* what may not be looked at: cannot be used, and cannot be ruled out (root may look) */
	if (geteuid() != 0)
	{
		CHECK(chmod(home, 0) == 0);
		CHECK(sesman_door_cert_possible(home) && !sesman_door_cert_usable(home));
		CHECK(chmod(home, 0700) == 0);
	}

	CHECK((unlink(crt) == 0) && (unlink(key) == 0));
	for (size_t x = sizeof(folders) / sizeof(folders[0]); x > 0; x--)
	{
		(void)snprintf(path, sizeof(path), "%s/%s", home, folders[x - 1]);
		CHECK(rmdir(path) == 0);
	}
	return true;
}

int TestSesmanDoorCert(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	const char* tmp = getenv("TMPDIR");
	char home[256];
	(void)snprintf(home, sizeof(home), "%s/TestSesmanDoorCert.XXXXXX", tmp ? tmp : "/tmp");
	if (!mkdtemp(home))
		return -1;
	const bool ok = run(home);
	(void)rmdir(home);
	return ok ? 0 : -1;
}
