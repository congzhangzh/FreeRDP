/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: the key of the stateless resets of RDP over QUIC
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_KEY_H
#define FREERDP_SERVER_SHADOW_SESMAN_KEY_H

/* When a user's shadow server is gone, the next one can tell its clients at once that their QUIC
 * connections are gone too (a stateless reset, libfreerdp/core/quic_cid.h), if both make the
 * connections' tokens from the same key. The session manager keeps that key: one master key, in a
 * file only root can read, over its own restarts. A shadow server gets only its own user's key,
 * derived from the master key and the user's number: from it neither the master key nor another
 * user's can be computed.
 *
 * While no shadow server serves QUIC, the session manager answers for the one that served it last
 * (sesman_quic_reset()); who that was is kept in the same way, sealed with the master key: a file
 * that is damaged, or from another master key, names nobody.
 *
 * In memory the master key is on a page of its own that is left out of core dumps and is empty in
 * a forked child, since a child reads what an unknown client sends. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define SESMAN_KEY_LEN 32
/** the master key's file in the state directory */
#define SESMAN_KEY_FILE "quic-reset.key"
/** the user whose shadow server served QUIC last, beside it */
#define SESMAN_KEY_LAST_FILE "quic-last-user"

	typedef enum
	{
		SESMAN_KEY_NONE,     /* no key at all: no resets */
		SESMAN_KEY_READ,     /* the file's */
		SESMAN_KEY_CREATED,  /* there was no file: a new key, saved */
		SESMAN_KEY_REPLACED, /* the file was damaged, or others could read it: a new key, saved */
		SESMAN_KEY_UNSAVED   /* a new key that no file keeps: gone with this process */
	} SesmanKeyState;

	/** Reads the master key from dir, or makes a new one there. Never a reason not to start.
	 *  @param dir the state directory, this user's and nobody else's to write to; NULL: none */
	SesmanKeyState sesman_key_init(const char* dir);

	/** The key of one user's shadow servers; the caller wipes it after use.
	 *  @return false without a master key, and in a forked child */
	bool sesman_key_for_user(uid_t uid, uint8_t key[SESMAN_KEY_LEN]);

	/** Whose shadow server serves QUIC now, kept for after it: -1 when that is not known. */
	void sesman_key_set_last(int64_t uid);

	/** @return the user whose shadow server served QUIC last, -1: nobody known. Any thread. */
	int64_t sesman_key_last(void);

	/** That user's key; the caller wipes it after use. Any thread.
	 *  @return false when nobody is known */
	bool sesman_key_for_last(uint8_t key[SESMAN_KEY_LEN]);

	/** One more file in the state directory, guarded like the key's: only this user can read it,
	 *  and it is replaced in one step. All false without such a directory.
	 *  @return false for a file of another length, too */
	bool sesman_key_load_file(const char* name, uint8_t* data, size_t length);
	bool sesman_key_save_file(const char* name, const uint8_t* data, size_t length);
	void sesman_key_remove_file(const char* name);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_KEY_H */
