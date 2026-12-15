/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Unit test for the download of the server's clipboard files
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

#include <winpr/crt.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/string.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/channels/cliprdr.h>
#include <freerdp/client.h>
#include <freerdp/freerdp.h>

#include "../client_cliprdr_download.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

#define FILE_SIZE (500u * 1000u)
#define TIMEOUT_MS 2500

typedef enum
{
	SERVE,         /* the contents */
	SERVE_TWICE,   /* each reply after one of the earlier stream */
	REFUSE,        /* CB_RESPONSE_FAIL */
	REFUSE_SECOND, /* after the first piece */
	EMPTY,         /* success without data */
	TOO_MUCH,      /* more than was asked for */
	SILENT,        /* no reply */
	CANCEL_SECOND, /* the user stops while the second piece is on its way */
	CHANGE_SECOND, /* another copy on the server */
	DETACH_SECOND  /* the connection ends */
} Behaviour;

typedef struct
{
	CliprdrClientContext cliprdr;
	CliprdrDownload* download;
	HANDLE cancel;
	Behaviour behaviour;
	UINT32 bytesPerMs; /* the link, 0: no delay */
	UINT32 requests;
	UINT32 largest;
	UINT64 progress;
	BOOL progressOk;
	HANDLE helper;
	CLIPRDR_FILE_CONTENTS_REQUEST late;
	BYTE* contents;
} Server;

static BOOL reply(Server* server, UINT32 streamId, UINT16 flags, const BYTE* data, UINT32 size)
{
	CLIPRDR_FILE_CONTENTS_RESPONSE response = WINPR_C_ARRAY_INIT;
	response.common.msgType = CB_FILECONTENTS_RESPONSE;
	response.common.msgFlags = flags;
	response.streamId = streamId;
	response.cbRequested = size;
	response.requestedData = data;
	return cliprdr_download_response(server->download, &response) == CHANNEL_RC_OK;
}

/* the link brings a reply after the time its size needs */
static DWORD WINAPI late_reply(LPVOID arg)
{
	Server* server = arg;
	const CLIPRDR_FILE_CONTENTS_REQUEST request = server->late;
	const UINT64 end = GetTickCount64() + request.cbRequested / server->bytesPerMs;
	while (GetTickCount64() < end)
		Sleep(5);
	(void)reply(server, request.streamId, CB_RESPONSE_OK, &server->contents[request.nPositionLow],
	            request.cbRequested);
	return 0;
}

static DWORD WINAPI disturb(LPVOID arg)
{
	Server* server = arg;
	Sleep(50);
	if (server->behaviour == CANCEL_SECOND)
		(void)SetEvent(server->cancel);
	else if (server->behaviour == CHANGE_SECOND)
		cliprdr_download_new_generation(server->download);
	else
		cliprdr_download_detach(server->download);
	return 0;
}

static void wait_helper(Server* server)
{
	if (!server->helper)
		return;
	(void)WaitForSingleObject(server->helper, INFINITE);
	(void)CloseHandle(server->helper);
	server->helper = nullptr;
}

