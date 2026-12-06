/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * AV1 decoding through FFmpeg (libavcodec)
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

/* One thin adapter: the same contract as the other AV1 backends (av1_d3d11va.h, av1_vaapi.h:
 * packet in, planes out), with FFmpeg behind it. "sw" = FFmpeg's libdav1d wrapper; a hardware
 * type = FFmpeg's native "av1" decoder with that hwaccel, strictly (no silent software fallback:
 * a stream the GPU refuses fails here, as a user-named decoder must). Switched on only by the
 * environment variable FREERDP_AV1_FFMPEG=<sw|vaapi|d3d11va|d3d12va|cuda|videotoolbox>[:device]
 * in a build with WITH_AV1_FFMPEG; without it nothing changes: FreeRDP's own AV1 backends stay
 * first until FFmpeg's path is proven at least as fast with the same pixels. D3D11VA pictures are
 * read from the decoder's texture through one staging texture (no extra copy in system memory);
 * the other hwaccels go through av_hwframe_transfer_data. */

#ifndef FREERDP_LIB_CODEC_AV1_FFMPEG_H
#define FREERDP_LIB_CODEC_AV1_FFMPEG_H

#include <winpr/wtypes.h>
#include <winpr/wlog.h>

typedef struct S_AV1_FFMPEG AV1_FFMPEG;

typedef struct
{
	const BYTE* planes[3];
	UINT32 strides[3];
	UINT32 width;
	UINT32 height;
	UINT32 bitDepth;   /* the stream's: 8 or 10 */
	UINT32 sampleBits; /* the samples' scale: 8, 10 (LSB-aligned, yuv420p10) or 16 (P010) */
	BOOL i444;
	BOOL hardware; /* the picture came from the GPU */
} AV1_FFMPEG_PICTURE;

/* @p spec "sw", "vaapi", "d3d11va", "d3d12va", "cuda", "videotoolbox", optionally ":<device>"
 * (a render node, an adapter index) */
AV1_FFMPEG* av1_ffmpeg_new(wLog* log, const char* spec);
void av1_ffmpeg_free(AV1_FFMPEG* dec);

/* "FFmpeg libdav1d" or "FFmpeg av1+d3d11va" */
const char* av1_ffmpeg_name(const AV1_FFMPEG* dec);

/* TRUE: a picture in @p pic (valid until the next call); FALSE: none yet; < 0: an error */
INT32 av1_ffmpeg_decode(AV1_FFMPEG* dec, const BYTE* pSrcData, UINT32 SrcSize,
                        AV1_FFMPEG_PICTURE* pic);

#endif /* FREERDP_LIB_CODEC_AV1_FFMPEG_H */
