/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Session hub: test the door for browsers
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
#include <sys/stat.h>
#include <unistd.h>

#include "../hub_line.c" /* what a browser asks for has no name outside of it */
#include "../hub_register.h"
#include "../hub_web.h"

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

#define NOW ((time_t)1800000000)
#define DAY ((time_t)24 * 3600)

static char folder[] = "/tmp/TestHubWeb.XXXXXX";

static hubJoin join(char digit, int browser, const char* code, hubDevice* dev)
{
	char secret[HUB_SECRET_MAX];
	char hub[HUB_FINGERPRINT];
	*dev = (hubDevice){ .kind = HUB_APP, .browser = browser };
	memset(dev->fingerprint, digit, HUB_FINGERPRINT - 1);
	return hub_code_split(code, secret, hub) == 0 ? hub_join(folder, dev, 0, secret, NOW)
	                                              : HUB_FAILED;
}

/* the mark is kept, and a code is for a browser or for the app, never for both */
static int test_mark(void)
{
	char code[HUB_CODE_MAX];
	hubDevice dev;
	hubDevices d;
	CHECK(hub_invite(folder, HUB_APP, NOW, code) == 0);
	CHECK(join('a', 1, code, &dev) == HUB_CODE_KIND);
	CHECK(join('a', 0, code, &dev) == HUB_JOINED);
	CHECK(hub_invite_browser(folder, NOW, code) == 0);
	CHECK(join('b', 0, code, &dev) == HUB_CODE_KIND);
	CHECK(join('b', 1, code, &dev) == HUB_JOINED);
	CHECK(hub_rename(folder, dev.fingerprint, "sofa") == HUB_JOINED);
	CHECK((hub_devices_read(folder, &d) == 0) && (d.count == 2));
	CHECK(!d.list[0].browser && d.list[1].browser && (d.list[1].kind == HUB_APP));
	CHECK(strcmp(hub_device_word(&d.list[0]), "app") == 0);
	CHECK(strcmp(hub_device_word(&d.list[1]), "browser") == 0);
	return 0;
}

/* open while a browser is on the list, and as long as a code for one is known */
static int test_door(void)
{
	char code[HUB_CODE_MAX];
	hubDevices d;
	const time_t later = NOW + HUB_CODE_TIME + HUB_CODE_KEPT;
	CHECK((hub_devices_read(folder, &d) == 0) && hub_browsers(folder, &d, later));
	CHECK(hub_remove(folder, "sofa") == 0);
	CHECK(hub_devices_read(folder, &d) == 0);
	CHECK(hub_browsers(folder, &d, later - 1) && !hub_browsers(folder, &d, later));
	CHECK(hub_invite(folder, HUB_APP, later, code) == 0);
	CHECK(!hub_browsers(folder, &d, later));
	CHECK(hub_invite_browser(folder, later, code) == 0);
	CHECK(hub_browsers(folder, &d, later));
	return 0;
}

static int origin(const char* page, const char* want)
{
	char out[64];
	const int rc = hub_web_origin(page, out, sizeof(out));
	return want ? (rc == 0) && (strcmp(out, want) == 0) : rc != 0;
}

static int test_pages(void)
{
	char pages[HUB_PAGES_MAX];
	char page[64];
	CHECK(origin("https://Example.org/web/?a=1", "https://example.org"));
	CHECK(origin("https://example.org:443/", "https://example.org"));
	CHECK(origin("http://127.0.0.1:8080", "http://127.0.0.1:8080"));
	CHECK(origin("https://[::1]:444/x", "https://[::1]:444"));
	CHECK(origin("example.org", NULL) && origin("https://", NULL) && origin("https://a/#b", NULL) &&
	      origin("ftp://a/", NULL));
	CHECK(origin("https://a,https://b/", NULL) && origin("https://a b/", NULL));
	CHECK(origin("https://a\nhttps://b/", NULL) && origin("https://user@a/", NULL));
	hub_web_pages(folder, pages);
	CHECK(pages[0] == '\0');
	CHECK(hub_web_page_add(folder, "https://example.org/web/") == 0);
	CHECK(hub_web_page_add(folder, "https://example.org/other") == 0);
	CHECK(hub_web_page_add(folder, "http://127.0.0.1:8080/") == 0);
	hub_web_pages(folder, pages);
	CHECK(strcmp(pages, "https://example.org,http://127.0.0.1:8080") == 0);
	for (int x = 2; x < HUB_PAGES; x++)
	{
		(void)snprintf(page, sizeof(page), "https://p%d.example/", x);
		CHECK(hub_web_page_add(folder, page) == 0);
	}
	CHECK(hub_web_page_add(folder, "https://onemore.example/") != 0);
	CHECK(hub_web_page_add(folder, "https://example.org/") == 0);
	return 0;
}

