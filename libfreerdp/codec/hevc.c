/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC Bitmap Compression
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

#include <stdlib.h>

#include <winpr/string.h>

#include <freerdp/codec/hevc.h>
#include <freerdp/primitives.h>
#include <freerdp/log.h>
#include <freerdp/codec/region.h>
#include <freerdp/codec/h264.h>

#include "h264.h"
#if defined(WITH_HEVC_VAAPI_ENCODE)
#include "hevc_vaapi_enc.h"
#endif
#if defined(WITH_HEVC_MF_ENCODE)
#include "hevc_mf_enc.h"
#endif

#define TAG FREERDP_TAG("codec.hevc")

struct S_FREERDP_HEVC_CONTEXT
{
	BOOL Compressor;
	wLog* log;
	H264_CONTEXT* context;

	/* 10 bit encoding: the picture as 16 bit samples, kept from one frame to the next so that
	 * only the region that changed is converted again */
	BYTE* planes16[3];
	size_t size16[3];
	UINT32 width16;
	UINT32 height16;
	BOOL i444_16;
};

WINPR_ATTR_NODISCARD
static H264_CONTEXT_OPTION hevc2h264option(FREERDP_HEVC_CONTEXT_OPTION option)
{
	switch (option)
	{
		case FREERDP_HEVC_CONTEXT_OPTION_PROFILE:
			return H264_CONTEXT_OPTION_HEVC444;
		case FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL:
			return H264_CONTEXT_OPTION_RATECONTROL;
		case FREERDP_HEVC_CONTEXT_OPTION_BITRATE:
			return H264_CONTEXT_OPTION_BITRATE;
		case FREERDP_HEVC_CONTEXT_OPTION_USAGETYPE:
			return H264_CONTEXT_OPTION_USAGETYPE;
		case FREERDP_HEVC_CONTEXT_OPTION_HW_ACCEL:
			return H264_CONTEXT_OPTION_HW_ACCEL;
		case FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH:
			return H264_CONTEXT_OPTION_HEVC_BIT_DEPTH;
		case FREERDP_HEVC_CONTEXT_OPTION_QP:
			return H264_CONTEXT_OPTION_QP;
		case FREERDP_HEVC_CONTEXT_OPTION_DECODED_BIT_DEPTH:
			return H264_CONTEXT_OPTION_DECODED_BIT_DEPTH;
		case FREERDP_HEVC_CONTEXT_OPTION_SOFTWARE_ENCODER:
			return H264_CONTEXT_OPTION_SOFTWARE_ENCODER;
		case FREERDP_HEVC_CONTEXT_OPTION_GPU_PICTURE:
			return H264_CONTEXT_OPTION_GPU_PICTURE;
		case FREERDP_HEVC_CONTEXT_OPTION_QP_OFFSETS:
			return H264_CONTEXT_OPTION_QP_OFFSETS;
		default:
			return 0;
	}
}
BOOL freerdp_hevc_context_set_option(FREERDP_HEVC_CONTEXT* hevc, FREERDP_HEVC_CONTEXT_OPTION option,
                                     UINT32 value)
{
	WINPR_ASSERT(hevc);
	if (option == FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL)
	{
		/* The H.264 context encodes HEVC and knows VBR and CQP only, with values that are not
		 * ours (FREERDP_HEVC_CBR has the value of H264_RATECONTROL_CQP): VBR, and constant
		 * quality as CQP with FREERDP_HEVC_CONTEXT_OPTION_QP. */
		switch (value)
		{
			case FREERDP_HEVC_VBR:
				return h264_context_set_option(hevc->context, H264_CONTEXT_OPTION_RATECONTROL,
				                               H264_RATECONTROL_VBR);
			case FREERDP_HEVC_Q:
				return h264_context_set_option(hevc->context, H264_CONTEXT_OPTION_RATECONTROL,
				                               H264_RATECONTROL_CQP);
			default:
				WLog_Print(hevc->log, WLOG_WARN,
				           "HEVC rate control is FREERDP_HEVC_VBR or FREERDP_HEVC_Q, not %" PRIu32,
				           value);
				return FALSE;
		}
	}
	return h264_context_set_option(hevc->context, hevc2h264option(option), value);
}

UINT32 freerdp_hevc_context_get_option(FREERDP_HEVC_CONTEXT* hevc,
                                       FREERDP_HEVC_CONTEXT_OPTION option)
{
	WINPR_ASSERT(hevc);
	if (option == FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL)
		return (h264_context_get_option(hevc->context, H264_CONTEXT_OPTION_RATECONTROL) ==
		        H264_RATECONTROL_CQP)
		           ? FREERDP_HEVC_Q
		           : FREERDP_HEVC_VBR;
	return h264_context_get_option(hevc->context, hevc2h264option(option));
}

