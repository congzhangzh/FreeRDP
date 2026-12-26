/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: a desktop without a graphics card, whose value of LP_NUM_THREADS counts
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

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../sesman_llvmpipe.h"
#include "../sesman_process.h"

/* what the desktop gets, after everything else the shell says */
#define DESKTOP "exec /bin/sh -c 'echo \"desktop:${LP_NUM_THREADS-none}\"'"

static char dir[] = "/tmp/TestSesmanLlvmpipe.XXXXXX";
static char tool[128];
static char files[128];

/* a program that answers this, or fails */
static bool program(const char* path, const char* args, const char* text)
{
	FILE* file = fopen(path, "w");
	if (!file)
		return false;
	(void)fprintf(file, "#!/bin/sh\n");
	if (text)
		(void)fprintf(file, "[ \"$*\" = '%s' ] && printf '%s'\n", args, text);
	else
		(void)fprintf(file, "echo 'Failed' >&2; exit 1\n");
	return (fclose(file) == 0) && (chmod(path, 0755) == 0);
}

/* env: the environment, conf: what the user's files say, text: what their manager says */
static bool starts(const char* what, const char* env, const char* conf, const char* text,
                   const char* desktop, const char* said)
{
	char* argv[] = { "/bin/sh", "-c", SESMAN_LLVMPIPE_SHELL_FILES("test-files") DESKTOP, NULL };
	char out[512] = { 0 };

	if (!program(tool, "--user show-environment", text) || !program(files, "", conf))
		return false;
	if (env)
		(void)setenv("LP_NUM_THREADS", env, 1);
	else
		(void)unsetenv("LP_NUM_THREADS");
	const bool ran = sesman_process_output(argv, 10000, out, sizeof(out));
	(void)unsetenv("LP_NUM_THREADS");

	/* one line about it, then the desktop */
	const char* line = strchr(out, '\n');
	const bool ok = ran && line && (strcmp(line + 1, desktop) == 0) && strstr(out, said) &&
	                (strstr(out, said) < line);
	if (!ok)
		(void)fprintf(stderr, "%s: failed: %s\n", what, out);
	return ok;
}

int TestSesmanLlvmpipe(int argc, char* argv[])
{
	(void)argc;
	(void)argv;

	/* systemd-run would fill it in itself, with nothing */
	if (strstr(SESMAN_LLVMPIPE_SHELL, "${"))
		return -1;
	if (!mkdtemp(dir))
		return -1;
	(void)snprintf(tool, sizeof(tool), "%s/systemctl", dir);
	(void)snprintf(files, sizeof(files), "%s/test-files", dir);
	const char* path = getenv("PATH");
	char with[4096];
	(void)snprintf(with, sizeof(with), "%s:%s", dir, path ? path : "/usr/bin:/bin");
	(void)setenv("PATH", with, 1);

	bool ok = true;
	const char* ours = "(LP_NUM_THREADS=0)";
	ok = starts("nobody set it", NULL, "", "LANG=C\\nXLP_NUM_THREADS=3\\n", "desktop:0\n", ours) &&
	     ok;
	ok = starts("no manager, no files", NULL, NULL, NULL, "desktop:0\n", ours) && ok;
	ok =
	    starts("environment", "4", "", "LANG=C\\n", "desktop:4\n", "LP_NUM_THREADS=4 is set") && ok;
	ok =
	    starts("set to nothing", "", "", "LANG=C\\n", "desktop:\n", "LP_NUM_THREADS= is set") && ok;
	ok = starts("manager", NULL, "", "LP_NUM_THREADS=6\\n", "desktop:6\n",
	            "LP_NUM_THREADS=6 is set") &&
	     ok;
	/* the manager still has the last desktop's value, the user has written a file since */
	ok = starts("files", NULL, "A=1\\nLP_NUM_THREADS=8\\n", "LP_NUM_THREADS=0\\n", "desktop:8\n",
	            "LP_NUM_THREADS=8 is set") &&
	     ok;
	ok = starts("all", "2", "LP_NUM_THREADS=8\\n", "LP_NUM_THREADS=6\\n", "desktop:2\n",
	            "LP_NUM_THREADS=2 is set") &&
	     ok;

	(void)unlink(tool);
	(void)unlink(files);
	(void)rmdir(dir);
	return ok ? 0 : -1;
}
