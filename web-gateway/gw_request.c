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

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <openssl/evp.h>
#include <openssl/sha.h>

#include "gw_request.h"

/* a piece of the request, not ended by a zero */
typedef struct
{
	const char* at;
	size_t len;
} gwText;

/* the headers that decide something: each may come once at most */
enum
{
	HOST,
	ORIGIN,
	UPGRADE,
	CONNECTION,
	KEY,
	VERSION,
	PROTOCOL,
	LENGTH,
	ENCODING,
	HEADERS
};

static const char* const names[HEADERS] = {
	"Host",
	"Origin",
	"Upgrade",
	"Connection",
	"Sec-WebSocket-Key",
	"Sec-WebSocket-Version",
	"Sec-WebSocket-Protocol",
	"Content-Length",
	"Transfer-Encoding",
};

static bool text_is(gwText t, const char* word)
{
	return (t.len == strlen(word)) && (memcmp(t.at, word, t.len) == 0);
}

static bool text_like(gwText t, const char* word)
{
	return (t.len == strlen(word)) && (strncasecmp(t.at, word, t.len) == 0);
}

static bool letter_or_digit(char c)
{
	return ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9'));
}

/* HTTP's "token" (RFC 9110, 5.6.2) */
static bool text_token(gwText t)
{
	for (size_t x = 0; x < t.len; x++)
	{
		if ((t.at[x] == '\0') || (!letter_or_digit(t.at[x]) && !strchr("!#$%&'*+-.^_`|~", t.at[x])))
			return false;
	}
	return t.len > 0;
}

static bool blank(char c)
{
	return (c == ' ') || (c == '\t');
}

static gwText text_trim(gwText t)
{
	for (; (t.len > 0) && blank(t.at[0]); t.len--)
		t.at++;
	for (; (t.len > 0) && blank(t.at[t.len - 1]); t.len--)
		;
	return t;
}

/* cuts off and returns what stands before the next "end", or everything */
static gwText text_cut(gwText* t, char end)
{
	const char* found = (t->len > 0) ? memchr(t->at, end, t->len) : NULL;
	const gwText first = { t->at, found ? (size_t)(found - t->at) : t->len };
	const size_t gone = first.len + (found ? 1 : 0);
	t->at += gone;
	t->len -= gone;
	return first;
}

static bool list_has(gwText list, const char* word, bool (*same)(gwText, const char*))
{
	while (list.len > 0)
	{
		if (same(text_trim(text_cut(&list, ',')), word))
			return true;
	}
	return false;
}

/* nothing, or ":" and a port */
static bool port_or_none(gwText t)
{
	unsigned port = 0;
	if (t.len == 0)
		return true;
	if ((t.at[0] != ':') || (t.len < 2) || (t.len > 6) || (t.at[1] == '0'))
		return false;
	for (size_t x = 1; x < t.len; x++)
	{
		if ((t.at[x] < '0') || (t.at[x] > '9'))
			return false;
		port = 10 * port + (unsigned)(t.at[x] - '0');
	}
	return port <= 65535;
}

/* host or host:port, where the host is a name of this computer only the computer itself answers
 * to. A name from the DNS never is, wherever it leads today. */
static bool host_is_loopback(gwText t)
{
	char address[INET_ADDRSTRLEN] = { 0 };
	struct in_addr four = { 0 };

	if (text_is((gwText){ t.at, t.len < 5 ? t.len : 5 }, "[::1]"))
		return port_or_none((gwText){ t.at + 5, t.len - 5 });
	const char* colon = (t.len > 0) ? memchr(t.at, ':', t.len) : NULL;
	const gwText host = { t.at, colon ? (size_t)(colon - t.at) : t.len };
	if (!port_or_none((gwText){ t.at + host.len, t.len - host.len }))
		return false;
	if (text_like(host, "localhost"))
		return true;
	if (host.len >= sizeof(address))
		return false;
	memcpy(address, host.at, host.len);
	return (inet_pton(AF_INET, address, &four) == 1) && ((ntohl(four.s_addr) >> 24) == 127);
}