BOOL freerdp_hevc_context_set_qp_offsets(FREERDP_HEVC_CONTEXT* hevc, const INT8* offsets,
                                         UINT32 columns, UINT32 rows)
{
	WINPR_ASSERT(hevc);
	return h264_context_set_qp_offsets(hevc->context, offsets, columns, rows);
}

/* The region to convert again: the one that changed, widened to even rows and columns for 4:2:0
 * (two rows and columns share a chroma sample), or the whole picture when the size, the chroma
 * format or the planes are new. */
WINPR_ATTR_NODISCARD
static RECTANGLE_16 hevc_region16(const FREERDP_HEVC_CONTEXT* hevc, BOOL i444, UINT32 width,
                                  UINT32 height, const RECTANGLE_16* regionRect, BOOL whole)
{
	const RECTANGLE_16 full = { 0, 0, (UINT16)width, (UINT16)height };
	if (whole || !regionRect || (hevc->width16 != width) || (hevc->height16 != height) ||
	    (hevc->i444_16 != i444))
		return full;

	RECTANGLE_16 r = *regionRect;
	r.right = MIN(r.right, full.right);
	r.bottom = MIN(r.bottom, full.bottom);
	r.left = MIN(r.left, r.right);
	r.top = MIN(r.top, r.bottom);
	if (!i444)
	{
		r.left &= (UINT16)~1u;
		r.top &= (UINT16)~1u;
		r.right = (UINT16)MIN(full.right, (r.right + 1u) & ~1u);
		r.bottom = (UINT16)MIN(full.bottom, (r.bottom + 1u) & ~1u);
	}
	return r;
}

/* 10 bits: the samples straight from RGB, rounded once (RGBToI420P16_8u, RGBToI444P16_8u), then
 * the subsystem gets 16 bit words. The whole picture is encoded every time; the metablock names
 * the region the caller asked for. */
WINPR_ATTR_NODISCARD
static INT32 hevc_compress16(FREERDP_HEVC_CONTEXT* hevc, const BYTE* pSrcData, DWORD SrcFormat,
                             UINT32 nSrcStep, UINT32 nSrcWidth, UINT32 nSrcHeight,
                             const RECTANGLE_16* regionRect, BYTE** ppDstData, UINT32* pDstSize,
                             RDPGFX_H264_METABLOCK* meta)
{
	WINPR_ASSERT(hevc);
	H264_CONTEXT* h264 = hevc->context;
	WINPR_ASSERT(h264);

	if (!meta || (nSrcWidth == 0) || (nSrcHeight == 0) || (nSrcWidth > UINT16_MAX) ||
	    (nSrcHeight > UINT16_MAX))
		return -1;
	const primitives_t* p = primitives_get();
	if (!p)
		return -1;

	const BOOL i444 = h264->hevc444;
	const UINT32 cw = i444 ? nSrcWidth : (nSrcWidth + 1) / 2;
	const UINT32 ch = i444 ? nSrcHeight : (nSrcHeight + 1) / 2;
	const UINT32 stride[3] = { nSrcWidth * 2, cw * 2, cw * 2 };
	const size_t need[3] = { 1ull * stride[0] * nSrcHeight, 1ull * stride[1] * ch,
		                     1ull * stride[2] * ch };
	BOOL whole = !h264->firstLumaFrameDone;
	for (size_t x = 0; x < 3; x++)
	{
		if (hevc->size16[x] >= need[x])
			continue;
		BYTE* plane = realloc(hevc->planes16[x], need[x]);
		if (!plane)
			return -1;
		hevc->planes16[x] = plane;
		hevc->size16[x] = need[x];
		whole = TRUE;
	}

	const RECTANGLE_16 r = hevc_region16(hevc, i444, nSrcWidth, nSrcHeight, regionRect, whole);
	if ((r.right > r.left) && (r.bottom > r.top))
	{
		const size_t shift = i444 ? 0 : 1;
		const size_t bpp = FreeRDPGetBytesPerPixel(SrcFormat);
		BYTE* dst[3] = WINPR_C_ARRAY_INIT;
		for (size_t x = 0; x < 3; x++)
		{
			const size_t s = (x == 0) ? 0 : shift;
			dst[x] = &hevc->planes16[x][(1ull * r.top >> s) * stride[x] + (1ull * r.left >> s) * 2];
		}
		const prim_size_t roi = { (UINT32)(r.right - r.left), (UINT32)(r.bottom - r.top) };
		const fn_RGBToYUV16_8u_t convert = i444 ? p->RGBToI444P16_8u : p->RGBToI420P16_8u;
		if (!convert ||
		    (convert(&pSrcData[1ull * r.top * nSrcStep + 1ull * r.left * bpp], SrcFormat, nSrcStep,
		             dst, stride, h264->hevcBitDepth, &roi) != PRIMITIVES_SUCCESS))
			return -1;
	}
	hevc->width16 = nSrcWidth;
	hevc->height16 = nSrcHeight;
	hevc->i444_16 = i444;

	const RECTANGLE_16 full = { 0, 0, (UINT16)nSrcWidth, (UINT16)nSrcHeight };
	RECTANGLE_16* rect = malloc(sizeof(RECTANGLE_16));
	if (!rect)
		return -1;
	*rect = regionRect ? *regionRect : full;
	if (!allocate_h264_metablock(h264->QP, rect, meta, 1))
	{
		free_h264_metablock(meta);
		return -1;
	}

	const BYTE* planes[3] = { hevc->planes16[0], hevc->planes16[1], hevc->planes16[2] };
	BYTE* coded = nullptr;
	UINT32 codedSize = 0;
	if (h264_subsystem_compress(h264, planes, stride, &coded, &codedSize) < 0)
	{
		free_h264_metablock(meta);
		return -1;
	}
	h264->firstLumaFrameDone = TRUE;
	*ppDstData = coded;
	*pDstSize = codedSize;
	return 1;
}

