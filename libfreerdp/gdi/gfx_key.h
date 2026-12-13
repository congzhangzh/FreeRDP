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

#ifndef FREERDP_LIB_GDI_GFX_KEY_H
#define FREERDP_LIB_GDI_GFX_KEY_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/codec/decode_result.h>

/* A decoder that fell back mid-stream (freerdp_decode_choice_failed) decodes from the next key
 * picture: the client asks the server for one with a Refresh Rect of the surface (a FreeRDP shadow
 * answers it with a key picture; other servers send the pixels again, a key or not). Asked again
 * every GDI_GFX_KEY_ASK_MS while that surface shows no picture, GDI_GFX_KEY_ASKS_MAX times. */
#define GDI_GFX_KEY_ASK_MS 2000u
#define GDI_GFX_KEY_ASKS_MAX 15u

typedef struct
{
	BOOL waiting;
	UINT16 surfaceId;
	UINT64 askedMs; /* 0: not asked yet */
	UINT32 asks;
} GDI_GFX_KEY;

typedef enum
{
	GDI_GFX_KEY_NOTHING = 0,
	GDI_GFX_KEY_ASK,       /* send a Refresh Rect of the surface now */
	GDI_GFX_KEY_RECOVERED, /* the surface shows pictures again */
	GDI_GFX_KEY_GAVE_UP    /* GDI_GFX_KEY_ASKS_MAX asks and no picture */
} GDI_GFX_KEY_STEP;

#ifdef __cplusplus
extern "C"
{
#endif

	/** what a surface's decode result asks of the client, at @p nowMs (a monotonic clock) */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL GDI_GFX_KEY_STEP gdi_gfx_key_step(
	    GDI_GFX_KEY* key, UINT16 surfaceId, const FREERDP_DECODE_RESULT* result, UINT64 nowMs);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_GDI_GFX_KEY_H */
