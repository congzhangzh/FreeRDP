/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Optimized YUV/RGB conversion operations using AVX2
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

#include <winpr/sysinfo.h>

#include <freerdp/config.h>

#include <string.h>
#include <freerdp/types.h>
#include <freerdp/primitives.h>
#include <freerdp/log.h>

#include "prim_internal.h"
#include "prim_YUV.h"

#if defined(SSE_AVX_INTRINSICS_ENABLED)
#include <immintrin.h>

static primitives_t* generic = nullptr;

/* RGBToI444_8u: one Y, U and V sample per pixel, with the exact integer math of
 * RGB2Y/RGB2U/RGB2V (16 bit lanes are wide enough for every intermediate value),
 * so the result matches the generic routine byte for byte. Same method as the
 * SSE4.1 version, 32 pixels per step. */

/* a vpshufb mask that, in each 128 bit half, moves byte off of each of four 32 bit
 * pixels into the low byte of 16 bit lane first..first+3 of that half */
static inline __m256i avx2_I444_mask(size_t off, size_t first)
{
	BYTE m[16];
	memset(m, 0x80, sizeof(m));
	for (size_t x = 0; x < 4; x++)
		m[2 * (first + x)] = (BYTE)(4 * x + off);
	const __m128i half = _mm_loadu_si128((const __m128i*)m);
	return _mm256_broadcastsi128_si256(half);
}

/* Y, U and V of sixteen pixels given as 16 bit R, G and B lanes */
static inline void avx2_I444_YUV(__m256i r, __m256i g, __m256i b, __m256i* WINPR_RESTRICT y,
                                 __m256i* WINPR_RESTRICT u, __m256i* WINPR_RESTRICT v)
{
	const __m256i c128 = _mm256_set1_epi16(128);
	const __m256i c64 = _mm256_set1_epi16(64);

	/* (54 R + 183 G + 19 B + 128) >> 8: at most 65408, exact as unsigned 16 bit */
	__m256i t = _mm256_add_epi16(_mm256_mullo_epi16(r, _mm256_set1_epi16(54)),
	                             _mm256_mullo_epi16(g, _mm256_set1_epi16(183)));
	t = _mm256_add_epi16(t, _mm256_mullo_epi16(b, _mm256_set1_epi16(19)));
	*y = _mm256_srli_epi16(_mm256_add_epi16(t, c128), 8);

	/* ((128 B - (29 R + 99 G) + 128) >> 8) + 128: both terms are at most 32640, so + 128 could
	 * overflow; ((t >> 1) + 64) >> 7 is the same value (t + 129 is never a multiple of 256 when
	 * t is odd). 256 (pure blue) is clipped by the saturating pack. */
	t = _mm256_add_epi16(_mm256_mullo_epi16(r, _mm256_set1_epi16(29)),
	                     _mm256_mullo_epi16(g, _mm256_set1_epi16(99)));
	t = _mm256_sub_epi16(_mm256_slli_epi16(b, 7), t);
	*u = _mm256_add_epi16(_mm256_srai_epi16(_mm256_add_epi16(_mm256_srai_epi16(t, 1), c64), 7),
	                      c128);

	/* ((128 R - (116 G + 12 B) + 128) >> 8) + 128, as U */
	t = _mm256_add_epi16(_mm256_mullo_epi16(g, _mm256_set1_epi16(116)),
	                     _mm256_mullo_epi16(b, _mm256_set1_epi16(12)));
	t = _mm256_sub_epi16(_mm256_slli_epi16(r, 7), t);
	*v = _mm256_add_epi16(_mm256_srai_epi16(_mm256_add_epi16(_mm256_srai_epi16(t, 1), c64), 7),
	                      c128);
}

/* sixteen pixels from two loads of eight. vpshufb works within 128 bit halves, so
 * the 16 bit lanes hold pixels 0-3, 8-11 | 4-7, 12-15 */
static inline void avx2_I444_16px(const BYTE* WINPR_RESTRICT src, const __m256i masks[6],
                                  __m256i* WINPR_RESTRICT y, __m256i* WINPR_RESTRICT u,
                                  __m256i* WINPR_RESTRICT v)
{
	const __m256i p0 = _mm256_loadu_si256(WINPR_PACKED_ALIGN_CAST(const __m256i*, src));
	const __m256i p1 = _mm256_loadu_si256(WINPR_PACKED_ALIGN_CAST(const __m256i*, &src[32]));
	const __m256i r =
	    _mm256_or_si256(_mm256_shuffle_epi8(p0, masks[0]), _mm256_shuffle_epi8(p1, masks[1]));
	const __m256i g =
	    _mm256_or_si256(_mm256_shuffle_epi8(p0, masks[2]), _mm256_shuffle_epi8(p1, masks[3]));
	const __m256i b =
	    _mm256_or_si256(_mm256_shuffle_epi8(p0, masks[4]), _mm256_shuffle_epi8(p1, masks[5]));
	avx2_I444_YUV(r, g, b, y, u, v);
}

