/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * AV1 encoding on the GPU through D3D12 Video Encode (FFmpeg's av1_d3d12va)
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

#ifndef FREERDP_LIB_CODEC_AV1_D3D12VA_H
#define FREERDP_LIB_CODEC_AV1_D3D12VA_H

#include <winpr/wtypes.h>
#include <winpr/wlog.h>

/** The GPU's AV1 encoder through D3D12 Video Encode (FFmpeg's av1_d3d12va): the thin path, before
 * Media Foundation (the decided encode order, 2026-12-04: hardware first, the thinnest path
 * first). 8 bit 4:2:0 in (I420, uploaded as NV12), AV1 temporal units in the low overhead
 * bitstream format out, one per frame, no B pictures, one picture in flight. */
typedef struct S_AV1_D3D12VA AV1_D3D12VA;

typedef enum
{
	AV1_D3D12VA_CBR, /**< constant bit rate, kbps */
	AV1_D3D12VA_VBR, /**< a variable bit rate around kbps, at most twice it */
	AV1_D3D12VA_CQP  /**< a constant quantizer: qindex, 0 to 255 */
} AV1_D3D12VA_RATE;

/** @return the encoder, or nullptr with the reason in @p why when this build's FFmpeg, the GPU
 *          or its driver has no D3D12 AV1 encoder that takes this size or rate */
AV1_D3D12VA* av1_d3d12va_new(wLog* log, UINT32 width, UINT32 height, AV1_D3D12VA_RATE rate,
                             UINT32 kbps, UINT32 qindex, char* why, size_t whySize);
void av1_d3d12va_free(AV1_D3D12VA* enc);

/** The adapter's name (UTF-8), for the log. */
const char* av1_d3d12va_name(const AV1_D3D12VA* enc);

/** Encode one frame (I420), shown @p durationMs after the last one; @p keyFrame asks for one.
 *
 * @return 1 and @p ppData / @p pSize set (valid until the next call) for a temporal unit,
 *         or < 0 when the encoder failed: it is then of no further use. */
INT32 av1_d3d12va_encode(AV1_D3D12VA* enc, const BYTE* const planes[3], const UINT32 strides[3],
                         UINT32 durationMs, BOOL keyFrame, const BYTE** ppData, UINT32* pSize);

#endif /* FREERDP_LIB_CODEC_AV1_D3D12VA_H */
