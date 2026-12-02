/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM client: which cameras are announced (device:<id> arguments)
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

#include <stdlib.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/string.h>

#include <freerdp/channels/log.h>

#include "camera_device_filter.h"

#define TAG CHANNELS_TAG("rdpecam-enum.client")

typedef struct
{
	char* id;      /* without the leading '-' */
	BOOL excluded; /* given as -<id> */
	BOOL seen;     /* found by the last enumeration */
} EcamFilterEntry;

struct s_ECAM_DEVICE_FILTER
{
	EcamFilterEntry* entries;
	size_t count;
	BOOL all;      /* "*" given: every camera, but the excluded ones */
	BOOL includes; /* at least one <id> given */
};

static BOOL ecam_device_filter_add(ECAM_DEVICE_FILTER* filter, const char* id, size_t len)
{
	WINPR_ASSERT(filter);
	WINPR_ASSERT(id);

	const BOOL excluded = (id[0] == '-');
	if (excluded)
	{
		id++;
		len--;
	}

	if (!excluded && (len == 1) && (id[0] == '*'))
	{
		filter->all = TRUE;
		return TRUE;
	}

	EcamFilterEntry* entries =
	    (EcamFilterEntry*)realloc(filter->entries, (filter->count + 1) * sizeof(EcamFilterEntry));
	if (!entries)
		return FALSE;
	filter->entries = entries;

	EcamFilterEntry* entry = &filter->entries[filter->count];
	entry->id = strndup(id, len);
	entry->excluded = excluded;
	entry->seen = FALSE;
	if (!entry->id)
		return FALSE;
	filter->count++;
	if (!excluded)
		filter->includes = TRUE;
	return TRUE;
}

ECAM_DEVICE_FILTER* ecam_device_filter_new(const ADDIN_ARGV* args, BOOL* malformed)
{
	WINPR_ASSERT(malformed);
	*malformed = FALSE;

	ECAM_DEVICE_FILTER* filter = (ECAM_DEVICE_FILTER*)calloc(1, sizeof(ECAM_DEVICE_FILTER));
	if (!filter)
		return nullptr;

	const size_t prefixLen = strlen(RDPECAM_DEVICE_ARG);
	/* argv[0] is the channel's name */
	for (int x = 1; args && (x < args->argc); x++)
	{
		const char* arg = args->argv[x];
		if (!arg || (strncmp(arg, RDPECAM_DEVICE_ARG, prefixLen) != 0))
			continue;

		const char* value = &arg[prefixLen];
		if (!rdpecam_device_arg_valid(value))
		{
			WLog_ERR(TAG,
			         "camera: \"%s\" is not a valid argument: give " RDPECAM_DEVICE_ARG
			         "<id> with an id from /list:camera, " RDPECAM_DEVICE_ARG
			         "* or " RDPECAM_DEVICE_ARG "-<id>",
			         arg);
			*malformed = TRUE;
			goto fail;
		}

		const char* cur = value;
		while (*cur)
		{
			const char* end = strchr(cur, ';');
			const size_t len = end ? (size_t)(end - cur) : strlen(cur);
			if ((len > 0) && !ecam_device_filter_add(filter, cur, len))
				goto fail;
			if (!end)
				break;
			cur = end + 1;
		}
	}
	return filter;

fail:
	ecam_device_filter_free(filter);
	return nullptr;
}

void ecam_device_filter_free(ECAM_DEVICE_FILTER* filter)
{
	if (!filter)
		return;
	for (size_t x = 0; x < filter->count; x++)
		free(filter->entries[x].id);
	free(filter->entries);
	free(filter);
}

BOOL ecam_device_filter_active(const ECAM_DEVICE_FILTER* filter)
{
	return filter && (filter->all || (filter->count > 0));
}

BOOL ecam_device_filter_wants(ECAM_DEVICE_FILTER* filter, const char* deviceId, const char** reason)
{
	const char* dummy = nullptr;
	if (!reason)
		reason = &dummy;

	if (!ecam_device_filter_active(filter))
	{
		*reason = "no " RDPECAM_DEVICE_ARG " argument: every camera";
		return TRUE;
	}
	if (!deviceId)
	{
		*reason = "the camera has no id";
		return FALSE;
	}

	BOOL listed = FALSE;
	BOOL excluded = FALSE;
	for (size_t x = 0; x < filter->count; x++)
	{
		EcamFilterEntry* entry = &filter->entries[x];
		if (strcmp(entry->id, deviceId) != 0)
			continue;
		entry->seen = TRUE;
		if (entry->excluded)
			excluded = TRUE;
		else
			listed = TRUE;
	}

	if (excluded)
	{
		*reason = "excluded by " RDPECAM_DEVICE_ARG "-<id>";
		return FALSE;
	}
	if (listed)
	{
		*reason = "listed by " RDPECAM_DEVICE_ARG "<id>";
		return TRUE;
	}
	if (filter->all || !filter->includes)
	{
		*reason = filter->all ? RDPECAM_DEVICE_ARG "* (every camera)"
		                      : "only " RDPECAM_DEVICE_ARG "-<id> given (every other camera)";
		return TRUE;
	}
	*reason = "not in the " RDPECAM_DEVICE_ARG "<id> list";
	return FALSE;
}

void ecam_device_filter_begin(ECAM_DEVICE_FILTER* filter)
{
	if (!filter)
		return;
	for (size_t x = 0; x < filter->count; x++)
		filter->entries[x].seen = FALSE;
}

size_t ecam_device_filter_end(const ECAM_DEVICE_FILTER* filter)
{
	size_t missing = 0;
	if (!filter)
		return 0;
	for (size_t x = 0; x < filter->count; x++)
	{
		const EcamFilterEntry* entry = &filter->entries[x];
		if (entry->excluded || entry->seen)
			continue;
		WLog_WARN(TAG,
		          "camera: " RDPECAM_DEVICE_ARG "%s names no camera of this computer: not "
		          "announced (/list:camera lists the ids)",
		          entry->id);
		missing++;
	}
	return missing;
}