/* @return what follows "start", nothing when it doesn't start so */
static gwText text_after(gwText t, const char* start)
{
	const size_t len = strlen(start);
	if ((t.len < len) || (memcmp(t.at, start, len) != 0))
		return (gwText){ t.at, 0 };
	return (gwText){ t.at + len, t.len - len };
}

/* A host as a browser writes it. One that ends in a number is an address, in the one form an
 * address is written in: a browser turns https://127.1 into https://127.0.0.1. */
static bool host_right(gwText host)
{
	char address[INET6_ADDRSTRLEN + 1] = { 0 };
	struct in_addr four = { 0 };
	gwText rest = host;
	gwText part = { host.at, 0 };
	if ((host.len > 0) && (host.at[host.len - 1] == '.'))
		rest.len--; /* https://a.b. is another host than https://a.b, and there is such a thing */
	if (rest.len == 0)
		return false;
	while (rest.len > 0)
	{
		const size_t before = rest.len;
		part = text_cut(&rest, '.');
		for (size_t x = 0; x < part.len; x++)
		{
			if (!letter_or_digit(part.at[x]) && (part.at[x] != '-') && (part.at[x] != '_'))
				return false;
		}
		if ((part.len == 0) || ((rest.len == 0) && (part.len < before)))
			return false; /* two dots, or one more at the end */
	}
	const bool hex = (part.len >= 2) && (part.at[0] == '0') && (part.at[1] == 'x');
	size_t digits = hex ? 2 : 0;
	while ((digits < part.len) && strchr(hex ? "0123456789abcdef" : "0123456789", part.at[digits]))
		digits++;
	if (digits < part.len)
		return true;
	if (host.len >= sizeof(address))
		return false;
	memcpy(address, host.at, host.len);
	return inet_pton(AF_INET, address, &four) == 1;
}

/* "[" address "]", the address in the one short form */
static bool six_right(gwText t)
{
	char address[INET6_ADDRSTRLEN] = { 0 };
	char again[INET6_ADDRSTRLEN] = { 0 };
	struct in6_addr six = { 0 };
	if ((t.len < 4) || (t.len - 2 >= sizeof(address)) || (t.at[t.len - 1] != ']'))
		return false;
	memcpy(address, t.at + 1, t.len - 2);
	return (inet_pton(AF_INET6, address, &six) == 1) &&
	       inet_ntop(AF_INET6, &six, again, sizeof(again)) && (strcmp(address, again) == 0);
}

static bool origin_right(gwText t)
{
	for (size_t x = 0; x < t.len; x++)
	{
		if ((t.at[x] >= 'A') && (t.at[x] <= 'Z'))
			return false;
	}
	const bool plain = text_after(t, "http://").len > 0;
	const gwText rest = text_after(t, plain ? "http://" : "https://");
	size_t host = 0;
	while ((host < rest.len) && ((rest.at[0] == '[') || (rest.at[host] != ':')))
	{
		if (rest.at[host++] == ']')
			break;
	}
	const gwText port = { rest.at + host, rest.len - host };
	/* a browser leaves out the port everybody knows: with it the entry would never match */
	if (!port_or_none(port) || text_is(port, plain ? ":80" : ":443"))
		return false;
	if (plain)
		return host_is_loopback(rest);
	const gwText name = { rest.at, host };
	return ((host > 0) && (name.at[0] == '[')) ? six_right(name) : host_right(name);
}

const char* gw_origins_wrong(const char* origins)
{
	const char* at = origins;
	while (*origins != '\0')
	{
		const size_t len = strcspn(at, ",");
		if (!origin_right((gwText){ at, len }))
			return at;
		if (at[len] == '\0')
			break;
		at += len + 1;
	}
	return NULL;
}

