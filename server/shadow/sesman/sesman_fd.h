/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: a descriptor beside the bytes on a Unix socket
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_FD_H
#define FREERDP_SERVER_SHADOW_SESMAN_FD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** Sends all of data with fd beside it; fd stays the caller's. */
	bool sesman_fd_send(int sock, const void* data, size_t len, int fd);

	/** Receives at most len bytes and the descriptors that came with them (close-on-exec). Every
	 *  descriptor beyond the first is closed; *fds counts all that came, so a caller can refuse a
	 *  message with more than one.
	 *  @param msgFlags MSG_PEEK, MSG_DONTWAIT or 0
	 *  @param uid may be NULL; the sender's user, -1 when the kernel did not say */
	ssize_t sesman_fd_receive(int sock, void* data, size_t len, int msgFlags, int* fd, size_t* fds,
	                          int* flags, int64_t* uid);

	/** Waits at most timeoutMs for something to read, an end counts too. */
	bool sesman_fd_readable(int fd, int timeoutMs);

	/** Reads exactly len bytes of a socket. *leftMs is the time for all of them, however slowly
	 *  they come, and afterwards what is left of it, for the packet's next part.
	 *  @return false: not in time, the other side closed, or an error */
	bool sesman_fd_read_full(int sock, void* data, size_t len, int* leftMs);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SESMAN_FD_H */
