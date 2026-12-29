/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * H.264 Bitmap Compression
 *
 * Copyright 2014 Mike McDonald <Mike.McDonald@software.dell.com>
 * Copyright 2017 David Fort <contact@hardening-consulting.com>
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

#include <stdarg.h>
#include <stdio.h>

#include <winpr/crt.h>
#include <winpr/print.h>
#include <winpr/library.h>
#include <winpr/bitstream.h>
#include <winpr/synch.h>
#include <winpr/interlocked.h>

#include <freerdp/codec/encode_floor.h>

#include <freerdp/primitives.h>
#include <freerdp/codec/h264.h>
#include <freerdp/codec/yuv.h>
#include <freerdp/log.h>
#include <freerdp/codec/region.h>
#include <freerdp/codecs.h>
#include <freerdp/codec/codec_system.h>

#include "h264.h"
#include "render_node.h"

#define TAG FREERDP_TAG("codec")

/* a hardware decoder that fails this many pictures in a row (or a key picture) is given up for
 * the stream: the next decoder of the order takes it from a key picture */
#define H264_HW_FAILURES_MAX 3

WINPR_ATTR_NODISCARD
static BOOL h264_decoder_select(H264_CONTEXT* h264);

WINPR_ATTR_NODISCARD
static BOOL yuv_ensure_buffer(H264_CONTEXT* h264, UINT32 stride, UINT32 width, UINT32 height)
{
	BOOL isNull = FALSE;
	UINT32 pheight = height;

	if (!h264)
		return FALSE;

	if (stride == 0)
	{
		const UINT32 pad = width % 16;
		stride = width;
		if (pad > 0)
			width += 16 - pad;
	}

	/* Add padding lines. Allows relaxing bounds checks in decoder functions */
	stride += 32 - stride % 16;
	pheight += 32 - pheight % 16;

	/* NV12 for a hardware decoder's pictures; an encoder converts to I420 (three planes) whatever
	 * encodes it, the GPU's H.264 encoder too */
	const BOOL nv12 = h264->hwAccel && !h264->Compressor;
	const size_t nPlanes = nv12 ? 2 : 3;

	for (size_t x = 0; x < nPlanes; x++)
	{
		if (!h264->pYUVData[x] || !h264->pOldYUVData[x])
			isNull = TRUE;
	}

	if (pheight == 0)
		return FALSE;
	if (stride == 0)
		return FALSE;

	if (isNull || (width != h264->width) || (height != h264->height) ||
	    (stride != h264->iStride[0]))
	{
		UINT32 iStride[3] = WINPR_C_ARRAY_INIT;
		if (nv12)
		{
			iStride[0] = stride;
			iStride[1] = stride;
			iStride[2] = 0;
		}
		else /* I420 */
		{
			iStride[0] = stride;
			iStride[1] = (stride + 1) / 2;
			iStride[2] = (stride + 1) / 2;
		}

		for (size_t x = 0; x < nPlanes; x++)
		{
			BYTE* tmp1 = winpr_aligned_recalloc(h264->pYUVData[x], iStride[x], pheight, 16);
			BYTE* tmp2 = winpr_aligned_recalloc(h264->pOldYUVData[x], iStride[x], pheight, 16);
			if (tmp1)
				h264->pYUVData[x] = tmp1;
			if (tmp2)
				h264->pOldYUVData[x] = tmp2;
			if (!tmp1 || !tmp2)
				return FALSE;
		}
		/* An encoder takes the frame size from its caller, so the YUV context must follow it:
		 * AVC444v2 converts whole rows of that width (yuv444_context_encode) and would read the
		 * source beside the frame with a stale, wider one. A decoder keeps its surface size. */
		if (h264->Compressor && !yuv_context_reset(h264->yuv, width, height))
			return FALSE;
		/* Only update the strides after the buffers were successfully allocated */
		memcpy(h264->iStride, iStride, sizeof(h264->iStride));
		h264->width = width;
		h264->height = height;
		h264->firstLumaFrameDone = FALSE;
	}

	return TRUE;
}

BOOL avc420_ensure_buffer(H264_CONTEXT* h264, UINT32 stride, UINT32 width, UINT32 height)
{
	return yuv_ensure_buffer(h264, stride, width, height);
}

