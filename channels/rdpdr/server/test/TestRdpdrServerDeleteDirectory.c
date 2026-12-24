/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Removing a folder of a client drive: a folder that is not empty stays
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

#include <winpr/wtsapi.h>

/* the requests go to the client below instead of a channel */
static BOOL test_channel_write(HANDLE channel, PCHAR buffer, ULONG length, PULONG written);
#define WTSVirtualChannelWrite test_channel_write
#include "../rdpdr_main.c"
#undef WTSVirtualChannelWrite

#define TEST_DEVICE 7u
#define TEST_FILE 42u

/* A client as they are in use: it looks whether a folder is empty when it is told to delete it
 * (FileDispositionInformation), and removes it with all that is in it when it is closed. */
typedef struct
{
	size_t files;       /* in the folder */
	UINT32 closeStatus; /* the answer to the close */
	BOOL there;
	BOOL open;
	BOOL deletePending;
	size_t lost; /* files removed with the folder */

	BYTE request[1024];
	size_t requestLength;

	size_t completions;
	UINT32 status;
	BOOL openAtCompletion;
	BOOL thereAtCompletion;
} TestClient;

static TestClient client;
static int failures = 0;

#define EXPECT(what, cond)                                                           \
	do                                                                               \
	{                                                                                \
		if (!(cond))                                                                 \
		{                                                                            \
			(void)fprintf(stderr, "FAIL %s: %s (line %d)\n", what, #cond, __LINE__); \
			failures++;                                                              \
		}                                                                            \
	} while (0)

static BOOL test_channel_write(WINPR_ATTR_UNUSED HANDLE channel, PCHAR buffer, ULONG length,
                               PULONG written)
{
	if ((client.requestLength != 0) || (length > sizeof(client.request)))
		return FALSE;
	memcpy(client.request, buffer, length);
	client.requestLength = length;
	*written = length;
	return TRUE;
}

static void test_complete(WINPR_ATTR_UNUSED RdpdrServerContext* context,
                          WINPR_ATTR_UNUSED void* callbackData, UINT32 ioStatus)
{
	client.completions++;
	client.status = ioStatus;
	client.openAtCompletion = client.open;
	client.thereAtCompletion = client.there;
}

/* Answers one request, FALSE when there is none */
static BOOL test_client_answer(const char* what, RdpdrServerContext* context)
{
	if (client.requestLength == 0)
		return FALSE;

	BYTE request[sizeof(client.request)] = WINPR_C_ARRAY_INIT;
	memcpy(request, client.request, client.requestLength);
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticConstInit(&sbuffer, request, client.requestLength);
	client.requestLength = 0;

	BYTE answer[64] = WINPR_C_ARRAY_INIT;
	wStream abuffer = WINPR_C_ARRAY_INIT;
	wStream* a = Stream_StaticInit(&abuffer, answer, sizeof(answer));

	Stream_Seek(s, RDPDR_HEADER_LENGTH);
	const UINT32 deviceId = Stream_Get_UINT32(s);
	const UINT32 fileId = Stream_Get_UINT32(s);
	const UINT32 completionId = Stream_Get_UINT32(s);
	const UINT32 major = Stream_Get_UINT32(s);
	Stream_Seek_UINT32(s); /* MinorFunction */
	EXPECT(what, deviceId == TEST_DEVICE);

	Stream_Write_UINT32(a, deviceId);
	Stream_Write_UINT32(a, completionId);
	switch (major)
	{
		case IRP_MJ_CREATE:
		{
			const UINT32 access = Stream_Get_UINT32(s);
			Stream_Seek(s, 8 + 4 + 4); /* AllocationSize, FileAttributes, SharedAccess */
			const UINT32 disposition = Stream_Get_UINT32(s);
			const UINT32 options = Stream_Get_UINT32(s);
			EXPECT(what, !client.open);
			EXPECT(what, (access & DELETE) != 0);
			EXPECT(what, disposition == FILE_OPEN);
			EXPECT(what, (options & FILE_DIRECTORY_FILE) != 0);
			client.open = client.there;
			client.deletePending = (options & FILE_DELETE_ON_CLOSE) != 0;
			Stream_Write_UINT32(a, client.there ? STATUS_SUCCESS : (UINT32)STATUS_NO_SUCH_FILE);
			Stream_Write_UINT32(a, client.there ? TEST_FILE : 0);
			Stream_Write_UINT8(a, 0); /* Information */
			break;
		}
		case IRP_MJ_SET_INFORMATION:
		{
			const UINT32 infoClass = Stream_Get_UINT32(s);
			const UINT32 length = Stream_Get_UINT32(s);
			Stream_Seek(s, 24); /* Padding */
			EXPECT(what, client.open && (fileId == TEST_FILE));
			EXPECT(what, infoClass == FileDispositionInformation);
			EXPECT(what, (length == 1) && (Stream_GetRemainingLength(s) == 1));
			EXPECT(what, Stream_Get_UINT8(s) == 1); /* DeletePending */
			client.deletePending = client.files == 0;
			Stream_Write_UINT32(a, client.deletePending ? STATUS_SUCCESS
			                                            : (UINT32)STATUS_DIRECTORY_NOT_EMPTY);
			Stream_Write_UINT32(a, length);
			break;
		}
		case IRP_MJ_CLOSE:
			EXPECT(what, client.open && (fileId == TEST_FILE));
			client.open = FALSE;
			if (client.deletePending && (client.closeStatus == STATUS_SUCCESS))
			{
				client.lost += client.files;
				client.files = 0;
				client.there = FALSE;
			}
			Stream_Write_UINT32(a, client.closeStatus);
			Stream_Zero(a, 4); /* Padding */
			break;
		default:
			EXPECT(what, !"an unexpected request");
			return FALSE;
	}

	Stream_SealLength(a);
	Stream_ResetPosition(a);
	const RDPDR_HEADER header = { .Component = RDPDR_CTYP_CORE,
		                          .PacketId = PAKID_CORE_DEVICE_IOCOMPLETION };
	EXPECT(what, rdpdr_server_receive_device_io_completion(context, a, &header) == CHANNEL_RC_OK);
	return TRUE;
}

/* @return the status the server application gets */
static UINT32 test_remove(const char* what, size_t files, BOOL there, UINT32 closeStatus)
{
	const TestClient empty = WINPR_C_ARRAY_INIT;
	client = empty;
	client.files = files;
	client.there = there;
	client.closeStatus = closeStatus;

	RdpdrServerContext* context = rdpdr_server_context_new(nullptr);
	if (!context)
	{
		failures++;
		return UINT32_MAX;
	}
	context->OnDriveDeleteDirectoryComplete = test_complete;

	int callbackData = 0;
	EXPECT(what, context->DriveDeleteDirectory(context, &callbackData, TEST_DEVICE, "/a/folder") ==
	                 CHANNEL_RC_OK);
	for (size_t x = 0; (x < 10) && test_client_answer(what, context); x++)
		;

	EXPECT(what, client.completions == 1);
	EXPECT(what, !client.open);
	EXPECT(what, ListDictionary_Count(context->priv->IrpList) == 0);
	rdpdr_server_context_free(context);
	return client.status;
}

int TestRdpdrServerDeleteDirectory(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	const char* what = "a folder with files in it";
	UINT32 status = test_remove(what, 3, TRUE, STATUS_SUCCESS);
	EXPECT(what, client.lost == 0);
	EXPECT(what, client.there && (client.files == 3));
	EXPECT(what, status == (UINT32)STATUS_DIRECTORY_NOT_EMPTY);

	what = "an empty folder";
	status = test_remove(what, 0, TRUE, STATUS_SUCCESS);
	EXPECT(what, status == STATUS_SUCCESS);
	EXPECT(what, !client.there);
	/* it is gone when it is closed, not before */
	EXPECT(what, !client.openAtCompletion && !client.thereAtCompletion);

	what = "an empty folder the client can not remove";
	status = test_remove(what, 0, TRUE, (UINT32)STATUS_ACCESS_DENIED);
	EXPECT(what, status == (UINT32)STATUS_ACCESS_DENIED);
	EXPECT(what, client.there);

	what = "no such folder";
	status = test_remove(what, 0, FALSE, STATUS_SUCCESS);
	EXPECT(what, status == (UINT32)STATUS_NO_SUCH_FILE);

	(void)fprintf(stderr, "%d failures\n", failures);
	return failures;
}
