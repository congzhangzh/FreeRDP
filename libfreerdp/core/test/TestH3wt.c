/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * WebTransport over HTTP/3: the request parser and the answers (h3wt.c)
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

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>

#include "../h3wt.h"

static int fails = 0;

#define CHECK(c)                                                     \
	do                                                               \
	{                                                                \
		if (!(c))                                                    \
		{                                                            \
			(void)printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
			fails++;                                                 \
		}                                                            \
	} while (0)

static size_t hex(const char* h, BYTE* out)
{
	size_t n = 0;
	while (h[0] && h[1])
	{
		unsigned v = 0;
		if (sscanf(h, "%2x", &v) != 1)
			break;
		out[n++] = (BYTE)v;
		h += 2;
	}
	return n;
}

static void put(BYTE* blk, size_t* k, const char* s)
{
	const size_t l = strlen(s);
	memcpy(&blk[*k], s, l);
	*k += l;
}

/* RFC 9000 A.1 */
static void test_varint(void)
{
	BYTE b[16] = WINPR_C_ARRAY_INIT;
	UINT64 v = 0;
	size_t n = hex("c2197c5eff14e88c", b);
	CHECK((h3wt_varint_get(b, n, &v) == 8) && (v == 151288809941952652ULL));
	n = hex("9d7f3e7d", b);
	CHECK((h3wt_varint_get(b, n, &v) == 4) && (v == 494878333ULL));
	n = hex("7bbd", b);
	CHECK((h3wt_varint_get(b, n, &v) == 2) && (v == 15293));
	n = hex("25", b);
	CHECK((h3wt_varint_get(b, n, &v) == 1) && (v == 37));
	CHECK(h3wt_varint_get(b, 0, &v) == 0);
	n = hex("9d7f3e", b);
	CHECK(h3wt_varint_get(b, n, &v) == 0); /* incomplete */

	BYTE w[8] = WINPR_C_ARRAY_INIT;
	CHECK((h3wt_varint_put(w, sizeof(w), 494878333ULL) == 4) &&
	      (memcmp(w, "\x9d\x7f\x3e\x7d", 4) == 0));
	CHECK((h3wt_varint_put(w, sizeof(w), 15293) == 2) && (w[0] == 0x7b) && (w[1] == 0xbd));
	CHECK(h3wt_varint_put(w, 1, 15293) == 0); /* no room */
}

/* byte for byte what the research server sent, which Chromium 156 and Firefox ESR 153 took */
static void test_control_stream(void)
{
	BYTE b[64] = WINPR_C_ARRAY_INIT;
	BYTE want[64] = WINPR_C_ARRAY_INIT;
	const size_t n = h3wt_control_stream(b, sizeof(b));
	const size_t wn = hex("00040d0100070008013301ab60374201", want);
	CHECK((n == wn) && (memcmp(b, want, n) == 0));
	CHECK(h3wt_control_stream(b, 8) == 0);
}

