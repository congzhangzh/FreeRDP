/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A knock: is the server there? Asked beside a connection that is lost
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

#ifndef FREERDP_LIB_CORE_KNOCK_H
#define FREERDP_LIB_CORE_KNOCK_H

#include <winpr/winsock.h>

#include <freerdp/api.h>
#include <freerdp/freerdp.h>

/* getaddrinfo(), or what a test puts in its place */
typedef int (*pKnockLookup)(const char* host, const char* service, const struct addrinfo* hints,
                            struct addrinfo** addrs);

WINPR_ATTR_MALLOC(freerdp_knock_free, 1)
WINPR_ATTR_NODISCARD
FREERDP_LOCAL rdpKnock* knock_new(const rdpSettings* settings, pKnockLookup lookup);

#endif /* FREERDP_LIB_CORE_KNOCK_H */
