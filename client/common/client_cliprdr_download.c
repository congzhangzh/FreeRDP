/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Clipboard: download the contents of the server's files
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

#include <freerdp/config.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/endian.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/string.h>
#include <winpr/sysinfo.h>

#include <freerdp/channels/cliprdr.h>
#include <freerdp/freerdp.h>
#include <freerdp/settings.h>

#include "client_cliprdr_download.h"

struct cliprdr_download
{
	wLog* log;
	CRITICAL_SECTION single;       /* held for the whole of a request: one at a time */
	CRITICAL_SECTION lock;         /* guards all below */
	CliprdrClientContext* cliprdr; /* nullptr: detached */
	UINT32 generation;
	HANDLE replied; /* the reply is there, or the wait is pointless: see below */
	HANDLE idle;    /* no request uses the channel */
	UINT32 streamId;
	BOOL waiting; /* for the reply to streamId */
	BOOL success;
	BYTE* data;
	UINT32 size;
};

void cliprdr_download_free(CliprdrDownload* download)
{
	if (!download)
		return;

	if (download->idle && download->replied)
		cliprdr_download_detach(download);
	if (download->replied)
		(void)CloseHandle(download->replied);
	if (download->idle)
		(void)CloseHandle(download->idle);
	free(download->data);
	DeleteCriticalSection(&download->lock);
	DeleteCriticalSection(&download->single);
	free(download);
}

CliprdrDownload* cliprdr_download_new(wLog* log)
{
	CliprdrDownload* download = calloc(1, sizeof(CliprdrDownload));
	if (!download)
		return nullptr;

	download->log = log;
	InitializeCriticalSection(&download->single);
	InitializeCriticalSection(&download->lock);
	download->replied = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	download->idle = CreateEvent(nullptr, TRUE, TRUE, nullptr);
	if (!download->replied || !download->idle)
	{
		WINPR_PRAGMA_DIAG_PUSH
		WINPR_PRAGMA_DIAG_IGNORED_MISMATCHED_DEALLOC
		cliprdr_download_free(download);
		WINPR_PRAGMA_DIAG_POP
		return nullptr;
	}
	return download;
}

void cliprdr_download_attach(CliprdrDownload* download, CliprdrClientContext* cliprdr)
{
	WINPR_ASSERT(download);

	EnterCriticalSection(&download->lock);
	download->cliprdr = cliprdr;
	LeaveCriticalSection(&download->lock);
}

void cliprdr_download_detach(CliprdrDownload* download)
{
	WINPR_ASSERT(download);

	EnterCriticalSection(&download->lock);
	download->cliprdr = nullptr;
	download->generation++;
	(void)SetEvent(download->replied);
	LeaveCriticalSection(&download->lock);

	(void)WaitForSingleObject(download->idle, INFINITE);
}

void cliprdr_download_new_generation(CliprdrDownload* download)
{
	WINPR_ASSERT(download);

	EnterCriticalSection(&download->lock);
	download->generation++;
	(void)SetEvent(download->replied);
	LeaveCriticalSection(&download->lock);
}

UINT32 cliprdr_download_generation(CliprdrDownload* download)
{
	WINPR_ASSERT(download);

	EnterCriticalSection(&download->lock);
	const UINT32 generation = download->generation;
	LeaveCriticalSection(&download->lock);
	return generation;
}

UINT cliprdr_download_response(CliprdrDownload* download,
                               const CLIPRDR_FILE_CONTENTS_RESPONSE* response)
{
	WINPR_ASSERT(download);
	WINPR_ASSERT(response);

	EnterCriticalSection(&download->lock);
	if (!download->waiting || (response->streamId != download->streamId))
	{
		/* A late reply to a request that was given up */
		WLog_Print(download->log, WLOG_WARN,
		           "file contents response for stale stream %" PRIu32 ", ignoring",
		           response->streamId);
		LeaveCriticalSection(&download->lock);
		return CHANNEL_RC_OK;
	}

	BOOL success = (response->common.msgFlags & CB_RESPONSE_OK) &&
	               !(response->common.msgFlags & CB_RESPONSE_FAIL);
	if (success && response->requestedData && (response->cbRequested > 0))
	{
		download->data = malloc(response->cbRequested);
		if (download->data)
		{
			memcpy(download->data, response->requestedData, response->cbRequested);
			download->size = response->cbRequested;
		}
		else
			success = FALSE;
	}
	download->success = success;
	download->waiting = FALSE;
	(void)SetEvent(download->replied);
	LeaveCriticalSection(&download->lock);
	return CHANNEL_RC_OK;
}