/* letter for letter: a browser always writes an origin in the same way */
static bool origin_allowed(gwText origin, const char* origins)
{
	gwText list = { origins, strlen(origins) };
	while (list.len > 0)
	{
		const gwText one = text_cut(&list, ',');
		if ((one.len > 0) && (one.len == origin.len) && (memcmp(one.at, origin.at, one.len) == 0))
			return true;
	}
	return false;
}

/* what somebody else wrote goes into our log: one line, no control characters, no quote that ends
 * ours */
static void origin_keep(gwRequest* r, gwText origin)
{
	static const char more[] = "...";
	const size_t most = sizeof(r->origin) - sizeof(more);
	size_t x = 0;
	for (; (x < origin.len) && (x < most); x++)
	{
		const char c = origin.at[x];
		r->origin[x] = ((c > ' ') && (c <= '~') && (c != '"') && (c != '\\')) ? c : '?';
	}
	memcpy(&r->origin[x], more, x < origin.len ? sizeof(more) : 0);
}

/* 16 bytes in base64, written in the one right way: 22 characters, the last of them with 4 unused
 * bits that are 0, and "==" */
static bool key_right(gwText key)
{
	if ((key.len != 24) || (memcmp(key.at + 22, "==", 2) != 0) || (key.at[21] == '\0') ||
	    !strchr("AQgw", key.at[21]))
		return false;
	for (size_t x = 0; x < 21; x++)
	{
		if (!letter_or_digit(key.at[x]) && (key.at[x] != '+') && (key.at[x] != '/'))
			return false;
	}
	return true;
}

