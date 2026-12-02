/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: the order a client's GFX capability sets are tried in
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

#include <winpr/assert.h>

#include "shadow_caps_order.h"

static BOOL shadow_caps_in(const UINT32* list, size_t count, UINT32 version)
{
	for (size_t x = 0; x < count; x++)
	{
		if (list[x] == version)
			return TRUE;
	}
	return FALSE;
}

/* the server sends this client the codec the version is for (10.x: H.264 and the others, always;
 * a version this build has no name for is never supported, so it never gets here) */
static BOOL shadow_caps_codec_on(UINT32 version, BOOL av2On, BOOL av1On, BOOL hevcOn)
{
	WINPR_UNUSED(av2On);
	WINPR_UNUSED(av1On);
	WINPR_UNUSED(hevcOn);

	switch (version)
	{
#if defined(WITH_GFX_AV2)
		case RDPGFX_CAPVERSION_FRDP_2:
			return av2On;
#endif
#if defined(WITH_GFX_AV1)
		case RDPGFX_CAPVERSION_FRDP_1:
			return av1On;
#endif
#if defined(WITH_GFX_AZURE)
		case RDPGFX_CAPVERSION_111:
		case RDPGFX_CAPVERSION_112:
		case RDPGFX_CAPVERSION_113:
		case RDPGFX_CAPVERSION_115:
			return hevcOn;
#endif
		default:
			return TRUE;
	}
}

size_t shadow_caps_client_order(const RDPGFX_CAPSET* sets, size_t setCount, const UINT32* supported,
                                size_t supportedCount, BOOL av2On, BOOL av1On, BOOL hevcOn,
                                UINT32* versions, size_t size)
{
	WINPR_ASSERT(sets || (setCount == 0));
	WINPR_ASSERT(supported || (supportedCount == 0));
	WINPR_ASSERT(versions || (size == 0));

	size_t n = 0;
	/* first the sets whose codec the server sends, then the others */
	for (int pass = 0; pass < 2; pass++)
	{
		const BOOL wantOn = (pass == 0);
		for (size_t x = setCount; (x > 0) && (n < size); x--)
		{
			const UINT32 version = sets[x - 1].version;
#if defined(WITH_GFX_AZURE)
			/* information only, never confirmed, whatever supported says */
			if (version == RDPGFX_CAPVERSION_FRDP_3)
				continue;
#endif
			if (!shadow_caps_in(supported, supportedCount, version))
				continue;
			const BOOL on = shadow_caps_codec_on(version, av2On, av1On, hevcOn);
			if ((on && !wantOn) || (!on && wantOn))
				continue;
			if (shadow_caps_in(versions, n, version))
				continue;
			versions[n++] = version;
		}
	}
	return n;
}

BOOL shadow_caps_81_first(const RDPGFX_CAPSET* sets, size_t setCount, UINT32 version, BOOL hevcOn)
{
	WINPR_ASSERT(sets || (setCount == 0));
	WINPR_UNUSED(hevcOn);

	BOOL avc81 = FALSE;
	const RDPGFX_CAPSET* set = nullptr;
	for (size_t x = 0; x < setCount; x++)
	{
		if ((sets[x].version == RDPGFX_CAPVERSION_81) &&
		    ((sets[x].flags & RDPGFX_CAPS_FLAG_AVC420_ENABLED) != 0))
			avc81 = TRUE;
		if (sets[x].version == version)
			set = &sets[x];
	}
	if (!avc81 || !set || (version < RDPGFX_CAPVERSION_10))
		return FALSE;
#if defined(WITH_GFX_AZURE)
	if (version > RDPGFX_CAPVERSION_115)
		return FALSE;
	if (hevcOn && (version >= RDPGFX_CAPVERSION_112) &&
	    ((set->flags & RDPGFX_CAPS_FLAG_HEVC_ENABLE) != 0))
		return FALSE;
#else
	if (version > RDPGFX_CAPVERSION_107)
		return FALSE;
#endif
	return (set->flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) != 0;
}

UINT32 shadow_caps_hevc_flags(const RDPGFX_CAPSET* sets, size_t setCount)
{
	WINPR_ASSERT(sets || (setCount == 0));
#if defined(WITH_GFX_AZURE)
	for (size_t x = 0; x < setCount; x++)
	{
		if (sets[x].version == RDPGFX_CAPVERSION_FRDP_3)
			return sets[x].flags;
	}
#else
	WINPR_UNUSED(sets);
	WINPR_UNUSED(setCount);
#endif
	return 0;
}
