/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: tests of the request a page opens its WebSocket with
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
#include <stdlib.h>
#include <string.h>

#include "../gw_request.h"

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

#define LIST "https://page.example,http://localhost:8080"
#define GET "GET / HTTP/1.1\r\n"
#define HOST "Host: 127.0.0.1:3390\r\n"
#define UP "Upgrade: websocket\r\nConnection: Upgrade\r\n"
#define V13 "Sec-WebSocket-Version: 13\r\n"
#define KEY "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
#define PAGE "Origin: https://page.example\r\n"
#define REST UP V13 KEY PAGE
#define END "\r\n"

typedef struct
{
	int status;
	const char* text;
} sample;

static const sample samples[] = {
	{ 101, GET HOST REST END },
	/* what Chromium and Firefox send */
	{ 101, GET "Host: 127.0.0.1:13390\r\nConnection: Upgrade\r\nPragma: no-cache\r\n"
	           "Cache-Control: no-cache\r\nUser-Agent: Mozilla/5.0 (X11; Linux x86_64)\r\n"
	           "Upgrade: websocket\r\nOrigin: https://page.example\r\n"
	           "Sec-WebSocket-Version: 13\r\nAccept-Encoding: gzip, deflate, br, zstd\r\n"
	           "Accept-Language: en\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
	           "Sec-WebSocket-Extensions: permessage-deflate; client_max_window_bits\r\n"
	           "Sec-WebSocket-Protocol: binary\r\n" END },
	{ 101, GET "Host: localhost:3390\r\nAccept: */*\r\nSec-WebSocket-Version: 13\r\n"
	           "Origin: https://page.example\r\n"
	           "Sec-WebSocket-Extensions: permessage-deflate\r\n"
	           "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nDNT: 1\r\n"
	           "Connection: keep-alive, Upgrade\r\nSec-Fetch-Dest: empty\r\n"
	           "Upgrade: websocket\r\n" END },

	/* the first line */
	{ 405, "POST / HTTP/1.1\r\n" HOST REST END },
	{ 405, "HEAD / HTTP/1.1\r\n" HOST REST END },
	{ 405, "get / HTTP/1.1\r\n" HOST REST END },
	{ 404, "GET /rdp HTTP/1.1\r\n" HOST REST END },
	{ 404, "GET /? HTTP/1.1\r\n" HOST REST END },
	{ 404, "GET // HTTP/1.1\r\n" HOST REST END },
	{ 404, "GET http://127.0.0.1:3390/ HTTP/1.1\r\n" HOST REST END },
	{ 400, "GET / HTTP/1.0\r\n" HOST REST END },
	{ 400, "GET / HTTP/2\r\n" HOST REST END },
	{ 400, "GET / http/1.1\r\n" HOST REST END },
	{ 400, "GET /\r\n" HOST REST END },
	{ 400, "GET  / HTTP/1.1\r\n" HOST REST END },
	{ 400, "GET / HTTP/1.1 \r\n" HOST REST END },
	{ 400, " GET / HTTP/1.1\r\n" HOST REST END },
	{ 400, "G@T / HTTP/1.1\r\n" HOST REST END },
	{ 400, END GET HOST REST END },
	{ 400, "\r\n\r\n" },

	/* lines */
	{ 400, "GET / HTTP/1.1\n" HOST REST END },
	{ 400, GET HOST REST "\n" },
	{ 400, GET HOST REST "X: a\rb\r\n" END },
	{ 400, GET HOST REST "X: a\r\r\n" END },
	{ 400, GET HOST REST "X: a\x01\r\n" END },
	{ 400, GET HOST REST "X: a\x7f\r\n" END },
	{ 101, GET HOST REST "Cookie: a=\xc3\xa9\tb\r\n" END },
	{ 400, GET HOST REST "X: a\r\n b\r\n" END },
	{ 400, GET HOST REST "X: a\r\n\tb\r\n" END },
	{ 400, GET " " HOST REST END },
	{ 400, GET HOST REST "X\r\n" END },
	{ 400, GET HOST REST ": a\r\n" END },
	{ 400, GET HOST REST "X : a\r\n" END },
	{ 400, GET HOST REST "X\xc3: a\r\n" END },
	{ 101, GET HOST REST "X:\r\n" END },
	{ 101, GET "hOST:127.0.0.1 \t\r\n" REST END },
	{ 400, GET HOST REST END "x" },
	{ 400, GET HOST REST END GET HOST REST END },

	/* once at most */
	{ 400, GET HOST HOST REST END },
	{ 400, GET HOST REST "Origin: https://page.example\r\n" END },
	{ 400, GET HOST REST "origin: https://evil.example\r\n" END },
	{ 400, GET HOST REST "Upgrade: websocket\r\n" END },
	{ 400, GET HOST REST "Connection: Upgrade\r\n" END },
	{ 400, GET HOST REST V13 END },
	{ 400, GET HOST REST KEY END },
	{ 400, GET HOST REST "Sec-WebSocket-Protocol: binary\r\nSec-WebSocket-Protocol: x\r\n" END },
	{ 101, GET HOST REST "X: 1\r\nX: 2\r\n" END },

	/* a body */
	{ 400, GET HOST REST "Content-Length: 1\r\n" END "x" },
	{ 400, GET HOST REST "Content-Length: 1\r\n" END },
	{ 400, GET HOST REST "Content-Length: 0\r\n" END },
	{ 400, GET HOST REST "Transfer-Encoding: chunked\r\n" END },

	/* Host */
	{ 400, GET REST END },
	{ 400, GET "Host:\r\n" REST END },
	{ 101, GET "Host: localhost\r\n" REST END },
	{ 101, GET "Host: LocalHost:1\r\n" REST END },
	{ 101, GET "Host: [::1]:65535\r\n" REST END },
	{ 101, GET "Host: 127.255.3.4:3390\r\n" REST END },
	{ 400, GET "Host: page.example:3390\r\n" REST END },
	{ 400, GET "Host: localhost.page.example\r\n" REST END },
	{ 400, GET "Host: 127.0.0.1.page.example\r\n" REST END },
	{ 400, GET "Host: 128.0.0.1\r\n" REST END },
	{ 400, GET "Host: 0.0.0.0:3390\r\n" REST END },
	{ 400, GET "Host: 127.1\r\n" REST END },
	{ 400, GET "Host: 127.0.0.256\r\n" REST END },
	{ 400, GET "Host: [::2]:3390\r\n" REST END },
	{ 400, GET "Host: [::1\r\n" REST END },
	{ 400, GET "Host: [::1]3390\r\n" REST END },
	{ 400, GET "Host: ::1\r\n" REST END },
	{ 400, GET "Host: localhost:\r\n" REST END },
	{ 400, GET "Host: localhost:0\r\n" REST END },
	{ 400, GET "Host: localhost:65536\r\n" REST END },
	{ 400, GET "Host: localhost:99999999999\r\n" REST END },
	{ 400, GET "Host: localhost:33x\r\n" REST END },
	{ 400, GET "Host: a@localhost\r\n" REST END },
	{ 400, GET "Host: localhost, page.example\r\n" REST END },

	/* Upgrade, Connection, version */
	{ 426, GET HOST END },
	{ 426, GET HOST "Connection: Upgrade\r\n" V13 KEY PAGE END },
	{ 426, GET HOST "Upgrade: websocket\r\n" V13 KEY PAGE END },
	{ 426, GET HOST "Upgrade: h2c\r\nConnection: Upgrade\r\n" V13 KEY PAGE END },
	{ 426, GET HOST "Upgrade: websocket\r\nConnection: close\r\n" V13 KEY PAGE END },
	{ 426, GET HOST "Upgrade: websocket\r\nConnection: Upgraded\r\n" V13 KEY PAGE END },
	{ 101, GET HOST "Upgrade: WebSocket\r\nConnection: a,,UPGRADE ,b\r\n" V13 KEY PAGE END },
	{ 426, GET HOST UP KEY PAGE END },
	{ 426, GET HOST UP KEY PAGE "Sec-WebSocket-Version: 8\r\n" END },
	{ 426, GET HOST UP KEY PAGE "Sec-WebSocket-Version: 13, 8\r\n" END },
	{ 426, GET HOST UP KEY PAGE "Sec-WebSocket-Version: 013\r\n" END },

	/* the key */
	{ 400, GET HOST UP V13 PAGE END },
	{ 400, GET HOST UP V13 PAGE "Sec-WebSocket-Key:\r\n" END },
	{ 400, GET HOST UP V13 PAGE "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ=\r\n" END },
	{ 400, GET HOST UP V13 PAGE "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ===\r\n" END },
	{ 400, GET HOST UP V13 PAGE "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZR==\r\n" END },
	{ 400, GET HOST UP V13 PAGE "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZZZZ\r\n" END },
	{ 400, GET HOST UP V13 PAGE "Sec-WebSocket-Key: dGhlIHNhbXBsZSB-b25jZQ==\r\n" END },
	{ 101, GET HOST UP V13 PAGE "Sec-WebSocket-Key: ++++////AAAA0000zzzzZg==\r\n" END },

	/* the page */
	{ 403, GET HOST UP V13 KEY END },
	{ 403, GET HOST UP V13 KEY "Origin:\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: null\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: https://evil.example\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: http://page.example\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: https://page.example:444\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: https://page.example/\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: https://page.exampl\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: https://page.example.evil.example\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: https://sub.page.example\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: https://PAGE.example\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: " LIST "\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: https://page.example https://evil.example\r\n" END },
	{ 101, GET HOST UP V13 KEY "Origin: http://localhost:8080\r\n" END },
	{ 403, GET HOST UP V13 KEY "Origin: http://localhost\r\n" END },

	/* the subprotocol */
	{ 101, GET HOST REST "Sec-WebSocket-Protocol: base64, binary\r\n" END },
	{ 400, GET HOST REST "Sec-WebSocket-Protocol: base64\r\n" END },
	{ 400, GET HOST REST "Sec-WebSocket-Protocol: Binary\r\n" END },
	{ 400, GET HOST REST "Sec-WebSocket-Protocol:\r\n" END },
	{ 400, GET HOST REST "Sec-WebSocket-Protocol: binary2\r\n" END },
};

