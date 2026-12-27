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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_START_H
#define FREERDP_SERVER_SHADOW_SESMAN_START_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "sesman_brake.h"

/* The shadow server runs in the user's own systemd manager, not as our child, so its end was not
 * seen: a server that could not start left the client waiting until the time was over. "systemd-run
 * --wait" stays as long as the unit runs and says how it ended. Its text tells apart:
 *
 *   "Running as unit: ..."       the unit was started. Without it systemd-run could not start one
 *                                (the last one is not gone yet): to be tried again;
 *   "Finished with result: ..."  the unit is over, the server and all it started: a server that
 *                                hands over to another process of its unit has not ended;
 *   neither at its end           systemd-run lost its connection, or writes something else one day:
 *                                nothing is known, so the wait for the socket goes on. */
typedef enum
{
	SESMAN_START_RUNS,        /* systemd-run runs: the unit starts or is up */
	SESMAN_START_NOT_STARTED, /* no unit was started */
	SESMAN_START_ENDED,       /* the unit was started and is over */
	SESMAN_START_UNKNOWN      /* systemd-run is gone, the unit may be up */
} SesmanStartState;

typedef struct
{
	pid_t pid; /* systemd-run --wait, 0 without one */
	int out;   /* what it writes, -1 without one */
	char text[2048];
	size_t length;
	SesmanStartState state;
} SesmanStart;

/* What systemd-run's text says once it is gone */
SesmanStartState sesman_start_parse(const char* text);

/* How the server ended, from that text, for a log line: "code=exited, status=255/EXCEPTION";
 * systemd-run's first line when it says no such thing */
void sesman_start_reason(const char* text, char* reason, size_t size);

/* Runs argv, a "systemd-run --wait" without --quiet, and returns at once */
bool sesman_start_run(SesmanStart* start, char* const argv[]);

/* Its state now, waited for up to ms while it is SESMAN_START_RUNS */
SesmanStartState sesman_start_state(SesmanStart* start, int ms);

/* Ends systemd-run, never the unit */
void sesman_start_free(SesmanStart* start);

/* The server's socket or -1 */
typedef int (*SesmanStartConnect)(void* context);

/* Starts the server with argv and waits up to seconds until connect gives its socket; -1 when the
 * time is over or, at once, when the server has ended before. reason says why. The brake says when
 * a server may be started, and learns how that went. */
int sesman_start_wait(char* const argv[], SesmanStartConnect connect, void* context, int seconds,
                      SesmanBrake* brake, char* reason, size_t size);

/* What "systemctl is-active" writes about the unit */
typedef enum
{
	SESMAN_UNIT_UNKNOWN, /* the user's systemd manager did not say */
	SESMAN_UNIT_THERE,
	SESMAN_UNIT_GONE
} SesmanUnitState;

SesmanUnitState sesman_unit_parse(const char* text);

/* What is looked at while a server starts; each may be NULL, context goes to both */
typedef struct
{
	/* Is the desktop still there that the server is for? One that was logged off still has its
	 * processes for a moment: a server started for it has nothing to share. Often: a cheap look */
	bool (*desktop)(void* context);
	/* The server's unit, asked for once a second: "systemd-run --wait" does not say that the unit
	 * is over when it is cut off from the user's bus, which GNOME restarts as it ends */
	SesmanUnitState (*unit)(void* context);
	/* The desktop is gone and a server for it was started here: ends it, without waiting. Called
	 * while the brake still keeps every other connection from starting one */
	void (*stop)(void* context);
	void* context;
} SesmanStartWatch;

#define SESMAN_START_NO_DESKTOP (-2)

/* sesman_start_wait() with a watch. SESMAN_START_NO_DESKTOP, at once, when the desktop is gone;
 * that is no failed start. With a desktop to look at, a server that has ended is a failed start
 * only when the desktop is still there 0.5 s later */
int sesman_start_watch(char* const argv[], SesmanStartConnect connect, void* context,
                       const SesmanStartWatch* watch, int seconds, SesmanBrake* brake, char* reason,
                       size_t size);

/* Starts a server that nobody asked for yet (sesman_door.h) and gives its socket with start still
 * running: its systemd-run keeps the user's systemd manager up. The caller ends start.
 * -1, with nothing of start left: no server, or another connection starts or has started one,
 * which goes first. A server that ends at its start does not count for the brake: a client that
 * comes right after it is not to wait or be refused for it. */
int sesman_start_hold(char* const argv[], SesmanStartConnect connect, void* context, int seconds,
                      SesmanBrake* brake, SesmanStart* start, char* reason, size_t size);

#endif /* FREERDP_SERVER_SHADOW_SESMAN_START_H */