INT32 freerdp_hevc_compress(FREERDP_HEVC_CONTEXT* hevc, const BYTE* pSrcData, DWORD SrcFormat,
                            UINT32 nSrcStep, UINT32 nSrcWidth, UINT32 nSrcHeight,
                            const RECTANGLE_16* regionRect, BYTE** ppDstData, UINT32* pDstSize,
                            RDPGFX_H264_METABLOCK* meta)
{
	WINPR_ASSERT(hevc);

	H264_CONTEXT* h264 = hevc->context;
	WINPR_ASSERT(h264);

	int rc = -1;
	BYTE* coded = nullptr;
	UINT32 codedSize = 0;

	if (!h264 || !h264->Compressor)
		return -1;

	if (!h264->subsystem->Compress)
		return -1;

	if (h264->hevcBitDepth > 8)
		return hevc_compress16(hevc, pSrcData, SrcFormat, nSrcStep, nSrcWidth, nSrcHeight,
		                       regionRect, ppDstData, pDstSize, meta);

	/* 4:2:0: the encoder takes half resolution chroma planes, the AVC420 conversion makes them */
	if (!h264->hevc444)
	{
		if ((nSrcWidth > UINT16_MAX) || (nSrcHeight > UINT16_MAX))
			return -1;
		const RECTANGLE_16 full = { 0, 0, (UINT16)nSrcWidth, (UINT16)nSrcHeight };
		return avc420_compress(h264, pSrcData, SrcFormat, nSrcStep, nSrcWidth, nSrcHeight,
		                       regionRect ? regionRect : &full, ppDstData, pDstSize, meta);
	}

	if (!avc420_ensure_buffer(h264, nSrcStep, nSrcWidth, nSrcHeight))
		return -1;

	if (!avc444_ensure_buffer(h264, nSrcHeight))
		return -1;

	prim_size_t roi = { .width = nSrcWidth, .height = nSrcHeight };

	const primitives_t* p = primitives_get();
	if (!p)
		return -1;

	/* every pixel its own chroma: RGBToYUV444_8u_P3AC4R is AVC444's conversion, which replaces
	 * the first chroma sample of each 2x2 block by the block's average for the main view */
	const pstatus_t res = p->RGBToI444_8u(pSrcData, SrcFormat, nSrcStep, h264->pYUV444Data,
	                                      h264->iYUV444Stride, &roi);
	if (res != 0)
		return -1;
	const BYTE* pcYUV444Data[3] = { h264->pYUV444Data[0], h264->pYUV444Data[1],
		                            h264->pYUV444Data[2] };

	if (!detect_changes(!h264->firstLumaFrameDone, h264->QP, regionRect, h264->pYUV444Data,
	                    h264->pOldYUV444Data, h264->iYUV444Stride, 0, meta))
		goto fail;
	if (h264_subsystem_compress(h264, pcYUV444Data, h264->iYUV444Stride, &coded, &codedSize) < 0)
		goto fail;
	h264->firstLumaFrameDone = TRUE;

	*ppDstData = coded;
	*pDstSize = codedSize;
	rc = 1;
fail:
	if (rc < 0)
		free_h264_metablock(meta);
	return rc;
}

