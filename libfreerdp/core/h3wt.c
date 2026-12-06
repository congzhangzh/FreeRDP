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

#include <freerdp/config.h>

#include <string.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/string.h>

#include "h3wt.h"
#include "h3wt_tables.h"

#define H3WT_FRAME_DATA 0x00
#define H3WT_FRAME_HEADERS 0x01
#define H3WT_FRAME_SETTINGS 0x04
#define H3WT_CAPSULE_CLOSE 0x2843

/* ---- QUIC variable-length integers (RFC 9000 section 16) ---- */

size_t h3wt_varint_put(BYTE* out, size_t cap, UINT64 v)
{
	size_t n = 0;
	BYTE top = 0;
	if (v < (1ULL << 6))
		n = 1;
	else if (v < (1ULL << 14))
	{
		n = 2;
		top = 0x40;
	}
	else if (v < (1ULL << 30))
	{
		n = 4;
		top = 0x80;
	}
	else if (v < (1ULL << 62))
	{
		n = 8;
		top = 0xC0;
	}
	else
		return 0;
	if (!out || (cap < n))
		return 0;
	for (size_t x = 0; x < n; x++)
		out[x] = (BYTE)(v >> (8 * (n - 1 - x)));
	out[0] |= top;
	return n;
}

size_t h3wt_varint_get(const BYTE* in, size_t len, UINT64* v)
{
	if (!in || !v || (len < 1))
		return 0;
	const size_t n = (size_t)1 << (in[0] >> 6);
	if (len < n)
		return 0;
	UINT64 r = in[0] & 0x3F;
	for (size_t x = 1; x < n; x++)
		r = (r << 8) | in[x];
	*v = r;
	return n;
}

/* ---- our control stream ---- */

size_t h3wt_control_stream(BYTE* out, size_t cap)
{
	/* what Chrome and Firefox check before they send CONNECT (draft-02, as they speak it today):
	 * QPACK_MAX_TABLE_CAPACITY 0 and QPACK_BLOCKED_STREAMS 0 (no dynamic table: the static one
	 * decodes everything), ENABLE_CONNECT_PROTOCOL, H3_DATAGRAM (required, though RDP sends none)
	 * and ENABLE_WEBTRANSPORT */
	static const UINT64 kv[][2] = {
		{ 0x01, 0 }, { 0x07, 0 }, { 0x08, 1 }, { 0x33, 1 }, { 0x2b603742, 1 }
	};
	BYTE set[64] = WINPR_C_ARRAY_INIT;
	size_t k = 0;
	for (size_t x = 0; x < ARRAYSIZE(kv); x++)
	{
		const size_t a = h3wt_varint_put(&set[k], sizeof(set) - k, kv[x][0]);
		const size_t b = a ? h3wt_varint_put(&set[k + a], sizeof(set) - k - a, kv[x][1]) : 0;
		if (!b)
			return 0;
		k += a + b;
	}
	size_t n = h3wt_varint_put(out, cap, H3WT_UNI_CONTROL);
	size_t m = n ? h3wt_varint_put(&out[n], cap - n, H3WT_FRAME_SETTINGS) : 0;
	n += m;
	m = m ? h3wt_varint_put(&out[n], cap - n, k) : 0;
	n += m;
	if (!m || (cap - n < k))
		return 0;
	memcpy(&out[n], set, k);
	return n + k;
}

/* ---- QPACK (RFC 9204), static table only ---- */

/* an integer with an N-bit prefix (RFC 7541 section 5.1) */
static BOOL h3wt_prefix_int(const BYTE** p, const BYTE* end, unsigned bits, UINT64* v)
{
	if (*p >= end)
		return FALSE;
	const UINT64 mask = (1u << bits) - 1u;
	UINT64 r = **p & mask;
	(*p)++;
	if (r < mask)
	{
		*v = r;
		return TRUE;
	}
	for (unsigned shift = 0; shift <= 56; shift += 7)
	{
		if (*p >= end)
			return FALSE;
		const BYTE b = **p;
		(*p)++;
		r += (UINT64)(b & 0x7F) << shift;
		if (!(b & 0x80))
		{
			*v = r;
			return TRUE;
		}
	}
	return FALSE;
}

/* Huffman (RFC 7541 Appendix B): match the bits read so far against every code of that length.
 * Slow, and enough: one request per connection, a few hundred bits. */
static BOOL h3wt_huffman_decode(const BYTE* in, size_t len, char* out, size_t cap, size_t* outLen)
{
	UINT32 code = 0;
	UINT8 bits = 0;
	size_t n = 0;
	for (size_t x = 0; x < len; x++)
	{
		for (int b = 7; b >= 0; b--)
		{
			code = (code << 1) | ((in[x] >> b) & 1u);
			bits++;
			if (bits > 30)
				return FALSE;
			if (bits < 5)
				continue;
			const UINT32 aligned = code << (32 - bits);
			for (size_t s = 0; s < ARRAYSIZE(h3wt_huffman); s++)
			{
				if ((h3wt_huffman[s].bits == bits) && (h3wt_huffman[s].code == aligned))
				{
					if (s == 256) /* EOS inside a string */
						return FALSE;
					if (n + 1 >= cap)
						return FALSE;
					out[n++] = (char)s;
					code = 0;
					bits = 0;
					break;
				}
			}
		}
	}
	/* padding: fewer than 8 bits, all ones (the start of EOS) */
	if ((bits >= 8) || (code != ((1u << bits) - 1u)))
		return FALSE;
	out[n] = '\0';
	*outLen = n;
	return TRUE;
}

