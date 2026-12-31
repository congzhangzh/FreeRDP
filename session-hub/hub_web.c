/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Session hub: the door for browsers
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

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hub_file.h"
#include "hub_register.h"
#include "hub_web.h"

static int hub_web_folder(const char* folder, char* name, size_t size)
{
	const int n = snprintf(name, size, "%s/web", folder);
	return (n > 0) && ((size_t)n < size) ? 0 : -1;
}

int hub_web_certs(const char* folder, time_t now, wtCertChain* chain)
{
	char dir[512];
	const int lock = hub_web_folder(folder, dir, sizeof(dir)) == 0 ? hub_lock(folder) : -1;
	if (lock < 0)
		return -1;
	const BOOL ok = wtcerts_ensure(dir, now, chain);
	(void)close(lock);
	return ok ? 0 : -1;
}

int hub_web_origin(const char* page, char* origin, size_t size)
{
	const size_t scheme = strncmp(page, "https://", 8) == 0  ? 8
	                      : strncmp(page, "http://", 7) == 0 ? 7
	                                                         : 0;
	const size_t host = strcspn(&page[scheme], "/?#");
	/* what the link needs is put after a # */
	if ((scheme == 0) || (host == 0) || (scheme + host >= size) || strpbrk(page, "# \t\r\n"))
		return -1;
	for (size_t x = 0; x < scheme + host; x++)
	{
		const unsigned char c = (unsigned char)page[x];
		if ((x >= scheme) && !isalnum(c) && !strchr("-.:[]", c))
			return -1;
		origin[x] = (char)tolower(c);
	}
	origin[scheme + host] = '\0';
	/* a browser leaves out the port everybody expects */
	char* port = strrchr(origin, ':');
	if (port && (strcmp(port, scheme == 8 ? ":443" : ":80") == 0))
		*port = '\0';
	return 0;
}

void hub_web_pages(const char* folder, char pages[HUB_PAGES_MAX])
{
	char name[512];
	char line[256];
	size_t len = 0;
	pages[0] = '\0';
	(void)snprintf(name, sizeof(name), "%s/web/pages", folder);
	FILE* f = fopen(name, "re");
	while (f && fgets(line, sizeof(line), f))
	{
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] && (line[0] != '#') && (len + strlen(line) + 2 < HUB_PAGES_MAX))
			len += (size_t)snprintf(&pages[len], HUB_PAGES_MAX - len, "%s%s", len ? "," : "", line);
	}
	if (f)
		(void)fclose(f);
}

int hub_web_page_add(const char* folder, const char* page)
{
	char dir[512];
	char origin[200];
	char pages[HUB_PAGES_MAX];
	char tmp[600];
	size_t count = 0;
	int rc = -1;
	if ((hub_web_folder(folder, dir, sizeof(dir)) != 0) ||
	    (hub_web_origin(page, origin, sizeof(origin)) != 0))
		return -1;
	const int lock = hub_lock(folder);
	if (lock < 0)
		return -1;
	(void)mkdir(dir, 0700); /* it may be there */
	hub_web_pages(folder, pages);
	FILE* f = hub_write_begin(dir, "pages.new", tmp, sizeof(tmp));
	int known = 0;
	char* more = NULL;
	for (const char* one = strtok_r(pages, ",", &more); f && one; one = strtok_r(NULL, ",", &more))
	{
		known |= strcmp(one, origin) == 0;
		count++;
		(void)fprintf(f, "%s\n", one);
	}
	if (f && !known)
		(void)fprintf(f, "%s\n", origin);
	if (f && !known && (count >= HUB_PAGES))
	{
		(void)fclose(f);
		(void)unlink(tmp);
	}
	else if (f)
		rc = hub_write_end(f, tmp, dir, "pages");
	(void)close(lock);
	return rc;
}
