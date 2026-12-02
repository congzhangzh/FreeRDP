/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM client: device:<id> picks the cameras that are announced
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

#include "../camera_device_filter.h"

#define CAM_A "usb-0000:00:14.0-1"
#define CAM_B "mf-1A2B3C4D"
#define CAM_C "avf-0F0E0D0C"

static int test_arg_valid(void)
{
	const struct
	{
		const char* value;
		BOOL valid;
	} cases[] = {
		{ CAM_A, TRUE },
		{ "*", TRUE },
		{ "-" CAM_B, TRUE },
		{ CAM_A ";" CAM_B, TRUE }, /* camerastoredirect's ';' list */
		{ CAM_A ";", TRUE },       /* a trailing ';' */
		{ "\\\\?\\usb#vid_046d&pid_0825&mi_00#7&1&0&0000#{e5323777}\\global", TRUE },
		{ "", FALSE },  /* device: */
		{ ";", FALSE }, /* no id at all */
		{ "-", FALSE }, /* a bare - */
		{ CAM_A ";-", FALSE },
		{ "-*", FALSE },     /* every camera excluded: leave the channel out */
		{ "usb 1", FALSE },  /* a space */
		{ "usb\t1", FALSE }, /* a control character */
		{ "usb\x7f", FALSE },
		{ nullptr, FALSE },
	};
	int rc = 0;
	for (size_t i = 0; i < ARRAYSIZE(cases); i++)
	{
		if (rdpecam_device_arg_valid(cases[i].value) != cases[i].valid)
		{
			(void)fprintf(stderr, "rdpecam_device_arg_valid(\"%s\") is not %d\n",
			              cases[i].value ? cases[i].value : "(null)", cases[i].valid);
			rc = -1;
		}
	}
	return rc;
}

/** the filter of these arguments: which of CAM_A, CAM_B, CAM_C it announces, as "ABC" with
 *  '-' for one not announced, and how many listed ids it did not find among the three */
static BOOL check(const char* name, const char* const* argv, int argc, const char* expected,
                  size_t expectedMissing)
{
	ADDIN_ARGV* args = freerdp_addin_argv_new((size_t)argc, argv);
	if (!args)
		return FALSE;

	BOOL malformed = TRUE;
	ECAM_DEVICE_FILTER* filter = ecam_device_filter_new(args, &malformed);
	freerdp_addin_argv_free(args);
	if (!filter || malformed)
	{
		(void)fprintf(stderr, "%s: no filter\n", name);
		ecam_device_filter_free(filter);
		return FALSE;
	}

	const char* ids[] = { CAM_A, CAM_B, CAM_C };
	char got[4] = "---";
	ecam_device_filter_begin(filter);
	for (size_t x = 0; x < ARRAYSIZE(ids); x++)
	{
		const char* reason = nullptr;
		if (ecam_device_filter_wants(filter, ids[x], &reason))
			got[x] = (char)('A' + x);
		if (!reason || (strlen(reason) == 0))
		{
			(void)fprintf(stderr, "%s: no reason for %s\n", name, ids[x]);
			ecam_device_filter_free(filter);
			return FALSE;
		}
	}
	const size_t missing = ecam_device_filter_end(filter);
	ecam_device_filter_free(filter);

	if ((strcmp(got, expected) != 0) || (missing != expectedMissing))
	{
		(void)fprintf(
		    stderr, "%s: announced %s (expected %s), %" PRIuz " not found (expected %" PRIuz ")\n",
		    name, got, expected, missing, expectedMissing);
		return FALSE;
	}
	return TRUE;
}

