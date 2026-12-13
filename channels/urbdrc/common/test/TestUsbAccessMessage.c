/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The words for a USB device that may not be opened (channels/urbdrc/common/urbdrc_helpers.c)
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

#include "urbdrc_helpers.h"

#define CHECK(cond)                                                                 \
	do                                                                              \
	{                                                                               \
		if (!(cond))                                                                \
		{                                                                           \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			return -1;                                                              \
		}                                                                           \
	} while (0)

static int test_words(void)
{
	char buffer[512] = WINPR_C_ARRAY_INIT;
	const char* msg = urbdrc_access_denied_message(buffer, sizeof(buffer), 0x0781, 0x5591, 1, 4);
	CHECK(msg == buffer);
	(void)printf("%s\n", msg);

#if defined(__linux__)
	const char* expect =
	    "USB device 0781:5591 (bus 1, address 4): no permission to open it, so it is not "
	    "redirected. Give your user access (a udev rule, or the group that owns "
	    "/dev/bus/usb/001/004) and connect again.";
#else
	const char* expect =
	    "USB device 0781:5591 (bus 1, address 4): no permission to open it, so it is not "
	    "redirected. Give your user access to it and connect again.";
#endif
	CHECK(strcmp(msg, expect) == 0);
	return 0;
}

/* lower case hex as lsusb shows it, the widest bus and address numbers */
static int test_limits(void)
{
	char buffer[512] = WINPR_C_ARRAY_INIT;
	const char* msg =
	    urbdrc_access_denied_message(buffer, sizeof(buffer), 0xABCD, 0xEF01, 255, 127);
	CHECK(msg);
	CHECK(strstr(msg, "USB device abcd:ef01 (bus 255, address 127): ") == msg);
#if defined(__linux__)
	CHECK(strstr(msg, "/dev/bus/usb/255/127)") != nullptr);
#endif
	return 0;
}

/* no buffer, or one too small, gives nullptr rather than a cut sentence */
static int test_bad_buffer(void)
{
	char small[16] = WINPR_C_ARRAY_INIT;
	CHECK(urbdrc_access_denied_message(nullptr, 512, 1, 2, 3, 4) == nullptr);
	CHECK(urbdrc_access_denied_message(small, 0, 1, 2, 3, 4) == nullptr);
	CHECK(urbdrc_access_denied_message(small, sizeof(small), 1, 2, 3, 4) == nullptr);
	return 0;
}

int TestUsbAccessMessage(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	if (test_words() != 0)
		return -1;
	if (test_limits() != 0)
		return -1;
	if (test_bad_buffer() != 0)
		return -1;
	return 0;
}
