/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

#ifndef FREERDP_SERVER_SHADOW_WLROOTS_KEYMAP_H
#define FREERDP_SERVER_SHADOW_WLROOTS_KEYMAP_H

#include <winpr/wtypes.h>

/** The xkb layout (and variant, "" for none) of an RDP keyboard layout id (0x40C French, 0x407
 *  German), from FreeRDP's table of xkb layouts (libfreerdp/locale/xkb_layout_ids.c), read the
 *  other way.
 *  @return TRUE when one is known */
WINPR_ATTR_NODISCARD
BOOL wlroots_keymap_names(UINT32 layoutId, char* layout, size_t layoutSize, char* variant,
                          size_t variantSize);

#endif /* FREERDP_SERVER_SHADOW_WLROOTS_KEYMAP_H */
