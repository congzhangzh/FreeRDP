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

/* The xkb layout of a client's keyboard layout. FreeRDP's X11 client finds the RDP layout id of
 * an xkb layout in libfreerdp's table (xkb_layout_ids.c), which is private to libfreerdp and
 * built only with X11: its code is compiled in here, its one function renamed, and the table read
 * the other way. */

#include <freerdp/config.h>

#include <ctype.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/crt.h>

#include <freerdp/locale/locale.h>

#include "wlroots_keymap.h"

#define find_keyboard_layout_in_xorg_rules wlroots_find_keyboard_layout_in_xorg_rules
#if defined(WITHOUT_FREERDP_3x_DEPRECATED)
/* its header declares it only with the deprecated API */
WINPR_ATTR_NODISCARD UINT32 wlroots_find_keyboard_layout_in_xorg_rules(const char* layout,
                                                                       const char* variant);
#endif
#include "../../../libfreerdp/locale/xkb_layout_ids.c"
#undef find_keyboard_layout_in_xorg_rules

/* the country of a layout id's language (its low word, a LANGID: 0x040C fr-FR), lower case: the
 * name of most xkb layouts */
static void wlroots_keymap_country(UINT32 layoutId, char* country, size_t size)
{
	WINPR_ASSERT(country);
	WINPR_ASSERT(size > 0);

	country[0] = '\0';
	size_t count = 0;
	const SYSTEM_LOCALE* locales = freerdp_get_system_locale_list(&count);
	for (size_t i = 0; locales && (i < count); i++)
	{
		if (locales[i].code != (layoutId & 0xFFFF))
			continue;
		size_t n = 0;
		for (; (n + 1 < size) && locales[i].country[n]; n++)
			country[n] = (char)tolower((unsigned char)locales[i].country[n]);
		country[n] = '\0';
		return;
	}
}

BOOL wlroots_keymap_names(UINT32 layoutId, char* layout, size_t layoutSize, char* variant,
                          size_t variantSize)
{
	WINPR_ASSERT(layout);
	WINPR_ASSERT(variant);
	WINPR_ASSERT(layoutSize > 0);
	WINPR_ASSERT(variantSize > 0);

	layout[0] = '\0';
	variant[0] = '\0';
	if (layoutId == 0)
		return FALSE;

	char country[LOCALE_COUNTRY_LEN] = WINPR_C_ARRAY_INIT;
	wlroots_keymap_country(layoutId, country, sizeof(country));

	/* Several xkb layouts have the same id (fr and ma, de and at): the best is the country's own
	 * layout, then one with that id, then a variant with it, then the country's layout */
	const char* bestLayout = nullptr;
	const char* bestVariant = nullptr;
	int bestRank = INT32_MAX;
	for (size_t i = 0; i < ARRAYSIZE(xkbLayouts); i++)
	{
		const XKB_LAYOUT* cur = &xkbLayouts[i];
		const BOOL own = (country[0] != '\0') && (strcmp(cur->layout, country) == 0);
		if (cur->keyboardLayoutID == (INT64)layoutId)
		{
			const int rank = own ? 0 : 2;
			if (rank < bestRank)
			{
				bestRank = rank;
				bestLayout = cur->layout;
				bestVariant = nullptr;
			}
		}
		for (const XKB_VARIANT* var = cur->variants; var && var->variant && var->variant[0]; var++)
		{
			if (var->keyboardLayoutID != (INT64)layoutId)
				continue;
			const int rank = own ? 1 : 3;
			if (rank < bestRank)
			{
				bestRank = rank;
				bestLayout = cur->layout;
				bestVariant = var->variant;
			}
		}
		if (own && (bestRank > 4))
		{
			bestRank = 4;
			bestLayout = cur->layout;
			bestVariant = nullptr;
		}
	}
	if (!bestLayout)
		return FALSE;

	(void)_snprintf(layout, layoutSize, "%s", bestLayout);
	(void)_snprintf(variant, variantSize, "%s", bestVariant ? bestVariant : "");
	return TRUE;
}
