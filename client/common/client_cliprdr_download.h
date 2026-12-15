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

#ifndef FREERDP_CLIENT_CLIPRDR_DOWNLOAD_H
#define FREERDP_CLIENT_CLIPRDR_DOWNLOAD_H

#include <winpr/shell.h>
#include <winpr/synch.h>
#include <winpr/wlog.h>
#include <winpr/wtypes.h>

#include <freerdp/client/client_cliprdr_file.h>
#include <freerdp/client/cliprdr.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/* The first piece asked for, and the bounds of the later ones: see
	 * cliprdr_download_next_piece() */
#define CLIPRDR_DOWNLOAD_PIECE_FIRST (64u * 1024u)
#define CLIPRDR_DOWNLOAD_PIECE_MIN (16u * 1024u)
#define CLIPRDR_DOWNLOAD_PIECE_MAX (1024u * 1024u)

	/** Asks the server for file contents, one request at a time, and waits for the replies, which
	 *  the channel thread hands in. Any thread but the channel's may download. */
	typedef struct cliprdr_download CliprdrDownload;

	void cliprdr_download_free(CliprdrDownload* download);

	WINPR_ATTR_MALLOC(cliprdr_download_free, 1)
	WINPR_ATTR_NODISCARD
	CliprdrDownload* cliprdr_download_new(wLog* log);

	/** The channel is there: downloads may run */
	void cliprdr_download_attach(CliprdrDownload* download, CliprdrClientContext* cliprdr);

	/** The channel goes away: fails the running download and every later one, and returns once none
	 *  uses the channel any more. */
	void cliprdr_download_detach(CliprdrDownload* download);

	/** The clipboard changed: the list indices of earlier file lists would address the files of
	 *  another copy now. Fails the downloads of every earlier generation. */
	void cliprdr_download_new_generation(CliprdrDownload* download);

	WINPR_ATTR_NODISCARD
	UINT32 cliprdr_download_generation(CliprdrDownload* download);

	/** A FILECONTENTS response (channel thread) */
	WINPR_ATTR_NODISCARD
	UINT cliprdr_download_response(CliprdrDownload* download,
	                               const CLIPRDR_FILE_CONTENTS_RESPONSE* response);

	/** Writes file \b listIndex of the server's list of \b generation to \b path and keeps its
	 *  modification time. Unless it returns CLIPRDR_FILE_DOWNLOAD_OK there is no file left at
	 *  \b path.
	 *  \param cancel an event that ends the download when it is set, or nullptr
	 *  \param progress told after each piece, or nullptr */
	WINPR_ATTR_NODISCARD
	CLIPRDR_FILE_DOWNLOAD_RESULT
	cliprdr_download_file(CliprdrDownload* download, UINT32 generation, UINT32 listIndex,
	                      const FILEDESCRIPTORW* descriptor, const char* path, HANDLE cancel,
	                      cliprdr_file_context_progress_fkt progress, void* userdata);

	/** The size to ask for after a piece of \b size took \b ms: near one second of the link, so a
	 *  slow one answers well within the timeout and stays free for the picture */
	WINPR_ATTR_NODISCARD
	UINT32 cliprdr_download_next_piece(UINT32 size, UINT64 ms);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CLIENT_CLIPRDR_DOWNLOAD_H */
