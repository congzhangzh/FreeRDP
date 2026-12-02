/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The session manager's listen addresses (--bind a,b,...) and what a missing one does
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

#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

#include "sesman_bind.h"
#include "../shadow_bind.h"

/* an entry that must be an IPv4 or IPv6 address: one with a colon (no host name has one), or
 * one of digits and dots only; anything else is a host name */
static bool looks_numeric(const char* host)
{
	if (strchr(host, ':'))
		return true;
	for (const char* c = host; *c; c++)
	{
		if (!(((*c >= '0') && (*c <= '9')) || (*c == '.')))
			return false;
	}
	return host[0] != '\0';
}

static bool numeric_ok(const char* host)
{
	struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_flags = AI_NUMERICHOST | AI_PASSIVE };
	struct addrinfo* res = NULL;
	if (getaddrinfo(host, NULL, &hints, &res) != 0)
		return false;
	freeaddrinfo(res);
	return true;
}

bool sesman_bind_parse(const char* value, SesmanBindList* list, char* why, size_t whySize)
{
	if (!list || !why || (whySize == 0))
		return false;
	memset(list, 0, sizeof(*list));
	why[0] = '\0';
	if (!value)
	{
		list->entries[0].shown[0] = '*';
		list->count = 1;
		return true;
	}

	const char* at = value;
	for (;;)
	{
		const char* comma = strchr(at, ',');
		const size_t length = comma ? (size_t)(comma - at) : strlen(at);
		char entry[SESMAN_BIND_HOST_MAX + 3] = { 0 };
		if (length == 0)
		{
			(void)snprintf(why, whySize, "--bind '%s': an empty address in the list", value);
			return false;
		}
		if (length >= sizeof(entry))
		{
			(void)snprintf(why, whySize, "--bind: an address longer than %d characters",
			               SESMAN_BIND_HOST_MAX - 1);
			return false;
		}
		memcpy(entry, at, length);
		if (list->count == SESMAN_BIND_MAX)
		{
			(void)snprintf(why, whySize, "--bind '%s': at most %d addresses", value,
			               SESMAN_BIND_MAX);
			return false;
		}

		SesmanBind* bind = &list->entries[list->count];
		if (!shadow_bind_address_host(entry, bind->host, sizeof(bind->host)))
		{
			(void)snprintf(why, whySize,
			               "--bind '%s': malformed (an IPv6 address goes in brackets, [::1])",
			               entry);
			return false;
		}
		if (looks_numeric(bind->host) && !numeric_ok(bind->host))
		{
			(void)snprintf(why, whySize, "--bind '%s': not an IPv4 or IPv6 address", entry);
			return false;
		}
		(void)snprintf(bind->shown, sizeof(bind->shown), strchr(bind->host, ':') ? "[%s]" : "%s",
		               bind->host);
		for (size_t x = 0; x < list->count; x++)
		{
			if (strcmp(list->entries[x].host, bind->host) == 0)
			{
				(void)snprintf(why, whySize, "--bind '%s': given twice", entry);
				return false;
			}
		}
		list->count++;
		if (!comma)
			return true;
		at = comma + 1;
	}
}

bool sesman_missing_parse(const char* word, SesmanMissing* missing)
{
	if (!word || !missing)
		return false;
	if (strcmp(word, "retry") == 0)
		*missing = SESMAN_MISSING_RETRY;
	else if (strcmp(word, "error") == 0)
		*missing = SESMAN_MISSING_ERROR;
	else
		return false;
	return true;
}
