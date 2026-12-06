/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * YUV 4:2:0 to RGB through libswscale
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

#ifndef FREERDP_LIB_CODEC_YUV_SWSCALE_H
#define FREERDP_LIB_CODEC_YUV_SWSCALE_H

#include <winpr/wtypes.h>
#include <freerdp/config.h>
#include <freerdp/types.h>

/* libswscale is there with WITH_SWSCALE (loaded or linked) and with WITH_VIDEO_FFMPEG (linked) */
#if defined(WITH_SWSCALE) || defined(WITH_VIDEO_FFMPEG)
#define FREERDP_YUV_SWSCALE

/* 8-bit 4:2:0 to 32-bit RGB with libswscale's converter, which is about 4 times as fast as the
 * primitives on one thread and twice as fast as them on the thread pool (x86-64 AVX2, 1080p and
 * 1440p). Same matrix as the primitives (BT.709, full range); the pictures differ by at most 2
 * levels. A converter belongs to one caller and one thread at a time. */
typedef struct S_YUV_SWSCALE YUV_SWSCALE;

/* nullptr when this build or this machine has no usable libswscale, or when
 * FREERDP_YUV_SWSCALE=0 turns it off (an A/B switch, said once at INFO) */
YUV_SWSCALE* yuv_swscale_new(void);
void yuv_swscale_free(YUV_SWSCALE* sws);

/* the destination formats it writes: BGRX32 and RGBX32 (it writes 0xFF in the fourth byte, so
 * never a format with alpha: the primitives keep that byte) */
BOOL yuv_swscale_takes(DWORD DstFormat);

/* Converts @p rect of the 4:2:0 picture (@p planes, @p strides, in picture coordinates) to the
 * same rectangle of @p pDst. FALSE: not taken (a format it does not write, an odd left or top
 * edge, swscale failed): nothing was written, the caller converts it as before. */
BOOL yuv_swscale_420(YUV_SWSCALE* sws, const BYTE* const planes[3], const UINT32 strides[3],
                     const RECTANGLE_16* rect, BYTE* pDst, UINT32 nDstStep, DWORD DstFormat);

#endif /* FREERDP_YUV_SWSCALE */

#endif /* FREERDP_LIB_CODEC_YUV_SWSCALE_H */