static UINT file_contents_request(CliprdrClientContext* context,
                                  const CLIPRDR_FILE_CONTENTS_REQUEST* request)
{
	Server* server = context->handle;
	server->requests++;

	if (request->dwFlags == FILECONTENTS_SIZE)
	{
		BYTE size[8] = WINPR_C_ARRAY_INIT;
		winpr_Data_Write_UINT64(size, FILE_SIZE);
		return reply(server, request->streamId, CB_RESPONSE_OK, size, sizeof(size))
		           ? CHANNEL_RC_OK
		           : ERROR_INTERNAL_ERROR;
	}

	const UINT32 offset = request->nPositionLow;
	const UINT32 size = request->cbRequested;
	if ((request->nPositionHigh != 0) || (offset + size > FILE_SIZE))
		return ERROR_INVALID_DATA;
	if (size > server->largest)
		server->largest = size;

	switch (server->behaviour)
	{
		case SERVE:
			if (server->bytesPerMs > 0)
			{
				wait_helper(server);
				server->late = *request;
				server->helper = CreateThread(nullptr, 0, late_reply, server, 0, nullptr);
				return server->helper ? CHANNEL_RC_OK : ERROR_INTERNAL_ERROR;
			}
			break;
		case SERVE_TWICE:
			if (!reply(server, request->streamId - 1, CB_RESPONSE_OK, server->contents, 1))
				return ERROR_INTERNAL_ERROR;
			break;
		case REFUSE:
			(void)reply(server, request->streamId, CB_RESPONSE_FAIL, nullptr, 0);
			return CHANNEL_RC_OK;
		case REFUSE_SECOND:
			if (offset > 0)
			{
				(void)reply(server, request->streamId, CB_RESPONSE_FAIL, nullptr, 0);
				return CHANNEL_RC_OK;
			}
			break;
		case EMPTY:
			(void)reply(server, request->streamId, CB_RESPONSE_OK, nullptr, 0);
			return CHANNEL_RC_OK;
		case TOO_MUCH:
			(void)reply(server, request->streamId, CB_RESPONSE_OK, server->contents, size + 1);
			return CHANNEL_RC_OK;
		case SILENT:
			return CHANNEL_RC_OK;
		case CANCEL_SECOND:
		case CHANGE_SECOND:
		case DETACH_SECOND:
			if (offset > 0)
			{
				server->helper = CreateThread(nullptr, 0, disturb, server, 0, nullptr);
				return server->helper ? CHANNEL_RC_OK : ERROR_INTERNAL_ERROR;
			}
			break;
		default:
			return ERROR_INTERNAL_ERROR;
	}
	(void)reply(server, request->streamId, CB_RESPONSE_OK, &server->contents[offset], size);
	return CHANNEL_RC_OK;
}

static void progress(void* userdata, UINT32 index, UINT64 done, UINT64 size)
{
	Server* server = userdata;
	if ((index != 3) || (done <= server->progress) || (done > size) || (size != FILE_SIZE))
		server->progressOk = FALSE;
	server->progress = done;
}

static CLIPRDR_FILE_DOWNLOAD_RESULT run(Server* server, Behaviour behaviour, UINT32 bytesPerMs,
                                        const FILEDESCRIPTORW* descriptor, const char* path)
{
	server->behaviour = behaviour;
	server->bytesPerMs = bytesPerMs;
	server->requests = 0;
	server->largest = 0;
	server->progress = 0;
	server->progressOk = TRUE;
	(void)ResetEvent(server->cancel);
	cliprdr_download_attach(server->download, &server->cliprdr);
	const CLIPRDR_FILE_DOWNLOAD_RESULT rc =
	    cliprdr_download_file(server->download, cliprdr_download_generation(server->download), 3,
	                          descriptor, path, server->cancel, progress, server);
	wait_helper(server);
	return rc;
}

static BOOL is_whole(const Server* server, const char* path)
{
	BYTE* data = malloc(FILE_SIZE + 1);
	FILE* fp = winpr_fopen(path, "rb");
	const size_t size = (fp && data) ? fread(data, 1, FILE_SIZE + 1, fp) : 0;
	if (fp)
		(void)fclose(fp);
	const BOOL rc = (size == FILE_SIZE) && (memcmp(data, server->contents, FILE_SIZE) == 0);
	free(data);
	return rc;
}

