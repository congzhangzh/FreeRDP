/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman's test: a server is started and held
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

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../sesman_start.h"

/* what systemd-run --wait (systemd 262) writes */
#define UNIT \
	"Running as unit: freerdp-sesman-shadow-gnome.service; invocation ID: eb020e7f1a734638\n"
#define OVER                                                              \
	"          Finished with result: exit-code\n"                         \
	"Main processes terminated with: code=exited, status=255/EXCEPTION\n" \
	"               Service runtime: 46ms\n"
#define THERE                                                                               \
	"Failed to start transient service unit: Unit freerdp-sesman-shadow-gnome.service was " \
	"already "                                                                              \
	"loaded or has a fragment file.\n"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return false;                                                    \
		}                                                                    \
	} while (0)

/* the server's socket is there once this file is */
static int connect_file(void* context)
{
	return open((const char*)context, O_RDONLY | O_CLOEXEC);
}

static bool nothing_left(void)
{
	return (waitpid(-1, NULL, WNOHANG) < 0) && (errno == ECHILD);
}

static int hold(const char* script, const char* file, int seconds, SesmanBrake* brake,
                SesmanStart* start, char* reason, size_t size)
{
	char* argv[] = { "sh", "-c", (char*)script, "sh", (char*)file, NULL };
	return sesman_start_hold(argv, connect_file, (void*)file, seconds, brake, start, reason, size);
}

static bool run(const char* dir)
{
	char file[300];
	char reason[256] = { 0 };
	SesmanStart start;
	SesmanBrake none = { .fd = -1 };
	(void)snprintf(file, sizeof(file), "%s/socket", dir);

	/* it comes up: held until the caller ends it, the server's end is seen */
	int fd = hold("printf '" UNIT "'; sleep 0.3; : > \"$1\"; exec sleep 60", file, 10, &none,
	              &start, reason, sizeof(reason));
	CHECK(fd >= 0);
	close(fd);
	CHECK(sesman_start_state(&start, 100) == SESMAN_START_RUNS);
	CHECK((start.pid > 0) && (kill(start.pid, 0) == 0));
	sesman_start_free(&start);
	CHECK(nothing_left());

	/* a socket is there before ours is started: not ours, nothing is started */
	fd = hold("echo x > \"$1.no\"; exec sleep 60", file, 10, &none, &start, reason, sizeof(reason));
	CHECK((fd < 0) && nothing_left());
	CHECK(strcmp(reason, "another connection has started one") == 0);
	char no[320];
	(void)snprintf(no, sizeof(no), "%s.no", file);
	CHECK(access(no, F_OK) != 0);
	CHECK(unlink(file) == 0);

	/* the last server's unit is not gone yet: asked again */
	fd = hold("[ -e \"$1.2\" ] || { : > \"$1.2\"; printf '" THERE
	          "'; exit 1; }; : > \"$1\"; printf '" UNIT "'; exec sleep 60",
	          file, 10, &none, &start, reason, sizeof(reason));
	CHECK(fd >= 0);
	close(fd);
	sesman_start_free(&start);
	CHECK(unlink(file) == 0);
	(void)snprintf(no, sizeof(no), "%s.2", file);
	CHECK(unlink(no) == 0);

	/* it ends at its start: no server, the reason, and the next connection may start one at once */
	SesmanBrake brake;
	sesman_brake_open(&brake, dir, getuid());
	fd = hold("printf '" UNIT OVER "'; exit 255", file, 10, &brake, &start, reason, sizeof(reason));
	CHECK((fd < 0) && nothing_left());
	CHECK(strcmp(reason, "code=exited, status=255/EXCEPTION") == 0);
	sesman_brake_close(&brake);
	sesman_brake_open(&brake, dir, getuid());
	CHECK(sesman_brake_state(&brake) == SESMAN_BRAKE_GO);

	/* another connection starts one meanwhile: this one starts none */
	SesmanBrake second;
	sesman_brake_open(&second, dir, getuid());
	fd = hold("exec sleep 60", file, 1, &second, &start, reason, sizeof(reason));
	CHECK((fd < 0) && nothing_left());
	sesman_brake_close(&second);
	sesman_brake_close(&brake);
	return true;
}

int TestSesmanHold(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	const char* tmp = getenv("TMPDIR");
	char dir[256];
	(void)snprintf(dir, sizeof(dir), "%s/TestSesmanHold.XXXXXX", tmp ? tmp : "/tmp");
	if (!mkdtemp(dir))
		return -1;
	const bool ok = run(dir);
	char* const clean[] = { "rm", "-rf", dir, NULL };
	const pid_t pid = fork();
	if (pid == 0)
	{
		(void)execvp(clean[0], clean);
		_exit(127);
	}
	if (pid > 0)
		(void)waitpid(pid, NULL, 0);
	return ok ? 0 : -1;
}
