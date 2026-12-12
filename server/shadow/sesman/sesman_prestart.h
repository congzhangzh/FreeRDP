/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The users whose shadow servers the session manager starts before any client (--prestart-file)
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_PRESTART_H
#define FREERDP_SERVER_SHADOW_SESMAN_PRESTART_H

/* A shadow server claims QUIC on the session manager's port with its first relayed connection.
 * Until then the session manager refuses QUIC and the client takes TCP: the first connection
 * after a boot or a shadow server's restart (an install) was TCP. The session manager makes that
 * first connection itself for the users in this file (the installer writes it, the doctor shows
 * it): one user name per line, '#' starts a comment. Only a user with a running desktop is
 * pre-started; none is ever started for it. */

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define SESMAN_PRESTART_FILE "/etc/freerdp/sesman/prestart"
#define SESMAN_PRESTART_NAME_MAX 32u
#define SESMAN_PRESTART_USERS_MAX 16u
/** the most of the file read; the rest is ignored */
#define SESMAN_PRESTART_FILE_MAX 4096u

	typedef struct
	{
		char name[SESMAN_PRESTART_USERS_MAX][SESMAN_PRESTART_NAME_MAX + 1];
		size_t count;
		size_t skipped; /**< lines that are no user name (logged by the caller) */
	} SesmanPrestartUsers;

	/** The users in text (len bytes): a name of [A-Za-z0-9._-], not starting with '-', at most
	 *  SESMAN_PRESTART_NAME_MAX; spaces around it and empty or '#' lines are fine; each once, at
	 *  most SESMAN_PRESTART_USERS_MAX, in the file's order. */
	void sesman_prestart_parse(const char* text, size_t len, SesmanPrestartUsers* users);

	/** The users in path; a missing file has none. @return false when it exists and cannot
	 *  be read */
	bool sesman_prestart_read(const char* path, SesmanPrestartUsers* users);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_PRESTART_H */
