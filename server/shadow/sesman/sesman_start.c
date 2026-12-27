/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: start a user's shadow server and wait for its socket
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

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "sesman_start.h"

#define STARTED "Running as unit"
#define FINISHED "Finished with result: "
#define TERMINATED "Main processes terminated with: "

#define LOOK_MS 250       /* for the socket */
#define TRY_AGAIN_MS 1000 /* to start a server when the last one was not gone yet */
#define UNIT_LOOK_MS 1000 /* for the server's unit */
#define UNIT_SAID_MS 5000 /* for systemd-run to say that it started one */
#define DESKTOP_GOES_MS 500 /* for the desktop, after its server */
#define DESKTOP_LOOK_MS 50

static uint64_t now_ms(void)
{
	struct timespec ts = { 0 };
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000u) + ((uint64_t)ts.tv_nsec / 1000000u);
}

SesmanStartState sesman_start_parse(const char* text)
{
	if (!strstr(text, STARTED))
		return SESMAN_START_NOT_STARTED;
	return strstr(text, FINISHED) ? SESMAN_START_ENDED : SESMAN_START_UNKNOWN;
}

void sesman_start_reason(const char* text, char* reason, size_t size)
{
	const char* from = strstr(text, TERMINATED);
	if (from)
		from += strlen(TERMINATED);
	else
	{
		from = strstr(text, FINISHED);
		from = from ? from + strlen(FINISHED) : text;
	}
	(void)snprintf(reason, size, "%.*s", (int)strcspn(from, "\n"), from);
}

SesmanUnitState sesman_unit_parse(const char* text)
{
	static const struct
	{
		const char* word;
		SesmanUnitState state;
	} words[] = { { "active", SESMAN_UNIT_THERE },       { "activating", SESMAN_UNIT_THERE },
		          { "deactivating", SESMAN_UNIT_THERE }, { "reloading", SESMAN_UNIT_THERE },
		          { "inactive", SESMAN_UNIT_GONE },      { "failed", SESMAN_UNIT_GONE } };
	const size_t length = strcspn(text, "\n");
	for (size_t x = 0; x < sizeof(words) / sizeof(words[0]); x++)
	{
		if ((length == strlen(words[x].word)) && (strncmp(text, words[x].word, length) == 0))
			return words[x].state;
	}
	return SESMAN_UNIT_UNKNOWN;
}

bool sesman_start_run(SesmanStart* start, char* const argv[])
{
	*start = (SesmanStart){ .out = -1, .state = SESMAN_START_NOT_STARTED };

	int fds[2];
	if (pipe2(fds, O_CLOEXEC) < 0)
		return false;
	const pid_t pid = fork();
	if (pid < 0)
	{
		close(fds[0]);
		close(fds[1]);
		return false;
	}
	if (pid == 0)
	{
		if ((dup2(fds[1], STDOUT_FILENO) < 0) || (dup2(fds[1], STDERR_FILENO) < 0))
			_exit(127);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(fds[1]);
	(void)fcntl(fds[0], F_SETFL, O_NONBLOCK);
	start->pid = pid;
	start->out = fds[0];
	start->state = SESMAN_START_RUNS;
	return true;
}

/* takes what systemd-run wrote; what does not fit is dropped */
static void take_text(SesmanStart* start)
{
	char more[512];
	while (start->out >= 0)
	{
		const ssize_t n = read(start->out, more, sizeof(more));
		if (n > 0)
		{
			const size_t room = sizeof(start->text) - 1 - start->length;
			const size_t take = ((size_t)n < room) ? (size_t)n : room;
			memcpy(start->text + start->length, more, take);
			start->length += take;
			start->text[start->length] = '\0';
		}
		else if ((n == 0) || ((errno != EAGAIN) && (errno != EINTR)))
		{
			close(start->out);
			start->out = -1;
		}
		else if (errno == EAGAIN)
			break;
	}
}

SesmanStartState sesman_start_state(SesmanStart* start, int ms)
{
	const uint64_t end = now_ms() + (uint64_t)ms;
	while (start->state == SESMAN_START_RUNS)
	{
		const pid_t gone = waitpid(start->pid, NULL, WNOHANG);
		/* after the look at the process: all it wrote is in the pipe once it is gone */
		take_text(start);
		if ((gone == start->pid) || ((gone < 0) && (errno != EINTR)))
		{
			start->pid = 0;
			start->state = sesman_start_parse(start->text);
			break;
		}

		const uint64_t now = now_ms();
		if (now >= end)
			break;
		/* its text wakes us, its end closes the pipe; without a pipe, a short sleep */
		struct pollfd p = { .fd = start->out, .events = POLLIN };
		const int left = (int)(end - now);
		(void)poll(&p, 1, (start->out >= 0) ? left : ((left < 10) ? left : 10));
	}
	return start->state;
}

void sesman_start_free(SesmanStart* start)
{
	if (start->pid > 0)
	{
		(void)kill(start->pid, SIGTERM);
		while ((waitpid(start->pid, NULL, 0) < 0) && (errno == EINTR))
			;
	}
	if (start->out >= 0)
		close(start->out);
	*start = (SesmanStart){ .out = -1, .state = SESMAN_START_NOT_STARTED };
}

static void sleep_ms(unsigned ms)
{
	struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L };
	(void)nanosleep(&ts, NULL);
}