INT32 freerdp_hevc_decompress(FREERDP_HEVC_CONTEXT* hevc, const BYTE* pSrcData, UINT32 SrcSize,
                              BYTE* pDstData, DWORD DstFormat, UINT32 nDstStep, UINT32 nDstWidth,
                              UINT32 nDstHeight, const RECTANGLE_16* regionRects,
                              UINT32 numRegionRect)
{
	WINPR_ASSERT(hevc);
	return h26X_decompress(hevc->context, pSrcData, SrcSize, pDstData, DstFormat, nDstStep,
	                       nDstWidth, nDstHeight, regionRects, numRegionRect);
}

BOOL freerdp_hevc_context_get_last_decode(const FREERDP_HEVC_CONTEXT* hevc,
                                          FREERDP_DECODE_RESULT* result)
{
	if (!hevc)
		return FALSE;
	return h264_context_get_last_decode(hevc->context, result);
}

BOOL freerdp_hevc_context_get_encode_info(const FREERDP_HEVC_CONTEXT* hevc,
                                          FREERDP_ENCODE_INFO* info)
{
	if (!hevc)
		return FALSE;
	return h264_context_get_encode_info(hevc->context, info);
}

FREERDP_GPU_PICTURE* freerdp_hevc_context_take_gpu_picture(FREERDP_HEVC_CONTEXT* hevc)
{
	return hevc ? h264_context_take_gpu_picture(hevc->context) : nullptr;
}

BOOL freerdp_hevc_context_reset(FREERDP_HEVC_CONTEXT* hevc, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(hevc);
	return h264_context_reset(hevc->context, width, height);
}

void freerdp_hevc_context_free(FREERDP_HEVC_CONTEXT* hevc)
{
	if (!hevc)
		return;

	h264_context_free(hevc->context);
	for (size_t x = 0; x < 3; x++)
		free(hevc->planes16[x]);
	free(hevc);
}

FREERDP_HEVC_CONTEXT* freerdp_hevc_context_new(BOOL Compressor)
{
	FREERDP_HEVC_CONTEXT* ctx = calloc(1, sizeof(FREERDP_HEVC_CONTEXT));
	if (!ctx)
		return nullptr;
	ctx->Compressor = Compressor;
	ctx->log = WLog_Get(TAG);
	/* 4:2:0 (FREERDP_HEVC_CONTEXT_OPTION_PROFILE 0) until the caller asks for 4:4:4: every HEVC
	 * subsystem does 4:2:0, not every one does 4:4:4 */
	ctx->context = h264_context_new_ex(Compressor, TRUE, FALSE);
	if (!ctx->context)
		goto fail;
	return ctx;

fail:
	freerdp_hevc_context_free(ctx);
	return nullptr;
}

void freerdp_hevc_hardware_list_free(char** list, size_t count)
{
	if (!list)
		return;
	for (size_t x = 0; x < count; x++)
		free(list[x]);
	free((void*)list);
}

char** freerdp_hevc_hardware_list(size_t* count)
{
	if (!count)
		return nullptr;
	*count = 0;
	char names[16][256] = WINPR_C_ARRAY_INIT;
	size_t n = 0;
	const char* api = "";
#if defined(WITH_HEVC_VAAPI_ENCODE)
	n = hevc_vaapi_enc_list(names, ARRAYSIZE(names));
	api = "VA-API";
#endif
	const char* apis[16] = WINPR_C_ARRAY_INIT;
#if defined(WITH_HEVC_D3D12VA_ENCODE)
	/* the thin path first, as the encoders' order */
	n = hevc_d3d12va_list(names, ARRAYSIZE(names));
	for (size_t x = 0; x < n; x++)
		apis[x] = "D3D12VA";
#endif
#if defined(WITH_HEVC_MF_ENCODE)
	{
		const size_t mf = hevc_mf_enc_list(HEVC_MF_ENC_HEVC, &names[n], ARRAYSIZE(names) - n);
		for (size_t x = n; x < n + mf; x++)
			apis[x] = "Media Foundation";
		n += mf;
	}
#endif
	char** list = calloc(n + 1, sizeof(char*));
	if (!list)
		return nullptr;
	for (size_t x = 0; x < n; x++)
	{
		size_t len = 0;
		if (winpr_asprintf(&list[x], &len, "%" PRIuz " %s %s (HEVC 4:2:0 encode)", x,
		                   apis[x] ? apis[x] : api, names[x]) < 0)
		{
			freerdp_hevc_hardware_list_free(list, x);
			return nullptr;
		}
	}
	*count = n;
	return list;
}
