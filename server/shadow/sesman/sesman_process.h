/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: a user's processes, and what a command says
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_PROCESS_H
#define FREERDP_SERVER_SHADOW_SESMAN_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* The process of the user that runs this program (its name as /proc/<pid>/status says, 15
 * characters at most), 0 without one. One that has ended and waits for its parent (a zombie) is
 * none, and so is one in a container (another PID namespace than that of proc): its desktop is not
 * this computer's. proc: NULL for "/proc" */
pid_t sesman_process_find(const char* proc, uid_t uid, const char* name);

/* Is that process still there, and still this program of this user? */
bool sesman_process_is(const char* proc, pid_t pid, uid_t uid, const char* name);

/* Runs a command and gives what it wrote to its standard output; one that takes longer than ms is
 * killed: false. Its exit status does not matter, its errors go nowhere */
bool sesman_process_output(char* const argv[], int ms, char* text, size_t size);

#endif /* FREERDP_SERVER_SHADOW_SESMAN_PROCESS_H */
