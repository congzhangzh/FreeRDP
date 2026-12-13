/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A key picture asked of the server after a video decoder fell back mid-stream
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

#include "gfx_key.h"

GDI_GFX_KEY_STEP gdi_gfx_key_step(GDI_GFX_KEY* key, UINT16 surfaceId,
                                  const FREERDP_DECODE_RESULT* result, UINT64 nowMs)
{
	WINPR_ASSERT(key);
	WINPR_ASSERT(result);
	const BOOL same = key->waiting && (key->surfaceId == surfaceId);
	/* the next decoder has none of the references (a fall back on a key picture takes it) */
	if (!same && result->fellBack && !result->keyFrame &&
	    (result->status != FREERDP_DECODE_PICTURE))
	{
		key->waiting = TRUE;
		key->surfaceId = surfaceId;
		key->asks = 0;
		key->askedMs = 0;
	}
	if (!key->waiting || (key->surfaceId != surfaceId))
		return GDI_GFX_KEY_NOTHING;
	if (result->status == FREERDP_DECODE_PICTURE)
	{
		key->waiting = FALSE;
		return GDI_GFX_KEY_RECOVERED;
	}
	if ((key->askedMs != 0) && (nowMs - key->askedMs < GDI_GFX_KEY_ASK_MS))
		return GDI_GFX_KEY_NOTHING;
	if (key->asks >= GDI_GFX_KEY_ASKS_MAX)
	{
		key->waiting = FALSE;
		return GDI_GFX_KEY_GAVE_UP;
	}
	key->askedMs = nowMs;
	key->asks++;
	return GDI_GFX_KEY_ASK;
}
