/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: is the shadow server behind a connection still there?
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_PEER_H
#define FREERDP_SERVER_SHADOW_SESMAN_PEER_H

#include <sys/types.h>

/* The shadow server is not the session manager's child (systemd-run starts it in the user's
 * manager): no SIGCHLD, no exit status. Its process is found by the socket's peer (SO_PEERCRED).
 *
 * A crashed one does not close its sockets at once: with a core_pattern pipe and
 * kernel.core_pipe_limit set (systemd's 50-coredump.conf), the kernel keeps the process, and
 * every file it has open, until the dump's helper is done; a helper that hangs holds it until
 * systemd stops the helper (systemd-coredump@.service RuntimeMaxSec=5min). Its clients see
 * nothing: no byte, no end. /proc/<pid>/status says so (CoreDumping: 1, Linux 4.15). */
typedef enum
{
	SESMAN_PEER_RUNNING,
	SESMAN_PEER_DUMPING, /* crashed, its core dump is being written */
	SESMAN_PEER_GONE     /* exited, or a zombie */
} SesmanPeerState;

/* From the text of /proc/<pid>/status; nullptr: GONE */
SesmanPeerState sesman_peer_parse(const char* status);

/* Reads <proc>/<pid>/status (proc: nullptr for "/proc"); a process with none is GONE */
SesmanPeerState sesman_peer_state(const char* proc, pid_t pid);

/* The word for a log line: "running", "writing a core dump", "gone" */
const char* sesman_peer_name(SesmanPeerState state);

#endif /* FREERDP_SERVER_SHADOW_SESMAN_PEER_H */
