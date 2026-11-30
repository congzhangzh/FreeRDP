/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A client's shared drives in the session: names and mounts, without I/O (tests)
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

#ifndef FREERDP_SERVER_SHADOW_DRIVE_NAMES_H
#define FREERDP_SERVER_SHADOW_DRIVE_NAMES_H

#include <stddef.h>

#include <winpr/wtypes.h>

#ifdef __cplusplus
extern "C"
{
#endif

/** The longest folder name a drive gets, in bytes, without its "-<n>" */
#define SHADOW_DRIVE_NAME_MAX 64

/** The source a mount of this server carries ("freerdp-shadow:<pid>"), so a later server
 *  knows its own stale mounts from anyone else's */
#define SHADOW_DRIVE_SOURCE_PREFIX "freerdp-shadow:"

	/**
	 * The folder name of a drive the client announced ([MS-RDPEFS] 2.2.1.3): its full name from
	 * the device data (UTF-8 as FreeRDP's client sends it, or UTF-16LE), else its preferred DOS
	 * name. Made safe as one folder in the user's home: no '/', '\\', control characters or
	 * leading dots, at most SHADOW_DRIVE_NAME_MAX bytes (cut at a character), "drive" when
	 * nothing is left.
	 * @return the length of the name in @a out (a C string), 0 when @a size is too small
	 */
	WINPR_ATTR_NODISCARD size_t shadow_drive_name(const BYTE* data, size_t length,
	                                              const char dosName[8], char* out, size_t size);

	/** Is @a name taken (a folder there, or another drive of this server)? */
	typedef BOOL (*ShadowDriveTaken)(const char* name, void* arg);

	/**
	 * The first of @a base, "<base>-2" ... "<base>-99" that is not taken
	 * @return FALSE when all are taken or @a out is too small
	 */
	WINPR_ATTR_NODISCARD BOOL shadow_drive_unique(const char* base, ShadowDriveTaken taken,
	                                              void* arg, char* out, size_t size);

	/**
	 * One line of /proc/self/mountinfo: its mount point (the octal escapes undone), its file
	 * system type and its source
	 * @return FALSE for a line that is not one
	 */
	WINPR_ATTR_NODISCARD BOOL shadow_drive_mountinfo(const char* line, char* mountPoint,
	                                                 size_t mountPointSize, char* fsType,
	                                                 size_t fsTypeSize, char* source,
	                                                 size_t sourceSize);

	/**
	 * Is it a mount of a FreeRDP shadow server (FUSE, source "freerdp-shadow:<pid>")?
	 * @param pid its server's process, when it is one
	 */
	WINPR_ATTR_NODISCARD BOOL shadow_drive_mount_is_ours(const char* fsType, const char* source,
	                                                     UINT32* pid);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_DRIVE_NAMES_H */
