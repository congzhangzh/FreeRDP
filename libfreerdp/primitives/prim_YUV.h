/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Primitives copy
 *
 * Copyright 2024 Armin Novak <anovak@thincast.com>
 * Copyright 2024 Thincast Technologies GmbH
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

#ifndef FREERDP_LIB_PRIM_YUV_H
#define FREERDP_LIB_PRIM_YUV_H

#include <winpr/wtypes.h>
#include <winpr/sysinfo.h>

#include <freerdp/config.h>
#include <freerdp/primitives.h>

#include "prim_internal.h"

/** RGBToI420P16_8u / RGBToI444P16_8u's weights for @p bitDepth, as prim_YUV.c computes them
 *  (YUV16_SHIFT = 24 fraction bits): Y from R, G, B, then U, then V; the chroma offset and the
 *  largest sample. The SIMD versions use these, so they give the very same samples. */
#define PRIM_YUV16_SHIFT 24
WINPR_ATTR_NODISCARD
FREERDP_LOCAL BOOL primitives_rgb16_coeffs(UINT32 bitDepth, INT64 k[9], INT64* half, INT64* max);

FREERDP_LOCAL void primitives_init_YUV_sse41_int(primitives_t* WINPR_RESTRICT prims);
static inline void primitives_init_YUV_sse41(primitives_t* WINPR_RESTRICT prims)
{
	if (!IsProcessorFeaturePresentEx(PF_EX_SSE41) ||
	    !IsProcessorFeaturePresent(PF_SSE4_1_INSTRUCTIONS_AVAILABLE))
		return;

	primitives_init_YUV_sse41_int(prims);
}

FREERDP_LOCAL void primitives_init_YUV_avx2_int(primitives_t* WINPR_RESTRICT prims);
static inline void primitives_init_YUV_avx2(primitives_t* WINPR_RESTRICT prims)
{
#if defined(WITH_AVX2)
	if (!IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE))
		return;

	primitives_init_YUV_avx2_int(prims);
#else
	WINPR_UNUSED(prims);
#endif
}

FREERDP_LOCAL void primitives_init_YUV_neon_int(primitives_t* WINPR_RESTRICT prims);
static inline void primitives_init_YUV_neon(primitives_t* WINPR_RESTRICT prims)
{
	if (!IsProcessorFeaturePresent(PF_ARM_NEON_INSTRUCTIONS_AVAILABLE))
		return;

	primitives_init_YUV_neon_int(prims);
}

#endif
