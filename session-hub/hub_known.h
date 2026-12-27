/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: what an app remembers of the computers it has been connected to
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

#ifndef FREERDP_SESSION_HUB_KNOWN_H
#define FREERDP_SESSION_HUB_KNOWN_H

#include "hub_register.h"

/* Two files in the app's folder:
 *
 *   known   a computer's ID and the fingerprint of its key as seen the first time
 *   names   a name the user connected by and the ID it led to the last time
 *
 * The key goes by the ID, so a new name asks nothing again. But then a name that somebody else has
 * now would look like a computer never seen before: `names` is there to notice it. */

/** @param key empty when this computer was never seen. @return 0, or -1: the file can't be read */
int hub_known_key(const char* folder, const char* id, char key[HUB_FINGERPRINT]);
/** @return 0, or -1: not written */
int hub_known_key_add(const char* folder, const char* id, const char* key);

/** @param id empty when this name was never used. @return 0, or -1: the file can't be read */
int hub_known_name(const char* folder, const char* name, char id[HUB_ID]);
/** @return 0, or -1: not written, all is as it was */
int hub_known_name_set(const char* folder, const char* name, const char* id);

#endif /* FREERDP_SESSION_HUB_KNOWN_H */
