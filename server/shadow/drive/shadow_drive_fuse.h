/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * One client drive as a FUSE 3 file system of the session's user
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

#ifndef FREERDP_SERVER_SHADOW_DRIVE_FUSE_H
#define FREERDP_SERVER_SHADOW_DRIVE_FUSE_H

#include <winpr/wtypes.h>

#include <freerdp/server/rdpdr.h>

#ifdef __cplusplus
extern "C"
{
#endif

	typedef struct s_shadow_drive_fuse ShadowDriveFuse;

	/** The callbackData of every request a drive sends: the completion callbacks of the rdpdr
	 *  context find the drive by its device and give it the request. The last completion of a
	 *  request frees it (a listing completes once per entry, then with no entry). */
	typedef struct
	{
		UINT32 deviceId;
		UINT32 requestId;
	} ShadowDriveRequestData;

	/**
	 * Mounts the client's drive @a deviceId at @a mountPath (an empty folder of the user) and
	 * serves it on a thread of its own. Requests go to @a rdpdr with the drive calls of 64-bit
	 * offsets; their answers come back through the completion functions below. A request with
	 * no answer within 60 s fails with EIO.
	 * @return the drive, NULL if it could not be mounted
	 */
	WINPR_ATTR_NODISCARD ShadowDriveFuse*
	shadow_drive_fuse_new(RdpdrServerContext* rdpdr, UINT32 deviceId, const char* mountPath);

	/** Fails what is pending, stops the thread and unmounts (the folder stays) */
	void shadow_drive_fuse_free(ShadowDriveFuse* drive);

	/** Completions, on the rdpdr channel's thread */
	void shadow_drive_fuse_query_directory_complete(ShadowDriveFuse* drive, UINT32 requestId,
	                                                UINT32 ioStatus,
	                                                const FILE_DIRECTORY_INFORMATION* fdi);
	void shadow_drive_fuse_open_file_complete(ShadowDriveFuse* drive, UINT32 requestId,
	                                          UINT32 ioStatus, UINT32 fileId);
	void shadow_drive_fuse_read_file_complete(ShadowDriveFuse* drive, UINT32 requestId,
	                                          UINT32 ioStatus, const char* buffer, UINT32 length);
	void shadow_drive_fuse_write_file_complete(ShadowDriveFuse* drive, UINT32 requestId,
	                                           UINT32 ioStatus, UINT32 bytesWritten);
	/** mkdir, unlink, rmdir, rename, set size, set times */
	void shadow_drive_fuse_status_complete(ShadowDriveFuse* drive, UINT32 requestId,
	                                       UINT32 ioStatus);
	void shadow_drive_fuse_volume_complete(ShadowDriveFuse* drive, UINT32 requestId,
	                                       UINT32 ioStatus, UINT64 totalBytes,
	                                       UINT64 availableBytes);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_DRIVE_FUSE_H */
