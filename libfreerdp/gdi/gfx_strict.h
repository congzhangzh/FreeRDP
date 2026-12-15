/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * /gfx-codec-strict: the video codec the user asked for, or the session ends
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

#ifndef FREERDP_LIB_GDI_GFX_STRICT_H
#define FREERDP_LIB_GDI_GFX_STRICT_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/settings.h>
#include <freerdp/channels/rdpgfx.h>

typedef enum
{
	GFX_STRICT_OK,
	GFX_STRICT_NEAR_MISS, /**< a large lossless frame that does not count yet (logged at DEBUG) */
	GFX_STRICT_MISMATCH,  /**< not what was asked for: the session ends */
	GFX_STRICT_NOT_SENT   /**< another video codec before any frame of the named one in this
	                         session: the server does not send it at all (RDPGFX 10.x caps have
	                         one AVC flag for 4:2:0 and 4:4:4): the session ends, not a switch */
} GFX_STRICT_VERDICT;

/* The decisions alone, no I/O: gdi/gfx.c calls them and ends the session */
typedef struct
{
	UINT32 codecs;      /**< 1u << RDPGFX_CODEC_ORDER_x for each codec named in /gfx */
	UINT32 chromaNamed; /**< and for each whose chroma was named too (HEVC:i444, AV1:i420) */
	BOOL hevc444;       /**< 4:4:4 named: insisted on (a bare HEVC takes either chroma) */
	BOOL av1444;
	BOOL av2444;
	UINT32 hevcDepth;   /**< 0 (none named), 8 or 10 */
	UINT32 av1Depth;    /**< 0 (none named), 8 or 10 */
	UINT32 av2Depth;    /**< 0 (none named), 8 or 10 */
	UINT32 version;     /**< the confirmed caps set */
	UINT32 flags;       /**< and its flags */
	UINT32 losslessRun; /**< large lossless frames in a row */
	UINT64 graceUntil;  /**< ms: no lossless verdict before (1 s after a confirm or a reset) */
	BOOL namedSeen;     /**< a frame of a named codec came since the confirm (this session) */
	const char* inUse;  /**< the named codec of the last such frame ("HEVC 4:2:0"), nullptr: none */
	char asked[160];    /**< "HEVC 4:4:4 10-bit", several joined with " or " */
} GFX_STRICT;

/* a lossless frame counts as a fallback from this many in a row, each covering at least half its
 * surface, never in the first GFX_STRICT_GRACE_MS after a caps confirm or a Reset Graphics */
#define GFX_STRICT_LOSSLESS_RUN 3
#define GFX_STRICT_GRACE_MS 1000

/* TRUE when /gfx-codec-strict is on and /gfx named a codec to keep */
FREERDP_LOCAL BOOL gfx_strict_init(GFX_STRICT* strict, const rdpSettings* settings);

/* the confirmed caps: MISMATCH when they carry none of the codecs asked for; offers then says what
 * they carry ("AVC420, AVC444, RemoteFX, progressive") */
FREERDP_LOCAL GFX_STRICT_VERDICT gfx_strict_caps(GFX_STRICT* strict, UINT32 version, UINT32 flags,
                                                 UINT64 now, char* offers, size_t size);

/* a Reset Graphics: the grace starts again */
FREERDP_LOCAL void gfx_strict_reset(GFX_STRICT* strict, UINT64 now);

/* a surface command: its codec id, its area and its surface's (pixels); came says what came */
FREERDP_LOCAL GFX_STRICT_VERDICT gfx_strict_frame(GFX_STRICT* strict, UINT32 codecId, UINT64 area,
                                                  UINT64 surfaceArea, UINT64 now, char* came,
                                                  size_t size);

/** @return the /gfx value that asks for the codec of a frame (codecId, its name from
 *  gfx_strict_frame()'s @p came for AV1/AV2), e.g. "AVC420", "HEVC:i444"; nullptr when /gfx has
 *  none (RemoteFX, progressive, a lossless codec) */
FREERDP_LOCAL const char* gfx_strict_ask_for(UINT32 codecId, const char* came);

#endif /* FREERDP_LIB_GDI_GFX_STRICT_H */
