/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * WebTransport over HTTP/3 for RDP over QUIC: the little HTTP/3 a browser needs (our own, not
 * MS-RDP*)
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

#ifndef FREERDP_LIB_CORE_H3WT_H
#define FREERDP_LIB_CORE_H3WT_H

/* A browser cannot open raw QUIC: it speaks HTTP/3, and WebTransport is its way through. One
 * HTTP/3 request (CONNECT, :protocol webtransport, :path /rdp) opens a session; after our 200 the
 * browser opens ONE bidirectional stream (signal 0x41 + the session's stream id) and from then on
 * that stream carries the same RDP bytes as native RDP over QUIC's stream 0 (ALPN rdp-quic/1), on
 * the same UDP port: the TLS ALPN says which kind of client it is.
 *
 * Only what that needs is here, all of it pure (no ngtcp2, no I/O), for quic.c and the tests:
 * - QUIC variable-length integers (RFC 9000 section 16);
 * - our control stream: SETTINGS as Chrome and Firefox speak WebTransport today (draft-02:
 *   ENABLE_WEBTRANSPORT 0x2b603742, H3_DATAGRAM 0x33, ENABLE_CONNECT_PROTOCOL 0x08, QPACK dynamic
 *   table capacity 0);
 * - the CONNECT request: QPACK with the static table only (RFC 9204; our capacity 0 leaves the
 *   browser no dynamic table) and the Huffman code (RFC 7541 Appendix B);
 * - the answer: :status 200 (+ sec-webtransport-http3-draft: draft02), 403 or 404;
 * - the end of a session: the CLOSE_WEBTRANSPORT_SESSION capsule (0x2843).
 * Everything read comes from the network: every length is checked, nothing is trusted. */

#include <winpr/wtypes.h>

#include <freerdp/api.h>

#define H3WT_ALPN "h3"
#define H3WT_PATH "/rdp"
#define H3WT_BIDI_SIGNAL 0x41        /* WEBTRANSPORT_STREAM: a client bidi stream for a session */
#define H3WT_UNI_STREAM 0x54         /* a WebTransport uni stream (not used by RDP) */
#define H3WT_UNI_CONTROL 0x00        /* the HTTP/3 control stream */
#define H3WT_MAX_HEADERS (16 * 1024) /* the largest HEADERS frame we take */

typedef struct
{
	char method[16];
	char protocol[32];
	char scheme[16];
	char path[64];
	char authority[256];
	char origin[256];
	BOOL draft02;   /* sec-webtransport-http3-draft02: 1 */
	BOOL truncated; /* a value we compare did not fit: the request is refused */
} h3wtRequest;

typedef enum
{
	H3WT_NEED_MORE = 0, /* the next frame is not complete yet */
	H3WT_REQUEST,       /* a HEADERS frame: *req is the request */
	H3WT_SKIP,          /* another frame or capsule: drop it */
	H3WT_CLOSE,         /* CLOSE_WEBTRANSPORT_SESSION: the browser ended the session */
	H3WT_ERROR          /* malformed or too large: close the connection */
} h3wtFrame;

typedef enum
{
	H3WT_ACCEPT = 200,
	H3WT_FORBIDDEN = 403, /* the page's origin is not allowed */
	H3WT_NOT_FOUND = 404  /* not a WebTransport CONNECT to /rdp */
} h3wtAnswer;

#ifdef __cplusplus
extern "C"
{
#endif

	WINPR_ATTR_NODISCARD FREERDP_LOCAL size_t h3wt_varint_put(BYTE* out, size_t cap, UINT64 v);
	WINPR_ATTR_NODISCARD FREERDP_LOCAL size_t h3wt_varint_get(const BYTE* in, size_t len,
	                                                          UINT64* v);

	/* our control stream's first bytes: its type and our SETTINGS frame */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL size_t h3wt_control_stream(BYTE* out, size_t cap);

	/* one QPACK field section (static table only); FALSE if malformed or it needs a dynamic table
	 */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL h3wt_qpack_decode_request(const BYTE* block, size_t len,
	                                                                  h3wtRequest* req);

	/* the next frame or capsule in the CONNECT stream's bytes; *used: how many bytes it took */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL h3wtFrame h3wt_connect_stream_next(const BYTE* in,
	                                                                      size_t len, size_t* used,
	                                                                      h3wtRequest* req);

	/* 200, 403 or 404 for a request, with the reason for the log in why. origins: the allowed page
	 * origins, comma separated (FreeRDP_QuicWebTransportOrigins); "" or nullptr allows none */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL h3wtAnswer h3wt_request_check(const h3wtRequest* req,
	                                                                 const char* origins, char* why,
	                                                                 size_t whySize);

	/* the HEADERS frame answering a request */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL size_t h3wt_response(BYTE* out, size_t cap,
	                                                        h3wtAnswer answer);

	/* the start of a client bidi stream: its signal and session id; 0 while incomplete */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL size_t h3wt_stream_header(const BYTE* in, size_t len,
	                                                             UINT64* signal, UINT64* session);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_CORE_H3WT_H */
