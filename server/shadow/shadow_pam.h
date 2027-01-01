/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow Server: which of PAM's services checks a login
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

#ifndef FREERDP_SERVER_SHADOW_PAM_H
#define FREERDP_SERVER_SHADOW_PAM_H

#include <stddef.h>
#include <stdio.h>

#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/wtypes.h>

/** The first of names that has a file below root ("" but for a test), nullptr for none. The folders
 *  are PAM's own: the administrator's, then the distribution's (openSUSE has login only there). A
 *  name in /etc wins over every name in the others: where /etc has one, nothing changes. */
WINPR_ATTR_NODISCARD
static inline const char* shadow_pam_find(const char* root, const char* const* names, size_t count)
{
	static const char* const folders[] = { "/etc/pam.d", "/usr/etc/pam.d", "/usr/lib/pam.d" };

	for (size_t x = 0; x < ARRAYSIZE(folders); x++)
	{
		for (size_t y = 0; y < count; y++)
		{
			char path[MAX_PATH] = WINPR_C_ARRAY_INIT;
			const int len = snprintf(path, sizeof(path), "%s%s/%s", root, folders[x], names[y]);
			if ((len > 0) && ((size_t)len < sizeof(path)) && winpr_PathFileExists(path))
				return names[y];
		}
	}
	return nullptr;
}

/** a service of our own if the system has one, else the console login's */
WINPR_ATTR_NODISCARD
static inline const char* shadow_pam_service(const char* root)
{
	static const char* const own[] = { "freerdp-shadow" };
	const char* service = shadow_pam_find(root, own, ARRAYSIZE(own));
	return service ? service : "login";
}

#endif /* FREERDP_SERVER_SHADOW_PAM_H */