/* pack the 16 bit results of pixels 0-15 and 16-31 into 32 bytes in pixel order.
 * vpackuswb also works within halves; its four byte groups then hold pixels
 * 0-3, 8-11, 16-19, 24-27, 4-7, 12-15, 20-23, 28-31 */
static inline __m256i avx2_I444_pack(__m256i a, __m256i b)
{
	const __m256i order = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
	return _mm256_permutevar8x32_epi32(_mm256_packus_epi16(a, b), order);
}

static pstatus_t avx2_RGBToI444_32bpp(const BYTE* WINPR_RESTRICT pSrc, UINT32 srcStep,
                                      BYTE* WINPR_RESTRICT pDst[3], const UINT32 dstStep[3],
                                      const prim_size_t* WINPR_RESTRICT roi, size_t rOff,
                                      size_t gOff, size_t bOff)
{
	const __m256i masks[6] = { avx2_I444_mask(rOff, 0), avx2_I444_mask(rOff, 4),
		                       avx2_I444_mask(gOff, 0), avx2_I444_mask(gOff, 4),
		                       avx2_I444_mask(bOff, 0), avx2_I444_mask(bOff, 4) };
	const size_t width = roi->width;

	for (size_t row = 0; row < roi->height; row++)
	{
		const BYTE* src = &pSrc[row * srcStep];
		BYTE* yd = &pDst[0][row * dstStep[0]];
		BYTE* ud = &pDst[1][row * dstStep[1]];
		BYTE* vd = &pDst[2][row * dstStep[2]];

		size_t x = 0;
		for (; x + 32 <= width; x += 32)
		{
			__m256i y0 = _mm256_setzero_si256();
			__m256i u0 = _mm256_setzero_si256();
			__m256i v0 = _mm256_setzero_si256();
			__m256i y1 = _mm256_setzero_si256();
			__m256i u1 = _mm256_setzero_si256();
			__m256i v1 = _mm256_setzero_si256();
			avx2_I444_16px(&src[4 * x], masks, &y0, &u0, &v0);
			avx2_I444_16px(&src[4 * x + 64], masks, &y1, &u1, &v1);

			__m256i* cyd = WINPR_PACKED_ALIGN_CAST(__m256i*, &yd[x]);
			__m256i* cud = WINPR_PACKED_ALIGN_CAST(__m256i*, &ud[x]);
			__m256i* cvd = WINPR_PACKED_ALIGN_CAST(__m256i*, &vd[x]);
			_mm256_storeu_si256(cyd, avx2_I444_pack(y0, y1));
			_mm256_storeu_si256(cud, avx2_I444_pack(u0, u1));
			_mm256_storeu_si256(cvd, avx2_I444_pack(v0, v1));
		}

		for (; x < width; x++)
		{
			const BYTE* px = &src[4 * x];
			const BYTE R = px[rOff];
			const BYTE G = px[gOff];
			const BYTE B = px[bOff];
			yd[x] = RGB2Y(R, G, B);
			ud[x] = RGB2U(R, G, B);
			vd[x] = RGB2V(R, G, B);
		}
	}

	return PRIMITIVES_SUCCESS;
}

static pstatus_t avx2_RGBToI444_8u(const BYTE* WINPR_RESTRICT pSrc, UINT32 SrcFormat,
                                   const UINT32 srcStep, BYTE* WINPR_RESTRICT pDst[3],
                                   const UINT32 dstStep[3], const prim_size_t* WINPR_RESTRICT roi)
{
	/* byte offsets of R, G and B in memory, as in general_RGBToI444_8u */
	switch (SrcFormat)
	{
		case PIXEL_FORMAT_BGRA32:
		case PIXEL_FORMAT_BGRX32:
			return avx2_RGBToI444_32bpp(pSrc, srcStep, pDst, dstStep, roi, 2, 1, 0);
		case PIXEL_FORMAT_RGBA32:
		case PIXEL_FORMAT_RGBX32:
			return avx2_RGBToI444_32bpp(pSrc, srcStep, pDst, dstStep, roi, 0, 1, 2);
		case PIXEL_FORMAT_ARGB32:
		case PIXEL_FORMAT_XRGB32:
			return avx2_RGBToI444_32bpp(pSrc, srcStep, pDst, dstStep, roi, 1, 2, 3);
		case PIXEL_FORMAT_ABGR32:
		case PIXEL_FORMAT_XBGR32:
			return avx2_RGBToI444_32bpp(pSrc, srcStep, pDst, dstStep, roi, 3, 2, 1);
		default:
			return generic->RGBToI444_8u(pSrc, SrcFormat, srcStep, pDst, dstStep, roi);
	}
}