/* a CONNECT in every encoding form a browser may use */
static void test_request(void)
{
	BYTE blk[256] = WINPR_C_ARRAY_INIT;
	size_t k = 0;
	blk[k++] = 0;    /* Required Insert Count */
	blk[k++] = 0;    /* Base */
	blk[k++] = 0xCF; /* static 15 :method CONNECT */
	blk[k++] = 0xD7; /* static 23 :scheme https */
	blk[k++] = 0x50; /* :authority (static 0), Huffman www.example.com (RFC 7541 C.4.1) */
	blk[k++] = 0x8C;
	k += hex("f1e3c2e5f23a6ba0ab90f4ff", &blk[k]);
	blk[k++] = 0x51; /* :path (static 1), plain */
	blk[k++] = 0x04;
	put(blk, &k, "/rdp");
	blk[k++] = 0x27; /* literal name, length 9 (3-bit prefix 7, then 2) */
	blk[k++] = 0x02;
	put(blk, &k, ":protocol");
	blk[k++] = 0x0c;
	put(blk, &k, "webtransport");
	blk[k++] = 0x5F; /* origin: static 90 (4-bit prefix 15, then 75) */
	blk[k++] = 90 - 15;
	blk[k++] = 0x11;
	put(blk, &k, "https://a.example");
	blk[k++] = 0x27; /* literal name, length 30 */
	blk[k++] = 30 - 7;
	put(blk, &k, "sec-webtransport-http3-draft02");
	blk[k++] = 0x01;
	put(blk, &k, "1");

	h3wtRequest r = WINPR_C_ARRAY_INIT;
	CHECK(h3wt_qpack_decode_request(blk, k, &r));
	CHECK((strcmp(r.method, "CONNECT") == 0) && (strcmp(r.scheme, "https") == 0) &&
	      (strcmp(r.authority, "www.example.com") == 0));
	CHECK((strcmp(r.path, "/rdp") == 0) && (strcmp(r.protocol, "webtransport") == 0) &&
	      (strcmp(r.origin, "https://a.example") == 0) && r.draft02);

	char why[128] = WINPR_C_ARRAY_INIT;
	CHECK(h3wt_request_check(&r, "https://b.example, https://a.example", why, sizeof(why)) ==
	      H3WT_ACCEPT);
	CHECK(h3wt_request_check(&r, "HTTPS://A.EXAMPLE", why, sizeof(why)) == H3WT_ACCEPT);
	CHECK(h3wt_request_check(&r, "https://a.example.evil", why, sizeof(why)) == H3WT_FORBIDDEN);
	CHECK(h3wt_request_check(&r, "https://a.exampl", why, sizeof(why)) == H3WT_FORBIDDEN);
	CHECK(h3wt_request_check(&r, "", why, sizeof(why)) == H3WT_FORBIDDEN);
	CHECK(h3wt_request_check(&r, nullptr, why, sizeof(why)) == H3WT_FORBIDDEN);

	h3wtRequest r2 = r;
	(void)_snprintf(r2.path, sizeof(r2.path), "/other");
	CHECK(h3wt_request_check(&r2, "https://a.example", why, sizeof(why)) == H3WT_NOT_FOUND);
	r2 = r;
	(void)_snprintf(r2.scheme, sizeof(r2.scheme), "http");
	CHECK(h3wt_request_check(&r2, "https://a.example", why, sizeof(why)) == H3WT_NOT_FOUND);
	r2 = r;
	(void)_snprintf(r2.protocol, sizeof(r2.protocol), "websocket");
	CHECK(h3wt_request_check(&r2, "https://a.example", why, sizeof(why)) == H3WT_NOT_FOUND);
	r2 = r;
	r2.origin[0] = '\0';
	CHECK(h3wt_request_check(&r2, "https://a.example", why, sizeof(why)) == H3WT_FORBIDDEN);
}

static void test_huffman(void)
{
	BYTE blk[64] = WINPR_C_ARRAY_INIT;
	h3wtRequest r = WINPR_C_ARRAY_INIT;

	/* custom-key: custom-value, both Huffman (RFC 7541 C.4.3): decoded, then not used */
	size_t k = 0;
	blk[k++] = 0;
	blk[k++] = 0;
	blk[k++] = 0x20 | 0x08 | 0x07; /* literal name, H, length 8 (7, then 1) */
	blk[k++] = 0x01;
	k += hex("25a849e95ba97d7f", &blk[k]);
	blk[k++] = 0x89;
	k += hex("25a849e95bb8e8b4bf", &blk[k]);
	CHECK(h3wt_qpack_decode_request(blk, k, &r));

	/* no-cache (RFC 7541 C.4.2) */
	k = 0;
	blk[k++] = 0;
	blk[k++] = 0;
	blk[k++] = 0x51;
	blk[k++] = 0x86;
	k += hex("a8eb10649cbf", &blk[k]);
	CHECK(h3wt_qpack_decode_request(blk, k, &r) && (strcmp(r.path, "no-cache") == 0));
}

static void test_refused_forms(void)
{
	h3wtRequest r = WINPR_C_ARRAY_INIT;
	const BYTE dynamic[] = { 1, 0 };                      /* Required Insert Count 1 */
	const BYTE dynIndex[] = { 0, 0, 0x80 | 5 };           /* an index into a dynamic table */
	const BYTE bigIndex[] = { 0, 0, 0xFF, 0x7F };         /* static 190: past the table */
	const BYTE pastEnd[] = { 0, 0, 0x51, 0x10, 'x' };     /* a length past the end */
	const BYTE badPadding[] = { 0, 0, 0x51, 0x81, 0x00 }; /* Huffman padding not all ones */
	CHECK(!h3wt_qpack_decode_request(dynamic, sizeof(dynamic), &r));
	CHECK(!h3wt_qpack_decode_request(dynIndex, sizeof(dynIndex), &r));
	CHECK(!h3wt_qpack_decode_request(bigIndex, sizeof(bigIndex), &r));
	CHECK(!h3wt_qpack_decode_request(pastEnd, sizeof(pastEnd), &r));
	CHECK(!h3wt_qpack_decode_request(badPadding, sizeof(badPadding), &r));
	CHECK(!h3wt_qpack_decode_request(nullptr, 0, &r));

	/* an origin of 300 bytes is refused, never cut into a match */
	BYTE big[512] = WINPR_C_ARRAY_INIT;
	size_t k = 0;
	big[k++] = 0;
	big[k++] = 0;
	big[k++] = 0x5F; /* origin, static 90 */
	big[k++] = 90 - 15;
	big[k++] = 0x7F;                        /* length 300: 7-bit prefix 127, */
	big[k++] = 0x80 | ((300 - 127) & 0x7F); /* then 173 in two 7-bit groups */
	big[k++] = (300 - 127) >> 7;
	memset(&big[k], 'a', 300);
	char why[64] = WINPR_C_ARRAY_INIT;
	CHECK(h3wt_qpack_decode_request(big, k + 300, &r) && r.truncated);
	CHECK(h3wt_request_check(&r, "a", why, sizeof(why)) == H3WT_NOT_FOUND);
}