static bool desktop_gone(const SesmanStartWatch* watch)
{
	return watch && watch->desktop && !watch->desktop(watch->context);
}

/* The server for it is over: does the desktop end? It lets go of the bus, which ends a server that
 * starts, a moment before its process is gone */
static bool desktop_goes(const SesmanStartWatch* watch)
{
	if (!watch || !watch->desktop)
		return false;
	const uint64_t end = now_ms() + DESKTOP_GOES_MS;
	while (!desktop_gone(watch))
	{
		if (now_ms() >= end)
			return false;
		sleep_ms(DESKTOP_LOOK_MS);
	}
	return true;
}

static bool unit_gone(const SesmanStartWatch* watch)
{
	return watch && watch->unit && (watch->unit(watch->context) == SESMAN_UNIT_GONE);
}

int sesman_start_wait(char* const argv[], SesmanStartConnect connect, void* context, int seconds,
                      SesmanBrake* brake, char* reason, size_t size)
{
	return sesman_start_watch(argv, connect, context, NULL, seconds, brake, reason, size);
}

int sesman_start_watch(char* const argv[], SesmanStartConnect connect, void* context,
                       const SesmanStartWatch* watch, int seconds, SesmanBrake* brake, char* reason,
                       size_t size)
{
	SesmanStart start = { .out = -1, .state = SESMAN_START_NOT_STARTED };
	const uint64_t end = now_ms() + ((uint64_t)seconds * 1000u);
	uint64_t tried = 0;
	uint64_t looked = 0;
	int fd = -1;

	(void)snprintf(reason, size, "not started");
	while (now_ms() < end)
	{
		if (desktop_gone(watch))
		{
			fd = SESMAN_START_NO_DESKTOP;
			break;
		}
		/* a client told that the server stops is back before its old unit is gone, and nothing
		 * else starts the new one: asked again each second */
		if ((start.state == SESMAN_START_NOT_STARTED) &&
		    ((tried == 0) || (now_ms() - tried >= TRY_AGAIN_MS)))
		{
			const SesmanBrakeState may = sesman_brake_state(brake);
			/* also when it may start one: whoever had the lock before may have done it */
			fd = connect(context);
			if (fd >= 0)
				break;
			if (may == SESMAN_BRAKE_FAILED)
			{
				(void)snprintf(reason, size, "it ended at its start for another connection");
				break;
			}
			if (may == SESMAN_BRAKE_WAIT)
			{
				sleep_ms(LOOK_MS);
				continue;
			}
			sesman_start_free(&start);
			tried = now_ms();
			looked = tried;
			if (!sesman_start_run(&start, argv))
				(void)snprintf(reason, size, "cannot run %s: %s", argv[0], strerror(errno));
		}

		SesmanStartState state = sesman_start_state(&start, LOOK_MS);
		/* the socket is looked at after the state: another connection may have started a server
		 * while ours ended */
		fd = connect(context);
		if (fd >= 0)
		{
			if (state == SESMAN_START_RUNS)
				sesman_brake_result(brake, true);
			break;
		}
		bool silent = false; /* it is over, and systemd-run does not say so */
		if (((state == SESMAN_START_RUNS) || (state == SESMAN_START_UNKNOWN)) &&
		    (now_ms() - looked >= UNIT_LOOK_MS))
		{
			looked = now_ms();
			/* before systemd-run says that it started the unit there may be none yet */
			const bool said = sesman_start_parse(start.text) != SESMAN_START_NOT_STARTED;
			if ((said || (looked - tried >= UNIT_SAID_MS)) && unit_gone(watch))
			{
				if (said)
				{
					/* it may have been about to say how */
					state = sesman_start_state(&start, 0);
					silent = state != SESMAN_START_ENDED;
					state = SESMAN_START_ENDED;
				}
				else
				{
					sesman_start_free(&start);
					state = start.state;
				}
			}
		}
		if (state == SESMAN_START_ENDED)
		{
			/* a server whose desktop went is no server that cannot start: before it counts */
			if (desktop_goes(watch))
			{
				fd = SESMAN_START_NO_DESKTOP;
				break;
			}
			sesman_brake_result(brake, false);
			if (silent)
				(void)snprintf(reason, size, "its unit is over");
			else
				sesman_start_reason(start.text, reason, size);
			break;
		}
		if (state == SESMAN_START_NOT_STARTED)
		{
			if (start.text[0])
				sesman_start_reason(start.text, reason, size);
			sleep_ms(LOOK_MS);
		}
		else
		{
			(void)snprintf(reason, size, "no answer within %d s", seconds);
			if (state == SESMAN_START_UNKNOWN)
				sleep_ms(LOOK_MS);
		}
	}
	if (fd == SESMAN_START_NO_DESKTOP)
	{
		(void)snprintf(reason, size, "its desktop has ended");
		const SesmanStartState said = sesman_start_parse(start.text);
		if (watch->stop && (said != SESMAN_START_NOT_STARTED) && (said != SESMAN_START_ENDED))
			watch->stop(watch->context);
	}
	sesman_start_free(&start);
	return fd;
}

