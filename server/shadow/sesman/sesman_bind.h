/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The session manager's listen addresses (--bind a,b,...) and what a missing one does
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_BIND_H
#define FREERDP_SERVER_SHADOW_SESMAN_BIND_H

/* --bind <address>[,<address>...]: the session manager listens on each, one TCP socket and (with
 * --udp) RDP's UDP, all on --port. At most SESMAN_BIND_MAX, as the shadow server's /bind-address
 * (the same parser for an entry: shadow_bind_address_host, an IPv6 address in brackets, [::1]).
 * Refused at start, naming the entry: an empty one, a bracket left open, text after the closing
 * one, a numeric address that is none (192.0.2.300, 2001:db8::zz), one given twice, more than
 * SESMAN_BIND_MAX. A host name is no error here: it is resolved when bound.
 *
 * --missing-address=retry|error: what a well-formed address that cannot be bound at start does
 * (not on this computer yet: a VPN interface that comes up later; a name that does not resolve
 * yet; the port still taken). retry (the default): the session manager starts on the others, says
 * which one waits and why, and tries it again every SESMAN_BIND_RETRY_S seconds until it binds;
 * with none bound it keeps waiting. error: it does not start, naming each one and why. */

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define SESMAN_BIND_MAX 5
#define SESMAN_BIND_RETRY_S 5
#define SESMAN_BIND_HOST_MAX 256 /* a host name's most, with its NUL */

	typedef struct
	{
		char host[SESMAN_BIND_HOST_MAX];      /* "" for any (no --bind) */
		char shown[SESMAN_BIND_HOST_MAX + 2]; /* as logged: "*", 127.0.0.1, [::1], a name */
	} SesmanBind;

	typedef struct
	{
		SesmanBind entries[SESMAN_BIND_MAX];
		size_t count;
	} SesmanBindList;

	typedef enum
	{
		SESMAN_MISSING_RETRY,
		SESMAN_MISSING_ERROR
	} SesmanMissing;

	/* Fills list from --bind's value; nullptr (no --bind) is one entry for any address. On a
	 * refusal returns false and writes why, naming the entry, to why. */
	bool sesman_bind_parse(const char* value, SesmanBindList* list, char* why, size_t whySize);

	/* "retry" or "error"; anything else is false */
	bool sesman_missing_parse(const char* word, SesmanMissing* missing);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_BIND_H */