static int test_filter(void)
{
	int rc = 0;
	{
		/* no device: = every camera, as before device: was read */
		const char* argv[] = { "rdpecam" };
		if (!check("none", argv, ARRAYSIZE(argv), "ABC", 0))
			rc = -1;
	}
	{
		/* other arguments are not device: ones */
		const char* argv[] = { "rdpecam", "sys:v4l", "encode:1", "quality:2" };
		if (!check("other", argv, ARRAYSIZE(argv), "ABC", 0))
			rc = -1;
	}
	{
		const char* argv[] = { "rdpecam", "device:" CAM_B };
		if (!check("one", argv, ARRAYSIZE(argv), "-B-", 0))
			rc = -1;
	}
	{
		const char* argv[] = { "rdpecam", "device:" CAM_A, "device:" CAM_C };
		if (!check("two", argv, ARRAYSIZE(argv), "A-C", 0))
			rc = -1;
	}
	{
		const char* argv[] = { "rdpecam", "device:" CAM_A ";" CAM_C ";" };
		if (!check("semicolons", argv, ARRAYSIZE(argv), "A-C", 0))
			rc = -1;
	}
	{
		/* an id no camera has: not announced, warned about */
		const char* argv[] = { "rdpecam", "device:" CAM_A, "device:usb-gone" };
		if (!check("gone", argv, ARRAYSIZE(argv), "A--", 1))
			rc = -1;
	}
	{
		/* only an id no camera has: nothing announced, never every camera */
		const char* argv[] = { "rdpecam", "device:usb-gone" };
		if (!check("only gone", argv, ARRAYSIZE(argv), "---", 1))
			rc = -1;
	}
	{
		const char* argv[] = { "rdpecam", "device:*" };
		if (!check("all", argv, ARRAYSIZE(argv), "ABC", 0))
			rc = -1;
	}
	{
		const char* argv[] = { "rdpecam", "device:-" CAM_B };
		if (!check("all but", argv, ARRAYSIZE(argv), "A-C", 0))
			rc = -1;
	}
	{
		const char* argv[] = { "rdpecam", "device:*", "device:-" CAM_A };
		if (!check("all but, with *", argv, ARRAYSIZE(argv), "-BC", 0))
			rc = -1;
	}
	{
		/* excluded wins over listed */
		const char* argv[] = { "rdpecam", "device:" CAM_A, "device:" CAM_B, "device:-" CAM_A };
		if (!check("listed and excluded", argv, ARRAYSIZE(argv), "-B-", 0))
			rc = -1;
	}
	{
		/* ids are exact: no prefix, no case folding */
		const char* argv[] = { "rdpecam", "device:usb-0000:00:14.0", "device:MF-1A2B3C4D" };
		if (!check("exact", argv, ARRAYSIZE(argv), "---", 2))
			rc = -1;
	}

	/* malformed: no filter, the channel refuses to load */
	const char* bad[] = { "device:", "device:-", "device:-*", "device:a b", "device:;" };
	for (size_t x = 0; x < ARRAYSIZE(bad); x++)
	{
		const char* argv[] = { "rdpecam", "device:" CAM_A, bad[x] };
		ADDIN_ARGV* args = freerdp_addin_argv_new(ARRAYSIZE(argv), argv);
		if (!args)
			return -1;
		BOOL malformed = FALSE;
		ECAM_DEVICE_FILTER* filter = ecam_device_filter_new(args, &malformed);
		freerdp_addin_argv_free(args);
		if (filter || !malformed)
		{
			(void)fprintf(stderr, "\"%s\" was not refused\n", bad[x]);
			rc = -1;
		}
		ecam_device_filter_free(filter);
	}

	/* no arguments at all (a channel loaded without any) */
	BOOL malformed = TRUE;
	ECAM_DEVICE_FILTER* filter = ecam_device_filter_new(nullptr, &malformed);
	if (!filter || malformed || ecam_device_filter_active(filter) ||
	    !ecam_device_filter_wants(filter, CAM_A, nullptr))
	{
		(void)fprintf(stderr, "no arguments: not every camera\n");
		rc = -1;
	}
	ecam_device_filter_free(filter);
	return rc;
}

int TestRdpecamDeviceFilter(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = 0;
	if (test_arg_valid() != 0)
		rc = -1;
	if (test_filter() != 0)
		rc = -1;
	return rc;
}