WINPR_ATTR_NODISCARD
static BOOL isRectValid(wLog* log, size_t pos, UINT32 width, UINT32 height,
                        const RECTANGLE_16* rect)
{
	WINPR_ASSERT(rect);
	if ((rect->left > width) || (rect->right > width) || (rect->left >= rect->right) ||
	    (rect->top > height) || (rect->bottom > height) || (rect->top >= rect->bottom))
	{
		char buffer[64] = WINPR_C_ARRAY_INIT;
		WLog_Print(log, WLOG_WARN,
		           "Rectangle %" PRIuz " %s outside of bounding frame %" PRIu32 "x%" PRIu32, pos,
		           rectangle_to_string(rect, buffer, sizeof(buffer)), width, height);
		return FALSE;
	}

	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL areRectsValid(wLog* log, UINT32 width, UINT32 height, const RECTANGLE_16* rects,
                          UINT32 count)
{
	WINPR_ASSERT(rects || (count == 0));
	for (size_t x = 0; x < count; x++)
	{
		const RECTANGLE_16* rect = &rects[x];
		if (!isRectValid(log, x, width, height, rect))
			return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static int log_decompress(H264_CONTEXT* h264, const BYTE* pSrcData, UINT32 SrcSize,
                          const RECTANGLE_16* rects, UINT32 nrRects)
{
	WINPR_ASSERT(h264);
	if (!h264->subsystem || !h264->subsystem->Decompress)
		return -1;

	/* an empty stream (an AVC444 command may carry one) has nothing to decode: no picture. Sent
	 * on, libavcodec refuses it (EINVAL), and three in a row gave the GPU's decoder up */
	if (SrcSize == 0)
		return 0;

	/* the decoder that took over mid-stream has none of the references: from a key picture */
	const BOOL keyFrame = h264->lastDecode.keyFrame;
	if (h264->waitKey && !keyFrame)
	{
		h264->lastDecode.fellBack = h264->askKey;
		h264->askKey = FALSE;
		return 0;
	}
	h264->askKey = FALSE;

	h264->decoderTaken = FALSE;
	int status = h264->subsystem->Decompress(h264, pSrcData, SrcSize);
	if ((status < 0) && h264->decoderTaken)
	{
		/* No failure of the GPU's decoder: it keeps the stream, only the references went with the
		 * one that was taken. A key picture starts the stream again by itself. */
		if (keyFrame)
			status = h264->subsystem->Decompress(h264, pSrcData, SrcSize);
		if (status < 0)
		{
			WLog_Print(h264->log, WLOG_INFO,
			           "the system took the decoder away: a new one from the next key picture");
			h264->hwFailures = 0;
			h264->waitKey = TRUE;
			/* gdi asks the server for a key picture (gfx_key.h); it takes a key picture for the
			 * answer, not for a question */
			h264->askKey = keyFrame;
			h264->lastDecode.fellBack = TRUE;
			return 0;
		}
	}
	if (status < 0)
	{
		WLog_Print(h264->log, WLOG_WARN, "H264 decompress failed with %d", status);
		const FREERDP_DECODER_ENTRY* entry = freerdp_decode_choice_current(h264->choice);
		if (!entry || !entry->hardware)
			return status;
		h264->hwFailures++;
		if (!keyFrame && (h264->hwFailures < H264_HW_FAILURES_MAX))
			return status;

		/* the GPU's decoder is given up for this stream (a lost device, a driver that fails
		 * the profile it listed): the next decoder of the order */
		char why[64] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(why, sizeof(why), "decode error %d, %" PRIu32 " in a row", status,
		                h264->hwFailures);
		freerdp_decode_choice_failed(h264->choice, why);
		IFCALL(h264->subsystem->Uninit, h264);
		h264->subsystem = nullptr;
		h264->lastDecode.fellBack = TRUE;
		h264->hwFailures = 0;
		if (!h264_decoder_select(h264))
			return status;
		h264->lastDecode.backend = h264->decoderName;
		h264->lastDecode.hardware = freerdp_decode_choice_hardware(h264->choice);
		h264->lastDecode.note = freerdp_decode_choice_note(h264->choice);
		h264->waitKey = TRUE;
		if (!keyFrame)
			return status;
		/* this is a key picture: the next decoder starts with it */
		status = h264->subsystem->Decompress(h264, pSrcData, SrcSize);
		if (status < 0)
			return status;
	}
	/* the key picture was taken (a decoder may hold it back: no picture yet), so the pictures
	 * after it can follow */
	if (keyFrame)
		h264->waitKey = FALSE;
	if (status > 0)
		h264->hwFailures = 0;

	/* no picture decoded, nothing to validate */
	if (status == 0)
		return 0;

	/* some server implementations (krdc) use H264 frames smaller than the surface sizes,
	 * validate the regions against this size as well */
	if (!areRectsValid(h264->log, h264->YUVWidth, h264->YUVHeight, rects, nrRects))
		return -1015;
	if (!areRectsValid(h264->log, h264->width, h264->height, rects, nrRects))
		return -1016;
	return status;
}

/* A full resolution 4:4:4 picture (HEVC 4:4:4): every pixel has its own chroma sample, convert
 * only the updated regions. The colour is BT.709 full range as for 4:2:0. */
WINPR_ATTR_NODISCARD
static BOOL yuv444_planes_decode(H264_CONTEXT* h264, DWORD DstFormat, BYTE* pDstData,
                                 UINT32 nDstStep, const RECTANGLE_16* regionRects,
                                 UINT32 numRegionRects)
{
	WINPR_ASSERT(h264);

	primitives_t* prims = primitives_get();
	if (!prims || !prims->I444ToRGB_8u)
		return FALSE;

	const size_t bpp = FreeRDPGetBytesPerPixel(DstFormat);
	for (UINT32 x = 0; x < numRegionRects; x++)
	{
		const RECTANGLE_16* rect = &regionRects[x];
		const prim_size_t roi = { .width = rect->right - rect->left,
			                      .height = rect->bottom - rect->top };
		const BYTE* pSrc[3] = WINPR_C_ARRAY_INIT;
		for (size_t p = 0; p < 3; p++)
			pSrc[p] = &h264->pYUVData[p][1ull * rect->top * h264->iStride[p] + rect->left];
		BYTE* pDst = &pDstData[1ull * rect->top * nDstStep + rect->left * bpp];

		if (prims->I444ToRGB_8u(pSrc, h264->iStride, pDst, nDstStep, DstFormat, &roi) !=
		    PRIMITIVES_SUCCESS)
			return FALSE;
	}
	return TRUE;
}

/* A picture with more than 8 bits per sample (HEVC Main 10, RExt 4:4:4 10): the samples go
 * straight to RGB, rounded once, no 8-bit YUV in between. */
WINPR_ATTR_NODISCARD
static BOOL yuv16_planes_decode(H264_CONTEXT* h264, DWORD DstFormat, BYTE* pDstData,
                                UINT32 nDstStep, const RECTANGLE_16* regionRects,
                                UINT32 numRegionRects)
{
	WINPR_ASSERT(h264);

	primitives_t* prims = primitives_get();
	if (!prims)
		return FALSE;
	fn_YUV16ToRGB_8u_t convert = h264->yuv444 ? prims->I444P16ToRGB_8u : prims->I420P16ToRGB_8u;
	if (!convert)
		return FALSE;

	const BYTE* pSrc[3] = { h264->pYUVData[0], h264->pYUVData[1], h264->pYUVData[2] };
	for (UINT32 x = 0; x < numRegionRects; x++)
	{
		const RECTANGLE_16* rect = &regionRects[x];
		if ((rect->right > h264->YUVWidth) || (rect->bottom > h264->YUVHeight))
		{
			WLog_Print(h264->log, WLOG_ERROR,
			           "region %" PRIu16 ",%" PRIu16 "-%" PRIu16 ",%" PRIu16
			           " is outside the %" PRIu32 "x%" PRIu32 " picture",
			           rect->left, rect->top, rect->right, rect->bottom, h264->YUVWidth,
			           h264->YUVHeight);
			return FALSE;
		}
		if (convert(pSrc, h264->iStride, h264->bitDepth, pDstData, nDstStep, DstFormat, rect) !=
		    PRIMITIVES_SUCCESS)
			return FALSE;
	}
	return TRUE;
}

/* The first slice decides, what comes before it (SPS, PPS, SEI) is short, so this costs little.
 * A recovery point SEI makes a random access point as well, but no key frame.
 * H.265 has a 2 byte NAL header with the type in bits 1-6: IRAP pictures (16-23) are the key
 * frames, the other types below 32 are slices as well. */
WINPR_ATTR_NODISCARD
static BOOL h264_is_key_frame(const BYTE* data, size_t size, BOOL hevc)
{
	if (!data)
		return FALSE;

	size_t pos = 0;
	while (pos + 3 < size)
	{
		if (data[pos + 2] > 1)
			pos += 3; /* no start code can begin at any of these three bytes */
		else if ((data[pos] == 0) && (data[pos + 1] == 0) && (data[pos + 2] == 1))
		{
			if (hevc)
			{
				const BYTE type = (data[pos + 3] >> 1) & 0x3f;
				if (type < 32)
					return (type >= 16) && (type <= 23);
			}
			else
			{
				const BYTE type = data[pos + 3] & 0x1f;
				if (type == 5)
					return TRUE;
				if ((type >= 1) && (type <= 4))
					return FALSE;
			}
			pos += 3;
		}
		else
			pos++;
	}
	return FALSE;
}

/* A failure is what remains unless the decode gets to its end */
static void h264_last_decode_begin(H264_CONTEXT* h264, BOOL keyFrame)
{
	WINPR_ASSERT(h264);
	const FREERDP_DECODE_RESULT result = { .status = FREERDP_DECODE_FAILED,
		                                   .keyFrame = keyFrame,
		                                   .fellBack = FALSE,
		                                   .hardware =
		                                       h264->choice
		                                           ? freerdp_decode_choice_hardware(h264->choice)
		                                           : h264->decoderHardware,
		                                   .backend = h264->decoderName ? h264->decoderName
		                                              : h264->subsystem ? h264->subsystem->name
		                                                                : nullptr,
		                                   .note = freerdp_decode_choice_note(h264->choice) };
	h264->lastDecode = result;
}

BOOL h264_context_get_last_decode(const H264_CONTEXT* h264, FREERDP_DECODE_RESULT* result)
{
	if (!h264 || !result)
		return FALSE;
	*result = h264->lastDecode;
	return TRUE;
}

INT32 avc420_decompress(H264_CONTEXT* h264, const BYTE* pSrcData, UINT32 SrcSize, BYTE* pDstData,
                        DWORD DstFormat, UINT32 nDstStep, UINT32 nDstWidth, UINT32 nDstHeight,
                        const RECTANGLE_16* regionRects, UINT32 numRegionRects)
{
	return h26X_decompress(h264, pSrcData, SrcSize, pDstData, DstFormat, nDstStep, nDstWidth,
	                       nDstHeight, regionRects, numRegionRects);
}

/* A picture was decoded. The first one after the decoder was selected proves where it ran
 * and names it in the log, the same line for every backend and codec (decode_order.c):
 * "HEVC 10-bit decoder: D3D11VA NVIDIA ... (hardware)", or "HEVC 4:4:4 decoder: libavcodec
 * (software), D3D11VA: <why it declined>" */
static void h264_last_decode_picture(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	h264->lastDecode.status = FREERDP_DECODE_PICTURE;
	h264->lastDecode.bitDepth = h264->bitDepth;
	if (h264->decoderNamed)
		return;
	h264->decoderNamed = TRUE;
	/* the picture's depth: a decoder opened for 10 bits (the client can) also takes 8-bit */
	freerdp_decode_choice_proven_depth(
	    h264->choice, h264->decoderHardware == FREERDP_DECODE_HARDWARE_YES, h264->bitDepth);
	h264->lastDecode.hardware = freerdp_decode_choice_hardware(h264->choice);
	h264->lastDecode.note = freerdp_decode_choice_note(h264->choice);
}

INT32 h26X_decompress(H264_CONTEXT* h264, const BYTE* pSrcData, UINT32 SrcSize, BYTE* pDstData,
                      DWORD DstFormat, UINT32 nDstStep, WINPR_ATTR_UNUSED UINT32 nDstWidth,
                      WINPR_ATTR_UNUSED UINT32 nDstHeight, const RECTANGLE_16* regionRects,
                      UINT32 numRegionRects)
{
	int status = 0;
	const BYTE* pYUVData[3];

	if (!h264)
		return -1001;

	h264_last_decode_begin(h264, h264_is_key_frame(pSrcData, SrcSize, h264->hevc));

	if (h264->Compressor)
		return -1001;

	if (!areRectsValid(h264->log, nDstWidth, nDstHeight, regionRects, numRegionRects))
		return -1013;

	/* a picture nobody took is not shown */
	freerdp_gpu_picture_free(h264_context_take_gpu_picture(h264));

	h264->decodeRects = regionRects;
	h264->numDecodeRects = numRegionRects;
	status = log_decompress(h264, pSrcData, SrcSize, regionRects, numRegionRects);
	h264->decodeRects = nullptr;
	h264->numDecodeRects = 0;

	if (status == 0)
	{
		h264->lastDecode.status = FREERDP_DECODE_NO_PICTURE;
		return 1;
	}

	if (status < 0)
		return status;

	/* the picture stays on the GPU: the caller draws it from there */
	if (h264->gpuPicture && (h264->gpuPictureMode == H264_GPU_PICTURE_ONLY))
	{
		h264_last_decode_picture(h264);
		return 1;
	}

	if (h264->bitDepth > 8)
	{
		if (!yuv16_planes_decode(h264, DstFormat, pDstData, nDstStep, regionRects, numRegionRects))
			return -1002;
		h264_last_decode_picture(h264);
		return 1;
	}

	if (h264->yuv444)
	{
		if (!yuv444_planes_decode(h264, DstFormat, pDstData, nDstStep, regionRects, numRegionRects))
			return -1002;
		h264_last_decode_picture(h264);
		return 1;
	}

	pYUVData[0] = h264->pYUVData[0];
	pYUVData[1] = h264->pYUVData[1];
	pYUVData[2] = h264->pYUVData[2];
	if (!yuv420_context_decode(h264->yuv, pYUVData, h264->iStride, h264->YUVHeight, DstFormat,
	                           pDstData, nDstStep, regionRects, numRegionRects))
		return -1002;

	h264_last_decode_picture(h264);
	return 1;
}

WINPR_ATTR_NODISCARD
BOOL allocate_h264_metablock(UINT32 QP, RECTANGLE_16* rectangles, RDPGFX_H264_METABLOCK* meta,
                             size_t count)
{
	/* [MS-RDPEGFX] 2.2.4.4.2 RDPGFX_AVC420_QUANT_QUALITY */
	if (!meta || (QP > UINT8_MAX))
	{
		free(rectangles);
		return FALSE;
	}

	meta->regionRects = rectangles;
	if (count == 0)
		return TRUE;

	if (count > UINT32_MAX)
		return FALSE;

	meta->quantQualityVals = calloc(count, sizeof(RDPGFX_H264_QUANT_QUALITY));

	if (!meta->quantQualityVals || !meta->regionRects)
		return FALSE;
	meta->numRegionRects = (UINT32)count;
	for (size_t x = 0; x < count; x++)
	{
		RDPGFX_H264_QUANT_QUALITY* cur = &meta->quantQualityVals[x];
		cur->qp = (UINT8)QP;

		/* qpVal bit 6 and 7 are flags, so mask them out here.
		 * qualityVal is [0-100] so 100 - qpVal [0-64] is always in range */
		cur->qualityVal = 100 - (QP & 0x3F);
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static inline BOOL diff_tile(const RECTANGLE_16* regionRect, BYTE* pYUVData[3],
                             BYTE* pOldYUVData[3], UINT32 const iStride[3])
{
	size_t size = 0;

	if (!regionRect || !pYUVData || !pOldYUVData || !iStride)
		return FALSE;
	size = regionRect->right - regionRect->left;
	if (regionRect->right > iStride[0])
		return FALSE;
	if (regionRect->right / 2u > iStride[1])
		return FALSE;
	if (regionRect->right / 2u > iStride[2])
		return FALSE;

	for (size_t y = regionRect->top; y < regionRect->bottom; y++)
	{
		const BYTE* cur0 = &pYUVData[0][y * iStride[0]];
		const BYTE* old0 = &pOldYUVData[0][y * iStride[0]];

		if (memcmp(&cur0[regionRect->left], &old0[regionRect->left], size) != 0)
			return TRUE;
	}

	/* the U and V planes have half the rows: the tile's chroma is on rows top / 2 to
	 * (bottom + 1) / 2. Row y of them is screen row 2 * y, so reading row y here compared
	 * another part of the screen (and past the planes' content below half height). */
	const size_t uvLeft = regionRect->left / 2u;
	const size_t uvSize = (regionRect->right + 1u) / 2u - uvLeft;
	for (size_t y = regionRect->top / 2u; y < (regionRect->bottom + 1u) / 2u; y++)
	{
		const BYTE* cur1 = &pYUVData[1][y * iStride[1]];
		const BYTE* cur2 = &pYUVData[2][y * iStride[2]];
		const BYTE* old1 = &pOldYUVData[1][y * iStride[1]];
		const BYTE* old2 = &pOldYUVData[2][y * iStride[2]];

		if (memcmp(&cur1[uvLeft], &old1[uvLeft], uvSize) != 0)
			return TRUE;
		if (memcmp(&cur2[uvLeft], &old2[uvLeft], uvSize) != 0)
			return TRUE;
	}
	return FALSE;
}

/* The AVC444v2 auxiliary view keeps the chroma detail of screen columns [left, right) in two
 * halves (MS-RDPEGFX 3.3.8.3.3): in its Y plane at [left / 2, right / 2) and, width / 2 further,
 * at [width / 2 + left / 2, width / 2 + right / 2) on the same rows; in its U and V planes at a
 * quarter of those columns on half the rows. Comparing the tile's own columns there, as
 * diff_tile does, looks at other pixels, so a tile whose chroma changed could go unreported
 * and the client kept its old colours. */
WINPR_ATTR_NODISCARD
static inline BOOL diff_tile_avc444v2_aux(const RECTANGLE_16* tile, UINT32 width, BYTE* pYUVData[3],
                                          BYTE* pOldYUVData[3], UINT32 const iStride[3])
{
	if (!tile || !pYUVData || !pOldYUVData || !iStride || (tile->right <= tile->left))
		return FALSE;

	const size_t l2 = tile->left / 2u;
	const size_t n2 = (tile->right + 1u) / 2u - l2;
	const size_t h2 = width / 2u;
	const size_t l4 = tile->left / 4u;
	const size_t n4 = (tile->right + 3u) / 4u - l4;
	const size_t h4 = width / 4u;

	if ((h2 + l2 + n2 > iStride[0]) || (h4 + l4 + n4 > iStride[1]) || (h4 + l4 + n4 > iStride[2]))
		return TRUE; /* can't tell: send it */

	for (size_t y = tile->top; y < tile->bottom; y++)
	{
		const BYTE* cur = &pYUVData[0][y * iStride[0]];
		const BYTE* old = &pOldYUVData[0][y * iStride[0]];
		if ((memcmp(&cur[l2], &old[l2], n2) != 0) ||
		    (memcmp(&cur[h2 + l2], &old[h2 + l2], n2) != 0))
			return TRUE;
	}

	for (size_t y = tile->top / 2u; y < (tile->bottom + 1u) / 2u; y++)
	{
		for (size_t p = 1; p < 3; p++)
		{
			const BYTE* cur = &pYUVData[p][y * iStride[p]];
			const BYTE* old = &pOldYUVData[p][y * iStride[p]];
			if ((memcmp(&cur[l4], &old[l4], n4) != 0) ||
			    (memcmp(&cur[h4 + l4], &old[h4 + l4], n4) != 0))
				return TRUE;
		}
	}
	return FALSE;
}

BOOL detect_changes(BOOL firstFrameDone, UINT32 QP, const RECTANGLE_16* regionRect,
                    BYTE* pYUVData[3], BYTE* pOldYUVData[3], UINT32 const iStride[3],
                    UINT32 v2AuxWidth, RDPGFX_H264_METABLOCK* meta)
{
	size_t count = 0;
	size_t wc = 0;
	size_t hc = 0;
	RECTANGLE_16* rectangles = nullptr;

	if (!regionRect || !pYUVData || !pOldYUVData || !iStride || !meta)
		return FALSE;

	wc = (regionRect->right - regionRect->left) / 64 + 1;
	hc = (regionRect->bottom - regionRect->top) / 64 + 1;
	rectangles = calloc(wc * hc, sizeof(RECTANGLE_16));
	if (!rectangles)
		return FALSE;

	if (firstFrameDone)
	{
		for (size_t y = 0; y < regionRect->bottom - regionRect->top; y += 64)
		{
			for (size_t x = 0; x < regionRect->right - regionRect->left; x += 64)
			{
				RECTANGLE_16 rect = {
					.left = (UINT16)MIN(UINT16_MAX, regionRect->left + x),
					.top = (UINT16)MIN(UINT16_MAX, regionRect->top + y),
					.right =
					    (UINT16)MIN(UINT16_MAX, MIN(regionRect->left + x + 64, regionRect->right)),
					.bottom =
					    (UINT16)MIN(UINT16_MAX, MIN(regionRect->top + y + 64, regionRect->bottom))
				};
				const BOOL changed =
				    v2AuxWidth
				        ? diff_tile_avc444v2_aux(&rect, v2AuxWidth, pYUVData, pOldYUVData, iStride)
				        : diff_tile(&rect, pYUVData, pOldYUVData, iStride);
				if (changed)
					rectangles[count++] = rect;
			}
		}
	}
	if (!firstFrameDone || (count > 1080))
	{
		rectangles[0] = *regionRect;
		count = 1;
	}
	if (!allocate_h264_metablock(QP, rectangles, meta, count))
		return FALSE;
	return TRUE;
}

INT32 h264_get_yuv_buffer(H264_CONTEXT* h264, UINT32 nSrcStride, UINT32 nSrcWidth,
                          UINT32 nSrcHeight, BYTE* YUVData[3], UINT32 stride[3])
{
	if (!h264 || !h264->Compressor || !h264->subsystem || !h264->subsystem->Compress)
		return -1;

	if (!yuv_ensure_buffer(h264, nSrcStride, nSrcWidth, nSrcHeight))
		return -1;

	for (size_t x = 0; x < 3; x++)
	{
		YUVData[x] = h264->pYUVData[x];
		stride[x] = h264->iStride[x];
	}

	return 0;
}

#if defined(WITH_HEVC_VAAPI_ENCODE) || defined(WITH_HEVC_MF_ENCODE) || \
    defined(WITH_HEVC_D3D12VA_ENCODE)
#define H264_HEVC_HW_ENCODE
WINPR_ATTR_NODISCARD
static BOOL h264_context_init(H264_CONTEXT* h264);

/* a GPU's HEVC encoder, or Media Foundation's H.264 one, which the next subsystem replaces when
 * it fails during the stream */
static BOOL h264_hevc_hw_encoder(const H264_CONTEXT* h264)
{
#ifdef WITH_HEVC_VAAPI_ENCODE
	if (h264->subsystem == &g_Subsystem_VAAPI_HEVC)
		return TRUE;
#endif
#ifdef WITH_HEVC_MF_ENCODE
	if ((h264->subsystem == &g_Subsystem_MF_HEVC) || (h264->subsystem == &g_Subsystem_MF_H264))
		return TRUE;
#endif
#ifdef WITH_HEVC_D3D12VA_ENCODE
	if (h264->subsystem == &g_Subsystem_D3D12VA_HEVC)
		return TRUE;
#endif
	return FALSE;
}

static void h264_subsystem_failed(H264_CONTEXT* h264);
static void h264_encoder_form(const H264_CONTEXT* h264, char* form, size_t size);
#endif

#ifdef H264_HEVC_HW_ENCODE
/* The GPU failed during the stream: the next subsystem from this picture on, whose first
 * picture is a key picture with the parameter sets, so the client starts over with it.
 * @return FALSE when there is none */
static BOOL h264_hevc_hw_failed(H264_CONTEXT* h264)
{
	const char* failed = h264->subsystem->name;
	char form[32] = WINPR_C_ARRAY_INIT;
	h264_encoder_form(h264, form, sizeof(form));
	h264_subsystem_failed(h264);
	IFCALL(h264->subsystem->Uninit, h264);
	if (!h264_context_init(h264))
	{
		WLog_Print(h264->log, WLOG_ERROR, "%s encoder: %s failed, and no other encoder", form,
		           failed);
		return FALSE;
	}
	WLog_Print(h264->log, WLOG_WARN,
	           "%s encoder: %s failed, %s (%s) from this picture on (a key picture)", form, failed,
	           h264->subsystem->name,
	           (h264->encoderHardware == FREERDP_DECODE_HARDWARE_YES) ? "hardware" : "software");
	return TRUE;
}
#endif

#ifndef H264_HEVC_HW_ENCODE
WINPR_ATTR_NODISCARD
static BOOL h264_context_init(H264_CONTEXT* h264);
static void h264_encoder_form(const H264_CONTEXT* h264, char* form, size_t size);
#endif
WINPR_ATTR_NODISCARD
static BOOL h264_subsystem_hardware_encoder(const H264_CONTEXT_SUBSYSTEM* subsystem);

/* The quality floor passed the stream's GPU encoder by after it was chosen (a session that
 * started before the measurement ended, the PO's decode-order v22): the next encoder from this
 * picture on, a key picture with the parameter sets, as when a GPU fails during the stream.
 * Asked only when the floor's generation moved, so a picture costs one atomic read. */
static void h264_floor_switch(H264_CONTEXT* h264)
{
	const UINT32 generation = freerdp_encoder_floor_generation();
	if (generation == h264->floorGeneration)
		return;
	h264->floorGeneration = generation;
	WLog_Print(h264->log, WLOG_DEBUG, "quality floor generation %" PRIu32 ": %s, %s", generation,
	           h264->subsystem ? h264->subsystem->name : "-",
	           h264_subsystem_hardware_encoder(h264->subsystem) ? "hardware" : "software");
	if (!h264_subsystem_hardware_encoder(h264->subsystem))
		return;
	const FREERDP_VIDEO_CODEC codec =
	    h264->hevc ? FREERDP_VIDEO_CODEC_HEVC : FREERDP_VIDEO_CODEC_H264;
	const UINT32 chroma = (h264->hevc && h264->hevc444) ? 444 : 420;
	const UINT32 depth = h264->hevc ? h264->hevcBitDepth : 8;
	char why[256] = WINPR_C_ARRAY_INIT;
	if (!freerdp_encoder_floor_declined(codec, chroma, depth, h264->subsystem->name, why,
	                                    sizeof(why)))
		return;
	const char* passed = h264->subsystem->name;
	char form[32] = WINPR_C_ARRAY_INIT;
	h264_encoder_form(h264, form, sizeof(form));
	IFCALL(h264->subsystem->Uninit, h264);
	if (!h264_context_init(h264))
	{
		WLog_Print(h264->log, WLOG_ERROR,
		           "%s encoder: %s passed by the quality floor (%s), and no other encoder", form,
		           passed, why);
		return;
	}
	WLog_Print(h264->log, WLOG_INFO,
	           "%s encoder: %s passed by the quality floor (%s), %s (%s) from this picture on (a "
	           "key picture)",
	           form, passed, why, h264->subsystem->name,
	           (h264->encoderHardware == FREERDP_DECODE_HARDWARE_YES) ? "hardware" : "software");
}

INT32 h264_subsystem_compress(H264_CONTEXT* h264, const BYTE** pSrcYuv, const UINT32* pStride,
                              BYTE** ppDstData, UINT32* pDstSize)
{
	WINPR_ASSERT(h264);
	h264_floor_switch(h264);
	WINPR_ASSERT(h264->subsystem);
	WINPR_ASSERT(h264->subsystem->Compress);
	INT32 rc = h264->subsystem->Compress(h264, pSrcYuv, pStride, ppDstData, pDstSize);
#ifdef H264_HEVC_HW_ENCODE
	if ((rc < 0) && h264_hevc_hw_encoder(h264))
	{
		if (!h264_hevc_hw_failed(h264))
			return rc;
		rc = h264->subsystem->Compress(h264, pSrcYuv, pStride, ppDstData, pDstSize);
	}
#endif
	if (rc > 0)
		h264->framesEncoded++;
	if ((rc >= 0) && pDstSize && (*pDstSize == 0))
		h264->framesSkipped++;
	return rc;
}

BOOL h264_context_get_encode_info(const H264_CONTEXT* h264, FREERDP_ENCODE_INFO* info)
{
	if (!h264 || !info || !h264->Compressor)
		return FALSE;
	const BOOL i444 = h264->hevc ? h264->hevc444 : h264->encoded444;
	const FREERDP_ENCODE_INFO i = { .backend = h264->subsystem ? h264->subsystem->name : nullptr,
		                            .hardware = h264->encoderHardware,
		                            .chroma = i444 ? 444 : 420,
		                            .bitDepth = (h264->hevc && (h264->hevcBitDepth > 8))
		                                            ? h264->hevcBitDepth
		                                            : 8,
		                            .frames = h264->framesEncoded,
		                            .skipped = h264->framesSkipped };
	*info = i;
	return TRUE;
}

INT32 h264_compress(H264_CONTEXT* h264, BYTE** ppDstData, UINT32* pDstSize)
{
	if (!h264 || !h264->Compressor || !h264->subsystem || !h264->subsystem->Compress)
		return -1;

	const BYTE* pcYUVData[3] = { h264->pYUVData[0], h264->pYUVData[1], h264->pYUVData[2] };

	return h264_subsystem_compress(h264, pcYUVData, h264->iStride, ppDstData, pDstSize);
}

/* The region to encode, rounded out to the 16 pixel macroblock grid inside the frame.
 * Clients rebuild AVC444 colours relative to each region's corner: the odd chroma columns and
 * rows, and every fourth sample in AVC444v2 (MS-RDPEGFX 3.3.8.3.2, 3.3.8.3.3), are counted from
 * left and top. A region starting at an odd or unaligned column or row (the shadow server sends
 * the bounding box of what changed, at any pixel) put those samples one pixel off. Encoders work
 * on 16x16 macroblocks anyway, so the wider region costs no bits. */
static RECTANGLE_16 h264_align_region(const RECTANGLE_16* rect, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(rect);
	const UINT32 right = MIN(width, ((UINT32)rect->right + 15u) & ~15u);
	const UINT32 bottom = MIN(height, ((UINT32)rect->bottom + 15u) & ~15u);
	const RECTANGLE_16 aligned = { (UINT16)(rect->left & ~15u), (UINT16)(rect->top & ~15u),
		                           (UINT16)MAX(rect->right, right),
		                           (UINT16)MAX(rect->bottom, bottom) };
	return aligned;
}

/* The encoder alternates between two sets of planes: the one it converts into this frame held
 * the frame before last, and only the region is converted. Outside the region the encoder then
 * saw that older picture, a change every frame where nothing changed, which costs bits (and
 * takes them from what did change). Start from the last frame, unless the region is all of it. */
static void h264_keep_last_frame(const RECTANGLE_16* region, UINT32 width, UINT32 height,
                                 BYTE* dst[3], BYTE* const src[3], const size_t size[3])
{
	WINPR_ASSERT(region);
	if ((region->left == 0) && (region->top == 0) && (region->right >= width) &&
	    (region->bottom >= height))
		return;

	for (size_t x = 0; x < 3; x++)
	{
		if (dst[x] && src[x] && (size[x] > 0))
			memcpy(dst[x], src[x], size[x]);
	}
}

/* the size of the 4:2:0 planes, as yuv_ensure_buffer allocates them */
static void h264_yuv420_plane_sizes(const H264_CONTEXT* h264, size_t size[3])
{
	const size_t rows = h264->height + 32u - h264->height % 16u;
	for (size_t x = 0; x < 3; x++)
		size[x] = 1ull * h264->iStride[x] * rows;
}

INT32 avc420_compress(H264_CONTEXT* h264, const BYTE* pSrcData, DWORD SrcFormat, UINT32 nSrcStep,
                      UINT32 nSrcWidth, UINT32 nSrcHeight, const RECTANGLE_16* regionRect,
                      BYTE** ppDstData, UINT32* pDstSize, RDPGFX_H264_METABLOCK* meta)
{
	INT32 rc = -1;
	BYTE* pYUVData[3] = WINPR_C_ARRAY_INIT;
	const BYTE* pcYUVData[3] = WINPR_C_ARRAY_INIT;
	BYTE* pOldYUVData[3] = WINPR_C_ARRAY_INIT;

	if (!h264 || !regionRect || !meta || !h264->Compressor)
		return -1;

	/* before the GPU conversion below too, which encodes without h264_subsystem_compress() */
	h264_floor_switch(h264);
	if (!h264->subsystem->Compress)
		return -1;

	if (!avc420_ensure_buffer(h264, nSrcStep, nSrcWidth, nSrcHeight))
		return -1;

#ifdef WITH_HEVC_VAAPI_ENCODE
	/* The GPU's encoder converts the colours itself when it can: the CPU copies the part that
	 * changed, nothing more. The region the client updates is that part. */
	if (h264->subsystem == &g_Subsystem_VAAPI_HEVC)
	{
		const RECTANGLE_16 changed = h264_align_region(regionRect, nSrcWidth, nSrcHeight);
		rc = h264_vaapi_hevc_compress_bgrx(h264, pSrcData, SrcFormat, nSrcStep, &changed, ppDstData,
		                                   pDstSize);
		if (rc > 0)
		{
			RECTANGLE_16* rects = calloc(1, sizeof(RECTANGLE_16));
			if (!rects)
				return -1;
			/* the first picture of a stream is all of it, as detect_changes says */
			const RECTANGLE_16 all = { 0, 0, (UINT16)nSrcWidth, (UINT16)nSrcHeight };
			rects[0] = h264->firstLumaFrameDone ? changed : all;
			if (!allocate_h264_metablock(h264->QP, rects, meta, 1))
			{
				free_h264_metablock(meta);
				return -1;
			}
			h264->framesEncoded++;
			h264->firstLumaFrameDone = TRUE;
			h264->encoded444 = FALSE;
			h264->yuvStale = TRUE;
			return rc;
		}
		/* rc == 0: the GPU doesn't convert this frame, the CPU does (below) */
		if ((rc < 0) && !h264_hevc_hw_failed(h264))
			return rc;
	}
#endif
	/* the planes miss the pictures the GPU converted: this frame whole, as a first one */
	const RECTANGLE_16 whole = { 0, 0, (UINT16)MIN(nSrcWidth, UINT16_MAX),
		                         (UINT16)MIN(nSrcHeight, UINT16_MAX) };
	if (h264->yuvStale)
	{
		regionRect = &whole;
		h264->firstLumaFrameDone = FALSE;
		h264->yuvStale = FALSE;
	}

	if (h264->encodingBuffer)
	{
		for (size_t x = 0; x < 3; x++)
		{
			pYUVData[x] = h264->pYUVData[x];
			pOldYUVData[x] = h264->pOldYUVData[x];
		}
	}
	else
	{
		for (size_t x = 0; x < 3; x++)
		{
			pYUVData[x] = h264->pOldYUVData[x];
			pOldYUVData[x] = h264->pYUVData[x];
		}
	}
	h264->encodingBuffer = !h264->encodingBuffer;
	{
		size_t size420[3] = WINPR_C_ARRAY_INIT;
		h264_yuv420_plane_sizes(h264, size420);
		h264_keep_last_frame(regionRect, nSrcWidth, nSrcHeight, pYUVData, pOldYUVData, size420);
	}

	const RECTANGLE_16 aligned = h264_align_region(regionRect, nSrcWidth, nSrcHeight);
	if (!yuv420_context_encode(h264->yuv, pSrcData, nSrcStep, SrcFormat, h264->iStride, pYUVData,
	                           &aligned, 1))
		goto fail;

	if (!detect_changes(h264->firstLumaFrameDone, h264->QP, &aligned, pYUVData, pOldYUVData,
	                    h264->iStride, 0, meta))
		goto fail;

	/* the same pixels with their own QP offsets (H264_CONTEXT_OPTION_QP_OFFSETS): a part coded
	 * coarser before is sharpened now, and the client shows the region again */
	if ((meta->numRegionRects == 0) && h264->qpOffsetsOn && h264->qpOffsetsSet)
	{
		free_h264_metablock(meta);
		RECTANGLE_16* rects = calloc(1, sizeof(RECTANGLE_16));
		if (!rects)
			goto fail;
		rects[0] = aligned; /* the metablock owns it */
		if (!allocate_h264_metablock(h264->QP, rects, meta, 1))
			goto fail;
	}

	if (meta->numRegionRects == 0)
	{
		rc = 0;
		goto fail;
	}

	for (size_t x = 0; x < 3; x++)
		pcYUVData[x] = pYUVData[x];

	rc = h264_subsystem_compress(h264, pcYUVData, h264->iStride, ppDstData, pDstSize);
	if (rc >= 0)
	{
		h264->firstLumaFrameDone = TRUE;
		h264->encoded444 = FALSE;
	}

fail:
	if (rc < 0)
		free_h264_metablock(meta);
	return rc;
}

INT32 avc444_compress(H264_CONTEXT* h264, const BYTE* pSrcData, DWORD SrcFormat, UINT32 nSrcStep,
                      UINT32 nSrcWidth, UINT32 nSrcHeight, BYTE version, const RECTANGLE_16* region,
                      BYTE* op, BYTE** ppDstData, UINT32* pDstSize, BYTE** ppAuxDstData,
                      UINT32* pAuxDstSize, RDPGFX_H264_METABLOCK* meta,
                      RDPGFX_H264_METABLOCK* auxMeta)
{
	int rc = -1;
	BYTE* coded = nullptr;
	UINT32 codedSize = 0;
	BYTE** pYUV444Data = nullptr;
	BYTE** pOldYUV444Data = nullptr;
	BYTE** pYUVData = nullptr;
	BYTE** pOldYUVData = nullptr;

	if (!h264 || !h264->Compressor)
		return -1;

	if (!h264->subsystem->Compress)
		return -1;

	if (!avc420_ensure_buffer(h264, nSrcStep, nSrcWidth, nSrcHeight))
		return -1;

	if (!avc444_ensure_buffer(h264, nSrcHeight))
		return -1;

	if (h264->encodingBuffer)
	{
		pYUV444Data = h264->pOldYUV444Data;
		pOldYUV444Data = h264->pYUV444Data;
		pYUVData = h264->pOldYUVData;
		pOldYUVData = h264->pYUVData;
	}
	else
	{
		pYUV444Data = h264->pYUV444Data;
		pOldYUV444Data = h264->pOldYUV444Data;
		pYUVData = h264->pYUVData;
		pOldYUVData = h264->pOldYUVData;
	}
	h264->encodingBuffer = !h264->encodingBuffer;
	{
		size_t size420[3] = WINPR_C_ARRAY_INIT;
		size_t size444[3] = WINPR_C_ARRAY_INIT;
		h264_yuv420_plane_sizes(h264, size420);
		for (size_t x = 0; x < 3; x++)
			size444[x] = h264->iYUV444Size[x];
		h264_keep_last_frame(region, nSrcWidth, nSrcHeight, pYUVData, pOldYUVData, size420);
		h264_keep_last_frame(region, nSrcWidth, nSrcHeight, pYUV444Data, pOldYUV444Data, size444);
	}

	const RECTANGLE_16 aligned = h264_align_region(region, nSrcWidth, nSrcHeight);
	if (!yuv444_context_encode(h264->yuv, version, pSrcData, nSrcStep, SrcFormat, h264->iStride,
	                           pYUV444Data, pYUVData, &aligned, 1))
		goto fail;

	if (!detect_changes(h264->firstLumaFrameDone, h264->QP, &aligned, pYUV444Data, pOldYUV444Data,
	                    h264->iStride, 0, meta))
		goto fail;
	/* in AVC444v2 the auxiliary view is laid out by the frame width, not by screen position */
	if (!detect_changes(h264->firstChromaFrameDone, h264->QP, &aligned, pYUVData, pOldYUVData,
	                    h264->iStride, (version == 2) ? h264->width : 0, auxMeta))
		goto fail;

	/* [MS-RDPEGFX] 2.2.4.5 RFX_AVC444_BITMAP_STREAM
	 * LC:
	 * 0 ... Luma & Chroma
	 * 1 ... Luma
	 * 2 ... Chroma
	 */
	if ((meta->numRegionRects > 0) && (auxMeta->numRegionRects > 0))
		*op = 0;
	else if (meta->numRegionRects > 0)
		*op = 1;
	else if (auxMeta->numRegionRects > 0)
		*op = 2;
	else
	{
		WLog_Print(h264->log, WLOG_TRACE, "no changes detected for luma or chroma frame");
		rc = 0;
		goto fail;
	}

	if ((*op == 0) || (*op == 1))
	{
		const BYTE* pcYUV444Data[3] = { pYUV444Data[0], pYUV444Data[1], pYUV444Data[2] };

		if (h264_subsystem_compress(h264, pcYUV444Data, h264->iStride, &coded, &codedSize) < 0)
			goto fail;
		h264->firstLumaFrameDone = TRUE;
		memcpy(h264->lumaData, coded, codedSize);
		*ppDstData = h264->lumaData;
		*pDstSize = codedSize;
	}

	if ((*op == 0) || (*op == 2))
	{
		const BYTE* pcYUVData[3] = { pYUVData[0], pYUVData[1], pYUVData[2] };

		if (h264_subsystem_compress(h264, pcYUVData, h264->iStride, &coded, &codedSize) < 0)
			goto fail;
		h264->firstChromaFrameDone = TRUE;
		*ppAuxDstData = coded;
		*pAuxDstSize = codedSize;
	}

	h264->encoded444 = TRUE;
	rc = 1;
fail:
	if (rc < 0)
	{
		free_h264_metablock(meta);
		free_h264_metablock(auxMeta);
	}
	return rc;
}

BOOL avc444_ensure_buffer(H264_CONTEXT* h264, DWORD nDstHeight)
{
	WINPR_ASSERT(h264);

	const UINT32* piMainStride = h264->iStride;
	UINT32* piDstSize = h264->iYUV444Size;
	UINT32* piDstStride = h264->iYUV444Stride;
	BYTE** ppYUVDstData = h264->pYUV444Data;
	BYTE** ppOldYUVDstData = h264->pOldYUV444Data;

	nDstHeight = MAX(h264->height, nDstHeight);
	const UINT32 pad = nDstHeight % 16;
	UINT32 padDstHeight = nDstHeight; /* Need alignment to 16x16 blocks */

	if (pad != 0)
		padDstHeight += 16 - pad;

	/* Add padding lines. Allows relaxing bounds checks in decoder functions */
	padDstHeight += 16;

	if ((piMainStride[0] == 0) || (padDstHeight == 0))
		return FALSE;

	const uint64_t dstsize = 1ull * piMainStride[0] * padDstHeight;
	if (dstsize > UINT32_MAX)
		return FALSE;

	if ((piMainStride[0] != piDstStride[0]) || (piDstSize[0] != dstsize))
	{
		const UINT32 size = WINPR_ASSERTING_INT_CAST(UINT32, dstsize);

		for (UINT32 x = 0; x < 3; x++)
		{
			BYTE* tmp1 = winpr_aligned_recalloc(ppYUVDstData[x], size, 1, 16);
			if (!tmp1)
				return FALSE;
			ppYUVDstData[x] = tmp1;
			BYTE* tmp2 = winpr_aligned_recalloc(ppOldYUVDstData[x], size, 1, 16);
			if (!tmp2)
				return FALSE;
			ppOldYUVDstData[x] = tmp2;
		}

		{
			BYTE* tmp = winpr_aligned_recalloc(h264->lumaData, size, 4, 16);
			if (!tmp)
				goto fail;
			h264->lumaData = tmp;
		}

		/* Only update stride and size after all buffers were successfully allocated,
		 * otherwise the next call would skip the reallocation and use too small planes */
		for (UINT32 x = 0; x < 3; x++)
		{
			piDstStride[x] = piMainStride[0];
			piDstSize[x] = size;
		}
	}

	for (UINT32 x = 0; x < 3; x++)
	{
		if (!ppOldYUVDstData[x] || !ppYUVDstData[x] || (piDstSize[x] == 0) || (piDstStride[x] == 0))
		{
			WLog_Print(h264->log, WLOG_ERROR,
			           "YUV buffer not initialized! check your decoder settings");
			goto fail;
		}
	}

	if (!h264->lumaData)
		goto fail;

	return TRUE;
fail:
	return FALSE;
}

WINPR_ATTR_NODISCARD
static BOOL avc444_process_rects(H264_CONTEXT* h264, const BYTE* pSrcData, UINT32 SrcSize,
                                 BYTE* pDstData, UINT32 DstFormat, UINT32 nDstStep,
                                 WINPR_ATTR_UNUSED UINT32 nDstWidth, UINT32 nDstHeight,
                                 const RECTANGLE_16* rects, UINT32 nrRects, avc444_frame_type type,
                                 BOOL* picture)
{
	const BYTE* pYUVData[3] = WINPR_C_ARRAY_INIT;
	BYTE* pYUVDstData[3] = WINPR_C_ARRAY_INIT;
	UINT32* piDstStride = h264->iYUV444Stride;
	BYTE** ppYUVDstData = h264->pYUV444Data;
	const UINT32* piStride = h264->iStride;

	const int status = log_decompress(h264, pSrcData, SrcSize, rects, nrRects);
	if (status < 0)
		return FALSE;
	if (status == 0)
		return TRUE;

	pYUVData[0] = h264->pYUVData[0];
	pYUVData[1] = h264->pYUVData[1];
	pYUVData[2] = h264->pYUVData[2];
	if (!avc444_ensure_buffer(h264, nDstHeight))
		return FALSE;

	pYUVDstData[0] = ppYUVDstData[0];
	pYUVDstData[1] = ppYUVDstData[1];
	pYUVDstData[2] = ppYUVDstData[2];
	if (!yuv444_context_decode(h264->yuv, (BYTE)type, pYUVData, piStride, h264->YUVHeight,
	                           pYUVDstData, piDstStride, DstFormat, pDstData, nDstStep, rects,
	                           nrRects))
		return FALSE;

	*picture = TRUE;
	return TRUE;
}

#if defined(AVC444_FRAME_STAT)
static UINT64 op1 = 0;
static double op1sum = 0;
static UINT64 op2 = 0;
static double op2sum = 0;
static UINT64 op3 = 0;
static double op3sum = 0;
static double avg(UINT64* count, double old, double size)
{
	double tmp = size + *count * old;
	(*count)++;
	tmp = tmp / *count;
	return tmp;
}
#endif

INT32 avc444_decompress(H264_CONTEXT* h264, BYTE op, const RECTANGLE_16* regionRects,
                        UINT32 numRegionRects, const BYTE* pSrcData, UINT32 SrcSize,
                        const RECTANGLE_16* auxRegionRects, UINT32 numAuxRegionRect,
                        const BYTE* pAuxSrcData, UINT32 AuxSrcSize, BYTE* pDstData, DWORD DstFormat,
                        UINT32 nDstStep, UINT32 nDstWidth, UINT32 nDstHeight, UINT32 codecId)
{
	INT32 status = -1;
	BOOL picture = FALSE;
	avc444_frame_type chroma =
	    (codecId == RDPGFX_CODECID_AVC444) ? AVC444_CHROMAv1 : AVC444_CHROMAv2;

	if (!h264)
		return -1001;

	/* only op 0 has a second stream */
	h264_last_decode_begin(h264,
	                       h264_is_key_frame(pSrcData, SrcSize, FALSE) ||
	                           ((op == 0) && h264_is_key_frame(pAuxSrcData, AuxSrcSize, FALSE)));

	if (!regionRects || !pSrcData || !pDstData || h264->Compressor)
		return -1001;

	if (!areRectsValid(h264->log, nDstWidth, nDstHeight, regionRects, numRegionRects))
		return -1013;
	if (!areRectsValid(h264->log, nDstWidth, nDstHeight, auxRegionRects, numAuxRegionRect))
		return -1014;

	switch (op)
	{
		case 0: /* YUV420 in stream 1
		         * Chroma420 in stream 2 */
			if (!avc444_process_rects(h264, pSrcData, SrcSize, pDstData, DstFormat, nDstStep,
			                          nDstWidth, nDstHeight, regionRects, numRegionRects,
			                          AVC444_LUMA, &picture))
				status = -1;
			else if (!avc444_process_rects(h264, pAuxSrcData, AuxSrcSize, pDstData, DstFormat,
			                               nDstStep, nDstWidth, nDstHeight, auxRegionRects,
			                               numAuxRegionRect, chroma, &picture))
				status = -1;
			else
				status = 0;

			break;

		case 2: /* Chroma420 in stream 1 */
			if (!avc444_process_rects(h264, pSrcData, SrcSize, pDstData, DstFormat, nDstStep,
			                          nDstWidth, nDstHeight, regionRects, numRegionRects, chroma,
			                          &picture))
				status = -1;
			else
				status = 0;

			break;

		case 1: /* YUV420 in stream 1 */
			if (!avc444_process_rects(h264, pSrcData, SrcSize, pDstData, DstFormat, nDstStep,
			                          nDstWidth, nDstHeight, regionRects, numRegionRects,
			                          AVC444_LUMA, &picture))
				status = -1;
			else
				status = 0;

			break;

		default: /* WTF? */
			break;
	}

	if (status == 0)
	{
		if (picture)
			h264_last_decode_picture(h264);
		else
			h264->lastDecode.status = FREERDP_DECODE_NO_PICTURE;
	}

#if defined(AVC444_FRAME_STAT)

	switch (op)
	{
		case 0:
			op1sum = avg(&op1, op1sum, SrcSize + AuxSrcSize);
			break;

		case 1:
			op2sum = avg(&op2, op2sum, SrcSize);
			break;

		case 2:
			op3sum = avg(&op3, op3sum, SrcSize);
			break;

		default:
			break;
	}

	WLog_Print(h264->log, WLOG_INFO,
	           "luma=%" PRIu64 " [avg=%lf] chroma=%" PRIu64 " [avg=%lf] combined=%" PRIu64
	           " [avg=%lf]",
	           op1, op1sum, op2, op2sum, op3, op3sum);
#endif
	return status;
}

/* Windows registers up to 9 (D3D11VA, the two Media Foundation H.264 encoders, D3D12VA and
 * Media Foundation HEVC, x265, Kvazaar, OpenH264, libavcodec); the registration has no bound */
#define MAX_SUBSYSTEMS 12
static INIT_ONCE subsystems_once = INIT_ONCE_STATIC_INIT;
static const H264_CONTEXT_SUBSYSTEM* subSystems[MAX_SUBSYSTEMS] = WINPR_C_ARRAY_INIT;

WINPR_ATTR_NODISCARD
static BOOL CALLBACK h264_register_subsystems(WINPR_ATTR_UNUSED PINIT_ONCE once,
                                              WINPR_ATTR_UNUSED PVOID param,
                                              WINPR_ATTR_UNUSED PVOID* context)
{
	int i = 0;

#ifdef WITH_MEDIACODEC
	{
		subSystems[i] = &g_Subsystem_mediacodec;
		i++;
	}
#endif
#if defined(H264_WITH_D3D11VA)
	/* H.264 and HEVC on the GPU first, Media Foundation the fallback (the RM, 2026-12-01) */
	{
		subSystems[i] = &g_Subsystem_D3D11VA;
		i++;
	}
#endif
#ifdef WITH_HEVC_MF_ENCODE
	/* the GPU's H.264 encoder MFT before Microsoft's software one (an encoder only): hardware
	 * first, as h264_vaapi before OpenH264 on Linux */
	{
		subSystems[i] = &g_Subsystem_MF_H264;
		i++;
	}
#endif
#if defined(_WIN32) && defined(WITH_MEDIA_FOUNDATION)
	{
		subSystems[i] = &g_Subsystem_MF;
		i++;
	}
#endif
#ifdef WITH_APPLE_VIDEOTOOLBOX
	{
		subSystems[i] = &g_Subsystem_VideoToolbox;
		i++;
	}
#endif
#ifdef WITH_HEVC_VAAPI_ENCODE
	/* HEVC 4:2:0 8-bit encoded on the GPU (Linux): hardware first, before the software encoders */
	{
		subSystems[i] = &g_Subsystem_VAAPI_HEVC;
		i++;
	}
#endif
#ifdef WITH_HEVC_D3D12VA_ENCODE
	/* HEVC 8-bit encoded on the GPU (Windows) through D3D12 Video Encode, the thin path: first
	 * (Boss Cong, 2026-12-03), 4:2:0 and 4:4:4 (a GPU with Main 4:4:4), Media Foundation its
	 * fallback for 4:2:0. The decoders above refuse an encoder (D3D11VA: d3d11va_init; MF: mf_init
	 * encodes H.264 only) */
	{
		subSystems[i] = &g_Subsystem_D3D12VA_HEVC;
		i++;
	}
#endif
#ifdef WITH_HEVC_MF_ENCODE
	/* HEVC 4:2:0 8-bit encoded on the GPU (Windows, a hardware MFT): hardware first, before the
	 * software encoders, as VA-API on Linux */
	{
		subSystems[i] = &g_Subsystem_MF_HEVC;
		i++;
	}
#endif
#ifdef WITH_X265
	/* the "-gpl" build's HEVC encoder in software: a build that has it was made for it */
	{
		subSystems[i] = &g_Subsystem_x265;
		i++;
	}
#endif
#ifdef WITH_KVAZAAR
	/* HEVC encoding in software, after the hardware encoders and before FFmpeg, whose HEVC
	 * encoder is x265 (GPL) where it has one */
	{
		subSystems[i] = &g_Subsystem_Kvazaar;
		i++;
	}
#endif
#if defined(H264_WITH_VAAPI_ENCODE)
	/* the GPU's H.264 encoder before OpenH264's software (an encoder only) */
	{
		subSystems[i] = &g_Subsystem_VAAPI_H264;
		i++;
	}
#endif
#ifdef WITH_OPENH264
	{
		subSystems[i] = &g_Subsystem_OpenH264;
		i++;
	}
#endif
#ifdef WITH_VIDEO_FFMPEG
	{
		subSystems[i] = &g_Subsystem_libavcodec;
		i++;
	}
#endif
#ifdef WITH_H264_WEBCODECS
	{
		subSystems[i] = &g_Subsystem_WebCodecs;
		i++;
	}
#endif
	return i > 0;
}

#ifdef H264_HEVC_HW_ENCODE
/* the context's encoder failed during the stream: h264_context_init() passes it by from now on */
static void h264_subsystem_failed(H264_CONTEXT* h264)
{
	for (size_t i = 0; (i < MAX_SUBSYSTEMS) && (i < 32); i++)
	{
		if (subSystems[i] == h264->subsystem)
			h264->failedEncoders |= 1u << i;
	}
}
#endif

void h264_decoder_text(H264_CONTEXT* h264, const char* fmt, ...)
{
	WINPR_ASSERT(h264);
	if (!h264->probeText || (h264->probeTextSize == 0))
		return;
	va_list ap = WINPR_C_ARRAY_INIT;
	va_start(ap, fmt);
	(void)vsnprintf(h264->probeText, h264->probeTextSize, fmt, ap);
	va_end(ap);
}

/* The subsystem that implements a decoder of the order in this build */
static const H264_CONTEXT_SUBSYSTEM* h264_decoder_subsystem(FREERDP_DECODER_ID id)
{
	switch (id)
	{
#if defined(H264_WITH_D3D11VA)
		case FREERDP_DECODER_D3D11VA:
			return &g_Subsystem_D3D11VA;
#endif
#ifdef WITH_VIDEO_FFMPEG
		/* one libavcodec context, with the hardware device of the decoder or none */
		case FREERDP_DECODER_D3D12VA:
		case FREERDP_DECODER_NVDEC:
		case FREERDP_DECODER_VAAPI:
		case FREERDP_DECODER_FFMPEG:
			return &g_Subsystem_libavcodec;
#endif
#if defined(_WIN32) && defined(WITH_MEDIA_FOUNDATION)
		case FREERDP_DECODER_MF_VENDOR:
		case FREERDP_DECODER_MF_MICROSOFT:
		case FREERDP_DECODER_MF_SOFTWARE:
			return &g_Subsystem_MF;
#endif
#ifdef WITH_APPLE_VIDEOTOOLBOX
		case FREERDP_DECODER_VIDEOTOOLBOX:
		case FREERDP_DECODER_VIDEOTOOLBOX_SOFTWARE:
			return &g_Subsystem_VideoToolbox;
#endif
#ifdef WITH_MEDIACODEC
		case FREERDP_DECODER_MEDIACODEC:
			return &g_Subsystem_mediacodec;
#endif
#ifdef WITH_OPENH264
		case FREERDP_DECODER_OPENH264:
			return &g_Subsystem_OpenH264;
#endif
#ifdef WITH_H264_WEBCODECS
		case FREERDP_DECODER_WEBCODECS:
			return &g_Subsystem_WebCodecs;
#endif
		default:
			return nullptr;
	}
}

/* freerdp_decode_probe_fn: the decoder's subsystem opens the stream's profile */
static BOOL h264_decoder_probe(void* context, const FREERDP_DECODER_ENTRY* entry,
                               WINPR_ATTR_UNUSED const FREERDP_VIDEO_PROFILE* profile, char* text,
                               size_t size)
{
	H264_CONTEXT* h264 = context;
	WINPR_ASSERT(h264);
	WINPR_ASSERT(entry);
	const H264_CONTEXT_SUBSYSTEM* subsystem = h264_decoder_subsystem(entry->id);
	if (!subsystem || !subsystem->Init)
	{
		(void)_snprintf(text, size, "not in this build");
		return FALSE;
	}
	/* VA-API: the device before the form, as the encoders */
	if ((entry->id == FREERDP_DECODER_VAAPI) && !freerdp_render_node_present(text, size))
		return FALSE;
	h264->decoderWanted = entry->id;
	h264->decoderName = nullptr;
	h264->decoderHardware = FREERDP_DECODE_HARDWARE_UNKNOWN;
	h264->probeText = text;
	h264->probeTextSize = size;
	const BOOL ok = subsystem->Init(h264);
	h264->probeText = nullptr;
	h264->probeTextSize = 0;
	if (!ok)
	{
		h264->decoderName = nullptr;
		return FALSE;
	}
	h264->subsystem = subsystem;
	/* the name for the overlay and the stats: process lifetime ("D3D11VA (<adapter>)" or the
	 * order's) */
	if (!h264->decoderName)
		h264->decoderName = entry->name;
	return TRUE;
}

/* The decoder of the stream's profile, in the order of decode_order.c. The same profile keeps
 * its choice over a reset, without the decoders that failed mid-stream. */
static BOOL h264_decoder_select(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	FREERDP_VIDEO_PROFILE profile = { .codec = h264->hevc ? FREERDP_VIDEO_CODEC_HEVC
		                                                  : FREERDP_VIDEO_CODEC_H264,
		                              .chroma = (h264->hevc && h264->hevc444) ? 444 : 420,
		                              .bitDepth = (h264->hevc && (h264->hevcBitDepth > 8)) ? 10 : 8,
		                              .width = h264->width,
		                              .height = h264->height };
	const FREERDP_VIDEO_PROFILE* had = freerdp_decode_choice_profile(h264->choice);
	if (had && (had->codec == profile.codec) && (had->chroma == profile.chroma) &&
	    (had->bitDepth == profile.bitDepth) &&
	    (h264->decoderSoftwareFirst == h264->choiceSoftwareFirst))
		freerdp_decode_choice_restart(h264->choice);
	else
	{
		freerdp_decode_choice_free(h264->choice);
		h264->choice = freerdp_decode_choice_new(h264->log, &profile, h264->decoderSoftwareFirst);
		h264->choiceSoftwareFirst = h264->decoderSoftwareFirst;
		if (!h264->choice)
			return FALSE;
	}
	h264->subsystem = nullptr;
	h264->decoderNamed = FALSE;
	return freerdp_decode_choice_select(h264->choice, h264_decoder_probe, h264) != nullptr;
}

/* /codec-list: the probe of a session, then the decoder closed again */
static BOOL h264_decoder_probe_closed(void* context, const FREERDP_DECODER_ENTRY* entry,
                                      const FREERDP_VIDEO_PROFILE* profile, char* text, size_t size)
{
	H264_CONTEXT* h264 = context;
	if (!h264_decoder_probe(context, entry, profile, text, size))
		return FALSE;
	IFCALL(h264->subsystem->Uninit, h264);
	h264->subsystem = nullptr;
	return TRUE;
}

size_t h264_decoder_probe_all(BOOL hevc, BOOL hevc444, UINT32 bitDepth,
                              FREERDP_DECODE_PROBE_RESULT* results, size_t max)
{
	H264_CONTEXT* h264 = (H264_CONTEXT*)calloc(1, sizeof(H264_CONTEXT));
	if (!h264)
		return 0;
	h264->log = WLog_Get(TAG);
	h264->hevc = hevc;
	h264->hevc444 = hevc && hevc444;
	h264->hevcBitDepth = (hevc && (bitDepth > 8)) ? 10 : 8;
	h264->width = 1920;
	h264->height = 1080;
	size_t n = 0;
	if (InitOnceExecuteOnce(&subsystems_once, h264_register_subsystems, nullptr, nullptr))
	{
		const FREERDP_VIDEO_PROFILE profile = { .codec = hevc ? FREERDP_VIDEO_CODEC_HEVC
			                                                  : FREERDP_VIDEO_CODEC_H264,
			                                    .chroma = h264->hevc444 ? 444 : 420,
			                                    .bitDepth = h264->hevcBitDepth,
			                                    .width = h264->width,
			                                    .height = h264->height };
		n = freerdp_decode_order_probe_all(&profile, h264_decoder_probe_closed, h264, results, max);
	}
	free(h264);
	return n;
}

/* The form an encoder is asked for: "H.264", "HEVC 4:4:4 10-bit" */
static void h264_encoder_form(const H264_CONTEXT* h264, char* text, size_t size)
{
	if (!h264->hevc)
		(void)_snprintf(text, size, "H.264");
	else
		(void)_snprintf(text, size, "HEVC %s %" PRIu32 "-bit", h264->hevc444 ? "4:4:4" : "4:2:0",
		                h264->hevcBitDepth);
}

/* The encoder order's choice for a form, said once a process (one context per monitor and probe,
 * and again after a reset) at INFO, then at DEBUG: the encoder that took it and every one before
 * it that passed, with its reason ("HEVC 4:4:4 8-bit encoder order: Kvazaar; passed: VA-API
 * (4:2:0 8-bit only)"). An encoder that does not make the codec at all says nothing. */
static void h264_encoder_order_log(H264_CONTEXT* h264, const char* chosen, const char* passed)
{
	/* INFO the first time a line is said for the form (the first, and a change: an encoder the
	 * quality floor passed by), DEBUG when it repeats: the hashes of the lines said, 0 for a free
	 * slot; past the slots, DEBUG */
	static LONG said[2][2][2][4] = WINPR_C_ARRAY_INIT;
	const size_t c = h264->hevc ? 1 : 0;
	const size_t i = (h264->hevc && h264->hevc444) ? 1 : 0;
	const size_t d = (h264->hevc && (h264->hevcBitDepth > 8)) ? 1 : 0;
	UINT32 hash = 5381;
	for (const char* p = chosen ? chosen : "-"; *p; p++)
		hash = hash * 33u + (BYTE)*p;
	for (const char* p = passed; *p; p++)
		hash = hash * 33u + (BYTE)*p;
	if (hash == 0)
		hash = 1;
	BOOL first = FALSE;
	for (size_t x = 0; x < ARRAYSIZE(said[c][i][d]); x++)
	{
		const LONG was = InterlockedCompareExchange(&said[c][i][d][x], (LONG)hash, 0);
		if (was == (LONG)hash)
			break;
		if (was == 0)
		{
			first = TRUE;
			break;
		}
	}
	char form[32] = WINPR_C_ARRAY_INIT;
	h264_encoder_form(h264, form, sizeof(form));
	/* not an error: a build may have no encoder for a form (a decoders-only FFmpeg and no
	 * OpenH264: no H.264), and the server asks every form to learn what it can send */
	if (!chosen)
		WLog_Print(h264->log, first ? WLOG_INFO : WLOG_DEBUG,
		           "%s encoder order: no encoder takes it; passed: %s", form,
		           passed[0] ? passed : "none in this build");
	else if (passed[0])
		WLog_Print(h264->log, first ? WLOG_INFO : WLOG_DEBUG, "%s encoder order: %s; passed: %s",
		           form, chosen, passed);
	else
		WLog_Print(h264->log, first ? WLOG_INFO : WLOG_DEBUG, "%s encoder order: %s", form, chosen);
}

/* a GPU's encoder, of either codec: the ones the quality floor measures and
 * H264_CONTEXT_OPTION_SOFTWARE_ENCODER passes by */
static BOOL h264_subsystem_hardware_encoder(const H264_CONTEXT_SUBSYSTEM* subsystem)
{
#ifdef WITH_HEVC_VAAPI_ENCODE
	if (subsystem == &g_Subsystem_VAAPI_HEVC)
		return TRUE;
#endif
#ifdef WITH_HEVC_MF_ENCODE
	if ((subsystem == &g_Subsystem_MF_HEVC) || (subsystem == &g_Subsystem_MF_H264))
		return TRUE;
#endif
#ifdef WITH_HEVC_D3D12VA_ENCODE
	if (subsystem == &g_Subsystem_D3D12VA_HEVC)
		return TRUE;
#endif
#ifdef WITH_APPLE_VIDEOTOOLBOX
	if (subsystem == &g_Subsystem_VideoToolbox)
		return TRUE;
#endif
#if defined(H264_WITH_VAAPI_ENCODE)
	if (subsystem == &g_Subsystem_VAAPI_H264)
		return TRUE;
#endif
	WINPR_UNUSED(subsystem);
	return FALSE;
}

/* The encoders of list 2 (codec_system.c, BACKEND_ORDER) and the subsystems that implement them
 * in this build: a backend may be several (VA-API: HEVC and H.264, each its own) */
static const struct
{
	const char* backend;
	const H264_CONTEXT_SUBSYSTEM* subsystem;
} h264Encoders[] = {
#ifdef WITH_MEDIACODEC
	{ "MediaCodec", &g_Subsystem_mediacodec },
#endif
#ifdef WITH_HEVC_D3D12VA_ENCODE
	{ "D3D12VA", &g_Subsystem_D3D12VA_HEVC },
#endif
#ifdef WITH_HEVC_MF_ENCODE
	{ "MediaFoundation-hardware", &g_Subsystem_MF_H264 },
	{ "MediaFoundation-hardware", &g_Subsystem_MF_HEVC },
#endif
#if defined(_WIN32) && defined(WITH_MEDIA_FOUNDATION)
	{ "MediaFoundation", &g_Subsystem_MF },
#endif
#ifdef WITH_APPLE_VIDEOTOOLBOX
	{ "VideoToolbox", &g_Subsystem_VideoToolbox },
#endif
#ifdef WITH_HEVC_VAAPI_ENCODE
	{ "VA-API", &g_Subsystem_VAAPI_HEVC },
#endif
#if defined(H264_WITH_VAAPI_ENCODE)
	{ "VA-API", &g_Subsystem_VAAPI_H264 },
#endif
#ifdef WITH_X265
	{ "x265", &g_Subsystem_x265 },
#endif
#ifdef WITH_KVAZAAR
	{ "Kvazaar", &g_Subsystem_Kvazaar },
#endif
#ifdef WITH_OPENH264
	{ "OpenH264", &g_Subsystem_OpenH264 },
#endif
#ifdef WITH_VIDEO_FFMPEG
	{ "libavcodec", &g_Subsystem_libavcodec },
#endif
#ifdef WITH_H264_WEBCODECS
	{ "WebCodecs", &g_Subsystem_WebCodecs },
#endif
	{ nullptr, nullptr }
};

/* One encoder's try, the same for a session and for /codec-list: passed by when it failed during
 * this stream or the quality floor declines it; then its Init. FALSE with why empty: passed by
 * without a word (software only). */
WINPR_ATTR_NODISCARD
static BOOL h264_encoder_try(H264_CONTEXT* h264, const H264_CONTEXT_SUBSYSTEM* subsystem, char* why,
                             size_t size)
{
	why[0] = '\0';
	for (size_t i = 0; (i < MAX_SUBSYSTEMS) && (i < 32); i++)
	{
		if ((subSystems[i] == subsystem) && ((h264->failedEncoders & (1u << i)) != 0))
		{
			(void)_snprintf(why, size, "failed during this stream");
			return FALSE;
		}
	}
	if (h264_subsystem_hardware_encoder(subsystem))
	{
		const FREERDP_VIDEO_CODEC codec =
		    h264->hevc ? FREERDP_VIDEO_CODEC_HEVC : FREERDP_VIDEO_CODEC_H264;
		const UINT32 chroma = (h264->hevc && h264->hevc444) ? 444 : 420;
		const UINT32 depth = h264->hevc ? h264->hevcBitDepth : 8;
		/* software only (the quality floor's reference): passed by without a word */
		if (h264->encoderSoftwareOnly)
			return FALSE;
		if (freerdp_encoder_floor_declined(codec, chroma, depth, subsystem->name, why, size) &&
		    why[0])
			return FALSE;
		why[0] = '\0';
	}
	h264->probeText = why;
	h264->probeTextSize = size;
	const BOOL rc = subsystem->Init(h264);
	h264->probeText = nullptr;
	h264->probeTextSize = 0;
	if (!rc)
		h264->decoderName = nullptr;
	return rc;
}

/* The encoder: list 2's hardware round, then its software round; in each the first backend whose
 * subsystem's Init takes the form. An Init that declines a form it could make says why through
 * h264_decoder_text(). A hardware encoder under the quality floor for the form (encode_floor.h)
 * is passed by. */
WINPR_ATTR_NODISCARD
static BOOL h264_encoder_select(H264_CONTEXT* h264)
{
	char passed[512] = WINPR_C_ARRAY_INIT;
	for (int round = FREERDP_CODEC_ROUND_HARDWARE; round <= FREERDP_CODEC_ROUND_SOFTWARE; round++)
	{
		const char* list = freerdp_codec_backend_order(
		    freerdp_decode_platform_native(), FREERDP_CODEC_ENCODE, (FREERDP_CODEC_ROUND)round);
		for (const char* p = list; p && *p;)
		{
			const char* comma = strchr(p, ',');
			const size_t n = comma ? (size_t)(comma - p) : strlen(p);
			for (size_t e = 0; h264Encoders[e].backend; e++)
			{
				if ((strlen(h264Encoders[e].backend) != n) ||
				    (_strnicmp(h264Encoders[e].backend, p, n) != 0))
					continue;
				const H264_CONTEXT_SUBSYSTEM* subsystem = h264Encoders[e].subsystem;
				char why[256] = WINPR_C_ARRAY_INIT;
				if (h264_encoder_try(h264, subsystem, why, sizeof(why)))
				{
					h264->subsystem = subsystem;
					h264_encoder_order_log(h264, subsystem->name, passed);
					return TRUE;
				}
				if (why[0])
				{
					char entry[300] = WINPR_C_ARRAY_INIT;
					(void)_snprintf(entry, sizeof(entry), "%s (%s)", subsystem->name, why);
					(void)winpr_str_append(entry, passed, sizeof(passed), ", ");
				}
			}
			p += n + (comma ? 1 : 0);
		}
	}

	h264_encoder_order_log(h264, nullptr, passed);
	return FALSE;
}

BOOL h264_encoder_probe_backend(const char* backend, BOOL hevc, BOOL hevc444, UINT32 bitDepth,
                                BOOL* takes, char* text, size_t size)
{
	WINPR_ASSERT(backend);
	WINPR_ASSERT(takes);
	WINPR_ASSERT(text);
	*takes = FALSE;
	text[0] = '\0';
	if (!InitOnceExecuteOnce(&subsystems_once, h264_register_subsystems, nullptr, nullptr))
		return FALSE;
	H264_CONTEXT* h264 = (H264_CONTEXT*)calloc(1, sizeof(H264_CONTEXT));
	if (!h264)
		return FALSE;
	h264->log = WLog_Get(TAG);
	h264->Compressor = TRUE;
	h264->hwAccel = TRUE;
	h264->BitRate = 1000000;
	h264->FrameRate = 30;
	h264->width = 1920;
	h264->height = 1080;
	h264->hevc = hevc;
	h264->hevc444 = hevc && hevc444;
	h264->hevcBitDepth = (hevc && (bitDepth > 8)) ? 10 : 8;
	BOOL built = FALSE;
	for (size_t e = 0; h264Encoders[e].backend && !*takes; e++)
	{
		if (_stricmp(h264Encoders[e].backend, backend) != 0)
			continue;
		built = TRUE;
		const H264_CONTEXT_SUBSYSTEM* subsystem = h264Encoders[e].subsystem;
		char why[192] = WINPR_C_ARRAY_INIT;
		if (h264_encoder_try(h264, subsystem, why, sizeof(why)))
		{
			*takes = TRUE;
			IFCALL(subsystem->Uninit, h264);
		}
		/* the last subsystem's words, or the one that took it */
		if (why[0] || *takes)
			(void)_snprintf(text, size, "%s", why);
	}
	/* every subsystem of the backend passed it by without a word: none of them makes this codec
	 * or form here (VA-API's HEVC encoder, without FFmpeg's h264_vaapi for H.264) */
	if (built && !*takes && !text[0])
	{
		if (hevc)
			(void)_snprintf(text, size, "no %s encoder for HEVC %s %" PRIu32 "-bit in this build",
			                backend, hevc444 ? "4:4:4" : "4:2:0", (bitDepth > 8) ? 10u : 8u);
		else
			(void)_snprintf(text, size, "no %s encoder for H.264 in this build", backend);
	}
	free(h264);
	return built;
}

WINPR_ATTR_NODISCARD
static BOOL h264_context_init(H264_CONTEXT* h264)
{
	if (!h264)
		return FALSE;

	h264->subsystem = nullptr;
	h264->yuv444 = FALSE;
	h264->bitDepth = 8;
	h264->decoderHardware = FREERDP_DECODE_HARDWARE_UNKNOWN;
	h264->decoderNamed = FALSE;
	h264->decoderName = nullptr;
	h264->decoderLevel[0] = '\0';
	h264->encoderHardware = FREERDP_DECODE_HARDWARE_UNKNOWN;
	h264->qpOffsetsHonoured = FALSE;
	if (!InitOnceExecuteOnce(&subsystems_once, h264_register_subsystems, nullptr, nullptr))
		return FALSE;

	/* decoders: the order of decode_order.c; encoders: the subsystems' registration order */
	if (!h264->Compressor)
		return h264_decoder_select(h264);
	return h264_encoder_select(h264);
}

static void h264_buffers_free(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	for (size_t x = 0; x < 3; x++)
	{
		if (h264->Compressor)
		{
			winpr_aligned_free(h264->pYUVData[x]);
			winpr_aligned_free(h264->pOldYUVData[x]);
		}
		winpr_aligned_free(h264->pYUV444Data[x]);
		winpr_aligned_free(h264->pOldYUV444Data[x]);

		h264->pYUVData[x] = nullptr;
		h264->pOldYUVData[x] = nullptr;
		h264->pYUV444Data[x] = nullptr;
		h264->pOldYUV444Data[x] = nullptr;
	}
	winpr_aligned_free(h264->lumaData);
	h264->lumaData = nullptr;
}

BOOL h264_context_reset(H264_CONTEXT* h264, UINT32 width, UINT32 height)
{
	if (!h264)
		return FALSE;

	if (width > UINT16_MAX)
	{
		WLog_Print(h264->log, WLOG_ERROR, "h264::width %" PRIu32 " > %d, aborting", width,
		           UINT16_MAX);
		return FALSE;
	}
	if (height > UINT16_MAX)
	{
		WLog_Print(h264->log, WLOG_ERROR, "h264::height %" PRIu32 " > %d, aborting", height,
		           UINT16_MAX);
		return FALSE;
	}

	if (h264->subsystem && h264->subsystem->Uninit)
		h264->subsystem->Uninit(h264);

	h264_buffers_free(h264);
	h264->width = width;
	h264->height = height;

	if (!h264_context_init(h264))
		return FALSE;

	return yuv_context_reset(h264->yuv, width, height);
}

/* hwAccel: H264_CONTEXT_OPTION_HW_ACCEL from the start, so the first choice of subsystem, made
 * here, is made with it: an encoder whose only H.264 encoder is a GPU's (the release kit's Linux
 * host: FFmpeg's h264_vaapi, no OpenH264) cannot be made with it off and turned on afterwards */
static H264_CONTEXT* h264_context_create(BOOL Compressor, BOOL hevc, BOOL hevc444, BOOL hwAccel)
{
	H264_CONTEXT* h264 = (H264_CONTEXT*)calloc(1, sizeof(H264_CONTEXT));
	if (!h264)
		return nullptr;

	h264->log = WLog_Get(TAG);

	if (!h264->log)
		goto fail;

	h264->hevc = hevc;
	h264->hevc444 = hevc444;
	h264->hevcBitDepth = 8;
	h264->Compressor = Compressor;
	h264->hwAccel = hwAccel;
	if (Compressor)
	{
		/* Default compressor settings, may be changed by caller */
		h264->BitRate = 1000000;
		h264->FrameRate = 30;
	}

	if (!h264_context_init(h264))
		goto fail;

	h264->yuv = yuv_context_new(Compressor, 0);
	if (!h264->yuv)
		goto fail;

	return h264;

fail:
	WINPR_PRAGMA_DIAG_PUSH
	WINPR_PRAGMA_DIAG_IGNORED_MISMATCHED_DEALLOC
	h264_context_free(h264);
	WINPR_PRAGMA_DIAG_POP
	return nullptr;
}

H264_CONTEXT* h264_context_new(BOOL Compressor)
{
	return h264_context_create(Compressor, FALSE, FALSE, FALSE);
}

H264_CONTEXT* h264_context_new_hw(BOOL Compressor, BOOL hwAccel)
{
	return h264_context_create(Compressor, FALSE, FALSE, hwAccel);
}

H264_CONTEXT* h264_context_new_ex(BOOL Compressor, BOOL hevc, BOOL hevc444)
{
	return h264_context_create(Compressor, hevc, hevc444, FALSE);
}

void h264_context_free(H264_CONTEXT* h264)
{
	if (!h264)
		return;

	if (h264->subsystem)
	{
		WINPR_ASSERT(h264->subsystem->Uninit);
		h264->subsystem->Uninit(h264);
	}

	h264_buffers_free(h264);

	freerdp_gpu_picture_free(h264->gpuPicture);
	free(h264->qpOffsets);
	freerdp_decode_choice_free(h264->choice);
	yuv_context_free(h264->yuv);
	free(h264);
}

BOOL h264_context_set_qp_offsets(H264_CONTEXT* h264, const INT8* offsets, UINT32 columns,
                                 UINT32 rows)
{
	if (!h264 || !h264->Compressor)
		return FALSE;
	h264->qpOffsetsSet = FALSE;
	if (!offsets || (columns == 0) || (rows == 0))
		return TRUE;
	if ((columns > UINT16_MAX) || (rows > UINT16_MAX))
		return FALSE;
	const size_t count = 1ull * columns * rows;
	if (count > 1ull * h264->qpOffsetCols * h264->qpOffsetRows)
	{
		INT8* map = realloc(h264->qpOffsets, count);
		if (!map)
			return FALSE;
		h264->qpOffsets = map;
	}
	memcpy(h264->qpOffsets, offsets, count);
	h264->qpOffsetCols = columns;
	h264->qpOffsetRows = rows;
	h264->qpOffsetsSet = TRUE;
	return TRUE;
}

FREERDP_GPU_PICTURE* h264_context_take_gpu_picture(H264_CONTEXT* h264)
{
	if (!h264)
		return nullptr;
	FREERDP_GPU_PICTURE* picture = h264->gpuPicture;
	h264->gpuPicture = nullptr;
	return picture;
}

#if !defined(H264_WITH_GPU_PICTURE)
/* no decoder of this build keeps a picture on the GPU: there is never one to free or export */
void freerdp_gpu_picture_free(WINPR_ATTR_UNUSED FREERDP_GPU_PICTURE* picture)
{
}

BOOL freerdp_gpu_picture_get_info(WINPR_ATTR_UNUSED const FREERDP_GPU_PICTURE* picture,
                                  WINPR_ATTR_UNUSED FREERDP_GPU_PICTURE_INFO* info)
{
	return FALSE;
}

BOOL freerdp_gpu_picture_export(WINPR_ATTR_UNUSED const FREERDP_GPU_PICTURE* picture,
                                WINPR_ATTR_UNUSED FREERDP_GPU_PLANE planes[2])
{
	return FALSE;
}

BOOL freerdp_gpu_picture_to_rgb(WINPR_ATTR_UNUSED const FREERDP_GPU_PICTURE* picture,
                                WINPR_ATTR_UNUSED const RECTANGLE_16* rects,
                                WINPR_ATTR_UNUSED UINT32 numRects, WINPR_ATTR_UNUSED BYTE* dst,
                                WINPR_ATTR_UNUSED UINT32 dstFormat,
                                WINPR_ATTR_UNUSED UINT32 dstStride)
{
	return FALSE;
}

BOOL freerdp_gpu_picture_probe(char* why, size_t size)
{
	if (why && (size > 0))
		(void)_snprintf(why, size, "this build has no VA-API decoder through FFmpeg");
	return FALSE;
}
#endif

void free_h264_metablock(RDPGFX_H264_METABLOCK* meta)
{
	RDPGFX_H264_METABLOCK m = WINPR_C_ARRAY_INIT;
	if (!meta)
		return;
	free(meta->quantQualityVals);
	free(meta->regionRects);
	*meta = m;
}

BOOL h264_context_set_option(H264_CONTEXT* h264, H264_CONTEXT_OPTION option, UINT32 value)
{
	WINPR_ASSERT(h264);
	switch (option)
	{
		case H264_CONTEXT_OPTION_BITRATE:
			h264->BitRate = value;
			return TRUE;
		case H264_CONTEXT_OPTION_FRAMERATE:
			h264->FrameRate = value;
			return TRUE;
		case H264_CONTEXT_OPTION_RATECONTROL:
		{
			switch (value)
			{
				case H264_RATECONTROL_VBR:
					h264->RateControlMode = H264_RATECONTROL_VBR;
					return TRUE;
				case H264_RATECONTROL_CQP:
					h264->RateControlMode = H264_RATECONTROL_CQP;
					return TRUE;
				default:
					WLog_Print(h264->log, WLOG_WARN,
					           "Unknown H264_CONTEXT_OPTION_RATECONTROL value [0x%08" PRIx32 "]",
					           value);
					return FALSE;
			}
			return TRUE;
		}
		case H264_CONTEXT_OPTION_QP:
			h264->QP = value;
			return TRUE;
		case H264_CONTEXT_OPTION_USAGETYPE:
			h264->UsageType = value;
			return TRUE;
		case H264_CONTEXT_OPTION_HW_ACCEL:
#ifdef WITH_APPLE_VIDEOTOOLBOX
			/* VideoToolbox follows Apple's decoder-selection policy;
			 * ignore this option without reinitializing the decoder. */
			if (h264->subsystem == &g_Subsystem_VideoToolbox)
				return TRUE;
#endif
			if (h264->hwAccel == value)
				return TRUE;
			h264->hwAccel = (value);
			if (!h264->subsystem)
				return TRUE;
			IFCALL(h264->subsystem->Uninit, h264);
			/* an encoder chooses again: the GPU's H.264 encoder (H264_WITH_VAAPI_ENCODE) comes
			 * before the one it had when asked for */
			if (h264->Compressor)
				return h264_context_init(h264);
			return IFCALLRESULT(TRUE, h264->subsystem->Init, h264);
		case H264_CONTEXT_OPTION_HEVC:
		{
			const BOOL hevc = value != 0;
			if (h264->hevc == hevc)
				return TRUE;
			/* the codec decides which subsystem can be used, select it again */
			if (h264->subsystem)
				IFCALL(h264->subsystem->Uninit, h264);
			h264->hevc = hevc;
			if (h264_context_init(h264))
				return TRUE;
			WLog_Print(h264->log, WLOG_WARN, "no H264 subsystem supports %s",
			           hevc ? "HEVC" : "H264");
			return FALSE;
		}
		case H264_CONTEXT_OPTION_SOFTWARE_ENCODER:
		{
			const BOOL software = value != 0;
			if (!h264->Compressor)
				return FALSE;
			if (h264->encoderSoftwareOnly == software)
				return TRUE;
			if (h264->subsystem)
				IFCALL(h264->subsystem->Uninit, h264);
			h264->encoderSoftwareOnly = software;
			return h264_context_init(h264);
		}
		case H264_CONTEXT_OPTION_HEVC444:
		{
			const BOOL hevc444 = value != 0;
			if (h264->hevc444 == hevc444)
				return TRUE;
			if (hevc444 && !h264->hevc)
			{
				WLog_Print(h264->log, WLOG_WARN, "HEVC 4:4:4 needs H264_CONTEXT_OPTION_HEVC");
				return FALSE;
			}
			if (h264->subsystem)
				IFCALL(h264->subsystem->Uninit, h264);
			h264->hevc444 = hevc444;
			if (h264_context_init(h264))
				return TRUE;
			WLog_Print(h264->log, WLOG_WARN, "no H264 subsystem supports HEVC %s",
			           hevc444 ? "4:4:4" : "4:2:0");
			return FALSE;
		}
		case H264_CONTEXT_OPTION_HEVC_BIT_DEPTH:
		{
			if (h264->hevcBitDepth == value)
				return TRUE;
			if (!h264->hevc || ((value != 8) && (value != 10)))
			{
				WLog_Print(h264->log, WLOG_WARN,
				           "HEVC bit depth %" PRIu32 ": 8 or 10, for HEVC only", value);
				return FALSE;
			}
			if (h264->subsystem)
				IFCALL(h264->subsystem->Uninit, h264);
			h264->hevcBitDepth = value;
			if (h264_context_init(h264))
				return TRUE;
			WLog_Print(h264->log, WLOG_WARN, "no H264 subsystem %s %" PRIu32 "-bit HEVC %s",
			           h264->Compressor ? "encodes" : "decodes", value,
			           h264->hevc444 ? "4:4:4" : "4:2:0");
			return FALSE;
		}
		case H264_CONTEXT_OPTION_GPU_PICTURE:
		{
			if (h264->gpuPictureMode == value)
				return TRUE;
			if (h264->Compressor || (value > H264_GPU_PICTURE_CHECK))
			{
				WLog_Print(h264->log, WLOG_WARN, "GPU picture mode %" PRIu32 ": 0-2, decoder only",
				           value);
				return FALSE;
			}
			const BOOL wasOff = (h264->gpuPictureMode == H264_GPU_PICTURE_OFF);
			h264->gpuPictureMode = value;
			/* off, or ONLY <-> CHECK: from the next picture on, the decoder as it is (a new one
			 * would lose its reference pictures: the fallback mid-stream must not). On from off:
			 * the decoder is made again with room in its surface pool for the pictures held
			 * outside it (set before the stream starts) */
			if (!wasOff || (value == H264_GPU_PICTURE_OFF) || !h264->subsystem)
				return TRUE;
			IFCALL(h264->subsystem->Uninit, h264);
			return h264_context_init(h264);
		}
		case H264_CONTEXT_OPTION_QP_OFFSETS:
			if (!h264->Compressor)
				return FALSE;
			/* the encoder opens again at its next picture if it must (Kvazaar: the map goes in
			 * the parameter sets of the stream's first picture) */
			h264->qpOffsetsOn = (value != 0);
			h264->qpOffsetsSet = FALSE;
			return TRUE;
		default:
			WLog_Print(h264->log, WLOG_WARN, "Unknown H264_CONTEXT_OPTION[0x%08" PRIx32 "]",
			           option);
			return FALSE;
	}
}

UINT32 h264_context_get_option(H264_CONTEXT* h264, H264_CONTEXT_OPTION option)
{
	WINPR_ASSERT(h264);
	switch (option)
	{
		case H264_CONTEXT_OPTION_BITRATE:
			return h264->BitRate;
		case H264_CONTEXT_OPTION_FRAMERATE:
			return h264->FrameRate;
		case H264_CONTEXT_OPTION_RATECONTROL:
			return h264->RateControlMode;
		case H264_CONTEXT_OPTION_QP:
			return h264->QP;
		case H264_CONTEXT_OPTION_USAGETYPE:
			return h264->UsageType;
		case H264_CONTEXT_OPTION_HW_ACCEL:
			return h264->hwAccel;
		case H264_CONTEXT_OPTION_HEVC:
			return h264->hevc ? 1 : 0;
		case H264_CONTEXT_OPTION_HEVC444:
			return h264->hevc444 ? 1 : 0;
		case H264_CONTEXT_OPTION_HEVC_BIT_DEPTH:
			return h264->hevcBitDepth;
		case H264_CONTEXT_OPTION_DECODED_BIT_DEPTH:
			return h264->bitDepth;
		case H264_CONTEXT_OPTION_SOFTWARE_ENCODER:
			return h264->encoderSoftwareOnly ? 1 : 0;
		case H264_CONTEXT_OPTION_GPU_PICTURE:
			return h264->gpuPictureMode;
		case H264_CONTEXT_OPTION_QP_OFFSETS:
			return (h264->qpOffsetsOn && h264->qpOffsetsHonoured) ? 1 : 0;
		default:
			WLog_Print(h264->log, WLOG_WARN, "Unknown H264_CONTEXT_OPTION[0x%08" PRIx32 "]",
			           option);
			return 0;
	}
}

/* [codec][0]: decodes, [codec][1]: encodes. Each side is found the first time it is asked, on its
 * own: a client asks only which codecs it decodes, and making an encoder to answer would load an
 * encoder library for nothing (and log, from AV1's stub, that the build has none). */
static BOOL codecSupportStatus[33][2];
static INIT_ONCE codecSupportStatusOnce[2] = { INIT_ONCE_STATIC_INIT, INIT_ONCE_STATIC_INIT };
static BOOL codecSupportSide[2] = { FALSE, TRUE };

static size_t codecFlagToIndex(FreeRDP_CodecFlags codec)
{
	for (size_t index = 0; index < 32; index++)
	{
		const size_t mask = 1ull << index;
		if (codec == mask)
			return index;
	}
	return ARRAYSIZE(codecSupportStatus) - 1;
}

static void setCodecSupportStatus(FreeRDP_CodecFlags codec, BOOL encoder, BOOL supported)
{
	codecSupportStatus[codecFlagToIndex(codec)][encoder ? 1 : 0] = supported;
}

#if defined(WITH_GFX_AV1)
WINPR_ATTR_NODISCARD
static BOOL test_av1(BOOL Compressor, UINT32 flags)
{
#if !defined(WITH_LIBAOM) && !defined(WITH_DAV1D)
#if defined(WITH_AV1_VIDEOTOOLBOX)
	/* Apple's hardware alone (iOS): 4:2:0 8-bit, on the devices that have it */
	if (!Compressor)
	{
		size_t count = 0;
		char** list =
		    (flags == FREERDP_CODEC_AV1_I420) ? freerdp_av1_hardware_list(FALSE, &count) : nullptr;
		freerdp_av1_hardware_list_free(list, count);
		return count > 0;
	}
#else
	/* no AV1 library: av1.c's context is a stub that decodes nothing, though it is made */
	if (!Compressor)
		return FALSE;
#endif
#endif
#if !defined(WITH_LIBAOM)
	/* no encoder library: av1.c's encoder is a stub that fails, logging that as an ERROR; that the
	 * build has none is the answer, not an error */
	if (Compressor)
		return FALSE;
#endif
	const BOOL ten =
	    (flags == FREERDP_CODEC_AV1_I420_10BIT) || (flags == FREERDP_CODEC_AV1_I444_10BIT);
#if !defined(WITH_DAV1D)
	/* 10-bit pictures are converted from dav1d's; libaom's decoder here takes 8-bit only */
	if (ten && !Compressor)
		return FALSE;
#endif
	FREERDP_AV1_CONTEXT* av1 = freerdp_av1_context_new(Compressor);
	if (!av1)
		return FALSE;
	UINT32 profile = 0;
	if ((flags == FREERDP_CODEC_AV1_I444) || (flags == FREERDP_CODEC_AV1_I444_10BIT))
		profile = 1;
	BOOL decoder = TRUE;
	if (Compressor)
	{
		decoder = freerdp_av1_context_set_option(av1, FREERDP_AV1_CONTEXT_OPTION_PROFILE, profile);
		if (decoder && ten)
			decoder = freerdp_av1_context_set_option(av1, FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH, 10);
	}
	freerdp_av1_context_free(av1);
	return decoder;
}
#endif

#if defined(WITH_GFX_AV2)
WINPR_ATTR_NODISCARD
static BOOL test_av2(BOOL Compressor, UINT32 flags)
{
	/* The decoders: libavm decodes 4:2:0 and 4:4:4, dav2d 4:2:0 only (no AV2 4:4:4, profile 4,
	 * yet), and without either av2.c's context is a stub that decodes nothing, though it is made.
	 * A client offers what this says, so it must not say yes for what can't be decoded. */
	if (!Compressor)
	{
#if defined(WITH_LIBAVM)
		WINPR_UNUSED(flags);
#elif defined(WITH_DAV2D)
		if (flags == FREERDP_CODEC_AV2_I444)
			return FALSE;
#else
		WINPR_UNUSED(flags);
		return FALSE;
#endif
	}
	const BOOL ten =
	    (flags == FREERDP_CODEC_AV2_I420_10BIT) || (flags == FREERDP_CODEC_AV2_I444_10BIT);
#if !defined(WITH_LIBAVM)
	/* dav2d's 10-bit pictures are not proven here: only libavm's are */
	if (ten && !Compressor)
		return FALSE;
#endif
	FREERDP_AV2_CONTEXT* av2 = freerdp_av2_context_new(Compressor);
	if (!av2)
		return FALSE;
	UINT32 profile = 0;
	if ((flags == FREERDP_CODEC_AV2_I444) || (flags == FREERDP_CODEC_AV2_I444_10BIT))
		profile = 1;
	BOOL decoder = TRUE;
	if (Compressor)
	{
		decoder = freerdp_av2_context_set_option(av2, FREERDP_AV2_CONTEXT_OPTION_PROFILE, profile);
		if (decoder && ten)
			decoder = freerdp_av2_context_set_option(av2, FREERDP_AV2_CONTEXT_OPTION_BIT_DEPTH, 10);
	}
	freerdp_av2_context_free(av2);
	return decoder;
}
#endif

#if defined(WITH_GFX_AZURE)
WINPR_ATTR_NODISCARD
static BOOL test_hevc(BOOL Compressor, UINT32 flags)
{
	FREERDP_HEVC_CONTEXT* hevc = freerdp_hevc_context_new(Compressor);
	if (!hevc)
		return FALSE;

	const UINT32 profile =
	    ((flags == FREERDP_CODEC_HEVC_I444) || (flags == FREERDP_CODEC_HEVC_I444_10BIT)) ? 1 : 0;
	const UINT32 bitDepth =
	    ((flags == FREERDP_CODEC_HEVC_I420_10BIT) || (flags == FREERDP_CODEC_HEVC_I444_10BIT)) ? 10
	                                                                                           : 8;
	BOOL decoder =
	    freerdp_hevc_context_set_option(hevc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE, profile);
	if (decoder && (bitDepth != 8))
		decoder =
		    freerdp_hevc_context_set_option(hevc, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH, bitDepth);
	freerdp_hevc_context_free(hevc);
	return decoder;
}
#endif

static BOOL CALLBACK codec_support_status_init(WINPR_ATTR_UNUSED PINIT_ONCE once, PVOID param,
                                               WINPR_ATTR_UNUSED PVOID* context)
{
	WINPR_ASSERT(param);
	const BOOL encoder = *(const BOOL*)param;
	WLog_DBG(TAG, "codec check: which codecs this build %s", encoder ? "encodes" : "decodes");

	setCodecSupportStatus(FREERDP_CODEC_INTERLEAVED, encoder, TRUE);
	setCodecSupportStatus(FREERDP_CODEC_PLANAR, encoder, TRUE);
	setCodecSupportStatus(FREERDP_CODEC_NSCODEC, encoder, TRUE);
	setCodecSupportStatus(FREERDP_CODEC_REMOTEFX, encoder, TRUE);
	setCodecSupportStatus(FREERDP_CODEC_CLEARCODEC, encoder, TRUE);
	setCodecSupportStatus(FREERDP_CODEC_ALPHACODEC, encoder, TRUE);
	setCodecSupportStatus(FREERDP_CODEC_PROGRESSIVE, encoder, TRUE);

#if defined(WITH_GFX_H264)
	{
		/* an encoder as the server makes one, the GPU allowed (h264_context_new_hw) */
		H264_CONTEXT* h264 = h264_context_new_hw(encoder, encoder);
		const BOOL supported = h264 != nullptr;
		h264_context_free(h264);

		setCodecSupportStatus(FREERDP_CODEC_AVC420, encoder, supported);
		setCodecSupportStatus(FREERDP_CODEC_AVC444, encoder, supported);
	}
#endif
#if defined(WITH_GFX_AV1)
	setCodecSupportStatus(FREERDP_CODEC_AV1_I420, encoder,
	                      test_av1(encoder, FREERDP_CODEC_AV1_I420));
	setCodecSupportStatus(FREERDP_CODEC_AV1_I444, encoder,
	                      test_av1(encoder, FREERDP_CODEC_AV1_I444));
	setCodecSupportStatus(FREERDP_CODEC_AV1_I420_10BIT, encoder,
	                      test_av1(encoder, FREERDP_CODEC_AV1_I420_10BIT));
	setCodecSupportStatus(FREERDP_CODEC_AV1_I444_10BIT, encoder,
	                      test_av1(encoder, FREERDP_CODEC_AV1_I444_10BIT));
#endif
#if defined(WITH_GFX_AV2)
	setCodecSupportStatus(FREERDP_CODEC_AV2_I420, encoder,
	                      test_av2(encoder, FREERDP_CODEC_AV2_I420));
	setCodecSupportStatus(FREERDP_CODEC_AV2_I444, encoder,
	                      test_av2(encoder, FREERDP_CODEC_AV2_I444));
	setCodecSupportStatus(FREERDP_CODEC_AV2_I420_10BIT, encoder,
	                      test_av2(encoder, FREERDP_CODEC_AV2_I420_10BIT));
	setCodecSupportStatus(FREERDP_CODEC_AV2_I444_10BIT, encoder,
	                      test_av2(encoder, FREERDP_CODEC_AV2_I444_10BIT));
#endif
#if defined(WITH_GFX_AZURE)
	setCodecSupportStatus(FREERDP_CODEC_HEVC_I420, encoder,
	                      test_hevc(encoder, FREERDP_CODEC_HEVC_I420));
	setCodecSupportStatus(FREERDP_CODEC_HEVC_I444, encoder,
	                      test_hevc(encoder, FREERDP_CODEC_HEVC_I444));
	setCodecSupportStatus(FREERDP_CODEC_HEVC_I420_10BIT, encoder,
	                      test_hevc(encoder, FREERDP_CODEC_HEVC_I420_10BIT));
	setCodecSupportStatus(FREERDP_CODEC_HEVC_I444_10BIT, encoder,
	                      test_hevc(encoder, FREERDP_CODEC_HEVC_I444_10BIT));
#endif

	return TRUE;
}

BOOL freerdp_codec_supported(WINPR_ATTR_UNUSED rdpContext* context, FreeRDP_CodecFlags codec,
                             BOOL encoder)
{
	const size_t side = encoder ? 1 : 0;
	if (!InitOnceExecuteOnce(&codecSupportStatusOnce[side], codec_support_status_init,
	                         &codecSupportSide[side], nullptr))
		return FALSE;
	return codecSupportStatus[codecFlagToIndex(codec)][side];
}