int sesman_start_hold(char* const argv[], SesmanStartConnect connect, void* context, int seconds,
                      SesmanBrake* brake, SesmanStart* start, char* reason, size_t size)
{
	const uint64_t end = now_ms() + ((uint64_t)seconds * 1000u);
	uint64_t tried = 0;
	*start = (SesmanStart){ .out = -1, .state = SESMAN_START_NOT_STARTED };

	(void)snprintf(reason, size, "not started");
	while (now_ms() < end)
	{
		if (start->state == SESMAN_START_NOT_STARTED)
		{
			const SesmanBrakeState may = sesman_brake_state(brake);
			/* before ours is started: whose socket this is, it is not ours */
			const int other = connect(context);
			if (other >= 0)
			{
				close(other);
				(void)snprintf(reason, size, "another connection has started one");
				break;
			}
			if (may == SESMAN_BRAKE_FAILED)
			{
				(void)snprintf(reason, size, "it ended at its start for another connection");
				break;
			}
			if ((may == SESMAN_BRAKE_WAIT) || ((tried != 0) && (now_ms() - tried < TRY_AGAIN_MS)))
			{
				sleep_ms(LOOK_MS);
				continue;
			}
			sesman_start_free(start);
			tried = now_ms();
			if (!sesman_start_run(start, argv))
				(void)snprintf(reason, size, "cannot run %s: %s", argv[0], strerror(errno));
		}

		const SesmanStartState state = sesman_start_state(start, LOOK_MS);
		if (state == SESMAN_START_RUNS)
		{
			(void)snprintf(reason, size, "no answer within %d s", seconds);
			const int fd = connect(context);
			if (fd >= 0)
			{
				sesman_brake_result(brake, true);
				return fd;
			}
			continue;
		}
		if (start->text[0])
			sesman_start_reason(start->text, reason, size);
		/* over, or not held any more */
		if (state != SESMAN_START_NOT_STARTED)
			break;
	}
	sesman_start_free(start);
	return -1;
}