static BOOL test_pieces(void)
{
	/* never below or above the bounds, at most doubled, about a second of a slow link */
	CHECK(cliprdr_download_next_piece(65536, 0) == 131072);
	CHECK(cliprdr_download_next_piece(65536, 500) == 131072);
	CHECK(cliprdr_download_next_piece(65536, 2000) == 32768);
	CHECK(cliprdr_download_next_piece(65536, 1000000) == CLIPRDR_DOWNLOAD_PIECE_MIN);
	CHECK(cliprdr_download_next_piece(CLIPRDR_DOWNLOAD_PIECE_MAX, 10) ==
	      CLIPRDR_DOWNLOAD_PIECE_MAX);
	/* the last piece of a file is small: the next file does not start from nothing */
	CHECK(cliprdr_download_next_piece(1, 0) == CLIPRDR_DOWNLOAD_PIECE_MIN);
	return TRUE;
}

static BOOL test_download(Server* server, const char* path)
{
	FILEDESCRIPTORW sized = WINPR_C_ARRAY_INIT;
	sized.dwFlags = FD_FILESIZE | FD_WRITESTIME;
	sized.nFileSizeLow = FILE_SIZE;
	/* 2020-01-02 03:04:05 UTC */
	const UINT64 filetime = (1577934245ull + 11644473600ull) * 10000000ull;
	sized.ftLastWriteTime.dwLowDateTime = (DWORD)(filetime & 0xFFFFFFFF);
	sized.ftLastWriteTime.dwHighDateTime = (DWORD)(filetime >> 32);

	CHECK(run(server, SERVE, 0, &sized, path) == CLIPRDR_FILE_DOWNLOAD_OK);
	CHECK(is_whole(server, path));
	CHECK(server->progressOk && (server->progress == FILE_SIZE));
	WIN32_FILE_ATTRIBUTE_DATA attributes = WINPR_C_ARRAY_INIT;
	CHECK(GetFileAttributesExA(path, GetFileExInfoStandard, &attributes));
	const UINT64 written = ((UINT64)attributes.ftLastWriteTime.dwHighDateTime << 32) |
	                       attributes.ftLastWriteTime.dwLowDateTime;
	CHECK(written / 10000000ull == filetime / 10000000ull);

	/* a reply to an earlier request changes nothing */
	CHECK(run(server, SERVE_TWICE, 0, &sized, path) == CLIPRDR_FILE_DOWNLOAD_OK);
	CHECK(is_whole(server, path));

	/* the list did not say the size */
	const FILEDESCRIPTORW unsized = WINPR_C_ARRAY_INIT;
	CHECK(run(server, SERVE, 0, &unsized, path) == CLIPRDR_FILE_DOWNLOAD_OK);
	CHECK(is_whole(server, path));

	/* an empty file */
	FILEDESCRIPTORW empty = WINPR_C_ARRAY_INIT;
	empty.dwFlags = FD_FILESIZE;
	CHECK(run(server, SERVE, 0, &empty, path) == CLIPRDR_FILE_DOWNLOAD_OK);
	CHECK(server->requests == 0);
	CHECK(winpr_PathFileExists(path));

	/* Every failure says which one it is and leaves no file: the path holds one before each */
	const struct
	{
		Behaviour behaviour;
		CLIPRDR_FILE_DOWNLOAD_RESULT result;
	} failures[] = { { REFUSE, CLIPRDR_FILE_DOWNLOAD_REFUSED },
		             { REFUSE_SECOND, CLIPRDR_FILE_DOWNLOAD_REFUSED },
		             { EMPTY, CLIPRDR_FILE_DOWNLOAD_REFUSED },
		             { TOO_MUCH, CLIPRDR_FILE_DOWNLOAD_REFUSED },
		             { SILENT, CLIPRDR_FILE_DOWNLOAD_LOST },
		             { CANCEL_SECOND, CLIPRDR_FILE_DOWNLOAD_CANCELLED },
		             { CHANGE_SECOND, CLIPRDR_FILE_DOWNLOAD_CHANGED },
		             { DETACH_SECOND, CLIPRDR_FILE_DOWNLOAD_LOST } };
	for (size_t x = 0; x < ARRAYSIZE(failures); x++)
	{
		const UINT64 start = GetTickCount64();
		const CLIPRDR_FILE_DOWNLOAD_RESULT rc = run(server, failures[x].behaviour, 0, &sized, path);
		if (rc != failures[x].result)
		{
			(void)fprintf(stderr, "failure %" PRIuz ": %d\n", x, (int)rc);
			return FALSE;
		}
		CHECK(!winpr_PathFileExists(path));
		/* nobody waits for the timeout but the one without a reply */
		if (failures[x].behaviour != SILENT)
			CHECK(GetTickCount64() - start < TIMEOUT_MS);
		CHECK(run(server, SERVE, 0, &sized, path) == CLIPRDR_FILE_DOWNLOAD_OK);
	}

	/* the list is of an earlier copy */
	const UINT32 old = cliprdr_download_generation(server->download);
	cliprdr_download_new_generation(server->download);
	server->requests = 0;
	CHECK(cliprdr_download_file(server->download, old, 3, &sized, path, nullptr, nullptr,
	                            nullptr) == CLIPRDR_FILE_DOWNLOAD_CHANGED);
	CHECK(server->requests == 0);

	/* no such folder */
	char* bad = nullptr;
	size_t len = 0;
	CHECK(winpr_asprintf(&bad, &len, "%s.none/file", path) > 0);
	const CLIPRDR_FILE_DOWNLOAD_RESULT rc = run(server, SERVE, 0, &sized, bad);
	free(bad);
	CHECK(rc == CLIPRDR_FILE_DOWNLOAD_NOT_WRITTEN);
	return TRUE;
}