/* a string literal: H flag + length with an N-bit prefix */
static BOOL h3wt_string(const BYTE** p, const BYTE* end, unsigned bits, char* out, size_t cap,
                        size_t* outLen)
{
	if (*p >= end)
		return FALSE;
	const BOOL huff = (**p & (1u << bits)) != 0;
	UINT64 len = 0;
	if (!h3wt_prefix_int(p, end, bits, &len) || (len > (UINT64)(end - *p)))
		return FALSE;
	const BYTE* s = *p;
	*p += len;
	if (huff)
		return h3wt_huffman_decode(s, (size_t)len, out, cap, outLen);
	if (len + 1 > cap)
		return FALSE;
	memcpy(out, s, (size_t)len);
	out[len] = '\0';
	*outLen = (size_t)len;
	return TRUE;
}

static void h3wt_field(h3wtRequest* req, const char* name, const char* value)
{
	struct
	{
		const char* name;
		char* dst;
		size_t cap;
	} const map[] = { { ":method", req->method, sizeof(req->method) },
		              { ":protocol", req->protocol, sizeof(req->protocol) },
		              { ":scheme", req->scheme, sizeof(req->scheme) },
		              { ":path", req->path, sizeof(req->path) },
		              { ":authority", req->authority, sizeof(req->authority) },
		              { "origin", req->origin, sizeof(req->origin) } };

	if ((strcmp(name, "sec-webtransport-http3-draft02") == 0) && (strcmp(value, "1") == 0))
		req->draft02 = TRUE;
	for (size_t x = 0; x < ARRAYSIZE(map); x++)
	{
		if (strcmp(name, map[x].name) != 0)
			continue;
		const size_t vl = strlen(value);
		if (vl >= map[x].cap)
			req->truncated = TRUE;
		else
			memcpy(map[x].dst, value, vl + 1);
	}
}

BOOL h3wt_qpack_decode_request(const BYTE* block, size_t len, h3wtRequest* req)
{
	WINPR_ASSERT(req);
	memset(req, 0, sizeof(*req));
	if (!block)
		return FALSE;
	const BYTE* p = block;
	const BYTE* end = block + len;

	/* the section prefix: Required Insert Count 0 (no dynamic table), any Base */
	UINT64 ric = 0;
	UINT64 base = 0;
	if (!h3wt_prefix_int(&p, end, 8, &ric) || (ric != 0) || !h3wt_prefix_int(&p, end, 7, &base))
		return FALSE;

	char name[256] = WINPR_C_ARRAY_INIT;
	char value[1024] = WINPR_C_ARRAY_INIT;
	while (p < end)
	{
		const BYTE b = *p;
		size_t nl = 0;
		size_t vl = 0;
		UINT64 idx = 0;
		if (b & 0x80)
		{
			/* indexed field line: static only (T = 1) */
			if (!(b & 0x40) || !h3wt_prefix_int(&p, end, 6, &idx) ||
			    (idx >= ARRAYSIZE(h3wt_qpack_static)))
				return FALSE;
			h3wt_field(req, h3wt_qpack_static[idx].name, h3wt_qpack_static[idx].value);
		}
		else if ((b & 0xC0) == 0x40)
		{
			/* literal with a static name reference (T = 1) */
			if (!(b & 0x10) || !h3wt_prefix_int(&p, end, 4, &idx) ||
			    (idx >= ARRAYSIZE(h3wt_qpack_static)) ||
			    !h3wt_string(&p, end, 7, value, sizeof(value), &vl))
				return FALSE;
			h3wt_field(req, h3wt_qpack_static[idx].name, value);
		}
		else if ((b & 0xE0) == 0x20)
		{
			/* literal with a literal name: H at bit 3, length with a 3-bit prefix */
			if (!h3wt_string(&p, end, 3, name, sizeof(name), &nl) ||
			    !h3wt_string(&p, end, 7, value, sizeof(value), &vl))
				return FALSE;
			h3wt_field(req, name, value);
		}
		else
			return FALSE; /* post-base forms need a dynamic table */
	}
	return TRUE;
}

/* ---- the CONNECT stream ---- */

