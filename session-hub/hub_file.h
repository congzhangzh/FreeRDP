/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: its small files: one change at a time, and never half a file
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

#ifndef FREERDP_SESSION_HUB_FILE_H
#define FREERDP_SESSION_HUB_FILE_H

#include <stddef.h>
#include <stdio.h>

#define HUB_FILE_MAX 512

/** @return 0, or -1: too long */
int hub_file(char* out, size_t size, const char* folder, const char* name);

/** Waits until nobody else changes the files of this folder. @return to close, or -1 */
int hub_lock(const char* folder);

/** A new file takes the old one's name only when all of it is on the disk.
 * @param name gets the new file's own name, for hub_write_end() */
FILE* hub_write_begin(const char* folder, const char* what, char* name, size_t size);
/** @return 0, or -1: the old file stays */
int hub_write_end(FILE* f, const char* from, const char* folder, const char* what);

#endif /* FREERDP_SESSION_HUB_FILE_H */
