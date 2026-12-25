/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: the register: who is in the circle, and the codes that let a device in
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

#ifndef FREERDP_SESSION_HUB_REGISTER_H
#define FREERDP_SESSION_HUB_REGISTER_H

#include <stddef.h>
#include <time.h>

#include "hub_line.h"

/* Two files in the hub's folder, for its own account only:
 *
 *   devices   fingerprint, app or computer, name
 *   codes     SHA-256 of the code's secret, app or computer, until when (unix time), open or used
 *
 * The running hub and the commands `invite` and `remove` work on the same files, one at a time (a
 * lock), and each change replaces the file as a whole. So the hub needs no second door for its
 * commands: it looks whether the file has changed.
 *
 * A code is the secret and the hub's fingerprint: a new device knows the right hub before it says
 * the secret, and the secret goes to that hub only. */

#define HUB_DEVICES 256
#define HUB_NAME_MAX 32
#define HUB_CODES 64
#define HUB_CODE_TIME (10 * 60)
#define HUB_CODE_KEPT (24 * 60 * 60) /* so long the hub can still say "used" or "too old" */
#define HUB_SECRET_MAX 33            /* 16 bytes in hex, and the end */
#define HUB_CODE_MAX (HUB_SECRET_MAX + HUB_FINGERPRINT - 1)

typedef enum
{
	HUB_NONE,
	HUB_APP,
	HUB_COMPUTER
} hubKind;

typedef struct
{
	char fingerprint[HUB_FINGERPRINT];
	hubKind kind;
	char name[HUB_NAME_MAX + 1];
} hubDevice;

typedef struct
{
	hubDevice list[HUB_DEVICES];
	size_t count;
} hubDevices;

typedef enum
{
	HUB_JOINED,
	HUB_CODE_UNKNOWN,
	HUB_CODE_USED,
	HUB_CODE_OLD,
	HUB_CODE_KIND, /* the code is for the other kind of device */
	HUB_NAME_BAD,
	HUB_NAME_TAKEN, /* the code stays good: ask again with another name */
	HUB_FULL,
	HUB_FAILED /* a file can't be read or written */
} hubJoin;

/** What the device's user reads. */
const char* hub_join_words(hubJoin answer);

const char* hub_kind_word(hubKind kind);
hubKind hub_kind(const char* word);
int hub_name_ok(const char* name);

/** A missing file is an empty list. @return 0, or -1: it can't be read, or a line in it is wrong */
int hub_devices_read(const char* folder, hubDevices* devices);
const hubDevice* hub_devices_key(const hubDevices* devices, const char* fingerprint);
/** Large and small letters are the same name. */
const hubDevice* hub_devices_name(const hubDevices* devices, const char* name);

/** Makes a code for one device of this kind, good for HUB_CODE_TIME. */
int hub_invite(const char* folder, hubKind kind, time_t now, char code[HUB_CODE_MAX]);
/** @return 0, or -1: this is no code */
int hub_code_split(const char* code, char secret[HUB_SECRET_MAX],
                   char fingerprint[HUB_FINGERPRINT]);
/** Is there a code for which an unknown key must be listened to? */
int hub_invited(const char* folder, time_t now);

/** A key that is on the list already joins again under its old name (name is filled in), with
 * whatever code: its first answer may have been lost. */
hubJoin hub_join(const char* folder, const char* fingerprint, hubKind kind,
                 char name[HUB_NAME_MAX + 1], const char* secret, time_t now);
/** @return 0; 1: no such name; -1: a file can't be read or written */
int hub_remove(const char* folder, const char* name);

#endif /* FREERDP_SESSION_HUB_REGISTER_H */
