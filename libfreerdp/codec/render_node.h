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

#ifndef FREERDP_LIB_CODEC_RENDER_NODE_H
#define FREERDP_LIB_CODEC_RENDER_NODE_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>

/** The words of a host without one, the same on every VA-API row (encoders and decoders) */
#define FREERDP_RENDER_NODE_NONE "no GPU render node (/dev/dri/renderD*)"

/** Whether this host has a DRM render node (/dev/dri/renderD*), the device every VA-API backend
 *  opens. Asked first, before a form's limits: a host without a GPU says so on every VA-API row,
 *  where a form limit ("4:2:0 8-bit only") would imply there is a GPU. Not cached: a GPU that
 *  comes later is seen at the next probe.
 *  FREERDP_DRI_DIR names the directory to look in instead of /dev/dri, a test seam: an empty
 *  directory is a host without a GPU. It moves this check only; a backend still opens its nodes
 *  in /dev/dri.
 *  @return TRUE when there is one, and always where there is no DRM (Windows, macOS, the web);
 *  FALSE with FREERDP_RENDER_NODE_NONE in @p why (when given) */
FREERDP_LOCAL BOOL freerdp_render_node_present(char* why, size_t size);

#endif /* FREERDP_LIB_CODEC_RENDER_NODE_H */