/* RGBToI420P16_8u / RGBToI444P16_8u (HEVC's 10-bit frames): the exact integer math of
 * general_RGBToYUV16_8u, its weights (primitives_rgb16_coeffs, 24 fraction bits) times the 8-bit
 * colours in 64-bit lanes (vpmuldq), so every sample is the C one. Each total is positive for these
 * BT.709 weights (the chroma offset outweighs the most negative sum), so the C code's clamp at 0
 * never acts and a logical shift is its division: 24 bits for a pixel, 26 for a 2x2 block. The
 * weights fit 32 bits up to 12-bit samples; above that, other pixel formats, and the right and
 * bottom strips this does not cover in whole 8 pixel steps go to the C function. */
typedef struct
{
	__m256i k[9];  /* Y from R, G, B, then U, then V */
	__m256i round; /* a pixel: half of 2^24 */
	__m256i chroma1; /* the chroma offset of a pixel, and its rounding */
	__m256i chroma4; /* of a 2x2 block */
	__m256i max;   /* the largest sample, in each 32 bit element */
} avx2_rgb16;

static BOOL avx2_rgb16_init(UINT32 bitDepth, avx2_rgb16* c)
{
	INT64 k[9] = { 0 };
	INT64 half = 0;
	INT64 max = 0;
	if ((bitDepth > 12) || !primitives_rgb16_coeffs(bitDepth, k, &half, &max))
		return FALSE;
	for (size_t x = 0; x < 9; x++)
	{
		if ((k[x] > INT32_MAX) || (k[x] < INT32_MIN))
			return FALSE;
		c->k[x] = _mm256_set1_epi64x(k[x]);
	}
	const INT64 one1 = 1LL << PRIM_YUV16_SHIFT;
	const INT64 one4 = 4LL << PRIM_YUV16_SHIFT;
	c->round = _mm256_set1_epi64x(one1 / 2);
	c->chroma1 = _mm256_set1_epi64x(half * one1 + one1 / 2);
	c->chroma4 = _mm256_set1_epi64x(half * one4 + one4 / 2);
	c->max = _mm256_set1_epi32((int)max);
	return TRUE;
}

/* kr * r + kg * g + kb * b + add, each in a 64 bit lane (the colours in the low 32 bits) */
static inline __m256i avx2_rgb16_dot(__m256i r, __m256i g, __m256i b, const __m256i* k,
                                     __m256i add)
{
	const __m256i a = _mm256_add_epi64(_mm256_mul_epi32(r, k[0]), _mm256_mul_epi32(g, k[1]));
	return _mm256_add_epi64(a, _mm256_add_epi64(_mm256_mul_epi32(b, k[2]), add));
}

/* four totals to four samples: shifted, clipped to max, in the low 128 bits as 32 bit values */
static inline __m128i avx2_rgb16_samples(__m256i total, __m128i shift, __m256i max)
{
	const __m256i v = _mm256_min_epi32(_mm256_srl_epi64(total, shift), max);
	const __m256i even = _mm256_permutevar8x32_epi32(v, _mm256_setr_epi32(0, 2, 4, 6, 1, 3, 5, 7));
	return _mm256_castsi256_si128(even);
}

