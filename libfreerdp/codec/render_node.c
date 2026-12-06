/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The GPU render nodes, asked before any VA-API form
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

#include "render_node.h"

#if defined(__linux__)
#include <glob.h>
#endif

BOOL freerdp_render_node_present(char* why, size_t size)
{
#if defined(__linux__)
	const char* dir = getenv("FREERDP_DRI_DIR");
	if (!dir || (dir[0] == '\0'))
		dir = "/dev/dri";
	char pattern[512] = WINPR_C_ARRAY_INIT;
	(void)snprintf(pattern, sizeof(pattern), "%s/renderD*", dir);
	glob_t g = WINPR_C_ARRAY_INIT;
	/* a node the user may not open still counts: the backend says why (the group render) */
	const BOOL found = (glob(pattern, 0, nullptr, &g) == 0) && (g.gl_pathc > 0);
	globfree(&g);
	if (found)
		return TRUE;
	if (why && (size > 0))
		(void)snprintf(why, size, "%s", FREERDP_RENDER_NODE_NONE);
	return FALSE;
#else
	WINPR_UNUSED(why);
	WINPR_UNUSED(size);
	return TRUE;
#endif
}
