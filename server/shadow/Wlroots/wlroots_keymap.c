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

/* The xkb layout of a client's keyboard layout: FreeRDP's public reverse lookup of its table of
 * xkb layouts (freerdp_keyboard_get_xkb_layout_from_id) */

#include <freerdp/config.h>

#include <winpr/assert.h>
#include <winpr/crt.h>

#include <freerdp/locale/keyboard.h>

#include "wlroots_keymap.h"

BOOL wlroots_keymap_names(UINT32 layoutId, char* layout, size_t layoutSize, char* variant,
                          size_t variantSize)
{
	WINPR_ASSERT(layout);
	WINPR_ASSERT(variant);
	WINPR_ASSERT(layoutSize > 0);
	WINPR_ASSERT(variantSize > 0);

	layout[0] = '\0';
	variant[0] = '\0';
	const char* xkbLayout = nullptr;
	const char* xkbVariant = nullptr;
	if (!freerdp_keyboard_get_xkb_layout_from_id(layoutId, &xkbLayout, &xkbVariant))
		return FALSE;

	(void)_snprintf(layout, layoutSize, "%s", xkbLayout);
	(void)_snprintf(variant, variantSize, "%s", xkbVariant ? xkbVariant : "");
	return TRUE;
}
