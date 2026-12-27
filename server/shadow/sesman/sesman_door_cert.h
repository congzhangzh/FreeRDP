/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: whether an account has a shadow server's certificate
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_DOOR_CERT_H
#define FREERDP_SERVER_SHADOW_SESMAN_DOOR_CERT_H

#include <stdbool.h>

/* For the session manager's decision whether a server may wait at the door (sesman_door_rules.h).
 * Only looked at, nothing is made. A process of its own does it: a home may be on a disk that does
 * not answer. */

/** As the user: whether the certificate and its key in this home are there, not empty and readable.
 *  Whether they belong together the server itself looks at, before it serves anybody. */
bool sesman_door_cert_usable(const char* home);

/** Whether an account with this home has served here: a certificate is there, or cannot be ruled
 *  out (a home nobody but its owner may look into). */
bool sesman_door_cert_possible(const char* home);

#endif /* FREERDP_SERVER_SHADOW_SESMAN_DOOR_CERT_H */