/* in two pieces, or byte by byte with cut 0. What comes after an answer isn't read any more, but
 * bytes behind a whole request are an error only when they come together with it. */
static int ask(gwRequest* r, const char* text, size_t cut, const char* origins)
{
	const size_t len = strlen(text);
	memset(r, 0, sizeof(*r));
	if (cut > 0)
	{
		const int status = gw_request_add(r, text, cut, origins);
		return status != 0 ? status : gw_request_add(r, text + cut, len - cut, origins);
	}
	for (size_t x = 0; x < len; x++)
	{
		const int status = gw_request_add(r, &text[x], 1, origins);
		if (status != 0)
			return status;
	}
	return 0;
}

static int test_samples(void)
{
	static gwRequest r;
	for (size_t x = 0; x < sizeof(samples) / sizeof(samples[0]); x++)
	{
		const sample* s = &samples[x];
		const size_t len = strlen(s->text);
		const char* end = strstr(s->text, "\r\n\r\n");
		const size_t whole = end ? (size_t)(end - s->text) + 4 : len;
		for (size_t cut = 0; cut <= len; cut++)
		{
			/* cut exactly behind the request, what follows is never seen */
			if ((whole < len) && ((cut == 0) || (cut == whole)))
				continue;
			const int status = ask(&r, s->text, cut, LIST);
			if (status != s->status)
				(void)printf("     sample %zu, cut at %zu: %d, not %d\n%s\n", x, cut, status,
				             s->status, s->text);
			CHECK(status == s->status);
			CHECK((status == 101) == (r.why == NULL));
		}
	}
	return 0;
}