/* a year of certificates, the same after a restart, and one for each day in it */
static int test_certs(void)
{
	static wtCertChain a;
	static wtCertChain b;
	struct stat st;
	char name[128];
	CHECK((hub_web_certs(folder, NOW, &a) == 0) && (a.n > 30));
	CHECK((hub_web_certs(folder, NOW + DAY, &b) == 0) && (b.n >= a.n));
	CHECK(memcmp(a.c[0].hash, b.c[0].hash, sizeof(a.c[0].hash)) == 0);
	for (time_t t = NOW; t < NOW + 365 * DAY; t += DAY)
		CHECK(wtcerts_current(&a, t));
	/* the link has today's and the next: good for whoever comes back within 12 days */
	CHECK(wtcerts_current(&a, NOW + 13 * DAY) == &a.c[1]);
	(void)snprintf(name, sizeof(name), "%s/web", folder);
	CHECK((stat(name, &st) == 0) && ((st.st_mode & 0777) == 0700));
	(void)snprintf(name, sizeof(name), "%s/web/wt-%lld.pem", folder, (long long)a.c[0].notBefore);
	CHECK((stat(name, &st) == 0) && ((st.st_mode & 0777) == 0600));
	wtcerts_free(&a);
	wtcerts_free(&b);
	return 0;
}

/* one request a session: a second one is not even decoded, it ends the line */
static int test_request(void)
{
	const uint8_t asks[] = { 0x01, 0x03, 0x00, 0x00, 0xCF }; /* HEADERS: :method CONNECT */
	const uint8_t skip[] = { 0x21, 0x01, 0x00 };             /* a frame nobody knows */
	hubTls tls = { 0 };
	hubLine* line = calloc(1, sizeof(hubLine));
	CHECK(line);
	line->tls = &tls;
	CHECK((hub_web_request(line, asks, 4) == 0) && !line->webAnswer.used);
	CHECK((hub_web_request(line, &asks[4], 1) == 0) && line->webAnswer.used);
	const uint64_t end = line->webAnswer.end;
	CHECK((end > 0) && line->webAnswer.fin && !line->webAccepted && line->webWhy);
	CHECK((hub_web_request(line, skip, sizeof(skip)) == 0) && (line->webRequestLen == 0));
	CHECK((hub_web_request(line, asks, sizeof(asks)) != 0) && (line->webAnswer.end == end));
	hub_pipe_clear(&line->webAnswer);
	free(line);
	return 0;
}

int main(void)
{
	char key[128];
	char crt[128];
	char clean[128];
	char fingerprint[HUB_FINGERPRINT];
	int bad = 0;
	if (!mkdtemp(folder))
		return 1;
	(void)snprintf(key, sizeof(key), "%s/line.key", folder);
	(void)snprintf(crt, sizeof(crt), "%s/line.crt", folder);
	if (hub_key_make(key, crt, fingerprint) != 0)
		return 1;
#define RUN(x)                                             \
	do                                                     \
	{                                                      \
		const int rc = (x);                                \
		(void)printf("%s %s\n", rc ? "FAIL" : "ok  ", #x); \
		bad += rc != 0;                                    \
	} while (0)
	RUN(test_mark());
	RUN(test_door());
	RUN(test_pages());
	RUN(test_certs());
	RUN(test_request());
	(void)snprintf(clean, sizeof(clean), "rm -rf %s", folder);
	bad += system(clean) != 0;
	return bad ? 1 : 0;
}
