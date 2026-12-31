/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: tickets that say whose server a QUIC client wants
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_TICKET_H
#define FREERDP_SERVER_SHADOW_SESMAN_TICKET_H

/* A client that logged in over QUIC gets tickets for its next connections, and sends one in its
 * first packet (libfreerdp/core/quicticket.h, which says why). They are made and read here alone:
 * 16 random bytes, of which only a hash is kept, with the user's number and the time. So a ticket
 * tells nobody else anything, and neither does the file.
 *
 * - one use, SESMAN_TICKET_DAYS at most, SESMAN_TICKET_PER_USER for one user: the oldest go first.
 * - it chooses whose server gets a packet, nothing else: it logs nobody in.
 * - kept over a restart, in the state directory of sesman_key.h; without one, as long as this
 *   process lives. */

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include "../../../libfreerdp/core/quicticket.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define SESMAN_TICKET_FILE "quic-tickets"
#define SESMAN_TICKET_PER_USER 8
#define SESMAN_TICKET_MAX 256 /* for all users */

	/** Reads those of an earlier session manager; after sesman_key_init(), whose directory it
	 *  uses. now: seconds since 1970, as in the calls below. */
	void sesman_ticket_init(uint64_t now);

	/** A new ticket for that user. Any thread. */
	bool sesman_ticket_new(uid_t uid, uint8_t ticket[QUICTICKET_LEN], uint64_t now);

	/** Uses a ticket up. Any thread.
	 *  @return the user it was made for, -1: unknown, too old, or used before */
	int64_t sesman_ticket_use(const uint8_t ticket[QUICTICKET_LEN], uint64_t now);

	/** Writes the file when something has changed: it waits for the disk, so the two above leave it
	 *  to this process's own thread. */
	void sesman_ticket_save(void);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_TICKET_H */