/* nothing is decided before the last byte, unless it is wrong already */
static int test_unfinished(void)
{
	static gwRequest r;
	const char* text = samples[1].text;
	char part[1024];
	for (size_t len = 0; len < strlen(text); len++)
	{
		memcpy(part, text, len);
		part[len] = '\0';
		CHECK(ask(&r, part, 0, LIST) == 0);
	}
	memset(&r, 0, sizeof(r));
	CHECK(gw_request_add(&r, "\x16\x03\x01", 3, LIST) == 400); /* somebody speaks TLS */
	memset(&r, 0, sizeof(r));
	CHECK(gw_request_add(&r, "\0", 1, LIST) == 400);
	return 0;
}

static int test_length(void)
{
	static gwRequest r;
	static char text[GW_REQUEST_MAX + 2];
	static const char start[] = GET HOST REST "X: ";
	for (int more = -1; more <= 1; more++)
	{
		const size_t len = (size_t)(GW_REQUEST_MAX + more);
		memset(text, 'x', sizeof(text));
		memcpy(text, start, sizeof(start) - 1);
		memcpy(&text[len - 4], "\r\n\r\n", 5);
		CHECK(ask(&r, text, 0, LIST) == (more > 0 ? 400 : 101));
		CHECK(ask(&r, text, 4000, LIST) == (more > 0 ? 400 : 101));
	}
	/* without an end it is refused at the limit, not kept for ever */
	memset(text, 'x', sizeof(text));
	memset(&r, 0, sizeof(r));
	CHECK(gw_request_add(&r, text, GW_REQUEST_MAX, LIST) == 0);
	CHECK(gw_request_add(&r, text, 1, LIST) == 400);
	return 0;
}

