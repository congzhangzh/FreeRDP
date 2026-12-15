/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC: the hosts where QUIC got no answer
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

#ifndef FREERDP_LIB_CORE_QUICMEMORY_H
#define FREERDP_LIB_CORE_QUICMEMORY_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>

/* /transport:auto tries QUIC first. Where UDP is dropped on the way that is a silent wait of
 * 5 s, so a host that cost it once is remembered and gets TCP at once from then on:
 *
 * - where: one text file in FreeRDP_ConfigPath, a line "<host> <port> <unix time>" per host and
 *   nothing else.
 * - added: QUIC waited in silence AND the same host then took the TCP connection (a network that
 *   is down says nothing about UDP). A closed port answers at once and is never remembered.
 * - cleared: by QUIC's answer. Each connection to a remembered host asks again in the background,
 *   beside the session, so a new network or a server that learned QUIC is noticed without anybody
 *   waiting: the connection after that takes QUIC. A QUIC connection clears it too.
 * - how long: QUIC_MEMORY_DAYS after the last silence; a host in use is never waited for twice. */
#define QUIC_MEMORY_FILE "quic-no-answer"
#define QUIC_MEMORY_DAYS 30
#define QUIC_MEMORY_HOSTS 64 /* the oldest go first */
/* less than this is an answer (a closed port, no route), not a wait */
#define QUIC_MEMORY_SILENCE_MS 900

#ifdef __cplusplus
extern "C"
{
#endif

	/** @brief is host:port remembered at now (unix time, s)? dir: FreeRDP_ConfigPath */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_memory_has(const char* dir, const char* host, UINT16 port, UINT64 now);

	/** @brief remember host:port, silent at now. FALSE: not written (the next connection waits
	 *  again, nothing worse) */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL quic_memory_add(const char* dir, const char* host, UINT16 port, UINT64 now);

	/** @brief forget host:port; nothing is written if it was not there */
	FREERDP_LOCAL void quic_memory_remove(const char* dir, const char* host, UINT16 port,
	                                      UINT64 now);

	typedef struct quic_check rdpQuicCheck;

	/** @brief stop a check that still runs (its result is dropped) and free it */
	FREERDP_LOCAL void quic_check_free(rdpQuicCheck* check);

	/** @brief ask a remembered host again, on a thread of its own: a QUIC handshake, closed at
	 *  once when it succeeds. An answer of any kind forgets the host, silence renews its time. */
	WINPR_ATTR_MALLOC(quic_check_free, 1)
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL rdpQuicCheck* quic_check_new(const char* dir, const char* host, UINT16 port,
	                                           DWORD timeout);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_CORE_QUICMEMORY_H */
