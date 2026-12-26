/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The client's line behind the session manager: the shadow server's side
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_LIFE_SHADOW_H
#define FREERDP_SERVER_SHADOW_SESMAN_LIFE_SHADOW_H

#include <freerdp/config.h>
#include <freerdp/server/shadow.h>

/* Built only with WITH_SHADOW_SESMAN_LIFE: the session manager and a static build, since what reads
 * a socket's signs of life is libfreerdp's own (libfreerdp/core/tcp.h). The protocol is in
 * sesman/sesman_life.h. */

/** Behind the session manager: takes its offer, before anything is read from the connection. Waits
 *  for the client's first byte, which the session manager already has. Client thread only. */
FREERDP_LOCAL void shadow_sesman_life_take(rdpShadowClient* client);

/** The client is logged in: asks for its socket, once. Client thread only. */
FREERDP_LOCAL void shadow_sesman_life_ask(rdpShadowClient* client);

/** As freerdp_get_life(), for the client behind the session manager. One thread at a time, and none
 *  while shadow_sesman_life_free() runs.
 *  @return FALSE while nothing is known: no session manager, an older one, no answer yet */
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL shadow_sesman_life_get(rdpShadowClient* client, UINT64* received, UINT64* acked,
                                          BOOL* waiting);

/** Closes what it holds of the client's connection */
FREERDP_LOCAL void shadow_sesman_life_free(rdpShadowClient* client);

#endif /* FREERDP_SERVER_SHADOW_SESMAN_LIFE_SHADOW_H */