static int test_answer(void)
{
	static gwRequest r;
	char out[512];
	/* RFC 6455, 1.3 */
	CHECK(ask(&r, samples[1].text, 0, LIST) == 101);
	CHECK(strcmp(r.accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0);
	size_t len = gw_request_answer(&r, 101, out, sizeof(out));
	CHECK((len > 0) && (len == strlen(out)));
	CHECK(strncmp(out, "HTTP/1.1 101 ", 13) == 0);
	CHECK(strstr(out, "\r\nSec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"));
	CHECK(strstr(out, "\r\nSec-WebSocket-Protocol: binary\r\n"));
	CHECK(!strstr(out, "Extensions")); /* it asked for one */
	CHECK(strcmp(&out[len - 4], "\r\n\r\n") == 0);
	CHECK(gw_request_answer(&r, 101, out, len) == 0);

	CHECK(ask(&r, samples[0].text, 0, LIST) == 101);
	CHECK(gw_request_answer(&r, 101, out, sizeof(out)) > 0);
	CHECK(!strstr(out, "Sec-WebSocket-Protocol"));

	static const int statuses[] = { 400, 403, 404, 405, 426, 503 };
	for (size_t x = 0; x < sizeof(statuses) / sizeof(statuses[0]); x++)
	{
		len = gw_request_answer(&r, statuses[x], out, sizeof(out));
		CHECK((len > 0) && (atoi(&out[9]) == statuses[x]));
		CHECK(strstr(out, "Connection: close") && !strstr(out, "Accept"));
		CHECK(strcmp(&out[len - 4], "\r\n\r\n") == 0);
	}
	CHECK(gw_request_answer(&r, 426, out, sizeof(out)) > 0);
	CHECK(strstr(out, "\r\nSec-WebSocket-Version: 13\r\n"));
	return 0;
}

/* an empty list lets nobody in, and what goes into the log can do no harm there */
static int test_origin(void)
{
	static gwRequest r;
	char text[2048];
	CHECK(ask(&r, samples[0].text, 0, "") == 403);
	CHECK(strcmp(r.origin, "https://page.example") == 0);
	CHECK(ask(&r, GET HOST UP V13 KEY "Origin:\r\n" END, 0, "") == 403);
	CHECK(ask(&r, GET HOST UP V13 KEY "Origin: a\"b\\c d\xff\te\r\n" END, 0, LIST) == 403);
	CHECK(strcmp(r.origin, "a?b?c?d??e") == 0);

	char name[1001] = { 0 };
	memset(name, 'n', 1000);
	(void)snprintf(text, sizeof(text), GET HOST UP V13 KEY "Origin: %s\r\n" END, name);
	CHECK(ask(&r, text, 0, LIST) == 403);
	CHECK((strlen(r.origin) == 103) && (strcmp(&r.origin[99], "n...") == 0));
	name[100] = '\0';
	(void)snprintf(text, sizeof(text), GET HOST UP V13 KEY "Origin: %s\r\n" END, name);
	CHECK(ask(&r, text, 0, LIST) == 403);
	CHECK(strcmp(r.origin, name) == 0);

	static const char* const right[] = { "",
		                                 "https://a",
		                                 "https://page.example:8443",
		                                 LIST,
		                                 "http://127.0.0.1:8080",
		                                 "http://[::1]:1",
		                                 "https://[2001:db8::1]:444" };
	for (size_t x = 0; x < sizeof(right) / sizeof(right[0]); x++)
		CHECK(gw_origins_wrong(right[x]) == NULL);
	static const char* const wrong[] = { "*",
		                                 "null",
		                                 "page.example",
		                                 "https://",
		                                 "https://*",
		                                 "https://a/",
		                                 "https://A",
		                                 "https://a b",
		                                 "https://a:",
		                                 "https://a:0",
		                                 "https://a:99999",
		                                 "http://a",
		                                 "http://localhost.a",
		                                 "http://",
		                                 "http://Localhost",
		                                 "ws://localhost",
		                                 "https://a@b",
		                                 "https://a, https://b",
		                                 "https://a,",
		                                 ",https://a",
		                                 "https://a,,https://b",
		                                 "https://:1",
		                                 "https://[",
		                                 "https://[::1",
		                                 "https://[]",
		                                 "https://a,*",
		                                 " https://a" };
	for (size_t x = 0; x < sizeof(wrong) / sizeof(wrong[0]); x++)
	{
		if (!gw_origins_wrong(wrong[x]))
			(void)printf("     let through: \"%s\"\n", wrong[x]);
		CHECK(gw_origins_wrong(wrong[x]) != NULL);
	}
	return 0;
}

int main(void)
{
	static const struct
	{
		const char* name;
		int (*run)(void);
	} tests[] = {
		{ "every rule, in one piece, in two and byte by byte", test_samples },
		{ "an unfinished request waits", test_unfinished },
		{ "8192 bytes and no more", test_length },
		{ "the answers", test_answer },
		{ "origins: the list, and the log", test_origin },
	};
	int failed = 0;
	for (size_t x = 0; x < sizeof(tests) / sizeof(tests[0]); x++)
	{
		const int rc = tests[x].run();
		(void)printf("%s %s\n", rc == 0 ? "ok  " : "FAIL", tests[x].name);
		failed += rc != 0 ? 1 : 0;
	}
	return failed == 0 ? 0 : 1;
}
