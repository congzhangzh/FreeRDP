/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: the request a page opens its WebSocket with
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

#ifndef FREERDP_WEB_GATEWAY_REQUEST_H
#define FREERDP_WEB_GATEWAY_REQUEST_H

#include <stdbool.h>
#include <stddef.h>

/* the whole request, its empty last line included */
#define GW_REQUEST_MAX 8192

/* Only what a browser sends for "new WebSocket(...)" gets through (RFC 6455, 4.2.1), and it is
 * read more strictly than HTTP asks for: whatever two readers could understand differently is
 * refused. No sockets here: bytes in, an answer out. */
typedef struct
{
	char text[GW_REQUEST_MAX];
	size_t used;
	char origin[104]; /* for the log only: printable, cut off when long, empty when none was read */
	char accept[29];  /* the answer to the page's key */
	bool binary;      /* the page asked for the subprotocol "binary" */
	const char* why;  /* in words, once it is refused */
} gwRequest;

/** Takes the next bytes of a request; all zero is the start of one.
 * @param origins the pages that may come in, see gw_origins_wrong()
 * @return 0: more has to come; 101: let in; else the HTTP status it is refused with */
int gw_request_add(gwRequest* r, const char* data, size_t len, const char* origins);

/** The HTTP answer for a status of gw_request_add(), or 503.
 * @return its length; 0: it doesn't fit */
size_t gw_request_answer(const gwRequest* r, int status, char* out, size_t size);

/** Looks at a list of origins: with commas and nothing else between them, each as a browser writes
 * it (https://host or https://host:port, small letters, no path). http only for this computer's
 * own names: anybody on the way could put words into another page without TLS. An empty list is
 * right, and lets nobody in.
 * @return the first entry that is wrong, NULL when there is none */
const char* gw_origins_wrong(const char* origins);

#endif /* FREERDP_WEB_GATEWAY_REQUEST_H */
