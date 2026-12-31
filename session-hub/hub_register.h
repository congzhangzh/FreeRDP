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

/* Three files in the hub's folder, for its own account only:
 *
 *   devices   fingerprint, app or computer, ID, name or -, and browser if the app is a web page
 *   ids       every ID ever given, and the fingerprint it belongs to; `remove` takes none out
 *   codes     SHA-256 of the code's secret, app or computer, until when (unix time), open or used,
 *             and browser if it is for a web page
 *
 * The running hub and the commands `invite` and `remove` work on the same files, one at a time (a
 * lock), and each change replaces the file as a whole. So the hub needs no second door for its
 * commands: it looks whether the file has changed.
 *
 * The hub gives every device an ID of nine digits, bound to its key: it works always and is never
 * given to another key. The name is for people: a device may have none, or change it.
 *
 * A code is the secret and the hub's fingerprint: a new device knows the right hub before it says
 * the secret, and the secret goes to that hub only. */

#define HUB_DEVICES 256
#define HUB_NAME_MAX 32
#define HUB_ID 10                         /* nine digits and the end */
#define HUB_LABEL_MAX (HUB_NAME_MAX + 16) /* office (482 913 007) */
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
	char id[HUB_ID];
	char name[HUB_NAME_MAX + 1]; /* empty: none */
	int browser;                 /* an app that is a web page; an older hub passes over it */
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
	HUB_JOINED_BARE, /* its host name is taken here: it is in, by its ID only */
	HUB_FAILED       /* a file can't be read or written */
} hubJoin;

/** What the device's user reads. */
const char* hub_join_words(hubJoin answer);

const char* hub_kind_word(hubKind kind);
hubKind hub_kind(const char* word);
/** A name has at least one letter: so it never looks like an ID. */
int hub_name_ok(const char* name);
/** An ID as people type it: with spaces, with hyphens or without. @return 0, or -1: this is none */
int hub_id_read(const char* text, char id[HUB_ID]);
/** How people read a device: "office (482 913 007)", or its ID alone. @return out */
const char* hub_label(const char* id, const char* name, char out[HUB_LABEL_MAX]);

/** A missing file is an empty list. @return 0, or -1: it can't be read, or a line in it is wrong */
int hub_devices_read(const char* folder, hubDevices* devices);
const hubDevice* hub_devices_key(const hubDevices* devices, const char* fingerprint);
/** Large and small letters are the same name. */
const hubDevice* hub_devices_name(const hubDevices* devices, const char* name);
/** By its ID or its name. */
const hubDevice* hub_devices_find(const hubDevices* devices, const char* text);

/** Makes a code for one device of this kind, good for HUB_CODE_TIME. */
int hub_invite(const char* folder, hubKind kind, time_t now, char code[HUB_CODE_MAX]);
/** The same for a browser. */
int hub_invite_browser(const char* folder, time_t now, char code[HUB_CODE_MAX]);
/** May browsers ask? Yes while one is on the list, or a code for one is still known. */
int hub_browsers(const char* folder, const hubDevices* devices, time_t now);
/** @return 0, or -1: this is no code */
int hub_code_split(const char* code, char secret[HUB_SECRET_MAX],
                   char fingerprint[HUB_FINGERPRINT]);
/** Is there a code for which an unknown key must be listened to? */
int hub_invited(const char* folder, time_t now);

/** A key that is on the list already joins again as it was, with whatever code: its first answer
 * may have been lost.
 * @param dev in: fingerprint, kind and the wanted name, or none; out: as it stands on the list
 * @param host the name is only the device's host name: when it is taken the device joins without */
hubJoin hub_join(const char* folder, hubDevice* dev, int host, const char* secret, time_t now);
/** Another name for this device, or none.
 * @return HUB_JOINED, HUB_NAME_BAD, HUB_NAME_TAKEN or HUB_FAILED (also: it is not on the list) */
hubJoin hub_rename(const char* folder, const char* fingerprint, const char* name);
/** app, computer or browser, as people read it */
const char* hub_device_word(const hubDevice* dev);
/** @param text its ID or its name. @return 0; 1: no such device; -1: a file can't be read or
 * written */
int hub_remove(const char* folder, const char* text);

#endif /* FREERDP_SESSION_HUB_REGISTER_H */
