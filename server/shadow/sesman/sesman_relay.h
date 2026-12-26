/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: copy a connection's bytes between the client and its shadow server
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_RELAY_H
#define FREERDP_SERVER_SHADOW_SESMAN_RELAY_H

#include <sys/types.h>

/* printf-like, one line without its end */
typedef void (*SesmanRelayLog)(const char* fmt, ...);

/* Copies the bytes between the client and the shadow server, whose process is peer (0: unknown),
 * until one of them ends. Both sockets stay the caller's, who closes them. Once per process: its
 * buffers are static. */
void sesman_relay(int client, int shadow, pid_t peer, SesmanRelayLog log);

/* The same, and once the shadow server asks for it on life (sesman_life.h; -1: nothing was
 * offered), it gets a descriptor of the client's socket, when it runs as uid. The client's
 * connection is then shut down before this returns. Closes life. */
void sesman_relay_life(int client, int shadow, pid_t peer, int life, uid_t uid, SesmanRelayLog log);

#endif