static bool key_answer(gwRequest* r, gwText key)
{
	static const char fixed[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
	unsigned char both[24 + sizeof(fixed) - 1];
	unsigned char hash[SHA_DIGEST_LENGTH];
	unsigned char text[sizeof(r->accept)];
	memcpy(both, key.at, 24);
	memcpy(both + 24, fixed, sizeof(fixed) - 1);
	if (!SHA1(both, sizeof(both), hash) ||
	    (EVP_EncodeBlock(text, hash, sizeof(hash)) != (int)sizeof(text) - 1))
		return false;
	memcpy(r->accept, text, sizeof(r->accept));
	return true;
}

static int refuse(gwRequest* r, int status, const char* why)
{
	r->why = why;
	return status;
}

/* the lines after the first one. @return 0 or the status it is refused with */
static int headers_read(gwRequest* r, gwText rest, gwText found[HEADERS])
{
	while (rest.len > 0)
	{
		gwText line = text_cut(&rest, '\n');
		line.len--; /* the CR: every line has one, gw_request_add() saw to that */
		if (line.len == 0)
			break;
		if (blank(line.at[0]))
			return refuse(r, 400, "a folded line");
		if (!memchr(line.at, ':', line.len))
			return refuse(r, 400, "a line without a colon");
		const gwText name = text_cut(&line, ':');
		const gwText value = text_trim(line);
		if (!text_token(name))
			return refuse(r, 400, "a header with a wrong name");
		for (size_t x = 0; x < HEADERS; x++)
		{
			if (!text_like(name, names[x]))
				continue;
			if (found[x].at)
				return refuse(r, 400, "a header that may come once came twice");
			found[x] = value;
			if (x == ORIGIN)
				origin_keep(r, value);
		}
	}
	return 0;
}

static int request_check(gwRequest* r, const char* origins)
{
	gwText found[HEADERS] = { 0 };
	gwText rest = { r->text, r->used };
	gwText line = text_cut(&rest, '\n');
	line.len--;
	const gwText method = text_cut(&line, ' ');
	const gwText path = text_cut(&line, ' ');

	const int status = headers_read(r, rest, found);
	if (status != 0)
		return status;
	if (!text_token(method) || (path.len == 0) || !text_is(line, "HTTP/1.1"))
		return refuse(r, 400, "not a request of HTTP/1.1");
	if (!text_is(method, "GET"))
		return refuse(r, 405, "not GET");
	if (!text_is(path, "/"))
		return refuse(r, 404, "another path than /");
	if (found[LENGTH].at || found[ENCODING].at)
		return refuse(r, 400, "a request with a body");
	/* The second lock: a page whose own name was made to lead here (DNS rebinding) names itself */
	if (!found[HOST].at || !host_is_loopback(found[HOST]))
		return refuse(r, 400, "asked for under a name that isn't this computer's own");
	if (!found[UPGRADE].at || !text_like(found[UPGRADE], "websocket") || !found[CONNECTION].at ||
	    !list_has(found[CONNECTION], "upgrade", text_like))
		return refuse(r, 426, "no WebSocket");
	if (!found[VERSION].at || !text_is(found[VERSION], "13"))
		return refuse(r, 426, "another version of WebSocket than 13");
	if (!found[ORIGIN].at)
		return refuse(r, 403, "it names no page (no Origin)");
	if (!origin_allowed(found[ORIGIN], origins))
		return refuse(r, 403, "this page is not on the list");
	if (!found[KEY].at || !key_right(found[KEY]))
		return refuse(r, 400, "no right Sec-WebSocket-Key");
	/* the answer may only name what was asked for, and we speak nothing but this */
	r->binary = found[PROTOCOL].at && list_has(found[PROTOCOL], "binary", text_is);
	if (found[PROTOCOL].at && !r->binary)
		return refuse(r, 400, "another subprotocol than binary");
	if (!key_answer(r, found[KEY]))
		return refuse(r, 503, "no SHA-1 here");
	return 101;
}

int gw_request_add(gwRequest* r, const char* data, size_t len, const char* origins)
{
	for (size_t x = 0; x < len; x++)
	{
		const char c = data[x];
		const char before = r->used > 0 ? r->text[r->used - 1] : '\0';
		if (r->used == sizeof(r->text))
			return refuse(r, 400, "a request that is too long");
		if ((c == '\n') != (before == '\r'))
			return refuse(r, 400, "a line that doesn't end with CR LF");
		/* above 0x7e: only in values nobody here reads, a cookie for instance */
		if (((c >= 0) && (c < ' ') && (c != '\t') && (c != '\r') && (c != '\n')) || (c == 0x7f))
			return refuse(r, 400, "a control character");
		r->text[r->used++] = c;
		if ((c != '\n') || (r->used < 4) || (memcmp(&r->text[r->used - 4], "\r\n\r\n", 4) != 0))
			continue;
		/* a browser waits for our answer before it sends more */
		if (x + 1 < len)
			return refuse(r, 400, "more bytes before the answer");
		return request_check(r, origins);
	}
	return 0;
}

size_t gw_request_answer(const gwRequest* r, int status, char* out, size_t size)
{
	int len = 0;
	if (status == 101)
		len = snprintf(out, size,
		               "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
		               "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n%s\r\n",
		               r->accept, r->binary ? "Sec-WebSocket-Protocol: binary\r\n" : "");
	else
	{
		const char* text = "400 Bad Request";
		const char* more = "Connection: close\r\n";
		if (status == 403)
			text = "403 Forbidden";
		else if (status == 404)
			text = "404 Not Found";
		else if (status == 405)
		{
			text = "405 Method Not Allowed";
			more = "Connection: close\r\nAllow: GET\r\n";
		}
		else if (status == 426)
		{
			text = "426 Upgrade Required";
			more = "Connection: close, Upgrade\r\nUpgrade: websocket\r\n"
			       "Sec-WebSocket-Version: 13\r\n";
		}
		else if (status == 503)
			text = "503 Service Unavailable";
		len = snprintf(out, size, "HTTP/1.1 %s\r\n%sContent-Length: 0\r\n\r\n", text, more);
	}
	return ((len > 0) && ((size_t)len < size)) ? (size_t)len : 0;
}
