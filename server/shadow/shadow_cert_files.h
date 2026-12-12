/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The server's own TLS key and its folder: its user's only, whatever the umask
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

#ifndef FREERDP_SERVER_SHADOW_CERT_FILES_H
#define FREERDP_SERVER_SHADOW_CERT_FILES_H

#include <winpr/wtypes.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

/* What shadow_cert_files_private did to one path */
typedef enum
{
	SHADOW_CERT_FILE_KEPT = 0,  /* private already, missing, or not ours to change */
	SHADOW_CERT_FILE_TIGHTENED, /* group and others had access: taken away */
	SHADOW_CERT_FILE_FAILED     /* group and others have access and chmod refused */
} SHADOW_CERT_FILE_RESULT;

/* One path made its owner's only (mode & ~077), when it is this process's own plain file
 * (want_dir FALSE) or folder (want_dir TRUE). Never through a link: a link is left as it is.
 * Windows: the profile folder's ACL already keeps it the user's. */
WINPR_ATTR_NODISCARD
static inline SHADOW_CERT_FILE_RESULT shadow_cert_file_private(const char* path, BOOL want_dir)
{
#if defined(_WIN32)
	WINPR_UNUSED(path);
	WINPR_UNUSED(want_dir);
	return SHADOW_CERT_FILE_KEPT;
#else
	struct stat st = { 0 };
	if (!path || (lstat(path, &st) != 0))
		return SHADOW_CERT_FILE_KEPT;
	if ((want_dir ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode)) || (st.st_uid != geteuid()))
		return SHADOW_CERT_FILE_KEPT;
	if ((st.st_mode & 077) == 0)
		return SHADOW_CERT_FILE_KEPT;
	if (chmod(path, st.st_mode & 07700) != 0)
		return SHADOW_CERT_FILE_FAILED;
	return SHADOW_CERT_FILE_TIGHTENED;
#endif
}

#endif /* FREERDP_SERVER_SHADOW_CERT_FILES_H */