/* A link that can not bring CLIPRDR_DOWNLOAD_PIECE_MAX within the timeout: the old fixed piece of
 * that size failed there */
static BOOL test_slow_link(Server* server, const char* path)
{
	const UINT32 bytesPerMs = 150;
	CHECK(CLIPRDR_DOWNLOAD_PIECE_MAX / bytesPerMs > TIMEOUT_MS);

	FILEDESCRIPTORW sized = WINPR_C_ARRAY_INIT;
	sized.dwFlags = FD_FILESIZE;
	sized.nFileSizeLow = FILE_SIZE;
	CHECK(run(server, SERVE, bytesPerMs, &sized, path) == CLIPRDR_FILE_DOWNLOAD_OK);
	CHECK(is_whole(server, path));
	CHECK(server->largest / bytesPerMs < TIMEOUT_MS);
	return TRUE;
}

int TestClientCliprdrDownload(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	int rc = -1;
	Server server = WINPR_C_ARRAY_INIT;
	char* path = nullptr;

	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Size = sizeof(entry);
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.ContextSize = sizeof(rdpClientContext);
	rdpContext* context = freerdp_client_context_new(&entry);
	if (!context ||
	    !freerdp_settings_set_uint32(context->settings, FreeRDP_TcpAckTimeout, TIMEOUT_MS))
		goto fail;

	server.contents = malloc(FILE_SIZE + 1);
	server.cancel = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	server.download = cliprdr_download_new(WLog_Get("com.freerdp.test"));
	path = GetKnownSubPath(KNOWN_PATH_TEMP, "TestClientCliprdrDownload.bin");
	if (!server.contents || !server.cancel || !server.download || !path)
		goto fail;
	for (size_t x = 0; x <= FILE_SIZE; x++)
		server.contents[x] = (BYTE)((x * 31u) ^ (x >> 8));
	server.cliprdr.handle = &server;
	server.cliprdr.rdpcontext = context;
	server.cliprdr.ClientFileContentsRequest = file_contents_request;

	if (test_pieces() && test_download(&server, path) && test_slow_link(&server, path))
		rc = 0;

fail:
	cliprdr_download_free(server.download);
	if (server.cancel)
		(void)CloseHandle(server.cancel);
	free(server.contents);
	if (path)
		(void)winpr_DeleteFile(path);
	free(path);
	freerdp_client_context_free(context);
	return rc;
}