h3wtFrame h3wt_connect_stream_next(const BYTE* in, size_t len, size_t* used, h3wtRequest* req)
{
	WINPR_ASSERT(used);
	*used = 0;
	UINT64 type = 0;
	UINT64 flen = 0;
	const size_t a = h3wt_varint_get(in, len, &type);
	const size_t b = a ? h3wt_varint_get(&in[a], len - a, &flen) : 0;
	if (!b)
		return (len >= 16) ? H3WT_ERROR : H3WT_NEED_MORE;
	if ((type == H3WT_FRAME_HEADERS) && (flen > H3WT_MAX_HEADERS))
		return H3WT_ERROR;
	if (flen > (UINT64)(len - a - b))
		return H3WT_NEED_MORE; /* the caller caps what it keeps (H3WT_MAX_HEADERS) */
	*used = a + b + (size_t)flen;
	const BYTE* payload = &in[a + b];

	switch (type)
	{
		case H3WT_FRAME_HEADERS:
			if (!req || !h3wt_qpack_decode_request(payload, (size_t)flen, req))
				return H3WT_ERROR;
			return H3WT_REQUEST;
		case H3WT_CAPSULE_CLOSE:
			return H3WT_CLOSE; /* a capsule straight on the stream */
		case H3WT_FRAME_DATA:
		{
			/* capsules inside DATA (RFC 9297 over HTTP/3) */
			UINT64 ctype = 0;
			if (h3wt_varint_get(payload, (size_t)flen, &ctype) && (ctype == H3WT_CAPSULE_CLOSE))
				return H3WT_CLOSE;
			return H3WT_SKIP;
		}
		default:
			return H3WT_SKIP;
	}
}

static BOOL h3wt_origin_allowed(const char* origin, const char* origins)
{
	if (!origin || (origin[0] == '\0') || !origins)
		return FALSE;
	const size_t ol = strlen(origin);
	const char* p = origins;
	while (*p)
	{
		while ((*p == ',') || (*p == ' '))
			p++;
		const char* e = p;
		while (*e && (*e != ','))
			e++;
		size_t l = (size_t)(e - p);
		while ((l > 0) && (p[l - 1] == ' '))
			l--;
		/* scheme and host are case-insensitive; no wildcard: name each page */
		if ((l > 0) && (l == ol) && (_strnicmp(p, origin, l) == 0))
			return TRUE;
		p = e;
	}
	return FALSE;
}

h3wtAnswer h3wt_request_check(const h3wtRequest* req, const char* origins, char* why,
                              size_t whySize)
{
	WINPR_ASSERT(req);
	const char* reason = nullptr;
	h3wtAnswer answer = H3WT_ACCEPT;

	if (req->truncated)
	{
		reason = "a header is too long";
		answer = H3WT_NOT_FOUND;
	}
	else if ((strcmp(req->method, "CONNECT") != 0) || (strcmp(req->protocol, "webtransport") != 0))
	{
		reason = "not a WebTransport CONNECT";
		answer = H3WT_NOT_FOUND;
	}
	else if (strcmp(req->scheme, "https") != 0)
	{
		reason = "not https";
		answer = H3WT_NOT_FOUND;
	}
	else if (strcmp(req->path, H3WT_PATH) != 0)
	{
		reason = "not the path " H3WT_PATH;
		answer = H3WT_NOT_FOUND;
	}
	else if (!h3wt_origin_allowed(req->origin, origins))
	{
		reason =
		    req->origin[0] ? "its page's origin is not allowed (/quic-web)" : "it names no origin";
		answer = H3WT_FORBIDDEN;
	}

	if (why && (whySize > 0))
		(void)_snprintf(why, whySize, "%s", reason ? reason : "accepted");
	return answer;
}

size_t h3wt_response(BYTE* out, size_t cap, h3wtAnswer answer)
{
	static const char name[] = "sec-webtransport-http3-draft";
	static const char value[] = "draft02";
	BYTE block[64] = WINPR_C_ARRAY_INIT;
	size_t k = 0;
	block[k++] = 0x00; /* Required Insert Count 0 */
	block[k++] = 0x00; /* Base 0 */
	switch (answer)
	{
		case H3WT_ACCEPT:
			block[k++] = 0xC0 | 25; /* static 25: :status 200 */
			/* literal name (length 28: 3-bit prefix 7, then 21), value "draft02" */
			block[k++] = 0x20 | 0x07;
			block[k++] = (BYTE)(sizeof(name) - 1 - 7);
			memcpy(&block[k], name, sizeof(name) - 1);
			k += sizeof(name) - 1;
			block[k++] = (BYTE)(sizeof(value) - 1);
			memcpy(&block[k], value, sizeof(value) - 1);
			k += sizeof(value) - 1;
			break;
		case H3WT_FORBIDDEN:
			block[k++] = 0xFF; /* static 68: :status 403 (6-bit prefix 63, then 5) */
			block[k++] = 68 - 63;
			break;
		case H3WT_NOT_FOUND:
		default:
			block[k++] = 0xC0 | 27; /* static 27: :status 404 */
			break;
	}
	size_t n = h3wt_varint_put(out, cap, H3WT_FRAME_HEADERS);
	const size_t m = n ? h3wt_varint_put(&out[n], cap - n, k) : 0;
	n += m;
	if (!m || (cap - n < k))
		return 0;
	memcpy(&out[n], block, k);
	return n + k;
}

size_t h3wt_stream_header(const BYTE* in, size_t len, UINT64* signal, UINT64* session)
{
	const size_t a = h3wt_varint_get(in, len, signal);
	const size_t b = a ? h3wt_varint_get(&in[a], len - a, session) : 0;
	return b ? a + b : 0;
}
