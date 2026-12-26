/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: the shadow server sees the line of the client behind the relay
 *
 * Copyright 2026 Cong Zhang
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_LIFE_H
#define FREERDP_SERVER_SHADOW_SESMAN_LIFE_H

/* Whether a client's line is alive shows on its own TCP socket: what the client's system confirmed,
 * and when. Behind the session manager the shadow server has a Unix socket, where the relay's
 * process confirms everything at once. So the relay can give the shadow server a second descriptor
 * of the client's socket. The shadow server only reads its TCP_INFO and SIOCOUTQ.
 *
 * Neither side needs the other's version:
 * - The relay sends the connection's first bytes with one end of a new socket pair beside them
 *   (SOCK_SEQPACKET). Not the client's socket: it does not know yet who reads.
 * - A shadow server that knows nothing of it reads the bytes, and the kernel closes that end. The
 *   relay sees that, and nothing was given. The bytes are the same.
 * - One that does looks at the first byte without taking it and gets the end. Once its client is
 *   logged in, it sends "LIFE" there; the relay checks the word and the sender's user, and answers
 *   once, with the client's socket. A client that never logs in gets no further than the pair.
 * - Neither waits for the other: the pair is one more descriptor in the relay's poll().
 *
 * With a second descriptor the relay's end no longer ends the client's connection by itself:
 * sesman_relay_life() shuts it down. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C"
{
#endif

/** The shadow server's message, without its terminating zero */
#define SESMAN_LIFE_WORD "LIFE"
#define SESMAN_LIFE_WORD_LEN 4

	typedef enum
	{
		SESMAN_LIFE_REFUSED = -1, /* something else came, or another user's: nothing was given */
		SESMAN_LIFE_CLOSED = 0,   /* the shadow server did not ask */
		SESMAN_LIFE_GIVEN = 1
	} SesmanLifeAnswer;

	/** Whether fd is a TCP socket, the only kind that has such signs. */
	bool sesman_life_is_tcp(int fd);

	/** The relay's process: sends the connection's first bytes to the shadow server, with the
	 * pair's other end beside them.
	 *  @param life the relay's end (close-on-exec), -1 when there is no pair: the bytes went alone
	 *  @return false when the bytes could not be sent */
	bool sesman_life_offer(int stream, const uint8_t* data, size_t len, int* life);

	/** The relay's process, when its end is readable: gives the client's socket if the message is
	 *  the word and a process of uid sent it. Once: the caller closes life after any answer. */
	SesmanLifeAnswer sesman_life_answer(int life, int client, uid_t uid);

	/** The shadow server, before it reads from the connection: the pair's end that came with the
	 *  first byte, waiting at most timeoutMs for it. Every byte stays to be read.
	 *  @return the end (close-on-exec), -1 without one (an older session manager) */
	int sesman_life_take(int stream, int timeoutMs);

	/** The shadow server: asks for the client's socket. Does not wait. */
	bool sesman_life_ask(int life);

	/** The shadow server, after sesman_life_ask(): takes the answer if it is there. Does not wait.
	 *  @param over the answer came or never will: life is of no more use
	 *  @return the client's socket (close-on-exec), -1 without one */
	int sesman_life_receive(int life, bool* over);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_LIFE_H */