static CLIPRDR_FILE_DOWNLOAD_RESULT wait_for_reply(CliprdrDownload* download, UINT32 generation,
                                                   rdpContext* context, HANDLE cancel)
{
	WINPR_ASSERT(download);
	WINPR_ASSERT(context);

	HANDLE handles[3] = { download->replied, freerdp_abort_event(context), cancel };
	const DWORD count = cancel ? 3 : 2;
	const UINT32 timeout = freerdp_settings_get_uint32(context->settings, FreeRDP_TcpAckTimeout);

	/* In short waits: a phone that puts the app to sleep, or a laptop, wakes up with the time
	 * gone but the reply still to be read. So the sleep costs one of them, not the timeout. */
	DWORD status = WAIT_TIMEOUT;
	for (UINT32 waited = 0; (status == WAIT_TIMEOUT) && (waited < timeout);)
	{
		const UINT32 slice = MIN(timeout - waited, 500);
		status = WaitForMultipleObjects(count, handles, FALSE, slice);
		waited += slice;
	}

	EnterCriticalSection(&download->lock);
	CLIPRDR_FILE_DOWNLOAD_RESULT rc = CLIPRDR_FILE_DOWNLOAD_LOST;
	if (cancel && (WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0))
		rc = CLIPRDR_FILE_DOWNLOAD_CANCELLED;
	else if (!download->cliprdr)
		rc = CLIPRDR_FILE_DOWNLOAD_LOST;
	else if (generation != download->generation)
		rc = CLIPRDR_FILE_DOWNLOAD_CHANGED;
	else if (status == WAIT_OBJECT_0)
		rc = download->success ? CLIPRDR_FILE_DOWNLOAD_OK : CLIPRDR_FILE_DOWNLOAD_REFUSED;
	else if (status == WAIT_TIMEOUT)
		WLog_Print(download->log, WLOG_ERROR,
		           "no file contents reply for stream %" PRIu32 " in %" PRIu32 " ms",
		           download->streamId, timeout);
	download->waiting = FALSE;
	LeaveCriticalSection(&download->lock);
	return rc;
}

static CLIPRDR_FILE_DOWNLOAD_RESULT request_contents(CliprdrDownload* download, UINT32 generation,
                                                     UINT32 listIndex, UINT32 flags, UINT64 offset,
                                                     UINT32 size, HANDLE cancel, BYTE** pdata,
                                                     UINT32* plen)
{
	WINPR_ASSERT(download);
	WINPR_ASSERT(pdata);
	WINPR_ASSERT(plen);

	*pdata = nullptr;
	*plen = 0;

	if (cancel && (WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0))
		return CLIPRDR_FILE_DOWNLOAD_CANCELLED;

	CLIPRDR_FILE_CONTENTS_REQUEST request = WINPR_C_ARRAY_INIT;
	request.common.msgType = CB_FILECONTENTS_REQUEST;
	request.listIndex = listIndex;
	request.dwFlags = flags;
	request.nPositionLow = (UINT32)(offset & 0xFFFFFFFF);
	request.nPositionHigh = (UINT32)(offset >> 32);
	request.cbRequested = size;

	EnterCriticalSection(&download->single);
	EnterCriticalSection(&download->lock);
	CliprdrClientContext* cliprdr = download->cliprdr;
	if (!cliprdr || !cliprdr->ClientFileContentsRequest || (generation != download->generation))
	{
		const CLIPRDR_FILE_DOWNLOAD_RESULT gone =
		    cliprdr ? CLIPRDR_FILE_DOWNLOAD_CHANGED : CLIPRDR_FILE_DOWNLOAD_LOST;
		LeaveCriticalSection(&download->lock);
		LeaveCriticalSection(&download->single);
		return gone;
	}
	request.streamId = ++download->streamId;
	download->waiting = TRUE;
	download->success = FALSE;
	free(download->data);
	download->data = nullptr;
	download->size = 0;
	(void)ResetEvent(download->replied);
	/* from here until idle is set again cliprdr_download_detach() waits: the channel is valid */
	(void)ResetEvent(download->idle);
	LeaveCriticalSection(&download->lock);

	CLIPRDR_FILE_DOWNLOAD_RESULT rc = CLIPRDR_FILE_DOWNLOAD_LOST;
	if (cliprdr->ClientFileContentsRequest(cliprdr, &request) == CHANNEL_RC_OK)
		rc = wait_for_reply(download, generation, cliprdr->rdpcontext, cancel);

	EnterCriticalSection(&download->lock);
	download->waiting = FALSE;
	if (rc == CLIPRDR_FILE_DOWNLOAD_OK)
	{
		*pdata = download->data;
		*plen = download->size;
		download->data = nullptr;
		download->size = 0;
	}
	(void)SetEvent(download->idle);
	LeaveCriticalSection(&download->lock);
	LeaveCriticalSection(&download->single);
	return rc;
}