/* the 4 colours of one channel of 4 pixels (16 bytes) at byte offset off, as 64 bit lanes */
static inline __m256i avx2_rgb16_channel(__m128i px, int off)
{
	const __m128i mask = _mm_setr_epi8((char)off, (char)(off + 4), (char)(off + 8), (char)(off + 12),
	                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
	return _mm256_cvtepu8_epi64(_mm_shuffle_epi8(px, mask));
}

/* the 8 colours of one channel of 8 pixels, as 16 bit values */
static inline __m128i avx2_rgb16_channel8(__m128i lo, __m128i hi, int off)
{
	const __m128i mask = _mm_setr_epi8((char)off, (char)(off + 4), (char)(off + 8), (char)(off + 12),
	                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
	return _mm_cvtepu8_epi16(_mm_unpacklo_epi32(_mm_shuffle_epi8(lo, mask), _mm_shuffle_epi8(hi, mask)));
}

static pstatus_t avx2_RGBToYUV16_8u(const BYTE* WINPR_RESTRICT pSrc, UINT32 SrcFormat,
                                    UINT32 srcStep, BYTE* WINPR_RESTRICT pDst[3],
                                    const UINT32 dstStep[3], UINT32 bitDepth,
                                    const prim_size_t* WINPR_RESTRICT roi, UINT32 chromaShift)
{
	fn_RGBToYUV16_8u_t c = chromaShift ? generic->RGBToI420P16_8u : generic->RGBToI444P16_8u;
	avx2_rgb16 k;
	if (!pSrc || !pDst || !dstStep || !roi || !avx2_rgb16_init(bitDepth, &k))
		return c(pSrc, SrcFormat, srcStep, pDst, dstStep, bitDepth, roi);
	int ro = 0;
	int go = 0;
	int bo = 0;
	switch (SrcFormat)
	{
		case PIXEL_FORMAT_BGRA32:
		case PIXEL_FORMAT_BGRX32:
			ro = 2;
			go = 1;
			bo = 0;
			break;
		default:
			return c(pSrc, SrcFormat, srcStep, pDst, dstStep, bitDepth, roi);
	}

	const UINT32 width = roi->width & ~7u;           /* whole 8 pixel steps */
	const UINT32 rows = roi->height & ~chromaShift; /* whole 2 row blocks for 4:2:0 */
	const __m128i shift1 = _mm_cvtsi32_si128(PRIM_YUV16_SHIFT);
	const __m128i shift4 = _mm_cvtsi32_si128(PRIM_YUV16_SHIFT + 2);

	for (UINT32 y = 0; (width > 0) && (y < rows); y++)
	{
		const BYTE* src = &pSrc[1ull * y * srcStep];
		UINT16* pY = (UINT16*)&pDst[0][1ull * y * dstStep[0]];
		UINT16* pU = (UINT16*)&pDst[1][1ull * (y >> chromaShift) * dstStep[1]];
		UINT16* pV = (UINT16*)&pDst[2][1ull * (y >> chromaShift) * dstStep[2]];
		for (UINT32 x = 0; x < width; x += 8)
		{
			const __m128i lo = _mm_loadu_si128((const __m128i*)&src[4ull * x]);
			const __m128i hi = _mm_loadu_si128((const __m128i*)&src[4ull * x + 16]);
			const __m256i r0 = avx2_rgb16_channel(lo, ro);
			const __m256i g0 = avx2_rgb16_channel(lo, go);
			const __m256i b0 = avx2_rgb16_channel(lo, bo);
			const __m256i r1 = avx2_rgb16_channel(hi, ro);
			const __m256i g1 = avx2_rgb16_channel(hi, go);
			const __m256i b1 = avx2_rgb16_channel(hi, bo);
			const __m128i y0 = avx2_rgb16_samples(avx2_rgb16_dot(r0, g0, b0, &k.k[0], k.round), shift1, k.max);
			const __m128i y1 = avx2_rgb16_samples(avx2_rgb16_dot(r1, g1, b1, &k.k[0], k.round), shift1, k.max);
			_mm_storeu_si128((__m128i*)&pY[x], _mm_packus_epi32(y0, y1));
			if (chromaShift == 0)
			{
				const __m128i u0 = avx2_rgb16_samples(avx2_rgb16_dot(r0, g0, b0, &k.k[3], k.chroma1), shift1, k.max);
				const __m128i u1 = avx2_rgb16_samples(avx2_rgb16_dot(r1, g1, b1, &k.k[3], k.chroma1), shift1, k.max);
				const __m128i v0 = avx2_rgb16_samples(avx2_rgb16_dot(r0, g0, b0, &k.k[6], k.chroma1), shift1, k.max);
				const __m128i v1 = avx2_rgb16_samples(avx2_rgb16_dot(r1, g1, b1, &k.k[6], k.chroma1), shift1, k.max);
				_mm_storeu_si128((__m128i*)&pU[x], _mm_packus_epi32(u0, u1));
				_mm_storeu_si128((__m128i*)&pV[x], _mm_packus_epi32(v0, v1));
			}
			else if ((y & 1) == 1)
			{
				/* the 2x2 blocks of this row and the one above: each channel summed in 16 bits
				 * (at most 4 x 255), then in 64 bit lanes */
				const BYTE* up = &pSrc[1ull * (y - 1) * srcStep];
				const __m128i ulo = _mm_loadu_si128((const __m128i*)&up[4ull * x]);
				const __m128i uhi = _mm_loadu_si128((const __m128i*)&up[4ull * x + 16]);
				const __m128i rs = _mm_add_epi16(avx2_rgb16_channel8(lo, hi, ro), avx2_rgb16_channel8(ulo, uhi, ro));
				const __m128i gs = _mm_add_epi16(avx2_rgb16_channel8(lo, hi, go), avx2_rgb16_channel8(ulo, uhi, go));
				const __m128i bs = _mm_add_epi16(avx2_rgb16_channel8(lo, hi, bo), avx2_rgb16_channel8(ulo, uhi, bo));
				const __m256i r4 = _mm256_cvtepu16_epi64(_mm_hadd_epi16(rs, rs));
				const __m256i g4 = _mm256_cvtepu16_epi64(_mm_hadd_epi16(gs, gs));
				const __m256i b4 = _mm256_cvtepu16_epi64(_mm_hadd_epi16(bs, bs));
				const __m128i u = avx2_rgb16_samples(avx2_rgb16_dot(r4, g4, b4, &k.k[3], k.chroma4), shift4, k.max);
				const __m128i v = avx2_rgb16_samples(avx2_rgb16_dot(r4, g4, b4, &k.k[6], k.chroma4), shift4, k.max);
				_mm_storel_epi64((__m128i*)&pU[x / 2], _mm_packus_epi32(u, u));
				_mm_storel_epi64((__m128i*)&pV[x / 2], _mm_packus_epi32(v, v));
			}
		}
	}

	/* the rest through the C function, which gives these strips the samples it gives a whole
	 * picture: the right strip from a whole block's column, the bottom row of an odd 4:2:0 height */
	if (width < roi->width)
	{
		const prim_size_t rest = { roi->width - width, roi->height };
		BYTE* dst[3] = { &pDst[0][2ull * width], &pDst[1][2ull * (width >> chromaShift)],
			             &pDst[2][2ull * (width >> chromaShift)] };
		const pstatus_t rc = c(&pSrc[4ull * width], SrcFormat, srcStep, dst, dstStep, bitDepth, &rest);
		if (rc != PRIMITIVES_SUCCESS)
			return rc;
	}
	if ((rows < roi->height) && (width > 0))
	{
		const UINT32 y = rows;
		const prim_size_t rest = { width, roi->height - rows };
		BYTE* dst[3] = { &pDst[0][1ull * y * dstStep[0]], &pDst[1][1ull * (y >> chromaShift) * dstStep[1]],
			             &pDst[2][1ull * (y >> chromaShift) * dstStep[2]] };
		return c(&pSrc[1ull * y * srcStep], SrcFormat, srcStep, dst, dstStep, bitDepth, &rest);
	}
	return PRIMITIVES_SUCCESS;
}

static pstatus_t avx2_RGBToI420P16_8u(const BYTE* WINPR_RESTRICT pSrc, UINT32 SrcFormat,
                                      UINT32 srcStep, BYTE* WINPR_RESTRICT pDst[3],
                                      const UINT32 dstStep[3], UINT32 bitDepth,
                                      const prim_size_t* WINPR_RESTRICT roi)
{
	return avx2_RGBToYUV16_8u(pSrc, SrcFormat, srcStep, pDst, dstStep, bitDepth, roi, 1);
}

static pstatus_t avx2_RGBToI444P16_8u(const BYTE* WINPR_RESTRICT pSrc, UINT32 SrcFormat,
                                      UINT32 srcStep, BYTE* WINPR_RESTRICT pDst[3],
                                      const UINT32 dstStep[3], UINT32 bitDepth,
                                      const prim_size_t* WINPR_RESTRICT roi)
{
	return avx2_RGBToYUV16_8u(pSrc, SrcFormat, srcStep, pDst, dstStep, bitDepth, roi, 0);
}
#endif

void primitives_init_YUV_avx2_int(primitives_t* WINPR_RESTRICT prims)
{
#if defined(SSE_AVX_INTRINSICS_ENABLED)
	generic = primitives_get_generic();

	WLog_VRB(PRIM_TAG, "AVX2 optimizations");
	prims->RGBToI444_8u = avx2_RGBToI444_8u;
	prims->RGBToI420P16_8u = avx2_RGBToI420P16_8u;
	prims->RGBToI444P16_8u = avx2_RGBToI444P16_8u;
#else
	WLog_VRB(PRIM_TAG, "undefined WITH_SIMD or WITH_AVX2 or AVX2 intrinsics not available");
	WINPR_UNUSED(prims);
#endif
}
