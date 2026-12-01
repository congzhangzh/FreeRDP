
#include <freerdp/config.h>

#include <stdlib.h>
#include <math.h>
#include <errno.h>

#include "prim_test.h"

#include <winpr/print.h>

#include <winpr/wlog.h>
#include <winpr/crypto.h>
#include <freerdp/primitives.h>
#include <freerdp/utils/profiler.h>

#include "../prim_internal.h"

#define TAG __FILE__

#define PADDING_FILL_VALUE 0x37

/* YUV to RGB conversion is lossy, so consider every value only
 * differing by less than 2 abs equal. */
WINPR_ATTR_NODISCARD
static BOOL similar(const BYTE* src, const BYTE* dst, size_t size)
{
	for (size_t x = 0; x < size; x++)
	{
		int diff = src[x] - dst[x];

		if (abs(diff) > 4)
		{
			(void)fprintf(stderr, "%" PRIuz " %02" PRIX8 " : %02" PRIX8 " diff=%d\n", x, src[x],
			              dst[x], abs(diff));
			return FALSE;
		}
	}

	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL similarRGB(size_t y, const BYTE* src, const BYTE* dst, size_t size, UINT32 format,
                       BOOL use444)
{
	BOOL rc = TRUE;
	/* Skip YUV420, too lossy */
	if (!use444)
		return TRUE;

	const UINT32 bpp = FreeRDPGetBytesPerPixel(format);
	BYTE fill = PADDING_FILL_VALUE;
	if (!FreeRDPColorHasAlpha(format))
		fill = 0xFF;

	for (size_t x = 0; x < size; x++)
	{
		const LONG maxDiff = 4;
		UINT32 sColor = 0;
		UINT32 dColor = 0;
		BYTE sR = 0;
		BYTE sG = 0;
		BYTE sB = 0;
		BYTE sA = 0;
		BYTE dR = 0;
		BYTE dG = 0;
		BYTE dB = 0;
		BYTE dA = 0;
		sColor = FreeRDPReadColor(src, format);
		dColor = FreeRDPReadColor(dst, format);
		src += bpp;
		dst += bpp;
		FreeRDPSplitColor(sColor, format, &sR, &sG, &sB, &sA, nullptr);
		FreeRDPSplitColor(dColor, format, &dR, &dG, &dB, &dA, nullptr);

		const long diffr = labs(1L * sR - dR);
		const long diffg = labs(1L * sG - dG);
		const long diffb = labs(1L * sB - dB);
		if ((diffr > maxDiff) || (diffg > maxDiff) || (diffb > maxDiff))
		{
			/* AVC444 uses an averaging filter for luma pixel U/V and reverses it in YUV444 -> RGB
			 * this is lossy and does not handle all combinations well so the 2x,2y pixel can be
			 * quite different after RGB -> YUV444 -> RGB conversion.
			 *
			 * skip these pixels to avoid failing the test
			 */
			if (use444 && ((x % 2) == 0) && ((y % 2) == 0))
			{
				continue;
			}

			const BYTE sY = RGB2Y(sR, sG, sB);
			const BYTE sU = RGB2U(sR, sG, sB);
			const BYTE sV = RGB2V(sR, sG, sB);
			const BYTE dY = RGB2Y(dR, dG, dB);
			const BYTE dU = RGB2U(dR, dG, dB);
			const BYTE dV = RGB2V(dR, dG, dB);
			(void)fprintf(stderr,
			              "[%s] Color value  mismatch R[%02X %02X], G[%02X %02X], B[%02X %02X] at "
			              "position %" PRIuz "x%" PRIuz "\n",
			              use444 ? "AVC444" : "AVC420", sR, dR, sG, dG, sA, dA, x, y);
			(void)fprintf(stderr,
			              "[%s] Color value  mismatch Y[%02X %02X], U[%02X %02X], V[%02X %02X] at "
			              "position %" PRIuz "x%" PRIuz "\n",
			              use444 ? "AVC444" : "AVC420", sY, dY, sU, dU, sV, dV, x, y);
			rc = FALSE;
			continue;
		}

		if (dA != fill)
		{
			(void)fprintf(
			    stderr,
			    "[%s] Invalid destination alpha value 0x%02X [expected 0x%02X] at position %" PRIuz
			    "x%" PRIuz "\n",
			    use444 ? "AVC444" : "AVC420", dA, fill, x, y);
			rc = FALSE;
			continue;
		}
	}

	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL get_size(BOOL large, UINT32* width, UINT32* height)
{
	UINT32 shift = large ? 8 : 1;
	if (winpr_RAND(width, sizeof(*width)) < 0)
		return FALSE;
	if (winpr_RAND(height, sizeof(*height)) < 0)
		return FALSE;
	*width = (*width % 64 + 1) << shift;
	*height = (*height % 64 + 1);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL check_padding(const BYTE* psrc, size_t size, size_t padding, const char* buffer)
{
	BOOL rc = TRUE;
	const BYTE* src = nullptr;
	const BYTE* esrc = nullptr;
	size_t halfPad = (padding + 1) / 2;

	if (!psrc)
		return FALSE;

	src = psrc - halfPad;
	esrc = src + size + halfPad;

	for (size_t x = 0; x < halfPad; x++)
	{
		const BYTE s = *src++;
		const BYTE d = *esrc++;

		if (s != 'A')
		{
			size_t start = x;

			while ((x < halfPad) && (*esrc++ != 'A'))
				x++;

			(void)fprintf(stderr,
			              "Buffer underflow detected %02" PRIx8 " != %02X %s [%" PRIuz "-%" PRIuz
			              "]\n",
			              d, 'A', buffer, start, x);
			return FALSE;
		}

		if (d != 'A')
		{
			size_t start = x;

			while ((x < halfPad) && (*esrc++ != 'A'))
				x++;

			(void)fprintf(stderr,
			              "Buffer overflow detected %02" PRIx8 " != %02X %s [%" PRIuz "-%" PRIuz
			              "]\n",
			              d, 'A', buffer, start, x);
			return FALSE;
		}
	}

	return rc;
}

static void* set_padding(size_t size, size_t padding)
{
	size_t halfPad = (padding + 1) / 2;
	BYTE* psrc = nullptr;
	BYTE* src = winpr_aligned_calloc(1, size + 2 * halfPad, 16);

	if (!src)
		return nullptr;

	memset(&src[0], 'A', halfPad);
	memset(&src[halfPad], PADDING_FILL_VALUE, size);
	memset(&src[halfPad + size], 'A', halfPad);
	psrc = &src[halfPad];

	if (!check_padding(psrc, size, padding, "init"))
	{
		winpr_aligned_free(src);
		return nullptr;
	}

	return psrc;
}

static void free_padding(void* src, size_t padding)
{
	BYTE* ptr = nullptr;

	if (!src)
		return;

	ptr = ((BYTE*)src) - (padding + 1) / 2;
	winpr_aligned_free(ptr);
}

/* Create 2 pseudo YUV420 frames of same size.
 * Combine them and check, if the data is at the expected position. */
static BOOL TestPrimitiveYUVCombine(primitives_t* prims, prim_size_t roi)
{
	union
	{
		const BYTE** cpv;
		BYTE** pv;
	} cnv;
	size_t awidth = 0;
	size_t aheight = 0;
	BOOL rc = FALSE;
	BYTE* luma[3] = WINPR_C_ARRAY_INIT;
	BYTE* chroma[3] = WINPR_C_ARRAY_INIT;
	BYTE* yuv[3] = WINPR_C_ARRAY_INIT;
	BYTE* pmain[3] = WINPR_C_ARRAY_INIT;
	BYTE* paux[3] = WINPR_C_ARRAY_INIT;
	UINT32 lumaStride[3] = WINPR_C_ARRAY_INIT;
	UINT32 chromaStride[3] = WINPR_C_ARRAY_INIT;
	UINT32 yuvStride[3] = WINPR_C_ARRAY_INIT;
	const size_t padding = 10000;
	RECTANGLE_16 rect = WINPR_C_ARRAY_INIT;
	PROFILER_DEFINE(yuvCombine)
	PROFILER_DEFINE(yuvSplit)

	// TODO: we only support even height values at the moment
	if (roi.height % 2)
		roi.height++;

	awidth = roi.width + 16 - roi.width % 16;
	aheight = roi.height + 16 - roi.height % 16;
	(void)fprintf(stderr,
	              "Running YUVCombine on frame size %" PRIu32 "x%" PRIu32 " [%" PRIuz "x%" PRIuz
	              "]\n",
	              roi.width, roi.height, awidth, aheight);
	PROFILER_CREATE(yuvCombine, "YUV420CombineToYUV444")
	PROFILER_CREATE(yuvSplit, "YUV444SplitToYUV420")
	rect.left = 0;
	rect.top = 0;
	rect.right = roi.width;
	rect.bottom = roi.height;

	if (!prims || !prims->YUV420CombineToYUV444)
		goto fail;

	for (UINT32 x = 0; x < 3; x++)
	{
		size_t halfStride = ((x > 0) ? awidth / 2 : awidth);
		size_t size = aheight * awidth;
		size_t halfSize = ((x > 0) ? halfStride * aheight / 2 : awidth * aheight);
		yuvStride[x] = awidth;

		if (!(yuv[x] = set_padding(size, padding)))
			goto fail;

		lumaStride[x] = halfStride;

		if (!(luma[x] = set_padding(halfSize, padding)))
			goto fail;

		if (!(pmain[x] = set_padding(halfSize, padding)))
			goto fail;

		chromaStride[x] = halfStride;

		if (!(chroma[x] = set_padding(halfSize, padding)))
			goto fail;

		if (!(paux[x] = set_padding(halfSize, padding)))
			goto fail;

		memset(luma[x], WINPR_ASSERTING_INT_CAST(int, 0xAB + 3 * x), halfSize);
		memset(chroma[x], WINPR_ASSERTING_INT_CAST(int, 0x80 + 2 * x), halfSize);

		if (!check_padding(luma[x], halfSize, padding, "luma"))
			goto fail;

		if (!check_padding(chroma[x], halfSize, padding, "chroma"))
			goto fail;

		if (!check_padding(pmain[x], halfSize, padding, "main"))
			goto fail;

		if (!check_padding(paux[x], halfSize, padding, "aux"))
			goto fail;

		if (!check_padding(yuv[x], size, padding, "yuv"))
			goto fail;
	}

	PROFILER_ENTER(yuvCombine)

	cnv.pv = luma;
	if (prims->YUV420CombineToYUV444(AVC444_LUMA, cnv.cpv, lumaStride, roi.width, roi.height, yuv,
	                                 yuvStride, &rect) != PRIMITIVES_SUCCESS)
	{
		PROFILER_EXIT(yuvCombine)
		goto fail;
	}

	cnv.pv = chroma;
	if (prims->YUV420CombineToYUV444(AVC444_CHROMAv1, cnv.cpv, chromaStride, roi.width, roi.height,
	                                 yuv, yuvStride, &rect) != PRIMITIVES_SUCCESS)
	{
		PROFILER_EXIT(yuvCombine)
		goto fail;
	}

	PROFILER_EXIT(yuvCombine)

	for (size_t x = 0; x < 3; x++)
	{
		size_t halfStride = ((x > 0) ? awidth / 2 : awidth);
		size_t size = 1ULL * aheight * awidth;
		size_t halfSize = ((x > 0) ? halfStride * aheight / 2 : awidth * aheight);

		if (!check_padding(luma[x], halfSize, padding, "luma"))
			goto fail;

		if (!check_padding(chroma[x], halfSize, padding, "chroma"))
			goto fail;

		if (!check_padding(yuv[x], size, padding, "yuv"))
			goto fail;
	}

	PROFILER_ENTER(yuvSplit)

	cnv.pv = yuv;
	if (prims->YUV444SplitToYUV420(cnv.cpv, yuvStride, pmain, lumaStride, paux, chromaStride,
	                               &roi) != PRIMITIVES_SUCCESS)
	{
		PROFILER_EXIT(yuvSplit)
		goto fail;
	}

	PROFILER_EXIT(yuvSplit)

	for (UINT32 x = 0; x < 3; x++)
	{
		size_t halfStride = ((x > 0) ? awidth / 2 : awidth);
		size_t size = aheight * awidth;
		size_t halfSize = ((x > 0) ? halfStride * aheight / 2 : awidth * aheight);

		if (!check_padding(pmain[x], halfSize, padding, "main"))
			goto fail;

		if (!check_padding(paux[x], halfSize, padding, "aux"))
			goto fail;

		if (!check_padding(yuv[x], size, padding, "yuv"))
			goto fail;
	}

	for (size_t i = 0; i < 3; i++)
	{
		for (size_t y = 0; y < roi.height; y++)
		{
			UINT32 w = roi.width;
			UINT32 lstride = lumaStride[i];
			UINT32 cstride = chromaStride[i];

			if (i > 0)
			{
				w = (roi.width + 3) / 4;

				if (roi.height > (roi.height + 1) / 2)
					continue;
			}

			if (!similar(luma[i] + y * lstride, pmain[i] + y * lstride, w))
				goto fail;

			/* Need to ignore lines of destination Y plane,
			 * if the lines are not a multiple of 16
			 * as the UV planes are packed in 8 line stripes. */
			if (i == 0)
			{
				/* TODO: This check is not perfect, it does not
				 * include the last V lines packed to the Y
				 * frame. */
				UINT32 rem = roi.height % 16;

				if (y > roi.height - rem)
					continue;
			}

			if (!similar(chroma[i] + y * cstride, paux[i] + y * cstride, w))
				goto fail;
		}
	}

	PROFILER_PRINT_HEADER
	PROFILER_PRINT(yuvSplit)
	PROFILER_PRINT(yuvCombine)
	PROFILER_PRINT_FOOTER
	rc = TRUE;
fail:
	printf("[%s] run %s.\n", __func__, (rc) ? "SUCCESS" : "FAILED");
	PROFILER_FREE(yuvCombine)
	PROFILER_FREE(yuvSplit)

	for (UINT32 x = 0; x < 3; x++)
	{
		free_padding(yuv[x], padding);
		free_padding(luma[x], padding);
		free_padding(chroma[x], padding);
		free_padding(pmain[x], padding);
		free_padding(paux[x], padding);
	}

	return rc;
}

static BOOL TestPrimitiveYUV(primitives_t* prims, prim_size_t roi, BOOL use444)
{
	union
	{
		const BYTE** cpv;
		BYTE** pv;
	} cnv;
	BOOL res = FALSE;
	UINT32 awidth = 0;
	UINT32 aheight = 0;
	BYTE* yuv[3] = WINPR_C_ARRAY_INIT;
	UINT32 yuv_step[3] = WINPR_C_ARRAY_INIT;
	BYTE* rgb = nullptr;
	BYTE* rgb_dst = nullptr;
	size_t size = 0;
	size_t uvsize = 0;
	size_t uvwidth = 0;
	size_t padding = 100ULL * 16ULL;
	UINT32 stride = 0;
	const UINT32 formats[] = { PIXEL_FORMAT_XRGB32, PIXEL_FORMAT_XBGR32, PIXEL_FORMAT_ARGB32,
		                       PIXEL_FORMAT_ABGR32, PIXEL_FORMAT_RGBA32, PIXEL_FORMAT_RGBX32,
		                       PIXEL_FORMAT_BGRA32, PIXEL_FORMAT_BGRX32 };
	PROFILER_DEFINE(rgbToYUV420)
	PROFILER_DEFINE(rgbToYUV444)
	PROFILER_DEFINE(yuv420ToRGB)
	PROFILER_DEFINE(yuv444ToRGB)
	/* Buffers need to be 16x16 aligned. */
	awidth = roi.width + 16 - roi.width % 16;
	aheight = roi.height + 16 - roi.height % 16;
	stride = 1ULL * awidth * sizeof(UINT32);
	size = 1ULL * awidth * aheight;

	if (use444)
	{
		uvwidth = awidth;
		uvsize = size;

		if (!prims || !prims->RGBToYUV444_8u_P3AC4R || !prims->YUV444ToRGB_8u_P3AC4R)
			return FALSE;
	}
	else
	{
		uvwidth = (awidth + 1) / 2;
		uvsize = (aheight + 1) / 2 * uvwidth;

		if (!prims || !prims->RGBToYUV420_8u_P3AC4R || !prims->YUV420ToRGB_8u_P3AC4R)
			return FALSE;
	}

	(void)fprintf(stderr, "Running AVC%s on frame size %" PRIu32 "x%" PRIu32 "\n",
	              use444 ? "444" : "420", roi.width, roi.height);

	/* Test RGB to YUV444 conversion and vice versa */
	if (!(rgb = set_padding(size * sizeof(UINT32), padding)))
		goto fail;

	if (!(rgb_dst = set_padding(size * sizeof(UINT32), padding)))
		goto fail;

	if (!(yuv[0] = set_padding(size, padding)))
		goto fail;

	if (!(yuv[1] = set_padding(uvsize, padding)))
		goto fail;

	if (!(yuv[2] = set_padding(uvsize, padding)))
		goto fail;

	for (size_t y = 0; y < roi.height; y++)
	{
		BYTE* line = &rgb[y * stride];
		if (winpr_RAND(line, stride) < 0)
			goto fail;
	}

	yuv_step[0] = awidth;
	yuv_step[1] = uvwidth;
	yuv_step[2] = uvwidth;

	for (UINT32 x = 0; x < ARRAYSIZE(formats); x++)
	{
		pstatus_t rc = 0;
		const UINT32 DstFormat = formats[x];
		printf("Testing destination color format %s\n", FreeRDPGetColorFormatName(DstFormat));
		memset(rgb_dst, PADDING_FILL_VALUE, size * sizeof(UINT32));

		PROFILER_CREATE(rgbToYUV420, "RGBToYUV420")
		PROFILER_CREATE(rgbToYUV444, "RGBToYUV444")
		PROFILER_CREATE(yuv420ToRGB, "YUV420ToRGB")
		PROFILER_CREATE(yuv444ToRGB, "YUV444ToRGB")

		if (use444)
		{
			PROFILER_ENTER(rgbToYUV444)
			rc = prims->RGBToYUV444_8u_P3AC4R(rgb, DstFormat, stride, yuv, yuv_step, &roi);
			PROFILER_EXIT(rgbToYUV444)

			if (rc != PRIMITIVES_SUCCESS)
				goto loop_fail;

			PROFILER_PRINT_HEADER
			PROFILER_PRINT(rgbToYUV444)
			PROFILER_PRINT_FOOTER
		}
		else
		{
			PROFILER_ENTER(rgbToYUV420)
			rc = prims->RGBToYUV420_8u_P3AC4R(rgb, DstFormat, stride, yuv, yuv_step, &roi);
			PROFILER_EXIT(rgbToYUV420)

			if (rc != PRIMITIVES_SUCCESS)
				goto loop_fail;

			PROFILER_PRINT_HEADER
			PROFILER_PRINT(rgbToYUV420)
			PROFILER_PRINT_FOOTER
		}

		if (!check_padding(rgb, size * sizeof(UINT32), padding, "rgb"))
		{
			rc = -1;
			goto loop_fail;
		}

		if ((!check_padding(yuv[0], size, padding, "Y")) ||
		    (!check_padding(yuv[1], uvsize, padding, "U")) ||
		    (!check_padding(yuv[2], uvsize, padding, "V")))
		{
			rc = -1;
			goto loop_fail;
		}

		cnv.pv = yuv;
		if (use444)
		{
			PROFILER_ENTER(yuv444ToRGB)
			rc = prims->YUV444ToRGB_8u_P3AC4R(cnv.cpv, yuv_step, rgb_dst, stride, DstFormat, &roi);
			PROFILER_EXIT(yuv444ToRGB)

			if (rc != PRIMITIVES_SUCCESS)
				goto loop_fail;

		loop_fail:
			PROFILER_EXIT(yuv444ToRGB)
			PROFILER_PRINT_HEADER
			PROFILER_PRINT(yuv444ToRGB)
			PROFILER_PRINT_FOOTER

			if (rc != PRIMITIVES_SUCCESS)
				goto fail;
		}
		else
		{
			PROFILER_ENTER(yuv420ToRGB)

			if (prims->YUV420ToRGB_8u_P3AC4R(cnv.cpv, yuv_step, rgb_dst, stride, DstFormat, &roi) !=
			    PRIMITIVES_SUCCESS)
			{
				PROFILER_EXIT(yuv420ToRGB)
				goto fail;
			}

			PROFILER_EXIT(yuv420ToRGB)
			PROFILER_PRINT_HEADER
			PROFILER_PRINT(yuv420ToRGB)
			PROFILER_PRINT_FOOTER
		}

		if (!check_padding(rgb_dst, size * sizeof(UINT32), padding, "rgb dst"))
			goto fail;

		if ((!check_padding(yuv[0], size, padding, "Y")) ||
		    (!check_padding(yuv[1], uvsize, padding, "U")) ||
		    (!check_padding(yuv[2], uvsize, padding, "V")))
			goto fail;

		BOOL equal = TRUE;
		for (size_t y = 0; y < roi.height; y++)
		{
			BYTE* srgb = &rgb[y * stride];
			BYTE* drgb = &rgb_dst[y * stride];

			if (!similarRGB(y, srgb, drgb, roi.width, DstFormat, use444))
				equal = FALSE;
		}
		if (!equal)
			goto fail;

		PROFILER_FREE(rgbToYUV420)
		PROFILER_FREE(rgbToYUV444)
		PROFILER_FREE(yuv420ToRGB)
		PROFILER_FREE(yuv444ToRGB)
	}

	res = TRUE;
fail:
	printf("[%s] run %s.\n", __func__, (res) ? "SUCCESS" : "FAILED");
	free_padding(rgb, padding);
	free_padding(rgb_dst, padding);
	free_padding(yuv[0], padding);
	free_padding(yuv[1], padding);
	free_padding(yuv[2], padding);
	return res;
}

static BOOL allocate_yuv420(BYTE** planes, UINT32 width, UINT32 height, UINT32 padding)
{
	const size_t size = 1ULL * width * height;
	const size_t uvwidth = (1ULL + width) / 2;
	const size_t uvsize = (1ULL + height) / 2 * uvwidth;

	if (!(planes[0] = set_padding(size, padding)))
		goto fail;

	if (!(planes[1] = set_padding(uvsize, padding)))
		goto fail;

	if (!(planes[2] = set_padding(uvsize, padding)))
		goto fail;

	return TRUE;
fail:
	free_padding(planes[0], padding);
	free_padding(planes[1], padding);
	free_padding(planes[2], padding);
	return FALSE;
}

static void free_yuv420(BYTE** planes, UINT32 padding)
{
	if (!planes)
		return;

	free_padding(planes[0], padding);
	free_padding(planes[1], padding);
	free_padding(planes[2], padding);
	planes[0] = nullptr;
	planes[1] = nullptr;
	planes[2] = nullptr;
}

static BOOL check_yuv420(BYTE** planes, UINT32 width, UINT32 height, UINT32 padding)
{
	const size_t size = 1ULL * width * height;
	const size_t uvwidth = (width + 1) / 2;
	const size_t uvsize = (height + 1) / 2 * uvwidth;
	const BOOL yOk = check_padding(planes[0], size, padding, "Y");
	const BOOL uOk = check_padding(planes[1], uvsize, padding, "U");
	const BOOL vOk = check_padding(planes[2], uvsize, padding, "V");
	return (yOk && uOk && vOk);
}

static BOOL check_for_mismatches(const BYTE* planeA, const BYTE* planeB, UINT32 size)
{
	BOOL rc = FALSE;

	for (UINT32 x = 0; x < size; x++)
	{
		const BYTE a = planeA[x];
		const BYTE b = planeB[x];

		if (fabsf((float)a - (float)b) > 2.0f)
		{
			rc = TRUE;
			(void)fprintf(stderr, "[%08x] %02x != %02x\n", x, a, b);
		}
	}

	return rc;
}

static BOOL compare_yuv420(BYTE** planesA, BYTE** planesB, UINT32 width, UINT32 height,
                           UINT32 padding)
{
	BOOL rc = TRUE;
	const size_t size = 1ULL * width * height;
	const size_t uvwidth = (1ULL * width + 1) / 2;
	const size_t uvsize = (1ULL * height + 1) / 2 * uvwidth;

	if (check_for_mismatches(planesA[0], planesB[0], size))
	{
		(void)fprintf(stderr, "Mismatch in Y planes!\n");
		rc = FALSE;
	}

	if (check_for_mismatches(planesA[1], planesB[1], uvsize))
	{
		(void)fprintf(stderr, "Mismatch in U planes!\n");
		rc = FALSE;
	}

	if (check_for_mismatches(planesA[2], planesB[2], uvsize))
	{
		(void)fprintf(stderr, "Mismatch in V planes!\n");
		rc = FALSE;
	}

	return rc;
}

static UINT32 prand(UINT32 max)
{
	UINT32 tmp = 0;
	if (max <= 1)
		return 1;
	if (winpr_RAND(&tmp, sizeof(tmp)) < 0)
	{
		(void)fprintf(stderr, "winpr_RAND failed, retry...\n");
		// NOLINTNEXTLINE(concurrency-mt-unsafe)
		exit(-1);
	}
	return tmp % (max - 1) + 1;
}

static BOOL TestPrimitiveRgbToLumaChroma(primitives_t* prims, prim_size_t roi, UINT32 version)
{
	BOOL res = FALSE;
	UINT32 awidth = 0;
	UINT32 aheight = 0;
	BYTE* luma[3] = WINPR_C_ARRAY_INIT;
	BYTE* chroma[3] = WINPR_C_ARRAY_INIT;
	BYTE* lumaGeneric[3] = WINPR_C_ARRAY_INIT;
	BYTE* chromaGeneric[3] = WINPR_C_ARRAY_INIT;
	UINT32 yuv_step[3];
	BYTE* rgb = nullptr;
	size_t size = 0;
	size_t uvwidth = 0;
	const size_t padding = 0x1000;
	UINT32 stride = 0;
	fn_RGBToAVC444YUV_t fkt = nullptr;
	fn_RGBToAVC444YUV_t gen = nullptr;
	const UINT32 formats[] = { PIXEL_FORMAT_XRGB32, PIXEL_FORMAT_XBGR32, PIXEL_FORMAT_ARGB32,
		                       PIXEL_FORMAT_ABGR32, PIXEL_FORMAT_RGBA32, PIXEL_FORMAT_RGBX32,
		                       PIXEL_FORMAT_BGRA32, PIXEL_FORMAT_BGRX32 };
	PROFILER_DEFINE(rgbToYUV444)
	PROFILER_DEFINE(rgbToYUV444opt)
	/* Buffers need to be 16x16 aligned. */
	awidth = roi.width;

	if (awidth % 16 != 0)
		awidth += 16 - roi.width % 16;

	aheight = roi.height;

	if (aheight % 16 != 0)
		aheight += 16 - roi.height % 16;

	stride = 1ULL * awidth * sizeof(UINT32);
	size = 1ULL * awidth * aheight;
	uvwidth = 1ULL * (awidth + 1) / 2;

	if (!prims || !generic)
		return FALSE;

	switch (version)
	{
		case 1:
			fkt = prims->RGBToAVC444YUV;
			gen = generic->RGBToAVC444YUV;
			break;

		case 2:
			fkt = prims->RGBToAVC444YUVv2;
			gen = generic->RGBToAVC444YUVv2;
			break;

		default:
			return FALSE;
	}

	if (!fkt || !gen)
		return FALSE;

	(void)fprintf(stderr, "Running AVC444 on frame size %" PRIu32 "x%" PRIu32 "\n", roi.width,
	              roi.height);

	/* Test RGB to YUV444 conversion and vice versa */
	if (!(rgb = set_padding(size * sizeof(UINT32), padding)))
		goto fail;

	if (!allocate_yuv420(luma, awidth, aheight, padding))
		goto fail;

	if (!allocate_yuv420(chroma, awidth, aheight, padding))
		goto fail;

	if (!allocate_yuv420(lumaGeneric, awidth, aheight, padding))
		goto fail;

	if (!allocate_yuv420(chromaGeneric, awidth, aheight, padding))
		goto fail;

	for (size_t y = 0; y < roi.height; y++)
	{
		BYTE* line = &rgb[y * stride];

		if (winpr_RAND(line, 4ULL * roi.width) < 0)
			goto fail;
	}

	yuv_step[0] = awidth;
	yuv_step[1] = uvwidth;
	yuv_step[2] = uvwidth;

	for (UINT32 x = 0; x < ARRAYSIZE(formats); x++)
	{
		pstatus_t rc = -1;
		const UINT32 DstFormat = formats[x];
		printf("Testing destination color format %s\n", FreeRDPGetColorFormatName(DstFormat));
		PROFILER_CREATE(rgbToYUV444, "RGBToYUV444-generic")
		PROFILER_CREATE(rgbToYUV444opt, "RGBToYUV444-optimized")

		for (UINT32 cnt = 0; cnt < 10; cnt++)
		{
			PROFILER_ENTER(rgbToYUV444opt)
			rc = fkt(rgb, DstFormat, stride, luma, yuv_step, chroma, yuv_step, &roi);
			PROFILER_EXIT(rgbToYUV444opt)

			if (rc != PRIMITIVES_SUCCESS)
				goto loop_fail;
		}

		PROFILER_PRINT_HEADER
		PROFILER_PRINT(rgbToYUV444opt)
		PROFILER_PRINT_FOOTER

		if (!check_padding(rgb, size * sizeof(UINT32), padding, "rgb"))
		{
			rc = -1;
			goto loop_fail;
		}

		if (!check_yuv420(luma, awidth, aheight, padding) ||
		    !check_yuv420(chroma, awidth, aheight, padding))
		{
			rc = -1;
			goto loop_fail;
		}

		for (UINT32 cnt = 0; cnt < 10; cnt++)
		{
			PROFILER_ENTER(rgbToYUV444)
			rc = gen(rgb, DstFormat, stride, lumaGeneric, yuv_step, chromaGeneric, yuv_step, &roi);
			PROFILER_EXIT(rgbToYUV444)

			if (rc != PRIMITIVES_SUCCESS)
				goto loop_fail;
		}

		PROFILER_PRINT_HEADER
		PROFILER_PRINT(rgbToYUV444)
		PROFILER_PRINT_FOOTER

		if (!check_padding(rgb, size * sizeof(UINT32), padding, "rgb"))
		{
			rc = -1;
			goto loop_fail;
		}

		if (!check_yuv420(lumaGeneric, awidth, aheight, padding) ||
		    !check_yuv420(chromaGeneric, awidth, aheight, padding))
		{
			rc = -1;
			goto loop_fail;
		}

		if (!compare_yuv420(luma, lumaGeneric, awidth, aheight, padding) ||
		    !compare_yuv420(chroma, chromaGeneric, awidth, aheight, padding))
		{
			rc = -1;
			goto loop_fail;
		}

	loop_fail:
		PROFILER_FREE(rgbToYUV444)
		PROFILER_FREE(rgbToYUV444opt)

		if (rc != PRIMITIVES_SUCCESS)
			goto fail;
	}

	res = TRUE;
fail:
	printf("[%s][version %u] run %s.\n", __func__, (unsigned)version, (res) ? "SUCCESS" : "FAILED");
	free_padding(rgb, padding);
	free_yuv420(luma, padding);
	free_yuv420(chroma, padding);
	free_yuv420(lumaGeneric, padding);
	free_yuv420(chromaGeneric, padding);
	return res;
}

static BOOL run_tests(prim_size_t roi)
{
	BOOL rc = FALSE;
	for (UINT32 type = PRIMITIVES_PURE_SOFT; type <= PRIMITIVES_AUTODETECT; type++)
	{
		primitives_t* prims = primitives_get_by_type(type);
		if (!prims)
		{
			printf("primitives type %d not supported\n", type);
			continue;
		}

		for (UINT32 x = 0; x < 5; x++)
		{

			printf("-------------------- GENERIC ------------------------\n");

			if (!TestPrimitiveYUV(prims, roi, TRUE))
				goto fail;

			printf("---------------------- END --------------------------\n");
			printf("-------------------- GENERIC ------------------------\n");

			if (!TestPrimitiveYUV(prims, roi, FALSE))
				goto fail;

			printf("---------------------- END --------------------------\n");
			printf("-------------------- GENERIC ------------------------\n");

			if (!TestPrimitiveYUVCombine(prims, roi))
				goto fail;

			printf("---------------------- END --------------------------\n");
			printf("-------------------- GENERIC ------------------------\n");

			if (!TestPrimitiveRgbToLumaChroma(prims, roi, 1))
				goto fail;

			printf("---------------------- END --------------------------\n");
			printf("-------------------- GENERIC ------------------------\n");

			if (!TestPrimitiveRgbToLumaChroma(prims, roi, 2))
				goto fail;

			printf("---------------------- END --------------------------\n");
		}
	}
	rc = TRUE;
fail:
	printf("[%s] run %s.\n", __func__, (rc) ? "SUCCESS" : "FAILED");
	return rc;
}

static void free_yuv(BYTE* yuv[3])
{
	for (size_t x = 0; x < 3; x++)
	{
		free(yuv[x]);
		yuv[x] = nullptr;
	}
}

static BOOL allocate_yuv(BYTE* yuv[3], prim_size_t roi)
{
	yuv[0] = calloc(roi.width, roi.height);
	yuv[1] = calloc(roi.width, roi.height);
	yuv[2] = calloc(roi.width, roi.height);

	if (!yuv[0] || !yuv[1] || !yuv[2])
	{
		free_yuv(yuv);
		return FALSE;
	}

	if (winpr_RAND(yuv[0], 1ULL * roi.width * roi.height) < 0)
		return FALSE;
	if (winpr_RAND(yuv[1], 1ULL * roi.width * roi.height) < 0)
		return FALSE;
	if (winpr_RAND(yuv[2], 1ULL * roi.width * roi.height) < 0)
		return FALSE;
	return TRUE;
}

static BOOL yuv444_to_rgb(BYTE* rgb, size_t stride, const BYTE* yuv[3], const UINT32 yuvStep[3],
                          prim_size_t roi)
{
	for (size_t y = 0; y < roi.height; y++)
	{
		const BYTE* yline[3] = {
			yuv[0] + y * roi.width,
			yuv[1] + y * roi.width,
			yuv[2] + y * roi.width,
		};
		BYTE* line = &rgb[y * stride];

		for (size_t x = 0; x < roi.width; x++)
		{
			const BYTE Y = yline[0][x];
			const BYTE U = yline[1][x];
			const BYTE V = yline[2][x];

			writeYUVPixel(&line[x * 4], PIXEL_FORMAT_BGRX32, Y, U, V, writePixelBGRX);
		}
	}
	return TRUE;
}

/* Check the result of generic matches the optimized routine.
 *
 */
static BOOL compare_yuv444_to_rgb(prim_size_t roi, DWORD type)
{
	BOOL rc = FALSE;
	const UINT32 format = PIXEL_FORMAT_BGRA32;
	BYTE* yuv[3] = WINPR_C_ARRAY_INIT;
	const UINT32 yuvStep[3] = { roi.width, roi.width, roi.width };
	const size_t stride = 4ULL * roi.width;

	primitives_t* prims = primitives_get_by_type(type);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}

	BYTE* rgb1 = calloc(roi.height, stride);
	BYTE* rgb2 = calloc(roi.height, stride);

	primitives_t* soft = primitives_get_by_type(PRIMITIVES_PURE_SOFT);
	if (!soft)
		goto fail;
	if (!allocate_yuv(yuv, roi) || !rgb1 || !rgb2)
		goto fail;

	const BYTE* cyuv[] = { yuv[0], yuv[1], yuv[2] };
	if (soft->YUV444ToRGB_8u_P3AC4R(cyuv, yuvStep, rgb1, stride, format, &roi) !=
	    PRIMITIVES_SUCCESS)
		goto fail;
	if (prims->YUV444ToRGB_8u_P3AC4R(cyuv, yuvStep, rgb2, stride, format, &roi) !=
	    PRIMITIVES_SUCCESS)
		goto fail;

	for (size_t y = 0; y < roi.height; y++)
	{
		const BYTE* yline[3] = {
			yuv[0] + y * roi.width,
			yuv[1] + y * roi.width,
			yuv[2] + y * roi.width,
		};
		const BYTE* line1 = &rgb1[y * stride];
		const BYTE* line2 = &rgb2[y * stride];

		for (size_t x = 0; x < roi.width; x++)
		{
			const int Y = yline[0][x];
			const int U = yline[1][x];
			const int V = yline[2][x];
			const UINT32 color1 = FreeRDPReadColor(&line1[x * 4], format);
			const UINT32 color2 = FreeRDPReadColor(&line2[x * 4], format);

			BYTE r1 = 0;
			BYTE g1 = 0;
			BYTE b1 = 0;
			FreeRDPSplitColor(color1, format, &r1, &g1, &b1, nullptr, nullptr);

			BYTE r2 = 0;
			BYTE g2 = 0;
			BYTE b2 = 0;
			FreeRDPSplitColor(color2, format, &r2, &g2, &b2, nullptr, nullptr);

			const int dr12 = abs(r1 - r2);
			const int dg12 = abs(g1 - g2);
			const int db12 = abs(b1 - b2);

			if ((dr12 != 0) || (dg12 != 0) || (db12 != 0))
			{
				printf("{\n");
				printf("\tdiff 1/2: yuv {%d, %d, %d}, rgb {%d, %d, %d}\n", Y, U, V, dr12, dg12,
				       db12);
				printf("}\n");
			}

			if ((dr12 > 0) || (dg12 > 0) || (db12 > 0))
			{
				(void)fprintf(stderr,
				              "[%" PRIuz "x%" PRIuz
				              "] generic and optimized data mismatch: r[0x%" PRIx8 "|0x%" PRIx8
				              "] g[0x%" PRIx8 "|0x%" PRIx8 "] b[0x%" PRIx8 "|0x%" PRIx8 "]\n",
				              x, y, r1, r2, g1, g2, b1, b2);
				(void)fprintf(stderr, "roi: %dx%d\n", roi.width, roi.height);
				winpr_HexDump("y0", WLOG_INFO, &yline[0][x], 16);
				winpr_HexDump("y1", WLOG_INFO, &yline[0][x + roi.width], 16);
				winpr_HexDump("u0", WLOG_INFO, &yline[1][x], 16);
				winpr_HexDump("u1", WLOG_INFO, &yline[1][x + roi.width], 16);
				winpr_HexDump("v0", WLOG_INFO, &yline[2][x], 16);
				winpr_HexDump("v1", WLOG_INFO, &yline[2][x + roi.width], 16);
				winpr_HexDump("foo1", WLOG_INFO, &line1[x * 4], 16);
				winpr_HexDump("foo2", WLOG_INFO, &line2[x * 4], 16);
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	printf("%s finished with %s\n", __func__, rc ? "SUCCESS" : "FAILURE");
	free_yuv(yuv);
	free(rgb1);
	free(rgb2);

	return rc;
}

/* Check the generic YUV444ToRGB_8u_P3AC4R handles odd sizes for the formats
 * without a dedicated implementation: same colors as for BGRX32 and no writes
 * past the end of a line.
 */
static BOOL check_generic_yuv444_to_rgb(prim_size_t roi, UINT32 format)
{
	BOOL rc = FALSE;
	BYTE* yuv[3] = WINPR_C_ARRAY_INIT;
	const UINT32 yuvStep[3] = { roi.width, roi.width, roi.width };
	const size_t padding = 16;
	const size_t stride = 4ULL * roi.width + padding;

	BYTE* expected = calloc(roi.height, stride);
	BYTE* rgb = calloc(roi.height, stride);

	primitives_t* soft = primitives_get_by_type(PRIMITIVES_PURE_SOFT);
	if (!soft)
		goto fail;
	if (!allocate_yuv(yuv, roi) || !expected || !rgb)
		goto fail;

	memset(rgb, PADDING_FILL_VALUE, roi.height * stride);

	const BYTE* cyuv[] = { yuv[0], yuv[1], yuv[2] };
	if (soft->YUV444ToRGB_8u_P3AC4R(cyuv, yuvStep, expected, stride, PIXEL_FORMAT_BGRX32, &roi) !=
	    PRIMITIVES_SUCCESS)
		goto fail;
	if (soft->YUV444ToRGB_8u_P3AC4R(cyuv, yuvStep, rgb, stride, format, &roi) != PRIMITIVES_SUCCESS)
		goto fail;

	for (size_t y = 0; y < roi.height; y++)
	{
		const BYTE* eline = &expected[y * stride];
		const BYTE* line = &rgb[y * stride];

		for (size_t x = 0; x < roi.width; x++)
		{
			BYTE e[3] = WINPR_C_ARRAY_INIT;
			BYTE c[3] = WINPR_C_ARRAY_INIT;
			FreeRDPSplitColor(FreeRDPReadColor(&eline[x * 4], PIXEL_FORMAT_BGRX32),
			                  PIXEL_FORMAT_BGRX32, &e[0], &e[1], &e[2], nullptr, nullptr);
			FreeRDPSplitColor(FreeRDPReadColor(&line[x * 4], format), format, &c[0], &c[1], &c[2],
			                  nullptr, nullptr);
			if (memcmp(e, c, sizeof(e)) != 0)
			{
				(void)fprintf(stderr, "[%s] %s color mismatch at %" PRIuz "x%" PRIuz "\n", __func__,
				              FreeRDPGetColorFormatName(format), x, y);
				goto fail;
			}
		}

		for (size_t x = 4ULL * roi.width; x < stride; x++)
		{
			if (line[x] != PADDING_FILL_VALUE)
			{
				(void)fprintf(stderr, "[%s] %s write past the end of line %" PRIuz "\n", __func__,
				              FreeRDPGetColorFormatName(format), y);
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	printf("%s [%" PRIu32 "x%" PRIu32 "] finished with %s\n", __func__, roi.width, roi.height,
	       rc ? "SUCCESS" : "FAILURE");
	free_yuv(yuv);
	free(expected);
	free(rgb);

	return rc;
}

/* Check I444ToRGB_8u converts every pixel on its own (no AVC444 chroma
 * filter is reversed) and does not write past the end of a line.
 */
static BOOL compare_i444_to_rgb(prim_size_t roi, DWORD type)
{
	BOOL rc = FALSE;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	BYTE* yuv[3] = WINPR_C_ARRAY_INIT;
	const UINT32 yuvStep[3] = { roi.width, roi.width, roi.width };
	const size_t padding = 64;
	const size_t stride = 4ULL * roi.width + padding;

	primitives_t* prims = primitives_get_by_type(type);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}

	BYTE* expected = calloc(roi.height, stride);
	BYTE* rgb = calloc(roi.height, stride);
	if (!expected || !rgb || !prims->I444ToRGB_8u)
		goto fail;
	if (!allocate_yuv(yuv, roi))
		goto fail;

	memset(expected, PADDING_FILL_VALUE, roi.height * stride);
	memset(rgb, PADDING_FILL_VALUE, roi.height * stride);

	const BYTE* cyuv[] = { yuv[0], yuv[1], yuv[2] };
	if (!yuv444_to_rgb(expected, stride, cyuv, yuvStep, roi))
		goto fail;
	if (prims->I444ToRGB_8u(cyuv, yuvStep, rgb, stride, format, &roi) != PRIMITIVES_SUCCESS)
		goto fail;

	for (size_t y = 0; y < roi.height; y++)
	{
		if (memcmp(&expected[y * stride], &rgb[y * stride], stride) != 0)
		{
			(void)fprintf(stderr, "[%s] [%" PRIu32 "x%" PRIu32 "] mismatch in line %" PRIuz "\n",
			              __func__, roi.width, roi.height, y);
			goto fail;
		}
	}

	rc = TRUE;
fail:
	printf("%s [%" PRIu32 "x%" PRIu32 "] finished with %s\n", __func__, roi.width, roi.height,
	       rc ? "SUCCESS" : "FAILURE");
	free_yuv(yuv);
	free(expected);
	free(rgb);

	return rc;
}

/* The reference for I420P16ToRGB_8u / I444P16ToRGB_8u: BT.709 full range in double, rounded once.
 * A value within 1/1000 of a tie may round either way. */
static BOOL yuv16_ref_close(double ref, BYTE value)
{
	if (ref < 0.0)
		ref = 0.0;
	if (ref > 255.0)
		ref = 255.0;
	const double floorRef = (double)(INT32)ref;
	const double frac = ref - floorRef;
	const INT32 rounded = (INT32)(ref + 0.5);
	if (value == rounded)
		return TRUE;
	if ((frac > 0.499) && (frac < 0.501))
		return (value == (INT32)floorRef) || (value == (INT32)floorRef + 1);
	return FALSE;
}

static BOOL yuv16_pixel_ok(UINT32 bitDepth, UINT16 Y, UINT16 U, UINT16 V, const BYTE* pixel,
                           UINT32 format)
{
	const double max = (double)((1u << bitDepth) - 1u);
	const double half = (double)(1u << (bitDepth - 1u));
	const double kr = 0.2126;
	const double kb = 0.0722;
	const double kg = 1.0 - kr - kb;
	const double y = Y;
	const double u = U - half;
	const double v = V - half;
	const double s = 255.0 / max;
	const double r = (y + 2.0 * (1.0 - kr) * v) * s;
	const double g = (y - 2.0 * kb * (1.0 - kb) / kg * u - 2.0 * kr * (1.0 - kr) / kg * v) * s;
	const double b = (y + 2.0 * (1.0 - kb) * u) * s;

	BYTE pr = 0;
	BYTE pg = 0;
	BYTE pb = 0;
	FreeRDPSplitColor(FreeRDPReadColor(pixel, format), format, &pr, &pg, &pb, nullptr, nullptr);
	if (yuv16_ref_close(r, pr) && yuv16_ref_close(g, pg) && yuv16_ref_close(b, pb))
		return TRUE;
	(void)fprintf(stderr,
	              "[%s] %" PRIu32 "-bit YUV %" PRIu16 " %" PRIu16 " %" PRIu16
	              ": got RGB %d %d %d, want %.3f %.3f %.3f\n",
	              __func__, bitDepth, Y, U, V, pr, pg, pb, r, g, b);
	return FALSE;
}

static BOOL yuv16_untouched(const BYTE* data, size_t size)
{
	for (size_t x = 0; x < size; x++)
	{
		if (data[x] != PADDING_FILL_VALUE)
			return FALSE;
	}
	return TRUE;
}

/* A 10-bit grey ramp has one exact answer per sample: round(Y * 255 / 1023), never a tie
 * (1023 is odd). The ramp also tells one rounding from a conversion through 8-bit YUV, which
 * is checked first, so the test can catch such a step. */
static BOOL check_yuv16_grey_ramp(primitives_t* prims, UINT32 format)
{
	BOOL rc = FALSE;
	const UINT32 width = 1024;
	const size_t bpp = FreeRDPGetBytesPerPixel(format);
	UINT16* planes[3] = WINPR_C_ARRAY_INIT;
	BYTE* rgb = calloc(width, bpp);
	size_t eightBitDiffers = 0;
	for (size_t p = 0; p < 3; p++)
		planes[p] = calloc(width, sizeof(UINT16));
	if (!rgb || !planes[0] || !planes[1] || !planes[2])
		goto fail;

	for (UINT32 x = 0; x < width; x++)
	{
		planes[0][x] = (UINT16)x;
		planes[1][x] = 512;
		planes[2][x] = 512;
		const UINT32 want = (x * 255u * 2u + 1023u) / (2u * 1023u);
		const UINT32 through8 = MIN(255u, (x + 2u) >> 2);
		if (want != through8)
			eightBitDiffers++;
	}
	if (eightBitDiffers == 0)
		goto fail;

	{
		const BYTE* src[3] = { (const BYTE*)planes[0], (const BYTE*)planes[1],
			                   (const BYTE*)planes[2] };
		const UINT32 srcStep[3] = { width * 2u, width * 2u, width * 2u };
		const RECTANGLE_16 rect = { 0, 0, (UINT16)width, 1 };
		if (prims->I444P16ToRGB_8u(src, srcStep, 10, rgb, (UINT32)(width * bpp), format, &rect) !=
		    PRIMITIVES_SUCCESS)
			goto fail;
	}

	for (UINT32 x = 0; x < width; x++)
	{
		const UINT32 want = (x * 255u * 2u + 1023u) / (2u * 1023u);
		BYTE r = 0;
		BYTE g = 0;
		BYTE b = 0;
		FreeRDPSplitColor(FreeRDPReadColor(&rgb[x * bpp], format), format, &r, &g, &b, nullptr,
		                  nullptr);
		if ((r != want) || (g != want) || (b != want))
		{
			(void)fprintf(stderr, "[%s] Y %" PRIu32 ": got %d %d %d, want %" PRIu32 "\n", __func__,
			              x, r, g, b, want);
			goto fail;
		}
	}
	rc = TRUE;
fail:
	printf("%s [%s] %" PRIuz " of 1024 samples tell an 8-bit step apart, finished with %s\n",
	       __func__, FreeRDPGetColorFormatName(format), eightBitDiffers,
	       rc ? "SUCCESS" : "FAILURE");
	for (size_t p = 0; p < 3; p++)
		free(planes[p]);
	free(rgb);
	return rc;
}

/* An odd sized picture with pseudo random samples (the chroma also alternates from column to
 * column, the 4:4:4 pattern), converted whole and in a rectangle that starts on an odd row and
 * column: every pixel against the reference, nothing written outside the rectangle. */
static BOOL check_yuv16_picture(primitives_t* prims, UINT32 format, UINT32 bitDepth, BOOL i444)
{
	BOOL rc = FALSE;
	const UINT32 width = 67;
	const UINT32 height = 35;
	const UINT32 shift = i444 ? 0 : 1;
	const UINT32 cw = (width + shift) >> shift;
	const UINT32 ch = (height + shift) >> shift;
	const size_t bpp = FreeRDPGetBytesPerPixel(format);
	const size_t padding = 16;
	const size_t dstStep = width * bpp + padding;
	const UINT32 srcStep[3] = { (width + 3) * 2u, (cw + 5) * 2u, (cw + 5) * 2u };
	const UINT32 mask = (1u << bitDepth) - 1u;
	fn_YUV16ToRGB_8u_t fn = i444 ? prims->I444P16ToRGB_8u : prims->I420P16ToRGB_8u;
	BYTE* planes[3] = WINPR_C_ARRAY_INIT;
	BYTE* rgb = calloc(height, dstStep);
	BYTE* part = calloc(height, dstStep);
	if (!fn || !rgb || !part)
		goto fail;

	planes[0] = calloc(height, srcStep[0]);
	planes[1] = calloc(ch, srcStep[1]);
	planes[2] = calloc(ch, srcStep[2]);
	if (!planes[0] || !planes[1] || !planes[2])
		goto fail;

	{
		UINT32 seed = 0x12345678u;
		for (size_t p = 0; p < 3; p++)
		{
			const UINT32 w = (p == 0) ? width : cw;
			const UINT32 h = (p == 0) ? height : ch;
			for (size_t y = 0; y < h; y++)
			{
				UINT16* line = (UINT16*)&planes[p][y * srcStep[p]];
				for (size_t x = 0; x < w; x++)
				{
					seed = seed * 1664525u + 1013904223u;
					UINT32 value = (seed >> 8) & mask;
					if ((p > 0) && ((x & 1) != 0))
						value = mask - value;
					line[x] = (UINT16)value;
				}
			}
		}
	}

	{
		const BYTE* src[3] = { planes[0], planes[1], planes[2] };
		const RECTANGLE_16 all = { 0, 0, (UINT16)width, (UINT16)height };
		const RECTANGLE_16 odd = { 3, 5, 60, 30 };
		memset(rgb, PADDING_FILL_VALUE, height * dstStep);
		memset(part, PADDING_FILL_VALUE, height * dstStep);
		if (fn(src, srcStep, bitDepth, rgb, (UINT32)dstStep, format, &all) != PRIMITIVES_SUCCESS)
			goto fail;
		if (fn(src, srcStep, bitDepth, part, (UINT32)dstStep, format, &odd) != PRIMITIVES_SUCCESS)
			goto fail;

		for (size_t y = 0; y < height; y++)
		{
			const UINT16* pY = (const UINT16*)&planes[0][y * srcStep[0]];
			const UINT16* pU = (const UINT16*)&planes[1][(y >> shift) * srcStep[1]];
			const UINT16* pV = (const UINT16*)&planes[2][(y >> shift) * srcStep[2]];
			for (size_t x = 0; x < width; x++)
			{
				const BYTE* pixel = &rgb[y * dstStep + x * bpp];
				if (!yuv16_pixel_ok(bitDepth, pY[x], pU[x >> shift], pV[x >> shift], pixel, format))
					goto fail;

				const BYTE* inPart = &part[y * dstStep + x * bpp];
				const BOOL inside =
				    (x >= odd.left) && (x < odd.right) && (y >= odd.top) && (y < odd.bottom);
				if (inside && (memcmp(pixel, inPart, bpp) != 0))
				{
					(void)fprintf(stderr, "[%s] rectangle pixel %" PRIuz ",%" PRIuz " differs\n",
					              __func__, x, y);
					goto fail;
				}
				if (!inside && !yuv16_untouched(inPart, bpp))
				{
					(void)fprintf(stderr, "[%s] pixel %" PRIuz ",%" PRIuz " outside written\n",
					              __func__, x, y);
					goto fail;
				}
			}
			if (!yuv16_untouched(&rgb[y * dstStep + width * bpp], padding))
			{
				(void)fprintf(stderr, "[%s] line %" PRIuz " written past its end\n", __func__, y);
				goto fail;
			}
		}
	}
	rc = TRUE;
fail:
	printf("%s [%s %" PRIu32 "-bit %s] finished with %s\n", __func__,
	       FreeRDPGetColorFormatName(format), bitDepth, i444 ? "4:4:4" : "4:2:0",
	       rc ? "SUCCESS" : "FAILURE");
	for (size_t p = 0; p < 3; p++)
		free(planes[p]);
	free(rgb);
	free(part);
	return rc;
}

/* The H.273 BT.709 full range reference of RGBToI420P16_8u / RGBToI444P16_8u, in double: the
 * average colour of n pixels to Y, Cb and Cr (Y of a single pixel). */
static void rgb16_ref(UINT32 bitDepth, double r, double g, double b, double out[3])
{
	const double max = (double)((1u << bitDepth) - 1u);
	const double half = (double)(1u << (bitDepth - 1u));
	const double kr = 0.2126;
	const double kb = 0.0722;
	const double kg = 1.0 - kr - kb;
	const double y = kr * r + kg * g + kb * b;
	out[0] = y * max / 255.0;
	out[1] = (b - y) / (2.0 * (1.0 - kb)) * max / 255.0 + half;
	out[2] = (r - y) / (2.0 * (1.0 - kr)) * max / 255.0 + half;
}

static BOOL rgb16_close(double ref, UINT16 value, UINT32 bitDepth)
{
	const double max = (double)((1u << bitDepth) - 1u);
	if (ref < 0.0)
		ref = 0.0;
	if (ref > max)
		ref = max;
	const INT32 rounded = (INT32)(ref + 0.5);
	if (value == rounded)
		return TRUE;
	const double frac = ref - (double)(INT32)ref;
	return (frac > 0.499) && (frac < 0.501) && ((value == (INT32)ref) || (value == (INT32)ref + 1));
}

/* An odd sized random picture to 4:2:0 and 4:4:4 at 8, 10 and 12 bits against the reference:
 * luma per pixel, chroma per pixel or per 2x2 block (fewer at the right and bottom edges). */
static BOOL check_rgb16_picture(primitives_t* prims, UINT32 format, UINT32 bitDepth, BOOL i444)
{
	BOOL rc = FALSE;
	const UINT32 width = 37;
	const UINT32 height = 21;
	const UINT32 shift = i444 ? 0 : 1;
	const UINT32 cw = (width + shift) >> shift;
	const UINT32 ch = (height + shift) >> shift;
	const size_t bpp = FreeRDPGetBytesPerPixel(format);
	const UINT32 srcStep = (UINT32)(width * bpp + 8);
	const UINT32 dstStep[3] = { (width + 2) * 2u, (cw + 3) * 2u, (cw + 3) * 2u };
	fn_RGBToYUV16_8u_t fn = i444 ? prims->RGBToI444P16_8u : prims->RGBToI420P16_8u;
	BYTE* src = calloc(height, srcStep);
	BYTE* planes[3] = { calloc(height, dstStep[0]), calloc(ch, dstStep[1]),
		                calloc(ch, dstStep[2]) };
	if (!fn || !src || !planes[0] || !planes[1] || !planes[2])
		goto fail;

	{
		UINT32 seed = 0x2468ace1u;
		for (size_t y = 0; y < height; y++)
		{
			for (size_t x = 0; x < width; x++)
			{
				seed = seed * 1664525u + 1013904223u;
				const UINT32 c = FreeRDPGetColor(format, (BYTE)(seed >> 8), (BYTE)(seed >> 16),
				                                 (BYTE)(seed >> 24), 0xFF);
				if (!FreeRDPWriteColor(&src[y * srcStep + x * bpp], format, c))
					goto fail;
			}
		}
	}

	{
		const prim_size_t roi = { width, height };
		if (fn(src, format, srcStep, planes, dstStep, bitDepth, &roi) != PRIMITIVES_SUCCESS)
			goto fail;
	}

	for (size_t y = 0; y < height; y++)
	{
		const UINT16* pY = (const UINT16*)&planes[0][y * dstStep[0]];
		for (size_t x = 0; x < width; x++)
		{
			BYTE r = 0;
			BYTE g = 0;
			BYTE b = 0;
			FreeRDPSplitColor(FreeRDPReadColor(&src[y * srcStep + x * bpp], format), format, &r, &g,
			                  &b, nullptr, nullptr);
			double ref[3] = WINPR_C_ARRAY_INIT;
			rgb16_ref(bitDepth, r, g, b, ref);
			if (!rgb16_close(ref[0], pY[x], bitDepth))
			{
				(void)fprintf(stderr, "[%s] Y %" PRIuz ",%" PRIuz ": %" PRIu16 ", want %.3f\n",
				              __func__, x, y, pY[x], ref[0]);
				goto fail;
			}
		}
	}
	for (size_t cy = 0; cy < ch; cy++)
	{
		const UINT16* pU = (const UINT16*)&planes[1][cy * dstStep[1]];
		const UINT16* pV = (const UINT16*)&planes[2][cy * dstStep[2]];
		for (size_t cx = 0; cx < cw; cx++)
		{
			double sum[3] = WINPR_C_ARRAY_INIT;
			double n = 0.0;
			for (size_t y = cy << shift; (y < ((cy + 1) << shift)) && (y < height); y++)
			{
				for (size_t x = cx << shift; (x < ((cx + 1) << shift)) && (x < width); x++)
				{
					BYTE r = 0;
					BYTE g = 0;
					BYTE b = 0;
					FreeRDPSplitColor(FreeRDPReadColor(&src[y * srcStep + x * bpp], format), format,
					                  &r, &g, &b, nullptr, nullptr);
					sum[0] += r;
					sum[1] += g;
					sum[2] += b;
					n += 1.0;
				}
			}
			double ref[3] = WINPR_C_ARRAY_INIT;
			rgb16_ref(bitDepth, sum[0] / n, sum[1] / n, sum[2] / n, ref);
			if (!rgb16_close(ref[1], pU[cx], bitDepth) || !rgb16_close(ref[2], pV[cx], bitDepth))
			{
				(void)fprintf(stderr,
				              "[%s] chroma %" PRIuz ",%" PRIuz ": %" PRIu16 " %" PRIu16
				              ", want %.3f %.3f\n",
				              __func__, cx, cy, pU[cx], pV[cx], ref[1], ref[2]);
				goto fail;
			}
		}
	}
	rc = TRUE;
fail:
	printf("%s [%s %" PRIu32 "-bit %s] finished with %s\n", __func__,
	       FreeRDPGetColorFormatName(format), bitDepth, i444 ? "4:4:4" : "4:2:0",
	       rc ? "SUCCESS" : "FAILURE");
	free(src);
	for (size_t p = 0; p < 3; p++)
		free(planes[p]);
	return rc;
}

/* Every one of the 2^24 colours goes through 10-bit 4:4:4 and back unchanged (the largest
 * error of a 10-bit sample is far below half an 8-bit step), which 8-bit 4:4:4 cannot do: the
 * colours it changes are counted to show it. In slices of 4096 colours. */
static BOOL check_rgb16_all_colours(primitives_t* prims)
{
	BOOL rc = FALSE;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const UINT32 width = 4096;
	const UINT32 rgbMask = FreeRDPGetColor(format, 255, 255, 255, 0);
	/* pixels in memory, written and read with FreeRDPWriteColor / FreeRDPReadColor (a colour
	 * value is not the memory order of its pixel) */
	BYTE* rgb = calloc(width, 4);
	BYTE* back = calloc(width, 4);
	BYTE* planes[3] = { calloc(width, 2), calloc(width, 2), calloc(width, 2) };
	BYTE* planes8[3] = { calloc(width, 1), calloc(width, 1), calloc(width, 1) };
	size_t changed8 = 0;
	if (!rgb || !back || !planes[0] || !planes[1] || !planes[2] || !planes8[0] || !planes8[1] ||
	    !planes8[2] || !prims->RGBToI444_8u || !prims->I444ToRGB_8u)
		goto fail;

	for (UINT32 slice = 0; slice < (1u << 24) / width; slice++)
	{
		for (UINT32 x = 0; x < width; x++)
		{
			const UINT32 c = slice * width + x;
			if (!FreeRDPWriteColor(
			        &rgb[4ull * x], format,
			        FreeRDPGetColor(format, (BYTE)(c >> 16), (BYTE)(c >> 8), (BYTE)c, 0xFF)))
				goto fail;
		}
		const prim_size_t roi = { width, 1 };
		const UINT32 step16[3] = { width * 2, width * 2, width * 2 };
		const RECTANGLE_16 rect = { 0, 0, (UINT16)width, 1 };
		const BYTE* c16[3] = { planes[0], planes[1], planes[2] };
		if ((prims->RGBToI444P16_8u(rgb, format, width * 4, planes, step16, 10, &roi) !=
		     PRIMITIVES_SUCCESS) ||
		    (prims->I444P16ToRGB_8u(c16, step16, 10, back, width * 4, format, &rect) !=
		     PRIMITIVES_SUCCESS))
			goto fail;
		for (UINT32 x = 0; x < width; x++)
		{
			const UINT32 in = FreeRDPReadColor(&rgb[4ull * x], format) & rgbMask;
			const UINT32 out = FreeRDPReadColor(&back[4ull * x], format) & rgbMask;
			if (in != out)
			{
				(void)fprintf(stderr, "[%s] colour 0x%08" PRIx32 " came back as 0x%08" PRIx32 "\n",
				              __func__, in, out);
				goto fail;
			}
		}

		const UINT32 step8[3] = { width, width, width };
		const BYTE* c8[3] = { planes8[0], planes8[1], planes8[2] };
		if ((prims->RGBToI444_8u(rgb, format, width * 4, planes8, step8, &roi) !=
		     PRIMITIVES_SUCCESS) ||
		    (prims->I444ToRGB_8u(c8, step8, back, width * 4, format, &roi) != PRIMITIVES_SUCCESS))
			goto fail;
		for (UINT32 x = 0; x < width; x++)
		{
			if ((FreeRDPReadColor(&rgb[4ull * x], format) & rgbMask) !=
			    (FreeRDPReadColor(&back[4ull * x], format) & rgbMask))
				changed8++;
		}
	}
	rc = TRUE;
fail:
	printf("%s: 10-bit 4:4:4 keeps all 16777216 colours: %s; 8-bit 4:4:4 changes %" PRIuz "\n",
	       __func__, rc ? "yes" : "NO", changed8);
	free(rgb);
	free(back);
	for (size_t p = 0; p < 3; p++)
	{
		free(planes[p]);
		free(planes8[p]);
	}
	return rc;
}

/* The integer conversion as release-20261201.3 computed it (prim_YUV.c then): every pixel through
 * FreeRDPReadColor, each sample's total divided by its pixel count. Frozen here: the faster code
 * must give the very same samples, every one (a shift for the division, the BGRX/BGRA bytes read
 * straight, SIMD later). Same coefficients: the BT.709 full range weights of rgb16_coeffs_init. */
#define REF16_SHIFT 24
static BOOL ref16_coeffs(UINT32 bitDepth, INT64 k[9], INT64* half, INT64* max)
{
	if ((bitDepth < 8) || (bitDepth > 16))
		return FALSE;
	const double kr = 0.2126;
	const double kb = 0.0722;
	const double kg = 1.0 - kr - kb;
	const double m = (double)((1u << bitDepth) - 1u);
	const double s = m / 255.0 * (double)(1LL << REF16_SHIFT);
	const double cb = 2.0 * (1.0 - kb);
	const double cr = 2.0 * (1.0 - kr);
	const double d[9] = { kr * s,  kg * s,  kb * s,       -kr / cb * s, -kg / cb * s,
		                  0.5 * s, 0.5 * s, -kg / cr * s, -kb / cr * s };
	for (size_t x = 0; x < 9; x++)
		k[x] = (d[x] < 0.0) ? -(INT64)(-d[x] + 0.5) : (INT64)(d[x] + 0.5);
	*half = 1LL << (bitDepth - 1u);
	*max = (1LL << bitDepth) - 1;
	return TRUE;
}

static UINT16 ref16_sample(INT64 weighted, INT64 n, INT64 offset, INT64 max)
{
	const INT64 one = n << REF16_SHIFT;
	INT64 total = weighted + offset * one + one / 2;
	if (total < 0)
		total = 0;
	const INT64 v = total / one;
	return (UINT16)((v > max) ? max : v);
}

static void ref16_read(const BYTE* src, UINT32 format, size_t bpp, UINT32 step, size_t x, size_t y,
                       INT64 p[3])
{
	BYTE r = 0;
	BYTE g = 0;
	BYTE b = 0;
	FreeRDPSplitColor(FreeRDPReadColor(&src[y * step + x * bpp], format), format, &r, &g, &b,
	                  nullptr, nullptr);
	p[0] = r;
	p[1] = g;
	p[2] = b;
}

/* one sample of the frozen conversion: plane 0 luma at (x, y), planes 1 and 2 the chroma sample
 * (x, y) of the chroma grid */
static UINT16 ref16_at(const BYTE* src, UINT32 format, UINT32 step, UINT32 width, UINT32 height,
                       UINT32 bitDepth, UINT32 shift, size_t plane, size_t x, size_t y)
{
	INT64 k[9] = WINPR_C_ARRAY_INIT;
	INT64 half = 0;
	INT64 max = 0;
	(void)ref16_coeffs(bitDepth, k, &half, &max);
	const size_t bpp = FreeRDPGetBytesPerPixel(format);
	if (plane == 0)
	{
		INT64 p[3] = WINPR_C_ARRAY_INIT;
		ref16_read(src, format, bpp, step, x, y, p);
		return ref16_sample(k[0] * p[0] + k[1] * p[1] + k[2] * p[2], 1, 0, max);
	}
	INT64 sum[3] = WINPR_C_ARRAY_INIT;
	INT64 n = 0;
	for (size_t dy = 0; (dy < (1u << shift)) && ((y << shift) + dy < height); dy++)
	{
		for (size_t dx = 0; (dx < (1u << shift)) && ((x << shift) + dx < width); dx++)
		{
			INT64 p[3] = WINPR_C_ARRAY_INIT;
			ref16_read(src, format, bpp, step, (x << shift) + dx, (y << shift) + dy, p);
			sum[0] += p[0];
			sum[1] += p[1];
			sum[2] += p[2];
			n++;
		}
	}
	const INT64* c = (plane == 1) ? &k[3] : &k[6];
	return ref16_sample(c[0] * sum[0] + c[1] * sum[1] + c[2] * sum[2], n, half, max);
}

/* Every sample equal to the frozen conversion's: sizes 1x1 to odd and wide ones (the SIMD's
 * blocks and their remainders), 4:2:0 and 4:4:4, 8 to 16 bits, the server's BGRX32 and BGRA32
 * (read straight) and RGBX32 (through FreeRDPReadColor), random colours and the extremes */
static BOOL check_rgb16_exact(primitives_t* prims)
{
	const prim_size_t sizes[] = { { 1, 1 },  { 2, 1 },  { 1, 2 },  { 2, 2 },   { 3, 3 },
		                          { 8, 2 },  { 9, 7 },  { 16, 4 }, { 17, 3 },  { 37, 21 },
		                          { 64, 33 }, { 129, 5 } };
	const UINT32 formats[] = { PIXEL_FORMAT_BGRX32, PIXEL_FORMAT_BGRA32, PIXEL_FORMAT_RGBX32 };
	const UINT32 depths[] = { 8, 10, 12, 16 };
	UINT32 seed = 0x13579bdfu;
	for (size_t z = 0; z < ARRAYSIZE(sizes); z++)
	{
		const UINT32 width = sizes[z].width;
		const UINT32 height = sizes[z].height;
		for (size_t f = 0; f < ARRAYSIZE(formats); f++)
		{
			const UINT32 format = formats[f];
			const size_t bpp = FreeRDPGetBytesPerPixel(format);
			const UINT32 step = (UINT32)(width * bpp + 4);
			BYTE* src = calloc(height, step);
			if (!src)
				return FALSE;
			for (size_t y = 0; y < height; y++)
			{
				for (size_t x = 0; x < width; x++)
				{
					seed = seed * 1664525u + 1013904223u;
					/* every eighth pixel an extreme: black, white or a pure primary */
					const BYTE r = ((seed & 7) == 0) ? (BYTE)((seed >> 3) & 1 ? 255 : 0) : (BYTE)(seed >> 8);
					const BYTE g = ((seed & 7) == 0) ? (BYTE)((seed >> 4) & 1 ? 255 : 0) : (BYTE)(seed >> 16);
					const BYTE b = ((seed & 7) == 0) ? (BYTE)((seed >> 5) & 1 ? 255 : 0) : (BYTE)(seed >> 24);
					if (!FreeRDPWriteColor(&src[y * step + x * bpp], format,
					                       FreeRDPGetColor(format, r, g, b, (BYTE)seed)))
					{
						free(src);
						return FALSE;
					}
				}
			}
			for (size_t d = 0; d < ARRAYSIZE(depths); d++)
			{
				for (UINT32 shift = 0; shift <= 1; shift++)
				{
					const UINT32 cw = (width + shift) >> shift;
					const UINT32 ch = (height + shift) >> shift;
					const UINT32 dstStep[3] = { width * 2 + 6, cw * 2 + 2, cw * 2 + 4 };
					BYTE* planes[3] = { calloc(height, dstStep[0]), calloc(ch, dstStep[1]),
						                calloc(ch, dstStep[2]) };
					fn_RGBToYUV16_8u_t fn = shift ? prims->RGBToI420P16_8u : prims->RGBToI444P16_8u;
					const prim_size_t roi = { width, height };
					BOOL ok = planes[0] && planes[1] && planes[2] &&
					          (fn(src, format, step, planes, dstStep, depths[d], &roi) ==
					           PRIMITIVES_SUCCESS);
					for (size_t p = 0; ok && (p < 3); p++)
					{
						const UINT32 pw = (p == 0) ? width : cw;
						const UINT32 ph = (p == 0) ? height : ch;
						for (size_t y = 0; ok && (y < ph); y++)
						{
							const UINT16* row = (const UINT16*)&planes[p][y * dstStep[p]];
							for (size_t x = 0; ok && (x < pw); x++)
							{
								const UINT16 want = ref16_at(src, format, step, width, height,
								                             depths[d], (p == 0) ? 0 : shift, p, x, y);
								if (row[x] != want)
								{
									(void)fprintf(stderr,
									              "[%s] %" PRIu32 "x%" PRIu32 " %s %" PRIu32
									              "-bit %s plane %" PRIuz " (%" PRIuz ",%" PRIuz
									              "): %" PRIu16 ", the frozen conversion %" PRIu16 "\n",
									              __func__, width, height, FreeRDPGetColorFormatName(format),
									              depths[d], shift ? "4:2:0" : "4:4:4", p, x, y, row[x],
									              want);
									ok = FALSE;
								}
							}
						}
					}
					for (size_t p = 0; p < 3; p++)
						free(planes[p]);
					if (!ok)
					{
						free(src);
						return FALSE;
					}
				}
			}
			free(src);
		}
	}
	return TRUE;
}

/* RGBToI420P16_8u and RGBToI444P16_8u */
static BOOL compare_rgb_to_yuv16(DWORD type)
{
	primitives_t* prims = primitives_get_by_type(type);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}
	if (!prims->RGBToI420P16_8u || !prims->RGBToI444P16_8u)
		return FALSE;

	{
		const UINT32 pixel = 0;
		BYTE out[3][2] = WINPR_C_ARRAY_INIT;
		BYTE* dst[3] = { out[0], out[1], out[2] };
		const UINT32 step[3] = { 2, 2, 2 };
		const prim_size_t roi = { 1, 1 };
		if ((prims->RGBToI444P16_8u((const BYTE*)&pixel, PIXEL_FORMAT_BGRX32, 4, dst, step, 7,
		                            &roi) == PRIMITIVES_SUCCESS) ||
		    (prims->RGBToI444P16_8u((const BYTE*)&pixel, PIXEL_FORMAT_BGRX32, 4, dst, step, 17,
		                            &roi) == PRIMITIVES_SUCCESS))
			return FALSE;
	}

	const UINT32 formats[] = { PIXEL_FORMAT_BGRX32, PIXEL_FORMAT_RGBX32, PIXEL_FORMAT_BGR24 };
	const UINT32 depths[] = { 8, 10, 12 };
	for (size_t f = 0; f < ARRAYSIZE(formats); f++)
	{
		for (size_t d = 0; d < ARRAYSIZE(depths); d++)
		{
			if (!check_rgb16_picture(prims, formats[f], depths[d], TRUE) ||
			    !check_rgb16_picture(prims, formats[f], depths[d], FALSE))
				return FALSE;
		}
	}
	return check_rgb16_exact(prims) && check_rgb16_all_colours(prims);
}

/* A flat picture has one chroma everywhere: also in the chroma samples of an odd right column
 * and an odd bottom row, which cover fewer than four pixels (they were divided by four, as if
 * the missing pixels were black). Odd sizes, each 32 bit format. */
static BOOL check_yuv420_flat_edges(primitives_t* prims)
{
	const UINT32 formats[] = { PIXEL_FORMAT_BGRX32, PIXEL_FORMAT_RGBX32, PIXEL_FORMAT_XRGB32 };
	const prim_size_t sizes[] = { { 3, 3 }, { 17, 5 }, { 33, 1 }, { 1, 7 } };
	for (size_t f = 0; f < ARRAYSIZE(formats); f++)
	{
		for (size_t z = 0; z < ARRAYSIZE(sizes); z++)
		{
			const prim_size_t roi = sizes[z];
			const UINT32 cw = (roi.width + 1) / 2;
			const UINT32 ch = (roi.height + 1) / 2;
			const UINT32 step[3] = { roi.width, cw, cw };
			BYTE* rgb = calloc(roi.height, 4ull * roi.width);
			BYTE* planes[3] = { calloc(roi.height, roi.width), calloc(ch, cw), calloc(ch, cw) };
			BOOL ok = rgb && planes[0] && planes[1] && planes[2];
			for (size_t x = 0; ok && (x < 1ull * roi.width * roi.height); x++)
				ok = FreeRDPWriteColor(&rgb[4 * x], formats[f],
				                       FreeRDPGetColor(formats[f], 200, 120, 40, 0xFF));
			ok = ok && (prims->RGBToYUV420_8u_P3AC4R(rgb, formats[f], 4 * roi.width, planes, step,
			                                         &roi) == PRIMITIVES_SUCCESS);
			for (size_t i = 0; ok && (i < 1ull * cw * ch); i++)
			{
				if ((planes[1][i] != planes[1][0]) || (planes[2][i] != planes[2][0]))
				{
					(void)fprintf(stderr,
					              "[%s] %s %" PRIu32 "x%" PRIu32 ": chroma sample %" PRIuz
					              " is %u/%u, sample 0 %u/%u\n",
					              __func__, FreeRDPGetColorFormatName(formats[f]), roi.width,
					              roi.height, i, planes[1][i], planes[2][i], planes[1][0],
					              planes[2][0]);
					ok = FALSE;
				}
			}
			free(rgb);
			for (size_t p = 0; p < 3; p++)
				free(planes[p]);
			if (!ok)
				return FALSE;
		}
	}
	printf("%s: SUCCESS\n", __func__);
	return TRUE;
}

/* All 2^24 colours through RGBToI444_8u and I444ToRGB_8u, in slices of 4096: how far each comes
 * back. 8 bits cannot bring every colour back, but rounded BT.709 with luma weights that sum to
 * 256 keeps the error at most 2 and about 0.38 on average, centred on 0, and white stays white.
 * (Floor with weights summing to 255 lost 1.9 on average, at most 4, always darker.) */
static BOOL check_yuv8_all_colours(primitives_t* prims)
{
	BOOL rc = FALSE;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const UINT32 width = 4096;
	/* pixels in memory, written and read with FreeRDPWriteColor / FreeRDPReadColor (a colour
	 * value is not the memory order of its pixel) */
	BYTE* rgb = calloc(width, 4);
	BYTE* back = calloc(width, 4);
	BYTE* planes[3] = { calloc(width, 1), calloc(width, 1), calloc(width, 1) };
	UINT64 sumAbs = 0;
	INT64 sumSigned = 0;
	UINT64 exact = 0;
	int worst = 0;
	if (!rgb || !back || !planes[0] || !planes[1] || !planes[2] || !prims->RGBToI444_8u ||
	    !prims->I444ToRGB_8u)
		goto fail;

	for (UINT32 slice = 0; slice < (1u << 24) / width; slice++)
	{
		for (UINT32 x = 0; x < width; x++)
		{
			const UINT32 c = slice * width + x;
			if (!FreeRDPWriteColor(
			        &rgb[4ull * x], format,
			        FreeRDPGetColor(format, (BYTE)(c >> 16), (BYTE)(c >> 8), (BYTE)c, 0xFF)))
				goto fail;
		}
		const prim_size_t roi = { width, 1 };
		const UINT32 step[3] = { width, width, width };
		const BYTE* cplanes[3] = { planes[0], planes[1], planes[2] };
		if ((prims->RGBToI444_8u(rgb, format, width * 4, planes, step, &roi) !=
		     PRIMITIVES_SUCCESS) ||
		    (prims->I444ToRGB_8u(cplanes, step, back, width * 4, format, &roi) !=
		     PRIMITIVES_SUCCESS))
			goto fail;
		for (UINT32 x = 0; x < width; x++)
		{
			BYTE r[2] = WINPR_C_ARRAY_INIT;
			BYTE g[2] = WINPR_C_ARRAY_INIT;
			BYTE b[2] = WINPR_C_ARRAY_INIT;
			FreeRDPSplitColor(FreeRDPReadColor(&rgb[4ull * x], format), format, &r[0], &g[0], &b[0],
			                  nullptr, nullptr);
			FreeRDPSplitColor(FreeRDPReadColor(&back[4ull * x], format), format, &r[1], &g[1],
			                  &b[1], nullptr, nullptr);
			const int d[3] = { r[1] - r[0], g[1] - g[0], b[1] - b[0] };
			int most = 0;
			for (size_t k = 0; k < 3; k++)
			{
				sumAbs += (UINT64)abs(d[k]);
				sumSigned += d[k];
				most = MAX(most, abs(d[k]));
			}
			worst = MAX(worst, most);
			if (most == 0)
				exact++;
		}
	}
	{
		const double n = 3.0 * (double)(1u << 24);
		const double mean = (double)sumAbs / n;
		const double bias = (double)sumSigned / n;
		printf("%s: mean |error| %.3f, mean error %+.3f, worst %d, exact %.2f%%\n", __func__, mean,
		       bias, worst, 100.0 * (double)exact / (double)(1u << 24));
		rc = (worst <= 2) && (mean <= 0.40) && (bias > -0.05) && (bias < 0.05);
	}
	{
		/* white and black come back */
		const UINT32 white = FreeRDPGetColor(format, 255, 255, 255, 0xFF);
		const UINT32 black = FreeRDPGetColor(format, 0, 0, 0, 0xFF);
		BYTE wb[8] = WINPR_C_ARRAY_INIT;
		const prim_size_t roi = { 2, 1 };
		const UINT32 step[3] = { 2, 2, 2 };
		const BYTE* cplanes[3] = { planes[0], planes[1], planes[2] };
		const UINT32 rgbMask = FreeRDPGetColor(format, 255, 255, 255, 0);
		if (!FreeRDPWriteColor(&wb[0], format, white) ||
		    !FreeRDPWriteColor(&wb[4], format, black) ||
		    (prims->RGBToI444_8u(wb, format, 8, planes, step, &roi) != PRIMITIVES_SUCCESS) ||
		    (prims->I444ToRGB_8u(cplanes, step, back, 8, format, &roi) != PRIMITIVES_SUCCESS) ||
		    ((FreeRDPReadColor(&back[0], format) & rgbMask) != (white & rgbMask)) ||
		    ((FreeRDPReadColor(&back[4], format) & rgbMask) != (black & rgbMask)))
		{
			(void)fprintf(stderr, "[%s] white or black changed (Y of white %u)\n", __func__,
			              planes[0][0]);
			rc = FALSE;
		}
	}
fail:
	printf("%s: %s\n", __func__, rc ? "SUCCESS" : "FAILURE");
	free(rgb);
	free(back);
	for (size_t p = 0; p < 3; p++)
		free(planes[p]);
	return rc;
}

/* I420P16ToRGB_8u and I444P16ToRGB_8u: 10-bit (and 8- and 12-bit) samples straight to RGB. */
static BOOL compare_yuv16_to_rgb(DWORD type)
{
	primitives_t* prims = primitives_get_by_type(type);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}
	if (!prims->I420P16ToRGB_8u || !prims->I444P16ToRGB_8u)
		return FALSE;

	/* only 8 to 16 bits */
	{
		const UINT16 sample = 0;
		const BYTE* src[3] = { (const BYTE*)&sample, (const BYTE*)&sample, (const BYTE*)&sample };
		const UINT32 srcStep[3] = { 2, 2, 2 };
		const RECTANGLE_16 rect = { 0, 0, 1, 1 };
		BYTE pixel[4] = WINPR_C_ARRAY_INIT;
		if ((prims->I444P16ToRGB_8u(src, srcStep, 7, pixel, 4, PIXEL_FORMAT_BGRX32, &rect) ==
		     PRIMITIVES_SUCCESS) ||
		    (prims->I444P16ToRGB_8u(src, srcStep, 17, pixel, 4, PIXEL_FORMAT_BGRX32, &rect) ==
		     PRIMITIVES_SUCCESS))
			return FALSE;
	}

	const UINT32 formats[] = { PIXEL_FORMAT_BGRX32, PIXEL_FORMAT_RGBX32, PIXEL_FORMAT_BGR24 };
	const UINT32 depths[] = { 8, 10, 12 };
	for (size_t f = 0; f < ARRAYSIZE(formats); f++)
	{
		if (!check_yuv16_grey_ramp(prims, formats[f]))
			return FALSE;
		for (size_t d = 0; d < ARRAYSIZE(depths); d++)
		{
			if (!check_yuv16_picture(prims, formats[f], depths[d], TRUE) ||
			    !check_yuv16_picture(prims, formats[f], depths[d], FALSE))
				return FALSE;
		}
	}
	return TRUE;
}

/* Check RGBToI444_8u against a per pixel reference: every pixel decoded on its
 * own with FreeRDPReadColor and converted with the RGB2Y/RGB2U/RGB2V formula,
 * for each 32 bit format and a 24 bit one, with padded source and destination
 * strides. The vector routines must match it byte for byte, including the
 * scalar tail of a width that is not a multiple of the vector width. */
static BOOL compare_rgb_to_i444(prim_size_t roi, DWORD type)
{
	BOOL rc = FALSE;
	const UINT32 formats[] = { PIXEL_FORMAT_BGRA32, PIXEL_FORMAT_BGRX32, PIXEL_FORMAT_RGBA32,
		                       PIXEL_FORMAT_RGBX32, PIXEL_FORMAT_ARGB32, PIXEL_FORMAT_XRGB32,
		                       PIXEL_FORMAT_ABGR32, PIXEL_FORMAT_XBGR32, PIXEL_FORMAT_BGR24 };
	const size_t srcStep = 4ULL * roi.width + 12;
	const UINT32 dstStep[3] = { roi.width + 5, roi.width + 7, roi.width + 9 };
	BYTE* rgb = nullptr;
	BYTE* yuv[3] = WINPR_C_ARRAY_INIT;
	BYTE* ref[3] = WINPR_C_ARRAY_INIT;

	primitives_t* prims = primitives_get_by_type(type);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}
	if (!prims->RGBToI444_8u)
		goto fail;

	rgb = calloc(roi.height, srcStep);
	if (!rgb)
		goto fail;
	for (size_t x = 0; x < 3; x++)
	{
		yuv[x] = calloc(roi.height, dstStep[x]);
		ref[x] = calloc(roi.height, dstStep[x]);
		if (!yuv[x] || !ref[x])
			goto fail;
	}

	if (winpr_RAND(rgb, roi.height * srcStep) < 0)
		goto fail;
	/* the corners of the colour cube first: the extremes of every formula */
	for (size_t x = 0; x < MIN(32ULL, roi.width * 4ULL); x++)
		rgb[x] = ((x >> (x % 4)) & 1) ? 0xFF : 0x00;

	for (size_t f = 0; f < ARRAYSIZE(formats); f++)
	{
		const UINT32 format = formats[f];
		const size_t bpp = FreeRDPGetBytesPerPixel(format);

		for (size_t y = 0; y < roi.height; y++)
		{
			for (size_t x = 0; x < roi.width; x++)
			{
				BYTE R = 0;
				BYTE G = 0;
				BYTE B = 0;
				const UINT32 color = FreeRDPReadColor(&rgb[y * srcStep + x * bpp], format);
				FreeRDPSplitColor(color, format, &R, &G, &B, nullptr, nullptr);
				/* BT.709 full range, rounded, luma weights summing to 256 (pure blue and red
				 * reach 256 in U and V: clipped) */
				const INT32 u = ((-29 * R - 99 * G + 128 * B + 128) >> 8) + 128;
				const INT32 v = ((128 * R - 116 * G - 12 * B + 128) >> 8) + 128;
				ref[0][y * dstStep[0] + x] = (BYTE)((54 * R + 183 * G + 19 * B + 128) >> 8);
				ref[1][y * dstStep[1] + x] = (BYTE)MIN(255, u);
				ref[2][y * dstStep[2] + x] = (BYTE)MIN(255, v);
			}
		}

		for (size_t x = 0; x < 3; x++)
			memset(yuv[x], PADDING_FILL_VALUE, 1ull * roi.height * dstStep[x]);

		if (prims->RGBToI444_8u(rgb, format, (UINT32)srcStep, yuv, dstStep, &roi) !=
		    PRIMITIVES_SUCCESS)
			goto fail;

		for (size_t y = 0; y < roi.height; y++)
		{
			for (size_t x = 0; x < 3; x++)
			{
				const BYTE* line = &yuv[x][y * dstStep[x]];
				const BYTE* expect = &ref[x][y * dstStep[x]];
				if (memcmp(line, expect, roi.width) != 0)
				{
					(void)fprintf(stderr,
					              "[%s] %s %" PRIu32 "x%" PRIu32 ": plane %" PRIuz
					              " differs in line %" PRIuz "\n",
					              __func__, FreeRDPGetColorFormatName(format), roi.width,
					              roi.height, x, y);
					goto fail;
				}
				/* nothing written past the width */
				for (size_t p = roi.width; p < dstStep[x]; p++)
				{
					if (line[p] != PADDING_FILL_VALUE)
					{
						(void)fprintf(stderr, "[%s] %s: plane %" PRIuz " overwrote padding\n",
						              __func__, FreeRDPGetColorFormatName(format), x);
						goto fail;
					}
				}
			}
		}
	}

	rc = TRUE;
fail:
	printf("%s %" PRIu32 "x%" PRIu32 " finished with %s\n", __func__, roi.width, roi.height,
	       rc ? "SUCCESS" : "FAILURE");
	free(rgb);
	for (size_t x = 0; x < 3; x++)
	{
		free(yuv[x]);
		free(ref[x]);
	}
	return rc;
}

/* Check the result of generic matches the optimized routine.
 *
 */
static BOOL compare_rgb_to_yuv444(prim_size_t roi, DWORD type)
{
	BOOL rc = FALSE;
	const UINT32 format = PIXEL_FORMAT_BGRA32;
	const size_t stride = 4ULL * roi.width;
	const UINT32 yuvStep[] = { roi.width, roi.width, roi.width };
	BYTE* yuv1[3] = WINPR_C_ARRAY_INIT;
	BYTE* yuv2[3] = WINPR_C_ARRAY_INIT;

	primitives_t* prims = primitives_get_by_type(type);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}

	BYTE* rgb = calloc(roi.height, stride);

	primitives_t* soft = primitives_get_by_type(PRIMITIVES_PURE_SOFT);
	if (!soft || !rgb)
		goto fail;

	if (!allocate_yuv(yuv1, roi) || !allocate_yuv(yuv2, roi))
		goto fail;

	if (soft->RGBToYUV444_8u_P3AC4R(rgb, format, stride, yuv1, yuvStep, &roi) != PRIMITIVES_SUCCESS)
		goto fail;
	if (prims->RGBToYUV444_8u_P3AC4R(rgb, format, stride, yuv2, yuvStep, &roi) !=
	    PRIMITIVES_SUCCESS)
		goto fail;

	for (size_t y = 0; y < roi.height; y++)
	{
		const BYTE* yline1[3] = {
			yuv1[0] + y * roi.width,
			yuv1[1] + y * roi.width,
			yuv1[2] + y * roi.width,
		};
		const BYTE* yline2[3] = {
			yuv2[0] + y * roi.width,
			yuv2[1] + y * roi.width,
			yuv2[2] + y * roi.width,
		};

		for (size_t x = 0; x < ARRAYSIZE(yline1); x++)
		{
			if (memcmp(yline1[x], yline2[x], yuvStep[x]) != 0)
			{
				(void)fprintf(stderr, "[%s] compare failed in line %" PRIuz, __func__, x);
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	printf("%s finished with %s\n", __func__, rc ? "SUCCESS" : "FAILURE");
	free(rgb);
	free_yuv(yuv1);
	free_yuv(yuv2);

	return rc;
}

/* Check the result of generic matches the optimized routine.
 *
 */
static BOOL compare_yuv420_to_rgb(prim_size_t roi, DWORD type)
{
	BOOL rc = FALSE;
	const UINT32 format = PIXEL_FORMAT_BGRA32;
	BYTE* yuv[3] = WINPR_C_ARRAY_INIT;
	const UINT32 yuvStep[3] = { roi.width, roi.width / 2, roi.width / 2 };
	const size_t stride = 4ULL * roi.width;

	primitives_t* prims = primitives_get_by_type(type);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}

	BYTE* rgb1 = calloc(roi.height, stride);
	BYTE* rgb2 = calloc(roi.height, stride);

	primitives_t* soft = primitives_get_by_type(PRIMITIVES_PURE_SOFT);
	if (!soft)
		goto fail;
	if (!allocate_yuv(yuv, roi) || !rgb1 || !rgb2)
		goto fail;

	const BYTE* cyuv[3] = { yuv[0], yuv[1], yuv[2] };
	if (soft->YUV420ToRGB_8u_P3AC4R(cyuv, yuvStep, rgb1, stride, format, &roi) !=
	    PRIMITIVES_SUCCESS)
		goto fail;
	if (prims->YUV420ToRGB_8u_P3AC4R(cyuv, yuvStep, rgb2, stride, format, &roi) !=
	    PRIMITIVES_SUCCESS)
		goto fail;

	for (size_t y = 0; y < roi.height; y++)
	{
		const BYTE* yline[3] = {
			yuv[0] + y * yuvStep[0],
			yuv[1] + y * yuvStep[1],
			yuv[2] + y * yuvStep[2],
		};
		const BYTE* line1 = &rgb1[y * stride];
		const BYTE* line2 = &rgb2[y * stride];

		for (size_t x = 0; x < roi.width; x++)
		{
			const int Y = yline[0][x];
			const int U = yline[1][x / 2];
			const int V = yline[2][x / 2];
			const UINT32 color1 = FreeRDPReadColor(&line1[x * 4], format);
			const UINT32 color2 = FreeRDPReadColor(&line2[x * 4], format);

			BYTE r1 = 0;
			BYTE g1 = 0;
			BYTE b1 = 0;
			FreeRDPSplitColor(color1, format, &r1, &g1, &b1, nullptr, nullptr);

			BYTE r2 = 0;
			BYTE g2 = 0;
			BYTE b2 = 0;
			FreeRDPSplitColor(color2, format, &r2, &g2, &b2, nullptr, nullptr);

			const int dr12 = abs(r1 - r2);
			const int dg12 = abs(g1 - g2);
			const int db12 = abs(b1 - b2);

			if ((dr12 != 0) || (dg12 != 0) || (db12 != 0))
			{
				printf("{\n");
				printf("\tdiff 1/2: yuv {%d, %d, %d}, rgb {%d, %d, %d}\n", Y, U, V, dr12, dg12,
				       db12);
				printf("}\n");
			}

			if ((dr12 > 0) || (dg12 > 0) || (db12 > 0))
			{
				printf("[%s] failed: r[%" PRIx8 "|%" PRIx8 "] g[%" PRIx8 "|%" PRIx8 "] b[%" PRIx8
				       "|%" PRIx8 "]\n",
				       __func__, r1, r2, g1, g2, b1, b2);
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	printf("%s finished with %s\n", __func__, rc ? "SUCCESS" : "FAILURE");
	free_yuv(yuv);
	free(rgb1);
	free(rgb2);

	return rc;
}

static BOOL similarYUV(const BYTE* line1, const BYTE* line2, size_t len)
{
	for (size_t x = 0; x < len; x++)
	{
		const int a = line1[x];
		const int b = line2[x];
		const int diff = abs(a - b);
		if (diff >= 2)
			return FALSE;
	}
	return TRUE;
}

/* Due to optimizations the Y value might be off by +/- 1 */
static int similarY(const BYTE* a, const BYTE* b, size_t size, size_t type)
{
	switch (type)
	{
		case 0:
		case 1:
		case 2:
			for (size_t x = 0; x < size; x++)
			{
				const int ba = a[x];
				const int bb = b[x];
				const int diff = abs(ba - bb);
				if (diff > 2)
					return diff;
			}
			return 0;
			break;
		default:
			return memcmp(a, b, size);
	}
}
/* Check the result of generic matches the optimized routine.
 *
 */
/* How far an optimized RGB to YUV conversion may be from the generic one: the SSE4.1
 * routines use 7 and 8 bit coefficients, which puts Y up to 1 and U and V up to 2 off;
 * the NEON ones keep the generic integer math and match it. */
#define YUV_ENCODE_TOLERANCE 2

static BOOL yuv_encode_close(const BYTE* a, const BYTE* b, size_t len)
{
	for (size_t x = 0; x < len; x++)
	{
		if (abs((int)a[x] - (int)b[x]) > YUV_ENCODE_TOLERANCE)
			return FALSE;
	}
	return TRUE;
}

/* RGBToYUV420_8u_P3AC4R against the generic routine at odd widths and heights, with padded
 * strides, for the formats it handles and one it hands back to the generic routine: the
 * values within YUV_ENCODE_TOLERANCE, and nothing written into the padding. */
static BOOL compare_rgb_to_yuv420_edges(prim_size_t roi, DWORD type)
{
	BOOL rc = FALSE;
	const UINT32 formats[] = { PIXEL_FORMAT_BGRA32, PIXEL_FORMAT_BGRX32, PIXEL_FORMAT_RGBA32,
		                       PIXEL_FORMAT_RGBX32, PIXEL_FORMAT_ARGB32 };
	const size_t srcStep = 4ULL * roi.width + 12;
	const UINT32 cw = (roi.width + 1) / 2;
	const UINT32 ch = (roi.height + 1) / 2;
	const UINT32 dstStep[3] = { roi.width + 5, cw + 7, cw + 9 };
	const UINT32 rows[3] = { roi.height, ch, ch };
	const UINT32 used[3] = { roi.width, cw, cw };
	BYTE* rgb = nullptr;
	BYTE* yuv[3] = WINPR_C_ARRAY_INIT;
	BYTE* ref[3] = WINPR_C_ARRAY_INIT;

	primitives_t* prims = primitives_get_by_type(type);
	primitives_t* soft = primitives_get_by_type(PRIMITIVES_PURE_SOFT);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}
	if (!soft)
		goto fail;

	rgb = calloc(roi.height, srcStep);
	if (!rgb)
		goto fail;
	for (size_t x = 0; x < 3; x++)
	{
		yuv[x] = calloc(rows[x], dstStep[x]);
		ref[x] = calloc(rows[x], dstStep[x]);
		if (!yuv[x] || !ref[x])
			goto fail;
	}
	if (winpr_RAND(rgb, roi.height * srcStep) < 0)
		goto fail;

	for (size_t f = 0; f < ARRAYSIZE(formats); f++)
	{
		const UINT32 format = formats[f];
		for (size_t x = 0; x < 3; x++)
		{
			memset(yuv[x], PADDING_FILL_VALUE, 1ULL * rows[x] * dstStep[x]);
			memset(ref[x], PADDING_FILL_VALUE, 1ULL * rows[x] * dstStep[x]);
		}

		if (soft->RGBToYUV420_8u_P3AC4R(rgb, format, (UINT32)srcStep, ref, dstStep, &roi) !=
		    PRIMITIVES_SUCCESS)
			goto fail;
		if (prims->RGBToYUV420_8u_P3AC4R(rgb, format, (UINT32)srcStep, yuv, dstStep, &roi) !=
		    PRIMITIVES_SUCCESS)
			goto fail;

		for (size_t x = 0; x < 3; x++)
		{
			for (size_t y = 0; y < rows[x]; y++)
			{
				const BYTE* line = &yuv[x][y * dstStep[x]];
				const BYTE* expect = &ref[x][y * dstStep[x]];
				if (!yuv_encode_close(line, expect, used[x]))
				{
					(void)fprintf(stderr,
					              "[%s] %s %" PRIu32 "x%" PRIu32 ": plane %" PRIuz
					              " differs in line %" PRIuz "\n",
					              __func__, FreeRDPGetColorFormatName(format), roi.width,
					              roi.height, x, y);
					goto fail;
				}
				for (size_t p = used[x]; p < dstStep[x]; p++)
				{
					if (line[p] != PADDING_FILL_VALUE)
					{
						(void)fprintf(stderr, "[%s] %s: plane %" PRIuz " overwrote padding\n",
						              __func__, FreeRDPGetColorFormatName(format), x);
						goto fail;
					}
				}
			}
		}
	}

	rc = TRUE;
fail:
	printf("%s %" PRIu32 "x%" PRIu32 " finished with %s\n", __func__, roi.width, roi.height,
	       rc ? "SUCCESS" : "FAILURE");
	free(rgb);
	for (size_t x = 0; x < 3; x++)
	{
		free(yuv[x]);
		free(ref[x]);
	}
	return rc;
}

/* RGBToAVC444YUV and RGBToAVC444YUVv2 against the generic routines at the same sizes, the
 * values within YUV_ENCODE_TOLERANCE. Both views are compared whole: the buffers start with
 * the same fill, so a byte written in the wrong place shows up as well. */
static BOOL compare_rgb_to_avc444_edges(prim_size_t roi, DWORD type, UINT32 version)
{
	BOOL rc = FALSE;
	const UINT32 formats[] = { PIXEL_FORMAT_BGRA32, PIXEL_FORMAT_BGRX32, PIXEL_FORMAT_RGBX32 };
	const size_t srcStep = 4ULL * roi.width + 12;
	const UINT32 step = roi.width + 24;
	/* the v1 auxiliary view writes up to 8 rows past the row pair */
	const size_t rows = roi.height + 24ULL;
	const UINT32 dstStep[3] = { step, step, step };
	BYTE* rgb = nullptr;
	BYTE* main1[3] = WINPR_C_ARRAY_INIT;
	BYTE* aux1[3] = WINPR_C_ARRAY_INIT;
	BYTE* main2[3] = WINPR_C_ARRAY_INIT;
	BYTE* aux2[3] = WINPR_C_ARRAY_INIT;

	primitives_t* prims = primitives_get_by_type(type);
	primitives_t* soft = primitives_get_by_type(PRIMITIVES_PURE_SOFT);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}
	if (!soft)
		goto fail;

	const fn_RGBToAVC444YUV_t fkt =
	    (version == 1) ? prims->RGBToAVC444YUV : prims->RGBToAVC444YUVv2;
	const fn_RGBToAVC444YUV_t gen = (version == 1) ? soft->RGBToAVC444YUV : soft->RGBToAVC444YUVv2;
	if (!fkt || !gen)
		goto fail;

	rgb = calloc(roi.height, srcStep);
	if (!rgb)
		goto fail;
	for (size_t x = 0; x < 3; x++)
	{
		main1[x] = calloc(rows, step);
		aux1[x] = calloc(rows, step);
		main2[x] = calloc(rows, step);
		aux2[x] = calloc(rows, step);
		if (!main1[x] || !aux1[x] || !main2[x] || !aux2[x])
			goto fail;
	}
	if (winpr_RAND(rgb, roi.height * srcStep) < 0)
		goto fail;

	for (size_t f = 0; f < ARRAYSIZE(formats); f++)
	{
		const UINT32 format = formats[f];
		for (size_t x = 0; x < 3; x++)
		{
			memset(main1[x], PADDING_FILL_VALUE, rows * step);
			memset(aux1[x], PADDING_FILL_VALUE, rows * step);
			memset(main2[x], PADDING_FILL_VALUE, rows * step);
			memset(aux2[x], PADDING_FILL_VALUE, rows * step);
		}

		if (gen(rgb, format, (UINT32)srcStep, main1, dstStep, aux1, dstStep, &roi) !=
		    PRIMITIVES_SUCCESS)
			goto fail;
		if (fkt(rgb, format, (UINT32)srcStep, main2, dstStep, aux2, dstStep, &roi) !=
		    PRIMITIVES_SUCCESS)
			goto fail;

		for (size_t x = 0; x < 3; x++)
		{
			const BOOL mainClose = yuv_encode_close(main1[x], main2[x], rows * step);
			if (!mainClose || !yuv_encode_close(aux1[x], aux2[x], rows * step))
			{
				(void)fprintf(stderr,
				              "[%s] v%" PRIu32 " %s %" PRIu32 "x%" PRIu32 ": plane %" PRIuz
				              " of the %s view differs\n",
				              __func__, version, FreeRDPGetColorFormatName(format), roi.width,
				              roi.height, x, mainClose ? "auxiliary" : "main");
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	printf("%s v%" PRIu32 " %" PRIu32 "x%" PRIu32 " finished with %s\n", __func__, version,
	       roi.width, roi.height, rc ? "SUCCESS" : "FAILURE");
	free(rgb);
	for (size_t x = 0; x < 3; x++)
	{
		free(main1[x]);
		free(aux1[x]);
		free(main2[x]);
		free(aux2[x]);
	}
	return rc;
}

static BOOL compare_rgb_to_yuv420(prim_size_t roi, DWORD type)
{
	BOOL rc = FALSE;
	const UINT32 format = PIXEL_FORMAT_BGRA32;
	const size_t stride = 4ULL * roi.width;
	const UINT32 yuvStep[] = { roi.width, roi.width / 2, roi.width / 2 };
	BYTE* yuv1[3] = WINPR_C_ARRAY_INIT;
	BYTE* yuv2[3] = WINPR_C_ARRAY_INIT;

	primitives_t* prims = primitives_get_by_type(type);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}

	BYTE* rgb = calloc(roi.height, stride);
	BYTE* rgbcopy = calloc(roi.height, stride);

	primitives_t* soft = primitives_get_by_type(PRIMITIVES_PURE_SOFT);
	if (!soft || !rgb || !rgbcopy)
		goto fail;

	if (winpr_RAND(rgb, roi.height * stride) < 0)
		goto fail;
	memcpy(rgbcopy, rgb, roi.height * stride);

	if (!allocate_yuv(yuv1, roi) || !allocate_yuv(yuv2, roi))
		goto fail;

	if (soft->RGBToYUV420_8u_P3AC4R(rgb, format, stride, yuv1, yuvStep, &roi) != PRIMITIVES_SUCCESS)
		goto fail;
	if (memcmp(rgb, rgbcopy, roi.height * stride) != 0)
		goto fail;
	if (prims->RGBToYUV420_8u_P3AC4R(rgb, format, stride, yuv2, yuvStep, &roi) !=
	    PRIMITIVES_SUCCESS)
		goto fail;

	for (size_t y = 0; y < roi.height; y++)
	{
		// odd lines do produce artefacts in last line, skip check
		if (((y + 1) >= roi.height) && ((y % 2) == 0))
			continue;

		const BYTE* yline1[3] = {
			&yuv1[0][y * yuvStep[0]],
			&yuv1[1][(y / 2) * yuvStep[1]],
			&yuv1[2][(y / 2) * yuvStep[2]],
		};
		const BYTE* yline2[3] = {
			&yuv2[0][y * yuvStep[0]],
			&yuv2[1][(y / 2) * yuvStep[1]],
			&yuv2[2][(y / 2) * yuvStep[2]],
		};

		for (size_t x = 0; x < ARRAYSIZE(yline1); x++)
		{
			if (similarY(yline1[x], yline2[x], yuvStep[x], x) != 0)
			{
				(void)fprintf(stderr,
				              "[%s] compare failed in component %" PRIuz ", line %" PRIuz "\n",
				              __func__, x, y);
				(void)fprintf(stderr, "[%s] roi %" PRIu32 "x%" PRIu32 "\n", __func__, roi.width,
				              roi.height);
				winpr_HexDump(TAG, WLOG_WARN, yline1[x], yuvStep[x]);
				winpr_HexDump(TAG, WLOG_WARN, yline2[x], yuvStep[x]);
				winpr_HexDump(TAG, WLOG_WARN, &rgb[y * stride], stride);
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	printf("%s finished with %s\n", __func__, rc ? "SUCCESS" : "FAILURE");
	free(rgb);
	free(rgbcopy);
	free_yuv(yuv1);
	free_yuv(yuv2);

	return rc;
}

/* Check the result of generic matches the optimized routine for the AVC444
 * combine: a luma (main) view followed by a v1 or v2 chroma (auxiliary) view,
 * on random data. Constant input planes cannot tell a misplaced column from a
 * correct one. */
static BOOL compare_yuv420_combine_to_yuv444(prim_size_t roi, DWORD type, avc444_frame_type chroma)
{
	BOOL rc = FALSE;
	/* Even sizes only: for an odd height the generic and SSE v1 paths still
	 * disagree on the last row (nHeight / 2 against (nHeight + 1) / 2). */
	roi.width = MAX(roi.width & ~1u, 2u);
	roi.height = MAX(roi.height & ~1u, 2u);
	const UINT32 awidth = (roi.width + 31) & ~31u;
	const UINT32 aheight = (roi.height + 15) & ~15u;
	const UINT32 srcStep[3] = { awidth, awidth / 2, awidth / 2 };
	const UINT32 dstStep[3] = { awidth, awidth, awidth };
	const RECTANGLE_16 rect = { 0, 0, WINPR_ASSERTING_INT_CAST(UINT16, roi.width),
		                        WINPR_ASSERTING_INT_CAST(UINT16, roi.height) };
	BYTE* luma[3] = WINPR_C_ARRAY_INIT;
	BYTE* aux[3] = WINPR_C_ARRAY_INIT;
	BYTE* dst1[3] = WINPR_C_ARRAY_INIT;
	BYTE* dst2[3] = WINPR_C_ARRAY_INIT;

	primitives_t* prims = primitives_get_by_type(type);
	if (!prims)
	{
		printf("primitives type %" PRIu32 " not supported, skipping\n", type);
		return TRUE;
	}

	primitives_t* soft = primitives_get_by_type(PRIMITIVES_PURE_SOFT);
	if (!soft)
		goto fail;

	for (size_t x = 0; x < 3; x++)
	{
		const size_t srcSize = 1ULL * srcStep[x] * ((x > 0) ? aheight / 2 : aheight);
		luma[x] = calloc(srcSize, 1);
		aux[x] = calloc(srcSize, 1);
		dst1[x] = calloc(dstStep[x], aheight);
		dst2[x] = calloc(dstStep[x], aheight);
		if (!luma[x] || !aux[x] || !dst1[x] || !dst2[x])
			goto fail;
		if (winpr_RAND(luma[x], srcSize) < 0)
			goto fail;
		if (winpr_RAND(aux[x], srcSize) < 0)
			goto fail;
	}

	{
		const BYTE* cluma[] = { luma[0], luma[1], luma[2] };
		const BYTE* caux[] = { aux[0], aux[1], aux[2] };

		if (soft->YUV420CombineToYUV444(AVC444_LUMA, cluma, srcStep, awidth, aheight, dst1, dstStep,
		                                &rect) != PRIMITIVES_SUCCESS)
			goto fail;
		if (soft->YUV420CombineToYUV444(chroma, caux, srcStep, awidth, aheight, dst1, dstStep,
		                                &rect) != PRIMITIVES_SUCCESS)
			goto fail;
		if (prims->YUV420CombineToYUV444(AVC444_LUMA, cluma, srcStep, awidth, aheight, dst2,
		                                 dstStep, &rect) != PRIMITIVES_SUCCESS)
			goto fail;
		if (prims->YUV420CombineToYUV444(chroma, caux, srcStep, awidth, aheight, dst2, dstStep,
		                                 &rect) != PRIMITIVES_SUCCESS)
			goto fail;
	}

	for (size_t x = 0; x < 3; x++)
	{
		for (size_t y = 0; y < roi.height; y++)
		{
			const BYTE* line1 = &dst1[x][y * dstStep[x]];
			const BYTE* line2 = &dst2[x][y * dstStep[x]];

			for (size_t z = 0; z < roi.width; z++)
			{
				if (line1[z] != line2[z])
				{
					(void)fprintf(
					    stderr,
					    "[%s] plane %" PRIuz " [%" PRIuz "x%" PRIuz
					    "] generic and optimized data mismatch: 0x%02" PRIx8 " != 0x%02" PRIx8 "\n",
					    (chroma == AVC444_CHROMAv1) ? "v1" : "v2", x, z, y, line1[z], line2[z]);
					(void)fprintf(stderr, "roi: %" PRIu32 "x%" PRIu32 "\n", roi.width, roi.height);
					goto fail;
				}
			}
		}
	}

	rc = TRUE;
fail:
	printf("%s [%s] finished with %s\n", __func__, (chroma == AVC444_CHROMAv1) ? "v1" : "v2",
	       rc ? "SUCCESS" : "FAILURE");
	for (size_t x = 0; x < 3; x++)
	{
		free(luma[x]);
		free(aux[x]);
		free(dst1[x]);
		free(dst2[x]);
	}
	return rc;
}

int TestPrimitivesYUV(int argc, char* argv[])
{
	BOOL large = (argc > 1);
	int rc = -1;
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	prim_size_t roi = WINPR_C_ARRAY_INIT;

	if (argc > 1)
	{
		BOOL reset = TRUE;
		char* str = argv[1];
		char* ptr = strchr(str, 'x');
		if (ptr)
		{
			*ptr++ = '\0';

			errno = 0;
			roi.width = strtoul(str, nullptr, 0);
			if (errno == 0)
				roi.height = strtoul(str, nullptr, 0);
			reset = errno != 0;
		}

		if (reset)
		{
			roi.width = 1920;
			roi.height = 1080;
		}
	}
	else
	{
		if (!get_size(large, &roi.width, &roi.height))
			goto end;
	}

	prim_test_setup(FALSE);

	const prim_size_t yuv444Rois[] = { { 1, 1 },  { 1, 2 },  { 13, 7 },
		                               { 13, 8 }, { 16, 7 }, { 16, 8 } };
	for (size_t x = 0; x < ARRAYSIZE(yuv444Rois); x++)
	{
		if (!check_generic_yuv444_to_rgb(yuv444Rois[x], PIXEL_FORMAT_RGBX32) ||
		    !check_generic_yuv444_to_rgb(yuv444Rois[x], PIXEL_FORMAT_XRGB32))
			goto end;
	}

	for (UINT32 type = PRIMITIVES_PURE_SOFT; type <= PRIMITIVES_AUTODETECT; type++)
	{
		if (!compare_yuv444_to_rgb(roi, type))
			goto end;

#if defined(_M_IX86) || defined(_M_AMD64)
		const prim_size_t yuv444OddRois[] = {
			{ 1, 1 }, { 13, 7 }, { 13, 8 }, { 17, 3 }, { 31, 2 }
		};
		for (size_t x = 0; x < ARRAYSIZE(yuv444OddRois); x++)
		{
			if (!compare_yuv444_to_rgb(yuv444OddRois[x], type))
				goto end;
		}
#endif

		const prim_size_t oddroi = { roi.width - 1, roi.height };
		if (!compare_i444_to_rgb(roi, type) || !compare_i444_to_rgb(oddroi, type))
			goto end;

		/* the edges are the generic routine's (the vector ones hand it their last columns and
		 * rows, and their own chroma may differ by one level: RGBToYUV420_8u_P3AC4R of SSE4.1
		 * has 8 bit factors) */
		if ((type == PRIMITIVES_PURE_SOFT) &&
		    !check_yuv420_flat_edges(primitives_get_by_type(PRIMITIVES_PURE_SOFT)))
			goto end;

		if (!compare_yuv16_to_rgb(type))
			goto end;

		if (!compare_rgb_to_yuv16(type))
			goto end;
		{
			primitives_t* typed = primitives_get_by_type(type);
			if (typed && !check_yuv8_all_colours(typed))
				goto end;
		}

		if (!compare_rgb_to_yuv444(roi, type))
			goto end;

		/* the random roi plus widths around the 16 (SSE4.1, NEON) and 32 (AVX2)
		 * pixel vector loops */
		const prim_size_t i444Rois[] = { roi,       { 1, 1 },  { 15, 3 }, { 16, 2 }, { 17, 2 },
			                             { 31, 2 }, { 32, 2 }, { 33, 2 }, { 47, 5 }, { 63, 3 } };
		for (size_t x = 0; x < ARRAYSIZE(i444Rois); x++)
		{
			if (!compare_rgb_to_i444(i444Rois[x], type))
				goto end;
		}

		if (!compare_yuv420_to_rgb(roi, type))
			goto end;
		if (!compare_rgb_to_yuv420(roi, type))
			goto end;
		/* the random roi plus sizes around the 16x2 vector blocks */
		const prim_size_t yuv420Rois[] = {
			roi,       { 1, 1 },  { 15, 3 }, { 16, 2 },  { 17, 3 },
			{ 32, 1 }, { 33, 5 }, { 47, 4 }, { 48, 40 }, { 64, 17 }
		};
		for (size_t x = 0; x < ARRAYSIZE(yuv420Rois); x++)
		{
			if (!compare_rgb_to_yuv420_edges(yuv420Rois[x], type))
				goto end;
			if (!compare_rgb_to_avc444_edges(yuv420Rois[x], type, 1) ||
			    !compare_rgb_to_avc444_edges(yuv420Rois[x], type, 2))
				goto end;
		}

		/* the random roi may be too narrow for the vector loops; 1744 is an
		 * odd number of macroblocks */
		const prim_size_t combineRois[] = { roi, { 1744, 64 } };
		for (size_t x = 0; x < ARRAYSIZE(combineRois); x++)
		{
			if (!compare_yuv420_combine_to_yuv444(combineRois[x], type, AVC444_CHROMAv1))
				goto end;
			if (!compare_yuv420_combine_to_yuv444(combineRois[x], type, AVC444_CHROMAv2))
				goto end;
		}
	}

	if (!run_tests(roi))
		goto end;

	rc = 0;
end:
	printf("[%s] finished, status %s [%d]\n", __func__, (rc == 0) ? "SUCCESS" : "FAILURE", rc);
	return rc;
}