UINT32 cliprdr_download_next_piece(UINT32 size, UINT64 ms)
{
	/* at most twice as much: one fast reply (a buffer on the way) says little about the link */
	UINT64 next = 2ull * size;
	if (ms > 500)
		next = 1000ull * size / ms;
	if (next < CLIPRDR_DOWNLOAD_PIECE_MIN)
		return CLIPRDR_DOWNLOAD_PIECE_MIN;
	if (next > CLIPRDR_DOWNLOAD_PIECE_MAX)
		return CLIPRDR_DOWNLOAD_PIECE_MAX;
	return (UINT32)next;
}

static CLIPRDR_FILE_DOWNLOAD_RESULT file_size(CliprdrDownload* download, UINT32 generation,
                                              UINT32 listIndex, const FILEDESCRIPTORW* descriptor,
                                              HANDLE cancel, UINT64* size)
{
	WINPR_ASSERT(descriptor);
	WINPR_ASSERT(size);

	if (descriptor->dwFlags & FD_FILESIZE)
	{
		*size = ((UINT64)descriptor->nFileSizeHigh << 32) | descriptor->nFileSizeLow;
		return CLIPRDR_FILE_DOWNLOAD_OK;
	}

	BYTE* data = nullptr;
	UINT32 len = 0;
	CLIPRDR_FILE_DOWNLOAD_RESULT rc = request_contents(
	    download, generation, listIndex, FILECONTENTS_SIZE, 0, sizeof(UINT64), cancel, &data, &len);
	if (rc == CLIPRDR_FILE_DOWNLOAD_OK)
	{
		if (len >= sizeof(UINT64))
			*size = winpr_Data_Get_UINT64(data);
		else
			rc = CLIPRDR_FILE_DOWNLOAD_REFUSED;
	}
	free(data);
	return rc;
}

static BOOL keep_write_time(const FILEDESCRIPTORW* descriptor, const char* path)
{
	WINPR_ASSERT(descriptor);

	if ((descriptor->dwFlags & FD_WRITESTIME) == 0)
		return TRUE;

	HANDLE file = winpr_CreateFile(path, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
	                               FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return FALSE;
	const BOOL rc = SetFileTime(file, nullptr, nullptr, &descriptor->ftLastWriteTime);
	(void)CloseHandle(file);
	return rc;
}

CLIPRDR_FILE_DOWNLOAD_RESULT
cliprdr_download_file(CliprdrDownload* download, UINT32 generation, UINT32 listIndex,
                      const FILEDESCRIPTORW* descriptor, const char* path, HANDLE cancel,
                      cliprdr_file_context_progress_fkt progress, void* userdata)
{
	WINPR_ASSERT(download);
	WINPR_ASSERT(descriptor);
	WINPR_ASSERT(path);

	UINT64 size = 0;
	CLIPRDR_FILE_DOWNLOAD_RESULT rc =
	    file_size(download, generation, listIndex, descriptor, cancel, &size);
	if (rc != CLIPRDR_FILE_DOWNLOAD_OK)
	{
		(void)winpr_DeleteFile(path);
		return rc;
	}

	FILE* fp = winpr_fopen(path, "wb");
	if (!fp)
		return CLIPRDR_FILE_DOWNLOAD_NOT_WRITTEN;

	UINT32 piece = CLIPRDR_DOWNLOAD_PIECE_FIRST;
	for (UINT64 offset = 0; (offset < size) && (rc == CLIPRDR_FILE_DOWNLOAD_OK);)
	{
		const UINT32 requested = (size - offset < piece) ? (UINT32)(size - offset) : piece;
		BYTE* data = nullptr;
		UINT32 len = 0;
		const UINT64 start = GetTickCount64();
		rc = request_contents(download, generation, listIndex, FILECONTENTS_RANGE, offset,
		                      requested, cancel, &data, &len);
		if (rc == CLIPRDR_FILE_DOWNLOAD_OK)
		{
			/* nothing more although the file should go on: it became shorter on the server */
			if ((len == 0) || (len > requested))
				rc = CLIPRDR_FILE_DOWNLOAD_REFUSED;
			else if (fwrite(data, 1, len, fp) != len)
				rc = CLIPRDR_FILE_DOWNLOAD_NOT_WRITTEN;
		}
		free(data);
		if (rc != CLIPRDR_FILE_DOWNLOAD_OK)
			break;

		offset += len;
		piece = cliprdr_download_next_piece(requested, GetTickCount64() - start);
		if (progress)
			progress(userdata, listIndex, offset, size);
	}

	if ((fclose(fp) != 0) && (rc == CLIPRDR_FILE_DOWNLOAD_OK))
		rc = CLIPRDR_FILE_DOWNLOAD_NOT_WRITTEN;
	if (rc != CLIPRDR_FILE_DOWNLOAD_OK)
		(void)winpr_DeleteFile(path);
	else if (!keep_write_time(descriptor, path))
		WLog_Print(download->log, WLOG_WARN, "failed to set the modification time of %s", path);
	return rc;
}
