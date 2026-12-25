/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: a brake for shadow servers that end at their start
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_BRAKE_H
#define FREERDP_SERVER_SHADOW_SESMAN_BRAKE_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

/* Whoever connects names a user and has not logged in yet. When that user's shadow server ends at
 * its start, each connection would start the next one at once. So one connection per user starts a
 * server at a time, and after a failed start the next one waits: 1 s, 2, 4, 8, then 10.
 *
 * What the connections' processes share is a file per user, <dir>/start-<uid>: how many starts in a
 * row failed and when the last one did (CLOCK_MONOTONIC: a changed time of day makes nobody wait).
 * Its lock (flock) goes away with its process. A server that runs is reached without it. Without
 * the file or its lock there is no brake. */
typedef struct
{
	int fd;          /* -1: no brake */
	bool locked;     /* this connection may start a server */
	uint64_t opened; /* ms */
	unsigned failed; /* starts in a row, as of the lock */
	uint64_t last;   /* when the last one failed, ms */
} SesmanBrake;

typedef enum
{
	SESMAN_BRAKE_GO,     /* start a server now */
	SESMAN_BRAKE_WAIT,   /* another connection starts one, or it is too early */
	SESMAN_BRAKE_FAILED, /* another connection's start failed while this one waited */
} SesmanBrakeState;

/* ms since some point, the same in each process */
uint64_t sesman_brake_now(void);

/* How long after a failed start the next one waits, ms */
unsigned sesman_brake_delay(unsigned failed);

/* dir belongs to us and nobody else can write to it */
void sesman_brake_open(SesmanBrake* brake, const char* dir, uid_t uid);

/* Never blocks: ask again after a look for the socket */
SesmanBrakeState sesman_brake_state(SesmanBrake* brake);

/* The start this connection was let to do: the server ended before its socket was there, or it
 * is up. Nothing else counts (an old server that is not gone yet, for one) */
void sesman_brake_result(SesmanBrake* brake, bool good);

void sesman_brake_close(SesmanBrake* brake);

#endif /* FREERDP_SERVER_SHADOW_SESMAN_BRAKE_H */