static void test_answers(void)
{
	BYTE b[96] = WINPR_C_ARRAY_INIT;
	BYTE want[16] = WINPR_C_ARRAY_INIT;
	size_t n = h3wt_response(b, sizeof(b), H3WT_FORBIDDEN);
	size_t wn = hex("01040000ff05", want); /* static 68: :status 403 */
	CHECK((n == wn) && (memcmp(b, want, n) == 0));
	n = h3wt_response(b, sizeof(b), H3WT_NOT_FOUND);
	wn = hex("01030000db", want); /* static 27: :status 404 */
	CHECK((n == wn) && (memcmp(b, want, n) == 0));
	n = h3wt_response(b, sizeof(b), H3WT_ACCEPT); /* static 25: :status 200, + draft02 */
	CHECK((n == 2 + 3 + 2 + 28 + 1 + 7) && (b[0] == 0x01) && (b[4] == 0xD9) &&
	      (memcmp(&b[7], "sec-webtransport-http3-draft", 28) == 0) &&
	      (memcmp(&b[36], "draft02", 7) == 0));
	CHECK(h3wt_response(b, 4, H3WT_ACCEPT) == 0);
}

static void test_connect_stream(void)
{
	BYTE cs[64] = WINPR_C_ARRAY_INIT;
	h3wtRequest r = WINPR_C_ARRAY_INIT;
	size_t used = 0;

	/* HEADERS { :method CONNECT } */
	size_t cn = 0;
	cs[cn++] = 0x01;
	cs[cn++] = 0x03;
	cs[cn++] = 0;
	cs[cn++] = 0;
	cs[cn++] = 0xCF;
	CHECK((h3wt_connect_stream_next(cs, cn - 1, &used, &r) == H3WT_NEED_MORE) && (used == 0));
	CHECK((h3wt_connect_stream_next(cs, cn, &used, &r) == H3WT_REQUEST) && (used == cn) &&
	      (strcmp(r.method, "CONNECT") == 0));

	/* DATA { CLOSE_WEBTRANSPORT_SESSION, length 0 } */
	cn = 0;
	cs[cn++] = 0x00;
	cs[cn++] = 0x03;
	cn += h3wt_varint_put(&cs[cn], sizeof(cs) - cn, 0x2843);
	cs[cn++] = 0x00;
	CHECK((h3wt_connect_stream_next(cs, cn, &used, &r) == H3WT_CLOSE) && (used == cn));

	/* the capsule straight on the stream: error code 0, no message */
	cn = h3wt_varint_put(cs, sizeof(cs), 0x2843);
	cs[cn++] = 0x04;
	memset(&cs[cn], 0, 4);
	cn += 4;
	CHECK((h3wt_connect_stream_next(cs, cn, &used, &r) == H3WT_CLOSE) && (used == cn));

	/* an unknown frame is skipped whole */
	const BYTE other[] = { 0x21, 0x01, 0xAA };
	CHECK((h3wt_connect_stream_next(other, sizeof(other), &used, &r) == H3WT_SKIP) &&
	      (used == sizeof(other)));

	/* HEADERS larger than we take */
	cn = 0;
	cs[cn++] = 0x01;
	cn += h3wt_varint_put(&cs[cn], sizeof(cs) - cn, H3WT_MAX_HEADERS + 1);
	CHECK(h3wt_connect_stream_next(cs, cn, &used, &r) == H3WT_ERROR);
}

/* the session's stream starts with the signal 0x41 and the CONNECT stream's id */
static void test_stream_header(void)
{
	const BYTE sh[] = { 0x40, 0x41, 0x00, 0xAB };
	UINT64 signal = 0;
	UINT64 session = 9;
	CHECK(h3wt_stream_header(sh, 1, &signal, &session) == 0);
	CHECK((h3wt_stream_header(sh, sizeof(sh), &signal, &session) == 3) &&
	      (signal == H3WT_BIDI_SIGNAL) && (session == 0));
}

int TestH3wt(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	test_varint();
	test_control_stream();
	test_request();
	test_huffman();
	test_refused_forms();
	test_answers();
	test_connect_stream();
	test_stream_header();
	(void)printf("TestH3wt: %s (%d failures)\n", fails ? "FAILED" : "all passed", fails);
	return (fails == 0) ? 0 : -1;
}
