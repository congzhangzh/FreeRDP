/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The server's TLS certificate and its key: made together, used only when they belong together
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

#ifndef FREERDP_SERVER_SHADOW_CERT_PAIR_H
#define FREERDP_SERVER_SHADOW_CERT_PAIR_H

#include <stddef.h>

#include <winpr/wtypes.h>

/** the names the server's two files have in its folder (makecert's for the name "shadow") */
#define SHADOW_CERT_PAIR_CRT "shadow.crt"
#define SHADOW_CERT_PAIR_KEY "shadow.key"

typedef enum
{
	SHADOW_CERT_PAIR_OK = 0,       /**< both are there and belong together */
	SHADOW_CERT_PAIR_NONE,         /**< neither is there */
	SHADOW_CERT_PAIR_MISMATCH,     /**< both are there, the key is another certificate's */
	SHADOW_CERT_PAIR_NO_CRT,       /**< only the key is there */
	SHADOW_CERT_PAIR_NO_KEY,       /**< only the certificate is there */
	SHADOW_CERT_PAIR_CRT_CLOSED,   /**< the certificate is there and can't be read */
	SHADOW_CERT_PAIR_KEY_CLOSED,   /**< the key is there and can't be read */
	SHADOW_CERT_PAIR_CRT_INVALID,  /**< no certificate in the certificate's file */
	SHADOW_CERT_PAIR_KEY_INVALID,  /**< no key in the key's file */
	SHADOW_CERT_PAIR_KEY_PASSWORD, /**< the key needs a password */
	SHADOW_CERT_PAIR_BUSY,         /**< another start still makes the pair */
	SHADOW_CERT_PAIR_FAILED        /**< the pair can't be made */
} SHADOW_CERT_PAIR_CODE;

typedef struct
{
	SHADOW_CERT_PAIR_CODE code;
	BOOL made;     /**< this call made the pair */
	BOOL unlocked; /**< the folder can't be locked: made without */
	char why[128]; /**< the system's word on it, or "" */
} SHADOW_CERT_PAIR;

typedef struct
{
	/** writes a new SHADOW_CERT_PAIR_CRT and SHADOW_CERT_PAIR_KEY into folder, which is empty
	 *  and nobody else's */
	BOOL (*make)(const char* folder, void* arg);
	void* arg;
	UINT32 waitMs; /**< how long to wait for another start that makes the pair */
	/** for the tests: called when the key is in its place and the certificate is not yet */
	void (*between)(void* arg);
	BOOL noLock; /**< for the tests: as in a folder that can't be locked */
} SHADOW_CERT_PAIR_MAKER;

#ifdef __cplusplus
extern "C"
{
#endif

	/** Looks at the two files, writes nothing. */
	void shadow_cert_pair_check(const char* folder, SHADOW_CERT_PAIR* pair);

	/** shadow_cert_pair_check(), and when neither file is there, both are made: aside, then put
	 *  in their places, under a lock of the kernel's on folder/.lock, so several starts at one
	 *  moment end with one pair. A file that is there is never written over, moved or removed.
	 *  maker nullptr: nothing is made. */
	void shadow_cert_pair_ensure(const char* folder, const SHADOW_CERT_PAIR_MAKER* maker,
	                             SHADOW_CERT_PAIR* pair);

	/** The one sentence for a pair the server doesn't start with: what is wrong and what to do.
	 *  Never what is in a file. The same words are in rdp-kit-server's doctor.
	 *  @return FALSE for SHADOW_CERT_PAIR_OK: nothing to say */
	BOOL shadow_cert_pair_text(const char* folder, const SHADOW_CERT_PAIR* pair, char* text,
	                           size_t size);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_CERT_PAIR_H */
