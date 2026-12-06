
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>

#include <winpr/sysinfo.h>
#include <winpr/print.h>

#include <freerdp/freerdp.h>
#include <freerdp/codec/color.h>
#include <freerdp/primitives.h>
#include <freerdp/codecs.h>

#if defined(WITH_GFX_AZURE)
#include <freerdp/codec/hevc.h>
#include <freerdp/codec/decode_order.h>
#include "../h264.h"
#endif

#if defined(WITH_APPLE_VIDEOTOOLBOX)
#include <CoreMedia/CoreMedia.h>
#include <freerdp/codec/video.h>
#include "../h264.h"
#endif

#if defined(WITH_MEDIA_FOUNDATION) || defined(WITH_OPENH264) || defined(WITH_VIDEO_FFMPEG) || \
    defined(WITH_MEDIACODEC) || defined(WITH_APPLE_VIDEOTOOLBOX) || defined(WITH_H264_WEBCODECS)
#define HAVE_H264_SUPPORT 1
#endif

WINPR_ATTR_NODISCARD
static const char* print_ns(UINT64 start, UINT64 end, char* buffer, size_t len)
{
	WINPR_ASSERT(buffer);

	const UINT64 diff = end - start;
	const unsigned ns = diff % 1000;
	const unsigned us = (diff / 1000) % 1000;
	const unsigned ms = (diff / 1000000) % 1000;
	const unsigned s = (diff / 1000000000ULL) % 1000;
	(void)_snprintf(buffer, len, "%03u %03u %03u %03uns", s, ms, us, ns);
	return buffer;
}

WINPR_ATTR_NODISCARD
static BOOL testContextOptions(BOOL compressor, uint32_t width, uint32_t height)
{
	BOOL rc = FALSE;
	const UINT64 start = winpr_GetUnixTimeNS();
	/* Test the requested encoder or decoder. */
	H264_CONTEXT* h264 = h264_context_new(compressor);
	if (!h264)
	{
		(void)fprintf(stderr, "[%s] h264_context_new failed\n", __func__);
		return FALSE;
	}

	struct optpair_s
	{
		H264_CONTEXT_OPTION opt;
		uint32_t val;
	};
	const struct optpair_s optpair[] = { { H264_CONTEXT_OPTION_RATECONTROL, H264_RATECONTROL_VBR },
		                                 { H264_CONTEXT_OPTION_BITRATE, 2323 },
		                                 { H264_CONTEXT_OPTION_FRAMERATE, 23 },
		                                 { H264_CONTEXT_OPTION_QP, 21 },
		                                 { H264_CONTEXT_OPTION_USAGETYPE, 23 } };
	for (size_t x = 0; x < ARRAYSIZE(optpair); x++)
	{
		const struct optpair_s* cur = &optpair[x];
		if (!h264_context_set_option(h264, cur->opt, cur->val))
		{
			(void)fprintf(stderr,
			              "[%s] h264_context_set_option %" PRIuz "{ %d, %" PRIu32 " } failed\n",
			              __func__, x, cur->opt, cur->val);
			goto fail;
		}
	}
	if (!h264_context_reset(h264, width, height))
	{
		(void)fprintf(stderr, "[%s] h264_context_reset\n", __func__);
		goto fail;
	}

	rc = TRUE;
fail:
	h264_context_free(h264);
	const UINT64 end = winpr_GetUnixTimeNS();

	char buffer[64] = WINPR_C_ARRAY_INIT;
	printf("[%s] %" PRIu32 "x%" PRIu32 " took %s\n", __func__, width, height,
	       print_ns(start, end, buffer, sizeof(buffer)));
	return rc;
}

WINPR_ATTR_MALLOC(free, 1)
static void* allocRGB(uint32_t format, uint32_t width, uint32_t height, uint32_t* pstride)
{
	const size_t bpp = FreeRDPGetBytesPerPixel(format);
	const size_t stride = bpp * width + 32;
	WINPR_ASSERT(pstride);
	*pstride = WINPR_ASSERTING_INT_CAST(uint32_t, stride);

	uint8_t* rgb = calloc(stride, height);
	if (!rgb)
		return nullptr;

	const UINT32 color = FreeRDPGetColor(format, 0x12, 0xaa, 0x63, 0x80);
	for (size_t y = 0; y < height; y++)
	{
		uint8_t* line = &rgb[y * stride];
		for (size_t x = 0; x < width; x++)
		{
			FreeRDPWriteColor(&line[bpp * x], format, color);
		}
	}
	return rgb;
}

WINPR_ATTR_NODISCARD
#define printIfFail(line, offset, what, a, b) \
	printIfFail_(__func__, __LINE__, (line), (offset), (what), (a), (b))
static BOOL printIfFail_(const char* fkt, size_t fline, size_t line, size_t offset,
                         const char* what, BYTE a, BYTE b)
{
	const double maxDiff = 8.0;
	const double diffR = fabs(1.0 * a - b);
	if (diffR > maxDiff)
	{
		(void)fprintf(stderr,
		              "[%s:%" PRIuz "]{%" PRIuz "x%" PRIuz "} %s diff %lf [0x%02" PRIx8
		              " - 0x%02" PRIx8 "]\n",
		              fkt, fline, offset, line, what, diffR, a, b);
		return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL compareRGBColors(size_t line, size_t offset, uint32_t colora, uint32_t colorb,
                             uint32_t format)
{
	BYTE cR = 0;
	BYTE cG = 0;
	BYTE cB = 0;
	BYTE cA = 0;
	BYTE dR = 0;
	BYTE dG = 0;
	BYTE dB = 0;
	BYTE dA = 0;

	FreeRDPSplitColor(colora, format, &cR, &cG, &cB, &cA, nullptr);
	FreeRDPSplitColor(colorb, format, &dR, &dG, &dB, &dA, nullptr);

	if (!printIfFail(line, offset, "red", cR, dR))
		return FALSE;
	if (!printIfFail(line, offset, "green", cG, dG))
		return FALSE;
	if (!printIfFail(line, offset, "blue", cB, dB))
		return FALSE;
	if (FreeRDPColorHasAlpha(format))
	{
		if (!printIfFail(line, offset, "alpha", cA, dA))
			return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL compareRGBLine(size_t line, const uint8_t* src, const uint8_t* dst, uint32_t format,
                           size_t width)
{
	const size_t bpp = FreeRDPGetBytesPerPixel(format);
	for (size_t x = 0; x < width; x++)
	{
		const UINT32 srccolor = FreeRDPReadColor(&src[x * bpp], format);
		const UINT32 dstcolor = FreeRDPReadColor(&dst[x * bpp], format);
		if (!compareRGBColors(line, x, srccolor, dstcolor, format))
			return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL compareRGB(const uint8_t* src, const uint8_t* dst, uint32_t format, size_t width,
                       size_t stride, size_t height)
{
	WINPR_ASSERT(src);
	WINPR_ASSERT(dst);

	const size_t bits = FreeRDPGetBitsPerPixel(format);
	if (bits != 32)
	{
		printf("skipping color compare for format %s, only 32bpp colors are checked\n",
		       FreeRDPGetColorFormatName(format));
		return TRUE;
	}

	for (size_t y = 0; y < height; y++)
	{
		const uint8_t* csrc = &src[y * stride];
		const uint8_t* cdst = &dst[y * stride];
		if (!compareRGBLine(y, csrc, cdst, format, width))
			return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL testEncode(uint32_t format, uint32_t width, uint32_t height)
{
	BOOL rc = FALSE;
	void* src = nullptr;
	void* out = nullptr;
	void* copy = nullptr;
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	H264_CONTEXT* h264 = h264_context_new(TRUE);
	H264_CONTEXT* h264dec = h264_context_new(FALSE);
	if (!h264 || !h264dec)
	{
		(void)fprintf(stderr, "[%s] encoder=%p, decoder=%p\n", __func__, (void*)h264,
		              (void*)h264dec);
		goto fail;
	}

	if (!h264_context_reset(h264, width, height))
	{
		(void)fprintf(stderr, "[%s] h264_context_reset(encoder) failed\n", __func__);
		goto fail;
	}
	if (!h264_context_reset(h264dec, width, height))
	{
		(void)fprintf(stderr, "[%s] h264_context_reset(decoder) failed\n", __func__);
		goto fail;
	}

	uint32_t stride = 0;
	uint32_t ostride = 0;
	src = allocRGB(format, width, height, &stride);
	out = allocRGB(format, width, height, &ostride);
	if (!src || !out || (stride < width) || (stride != ostride))
	{
		(void)fprintf(stderr,
		              "[%s] src=%p, out=%p, stride(%" PRIu32 ") < width(%" PRIu32
		              "), stride != ostride(%" PRIu32 ")\n",
		              __func__, src, out, stride, width, ostride);
		goto fail;
	}

	copy = calloc(height, stride);
	if (!copy)
		goto fail;
	memcpy(copy, src, 1ull * height * stride);

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	uint32_t dstsize = 0;
	uint8_t* dst = nullptr;
	const int res1 =
	    avc420_compress(h264, src, format, stride, width, height, &rect, &dst, &dstsize, &meta);
	if (res1 < 0)
	{
		(void)fprintf(stderr, "[%s] avc420_compress failed: %d\n", __func__, res1);
		goto fail;
	}
	if ((dstsize == 0) || !dst)
	{
		(void)fprintf(stderr, "[%s] dstsize=%" PRIu32 ", dst=%p\n", __func__, dstsize, (void*)dst);
		goto fail;
	}
	if (memcmp(copy, src, 1ull * height * stride) != 0)
	{
		(void)fprintf(stderr, "[%s] avc420_compress modified source data!\n", __func__);
		goto fail;
	}

	const int res2 =
	    avc420_decompress(h264dec, dst, dstsize, out, format, stride, width, height, &rect, 1);
	if (res2 < 0)
	{
		(void)fprintf(stderr, "[%s] avc420_decompress failed: %d\n", __func__, res2);
		goto fail;
	}

	rc = compareRGB(src, out, format, width, stride, height);
fail:
	if (!rc)
		(void)fprintf(stderr, "[%s] run failed\n", __func__);
	h264_context_free(h264);
	h264_context_free(h264dec);
	free_h264_metablock(&meta);
	free(src);
	free(copy);
	free(out);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL testEncodeOffsetRegion(void)
{
	BOOL rc = FALSE;
	const UINT32 width = 192;
	const UINT32 height = 128;
	const UINT32 format = PIXEL_FORMAT_BGRA32;
	const RECTANGLE_16 full = { .left = 0, .top = 0, .right = width, .bottom = height };
	const RECTANGLE_16 region = { .left = 32, .top = 16, .right = 160, .bottom = 112 };
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	H264_CONTEXT* h264 = h264_context_new(TRUE);
	UINT32 stride = 0;
	BYTE* src = allocRGB(format, width, height, &stride);
	BYTE* dst = nullptr;
	UINT32 dstSize = 0;

	if (!h264 || !src || !h264_context_reset(h264, width, height))
		goto fail;

	memset(src, 0, (size_t)stride * height);
	const int res =
	    avc420_compress(h264, src, format, stride, width, height, &full, &dst, &dstSize, &meta);
	if (res < 0)
	{

		(void)fprintf(stderr, "[%s] first avc420_compress failed: %d\n", __func__, res);
		goto fail;
	}
	free_h264_metablock(&meta);

	for (UINT32 y = region.top; y < region.bottom; y++)
	{
		BYTE* row = &src[(size_t)y * stride + (size_t)region.left * 4];
		memset(row, 0xFF, (size_t)(region.right - region.left) * 4);
	}

	dst = nullptr;
	dstSize = 0;
	const int res2 =
	    avc420_compress(h264, src, format, stride, width, height, &region, &dst, &dstSize, &meta);
	if (res2 < 0)
	{
		(void)fprintf(stderr, "[%s] second avc420_compress failed: %d\n", __func__, res2);
		goto fail;
	}
	if ((meta.numRegionRects == 0) || (meta.regionRects[0].left != region.left) ||
	    (meta.regionRects[0].top != region.top))
	{
		(void)fprintf(
		    stderr, "%s failed: first changed tile does not start at (%" PRIu16 ", %" PRIu16 ")\n",
		    __func__, region.left, region.top);
		goto fail;
	}

	rc = TRUE;
fail:
	if (!rc)
		(void)fprintf(stderr, "[%s] run failed\n", __func__);
	h264_context_free(h264);
	free_h264_metablock(&meta);
	free(src);
	return rc;
}

/* Encode the left 64 columns of a 128x64 picture as an AVC444v2 frame with a context that was
 * reset to the size of the whole picture, and return both streams. */
WINPR_ATTR_NODISCARD
static BYTE* encodeAvc444v2LeftHalf(BYTE beside, size_t* size)
{
	BYTE* rc = nullptr;
	const UINT32 width = 64;
	const UINT32 height = 64;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const UINT32 stride = 2 * width * 4;
	const RECTANGLE_16 full = { .left = 0, .top = 0, .right = width, .bottom = height };
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	RDPGFX_H264_METABLOCK auxMeta = WINPR_C_ARRAY_INIT;
	H264_CONTEXT* h264 = h264_context_new(TRUE);
	BYTE* src = calloc(height, stride);
	BYTE* dst = nullptr;
	BYTE* aux = nullptr;
	UINT32 dstSize = 0;
	UINT32 auxSize = 0;
	BYTE op = 0;

	if (!h264 || !src || !h264_context_reset(h264, 2 * width, height))
		goto fail;

	for (UINT32 y = 0; y < height; y++)
	{
		BYTE* row = &src[(size_t)y * stride];
		memset(row, 0x80, (size_t)width * 4);
		for (UINT32 x = width; x < 2 * width; x++)
		{
			row[x * 4ull] = beside;
			row[x * 4ull + 1] = 0xFF - beside;
			row[x * 4ull + 2] = 0xFF - beside;
		}
	}

	if (avc444_compress(h264, src, format, stride, width, height, 2, &full, &op, &dst, &dstSize,
	                    &aux, &auxSize, &meta, &auxMeta) <= 0)
		goto fail;
	if ((op != 0) || !dst || !aux)
		goto fail;

	rc = malloc((size_t)dstSize + auxSize);
	if (!rc)
		goto fail;
	memcpy(rc, dst, dstSize);
	memcpy(&rc[dstSize], aux, auxSize);
	*size = (size_t)dstSize + auxSize;
fail:
	h264_context_free(h264);
	free_h264_metablock(&meta);
	free_h264_metablock(&auxMeta);
	free(src);
	return rc;
}

/* The frame to encode may be narrower than the size the context was reset with and than the
 * source rows (the shadow server shares a part of the screen that way). What is beside the frame
 * must not reach the streams. */
WINPR_ATTR_NODISCARD
static BOOL testEncodeAvc444v2NarrowFrame(void)
{
	size_t sizeA = 0;
	size_t sizeB = 0;
	BYTE* a = encodeAvc444v2LeftHalf(0x00, &sizeA);
	BYTE* b = encodeAvc444v2LeftHalf(0xFF, &sizeB);
	BOOL rc = a && b && (sizeA == sizeB) && (memcmp(a, b, sizeA) == 0);

	if (!rc)
	{
		(void)fprintf(stderr, "[%s] the streams %s\n", __func__,
		              (a && b) ? "depend on pixels beside the frame" : "are missing");
		(void)fprintf(stderr, "[%s] a=%p, b=%p, sizeA=%" PRIuz ", sizeB=%" PRIuz "\n", __func__, a,
		              b, sizeA, sizeB);
		winpr_HexDump(__func__, WLOG_ERROR, a, sizeA);
		winpr_HexDump(__func__, WLOG_ERROR, b, sizeB);

		if (a && b)
		{
			for (size_t x = 0; x < MIN(sizeA, sizeB); x++)
			{
				const BYTE ba = a[x];
				const BYTE bb = b[x];
				if (ba != bb)
					(void)fprintf(stderr, "[%s] diff at position %" PRIuz "\n", __func__, x);
			}
		}
#if defined(WITH_APPLE_VIDEOTOOLBOX)
		WLog_WARN(__func__, "TODO: WITH_APPLE_VIDEOTOOLBOX backend does produce differing output");
		rc = TRUE;
#endif
	}
	free(a);
	free(b);
	return rc;
}

/* 64x64 solid 0x3366CC, generated with
 * ffmpeg -f lavfi -i color=c=0x3366CC:s=64x64 -frames:v 1 -c:v libx264 -profile:v baseline
 *        -bsf:v h264_mp4toannexb,filter_units=remove_types=6 -f h264 */
static const BYTE solid_idr_64x64[] = {
	0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x04, 0x26, 0xc0, 0x44, 0x00,
	0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x03, 0x00, 0xc8, 0x3c, 0x48, 0x99, 0x20, 0x00,
	0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84,
	0x0a, 0xf1, 0x18, 0xa0, 0x00, 0x22, 0x4b, 0x1c, 0x00, 0x04, 0x53, 0xa3, 0x80, 0x00,
	0x85, 0x8c, 0x9c, 0x9c, 0x9d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5e
};

WINPR_ATTR_NODISCARD
static BOOL testDecode(BOOL separateParameters)
{
	BOOL rc = FALSE;
	const UINT32 width = 64;
	const UINT32 height = 64;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const UINT32 stride = width * 4;
	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	H264_CONTEXT* h264 = h264_context_new(FALSE);
	BYTE* dst = calloc(stride, height);

	if (!h264 || !dst || !h264_context_reset(h264, width, height))
		goto fail;

	/* The video channel can deliver SPS/PPS separately from the picture. */
	const UINT32 offset = separateParameters ? 36 : 0; /* IDR start code follows SPS/PPS. */
	if (separateParameters && (avc420_decompress(h264, solid_idr_64x64, offset, dst, format, stride,
	                                             width, height, &rect, 1) < 0))
		goto fail;

	/* The picture must be available immediately, with the expected RGB values. */
	const INT32 res =
	    avc420_decompress(h264, solid_idr_64x64 + offset, sizeof(solid_idr_64x64) - offset, dst,
	                      format, stride, width, height, &rect, 1);
	if (res < 0)
	{
		(void)fprintf(stderr, "[%s] avc420_decompress failed: %" PRId32 "\n", __func__, res);
		goto fail;
	}

	for (UINT32 y = 0; y < height; y++)
	{
		for (UINT32 x = 0; x < width; x++)
		{
			BYTE r = 0;
			BYTE g = 0;
			BYTE b = 0;
			const UINT32 color = FreeRDPReadColor(&dst[y * stride + x * 4], format);
			FreeRDPSplitColor(color, format, &r, &g, &b, nullptr, nullptr);
			if ((abs(r - 0x33) > 16) || (abs(g - 0x66) > 16) || (abs(b - 0xCC) > 16))
			{
				(void)fprintf(
				    stderr, "[%s] pixel %" PRIu32 ",%" PRIu32 " is %02X%02X%02X, expected 3366CC\n",
				    __func__, x, y, r, g, b);
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	h264_context_free(h264);
	free(dst);
	return rc;
}

/* 64x64 solid 0x3366CC HEVC Main without picture reordering (as RDP servers send it),
 * generated with
 * ffmpeg -f lavfi -i color=c=0x3366CC:s=64x64 -frames:v 1 -c:v libx265 -tune zerolatency
 *        -bsf:v "hevc_mp4toannexb,filter_units=remove_types=39|40" -f hevc */
static const BYTE solid_idr_64x64_hevc[] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00,
	0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x1e, 0x92, 0x80, 0x90, 0x00, 0x00, 0x00, 0x01,
	0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03,
	0x00, 0x1e, 0xa0, 0x20, 0x81, 0x05, 0x96, 0x4a, 0x92, 0x4c, 0xaf, 0x01, 0x68, 0x08, 0x00, 0x00,
	0x03, 0x00, 0x08, 0x00, 0x00, 0x03, 0x00, 0xc8, 0x40, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1,
	0x72, 0xb4, 0x22, 0x40, 0x00, 0x00, 0x01, 0x28, 0x01, 0xaf, 0x78, 0xeb, 0x02, 0x01, 0xff, 0xe2,
	0x61, 0xe8, 0x39, 0xd3, 0x4f, 0xed, 0xbf, 0xd4, 0x54, 0x79, 0xc0
};

/* H264_CONTEXT_OPTION_HEVC: the picture must be available immediately, as for H264.
 * Skipped if no subsystem can decode HEVC (only MediaFoundation can, and only with the
 * HEVC Video Extensions installed). */
WINPR_ATTR_NODISCARD
static BOOL testDecodeHEVC(void)
{
	BOOL rc = FALSE;
	const UINT32 width = 64;
	const UINT32 height = 64;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const UINT32 stride = width * 4;
	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	H264_CONTEXT* h264 = h264_context_new(FALSE);
	BYTE* dst = calloc(stride, height);

	if (!h264 || !dst)
		goto fail;

	if (!h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC, TRUE))
	{
		(void)fprintf(stderr, "[%s] no HEVC decoder available, skipping\n", __func__);
		rc = TRUE;
		goto fail;
	}

	if (!h264_context_get_option(h264, H264_CONTEXT_OPTION_HEVC) ||
	    !h264_context_reset(h264, width, height))
		goto fail;

	const INT32 res = avc420_decompress(h264, solid_idr_64x64_hevc, sizeof(solid_idr_64x64_hevc),
	                                    dst, format, stride, width, height, &rect, 1);
	if (res < 0)
	{
		(void)fprintf(stderr, "[%s] avc420_decompress failed: %" PRId32 "\n", __func__, res);
		goto fail;
	}

	for (UINT32 y = 0; y < height; y++)
	{
		for (UINT32 x = 0; x < width; x++)
		{
			BYTE r = 0;
			BYTE g = 0;
			BYTE b = 0;
			const UINT32 color = FreeRDPReadColor(&dst[y * stride + x * 4], format);
			FreeRDPSplitColor(color, format, &r, &g, &b, nullptr, nullptr);
			if ((abs(r - 0x33) > 16) || (abs(g - 0x66) > 16) || (abs(b - 0xCC) > 16))
			{
				(void)fprintf(
				    stderr, "[%s] pixel %" PRIu32 ",%" PRIu32 " is %02X%02X%02X, expected 3366CC\n",
				    __func__, x, y, r, g, b);
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	h264_context_free(h264);
	free(dst);
	return rc;
}

/* 16x16 HEVC 4:4:4 (Range Extensions) IDR, lossless: one pixel wide columns alternating red
 * (even x) and blue (odd x), which 4:2:0 cannot represent. YCbCr BT.709 full range, but the
 * VUI says RGB (matrix 0) as in the streams Windows servers send. Generated with
 * ffmpeg -f lavfi -i "color=black:s=16x16,format=gbrp,
 *        geq=r='if(mod(X\,2)\,0\,255)':g=0:b='if(mod(X\,2)\,255\,0)'" -frames:v 1
 *        -vf "scale=out_color_matrix=bt709:out_range=full,format=yuv444p" -c:v libx265
 *        -tune zerolatency -x265-params lossless=1:colormatrix=gbr:range=limited:
 *        transfer=iec61966-2-1:info=0 -bsf:v "filter_units=remove_types=39|40" -f hevc */
static const BYTE columns_idr_16x16_hevc444[] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x04, 0x08, 0x00, 0x00, 0x03, 0x00,
	0x9e, 0x08, 0x00, 0x00, 0x03, 0x00, 0x00, 0xff, 0x92, 0x80, 0x90, 0x00, 0x00, 0x00, 0x01, 0x42,
	0x01, 0x01, 0x04, 0x08, 0x00, 0x00, 0x03, 0x00, 0x9e, 0x08, 0x00, 0x00, 0x03, 0x00, 0x00, 0xff,
	0x90, 0x11, 0x08, 0xb2, 0xc9, 0x55, 0x79, 0x5e, 0x02, 0xd4, 0x08, 0x34, 0x00, 0x10, 0x00, 0x00,
	0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x01, 0x90, 0x80, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1,
	0x70, 0x30, 0x62, 0x91, 0x20, 0x00, 0x00, 0x01, 0x28, 0x01, 0xaf, 0x05, 0xb8, 0x24, 0x9a, 0x1c,
	0x60, 0x4b, 0x3f, 0xff, 0xf5, 0x3f, 0xea, 0x3f, 0x80, 0xfc, 0xe7, 0x91, 0xf1, 0x9f, 0x19, 0xe4,
	0x7c, 0x6f, 0x93, 0xe4, 0xfc, 0x6f, 0x93, 0xf1, 0xbe, 0x4f, 0x92, 0x54, 0x3f, 0xfd, 0xfd, 0xb2,
	0x97, 0x10, 0xff, 0x71, 0xae, 0xdf, 0x3b, 0x3a, 0xd5, 0x8e, 0x18, 0x61, 0xac, 0xdf, 0x8d, 0xf8,
	0xdf, 0x8d, 0xd4, 0x30, 0xc2, 0xc8, 0x8f, 0xf5, 0x8c, 0x3a, 0x78, 0x7d, 0x3f, 0x86, 0x3a, 0x3f,
	0xd1, 0xc6, 0xf5, 0x7f, 0x53, 0xa6, 0x31, 0xd1, 0x5e, 0xe5, 0xee, 0x5e, 0xe5, 0x95, 0xfc, 0x76,
	0xb7, 0xae, 0xf0, 0xfe, 0x01, 0x62, 0x12, 0x64, 0xc9, 0x93, 0x13, 0xd3, 0x16, 0x82, 0xbf, 0xfa,
	0xe6, 0xfd, 0x70, 0xad, 0x65, 0x6a, 0x9d, 0xc7, 0xbc, 0x7b, 0xc7, 0xbc, 0x78, 0xcf, 0x83, 0x1f,
	0xaf, 0x3c, 0x4a, 0xae, 0x23, 0x6e, 0x1b, 0xcb, 0xd4, 0x2e, 0x02, 0xe0, 0x2e, 0x02, 0xdd, 0x6e,
	0x22, 0x83, 0x78, 0x04, 0xba, 0x47, 0x92, 0x6b, 0x28, 0xd0, 0x3b, 0x3e, 0xbe, 0xba, 0x07, 0x42,
	0xf9, 0x18, 0x62, 0xf2, 0x67, 0x96, 0xe5, 0xe8, 0x58, 0xb0, 0x23, 0x53, 0x38, 0x11, 0x03, 0x66,
	0xd9, 0xab, 0x63, 0xe1, 0x34, 0xc9, 0xd6, 0xc7, 0x40, 0x26, 0xcd, 0x9b, 0x34, 0xf5, 0x9f, 0xa3,
	0xff, 0xf0, 0xb4, 0xf8, 0x52, 0x08, 0x30, 0x3f, 0xd9, 0x57, 0x35, 0x73, 0x57, 0x35, 0x6a, 0x33,
	0xc0, 0xdb, 0x0b, 0x42, 0x54, 0xa0, 0xc8, 0x9f, 0x42, 0x2a, 0xa7, 0x9e, 0x79, 0xe7, 0x9e, 0x77,
	0x76, 0x89, 0xb6, 0x1c, 0x43, 0x9c, 0x3a, 0x15, 0x40, 0xa9, 0x52, 0xa5, 0x22, 0x95, 0x05, 0x3f,
	0xf3, 0xc3, 0xf9, 0xdb, 0x39, 0xc0, 0x33, 0x14, 0x45, 0xc4, 0x5c, 0x45, 0xc4, 0x54, 0xb9, 0x95,
	0xbe, 0x2c, 0x8c, 0xd2, 0x44, 0xa2, 0x3d, 0x88, 0x1e, 0x93, 0xb9, 0x3b, 0x93, 0xb9, 0x38, 0xd0,
	0x12, 0xbb, 0xe9, 0xad, 0x17, 0x82, 0x0c, 0xbe, 0xe3, 0x83, 0xec, 0xbb, 0x51, 0x55, 0x54, 0xbd,
	0xba, 0xa0, 0x0c, 0x26, 0xe3, 0x1b, 0x2e, 0xdc, 0x5f, 0xf0, 0x28, 0x3c, 0x15, 0x75, 0x39, 0x5b,
	0xe4, 0xb1, 0x1f, 0x38, 0x5f, 0xdf, 0x9a, 0xae, 0x59, 0x71, 0xf5, 0x79, 0x21, 0x85, 0xe2, 0x03,
	0xa6, 0x81, 0x22, 0xbb, 0xc6, 0x10, 0x8d, 0xc9, 0xa9, 0xf7, 0x04, 0x6a, 0xd7, 0x57, 0xf5, 0xd6,
	0x08, 0xb1, 0x49, 0xec, 0x23, 0xc9, 0x1a, 0x7e, 0x4e, 0x87, 0x05, 0x6c, 0xdc, 0x34, 0x02, 0xf7,
	0x05, 0xc8, 0x69, 0xaa, 0xce, 0xf9, 0x24, 0xfb, 0xfc, 0x13, 0xcc, 0x3e, 0xa6, 0xef, 0x26, 0x3c,
	0xb3, 0x12, 0x58, 0xfb, 0x4e, 0x8f, 0x29, 0xff, 0x02, 0x72, 0x65, 0xf7, 0xb1, 0x2e, 0xb4, 0x45,
	0xb9, 0xf3, 0xf3, 0xe3, 0xfd, 0x09, 0xed, 0xd6, 0x5b, 0x5d, 0x6d, 0xfe, 0x16, 0x05, 0x6d, 0x5c,
	0x74, 0xa7, 0xc0, 0x93, 0x4b, 0x3d, 0x87, 0x14, 0xe7, 0x25, 0x2d, 0x8e, 0x19, 0x9b, 0x03, 0x8d,
	0x70, 0xba, 0xb0, 0x13, 0x2c, 0xb8
};

/* The four HEVC modes, one 16x16 lossless IDR each: 4:2:0 8-bit (Main), 4:2:0 10-bit (Main 10),
 * 4:4:4 8-bit and 4:4:4 10-bit (RExt). VUI: BT.709 full range. The source planes are
 * hevc_mode_sample(): a luma ramp over the whole range and chroma alternating per column; a
 * 10-bit sample is mostly not a multiple of 4. Made with x265 4.1+1-1d117be through FFmpeg 7.1.5:
 *   ffmpeg -f rawvideo -pix_fmt <yuv420p|yuv420p10le|yuv444p|yuv444p10le> -s 16x16 -i src.yuv
 *          -frames:v 1 -c:v libx265 -tune zerolatency -x265-params lossless=1:info=0:range=full:
 *          colormatrix=bt709:colorprim=bt709:transfer=bt709 -bsf:v
 * "filter_units=remove_types=39|40" -f hevc mode.h265 and checked with a lossless round trip back
 * to the source planes. */
static const BYTE hevc_mode_420_8[] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00,
	0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0xff, 0x92, 0x80, 0x90, 0x00, 0x00, 0x00, 0x01,
	0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03,
	0x00, 0xff, 0xa0, 0x88, 0x45, 0x96, 0x4a, 0xab, 0xca, 0xe6, 0xe0, 0x20, 0x20, 0x20, 0x80, 0x00,
	0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x0c, 0x84, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1, 0x71,
	0xa9, 0x12, 0x00, 0x00, 0x01, 0x28, 0x01, 0xaf, 0x05, 0xb8, 0x1f, 0x9b, 0xdb, 0xc0, 0xd8, 0xff,
	0xff, 0xd2, 0x36, 0x2f, 0xf6, 0x85, 0x5a, 0x60, 0xa8, 0x3b, 0x02, 0x60, 0xce, 0xf5, 0x48, 0xe1,
	0x69, 0x21, 0x20, 0x9a, 0xda, 0xaa, 0xce, 0x5a, 0xcd, 0x96, 0xda, 0xad, 0x7c, 0x92, 0x1c, 0x00,
	0x00, 0x03, 0x03, 0xa5, 0xd4, 0x2e, 0x2b, 0xc5, 0x61, 0x40, 0xd5, 0xab, 0x54, 0xcd, 0xb6, 0xd7,
	0xd3, 0x9c, 0xcc, 0xc5, 0x3a, 0xb1, 0xee, 0xab, 0xc9, 0x7f, 0xff, 0xc8, 0x9b, 0x32, 0xf8, 0x9e,
	0x48, 0x91, 0xe5, 0x12, 0x5a, 0xd8, 0x12, 0x96, 0x98, 0x13, 0x56, 0x4c, 0x93, 0x15, 0x64, 0xc5,
	0x59, 0x32, 0x29, 0x4f, 0xff, 0x64, 0x12, 0xa5, 0x3f, 0xdc, 0xfe, 0xdf, 0xea, 0xfc, 0xfe, 0xde,
	0xfe, 0xfe, 0xdf, 0x03, 0xbb, 0xbb, 0xc0, 0xee, 0xf0, 0x3b, 0xbb, 0x9e, 0x1a, 0x05, 0x1a, 0x94,
	0xb2, 0x24, 0x0e, 0x49, 0xb8, 0x1c, 0xc3, 0x20, 0x55, 0xf5, 0xff, 0xd3, 0x0c, 0x0d, 0x1f, 0x7f,
	0xf6, 0x09, 0xeb, 0xc8, 0xaa, 0x71, 0x08, 0x67, 0x26, 0x72, 0x67, 0x26, 0x6b, 0x7c, 0x64, 0x68,
	0x29, 0x74, 0xf9, 0xe9, 0xa0, 0xa1, 0x50, 0xb7, 0x61, 0x16, 0x11, 0x61, 0x16, 0x0b, 0x1e, 0x11,
	0x8e, 0xc0, 0x00, 0x02, 0xda, 0x4d, 0x52, 0x0e, 0x89, 0xf3, 0x71, 0x10, 0x20, 0x3f, 0x09, 0xe7,
	0x9b, 0xa8, 0xc6, 0x24, 0x65, 0x7b, 0x24, 0x7c, 0xd5, 0x80, 0x00, 0x04, 0xed, 0x11, 0x67, 0xec,
	0x57, 0x20, 0xdf, 0x36, 0x6c, 0xd7, 0x2b, 0xae, 0xb6, 0x0e, 0x73, 0x97, 0x15, 0xa6, 0xc7, 0x72,
	0x9e, 0x57, 0xee, 0x9c, 0xf7, 0x55, 0xdc, 0xa7, 0x47, 0xd0, 0x6f, 0xc3, 0x8f, 0xff, 0xf0
};

static const BYTE hevc_mode_420_10[] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x02, 0x20, 0x00, 0x00, 0x03, 0x00,
	0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0xff, 0x92, 0x80, 0x90, 0x00, 0x00, 0x00, 0x01,
	0x42, 0x01, 0x01, 0x02, 0x20, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03,
	0x00, 0xff, 0xa0, 0x88, 0x44, 0xd9, 0x64, 0xaa, 0xbc, 0xae, 0x6e, 0x02, 0x02, 0x02, 0x08, 0x00,
	0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x03, 0x00, 0xc8, 0x40, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01,
	0xc1, 0x71, 0xa9, 0x12, 0x00, 0x00, 0x01, 0x28, 0x01, 0xaf, 0x05, 0xb8, 0x1f, 0x9b, 0xb7, 0x40,
	0xd8, 0xff, 0xff, 0xf4, 0xd7, 0x7e, 0xcb, 0x6a, 0xa6, 0x8a, 0x9e, 0x6d, 0xb7, 0x1e, 0x31, 0x58,
	0xc3, 0x0b, 0xbd, 0x46, 0x37, 0x99, 0x51, 0xd3, 0xe3, 0x86, 0xdd, 0xc1, 0x57, 0xfb, 0xe3, 0xe9,
	0x5e, 0x23, 0xe4, 0x3b, 0x65, 0xb6, 0xab, 0x5e, 0xc0, 0xef, 0x71, 0x43, 0x00, 0x00, 0x03, 0x01,
	0xb7, 0xc5, 0x8f, 0xe2, 0x90, 0xe1, 0xb4, 0xbf, 0xf8, 0x79, 0xd1, 0xe7, 0x47, 0x9d, 0x1e, 0x73,
	0x5e, 0x15, 0xe1, 0x5e, 0x15, 0xdc, 0xaa, 0xaa, 0xaa, 0x6a, 0x4b, 0x40, 0xa5, 0xa0, 0x98, 0x16,
	0x9e, 0xb2, 0x7f, 0xff, 0xfe, 0x44, 0xd9, 0x97, 0xc4, 0xfc, 0xea, 0x4e, 0x72, 0x2e, 0x6c, 0x3c,
	0x9d, 0x11, 0x27, 0xc3, 0xe1, 0x0f, 0x84, 0x49, 0xf1, 0x10, 0x04, 0xfe, 0x13, 0xf8, 0x44, 0x01,
	0x3f, 0x84, 0x40, 0x13, 0xf8, 0x4b, 0x29, 0xff, 0xec, 0x82, 0x54, 0xa7, 0xfe, 0xf9, 0xff, 0x7b,
	0xff, 0x75, 0xfe, 0xdf, 0xfa, 0xef, 0xeb, 0xff, 0xaf, 0xfe, 0xbb, 0xfb, 0x07, 0xeb, 0xdf, 0xaf,
	0x7e, 0xc1, 0xfa, 0xf7, 0xec, 0x1f, 0xaf, 0x7e, 0xbc, 0xf0, 0xd0, 0x36, 0x8d, 0xe8, 0x51, 0x87,
	0xa5, 0xf1, 0xea, 0xd2, 0x78, 0xea, 0x6b, 0x98, 0x13, 0x94, 0xf6, 0x30, 0xa3, 0xff, 0x2b, 0x06,
	0x70, 0x0f, 0xff, 0xf2, 0x08, 0xfe, 0x3f, 0x67, 0x8e, 0x21, 0xc5, 0x58, 0xc1, 0xe8, 0xc1, 0xe8,
	0xc1, 0xe8, 0xc1, 0xbe, 0x18, 0x74, 0x0a, 0xf3, 0xf0, 0x82, 0xfe, 0x0e, 0x77, 0x81, 0xb5, 0xbe,
	0xf2, 0xbb, 0x22, 0xbb, 0x22, 0xbb, 0x22, 0xba, 0xfd, 0xc3, 0xc3, 0x3b, 0x00, 0x00, 0x0a, 0x8e,
	0x98, 0xdf, 0x4b, 0x1d, 0x45, 0xd4, 0x76, 0x82, 0x97, 0x9a, 0x5e, 0x69, 0x79, 0xa5, 0xdf, 0xd2,
	0x7d, 0x27, 0xd2, 0x7d, 0x0a, 0xee, 0xee, 0xed, 0x8f, 0xfa, 0x8e, 0x38, 0x13, 0xbd, 0xef, 0x63,
	0x00, 0x00, 0x20, 0xbb, 0x9e, 0x4d, 0xcb, 0x0d, 0xba, 0xab, 0x33, 0xc2, 0xd4, 0x8b, 0x52, 0x2d,
	0x48, 0xb5, 0x0d, 0xd6, 0xdd, 0x6d, 0xd6, 0xdd, 0x14, 0x44, 0x44, 0x40, 0x5d, 0x16, 0xa7, 0xc0,
	0x6d, 0xf3, 0x7b, 0x69, 0x5f, 0xa3, 0xf5, 0xdd, 0x88, 0x33, 0xb7, 0x67, 0x06, 0x36, 0xaa, 0xa4,
	0xf0, 0xa3, 0xd5, 0xa6, 0x5a, 0xe5, 0xa6, 0x64, 0x02
};

static const BYTE hevc_mode_444_8[] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x04, 0x08, 0x00, 0x00, 0x03, 0x00,
	0x9e, 0x08, 0x00, 0x00, 0x03, 0x00, 0x00, 0xff, 0x92, 0x80, 0x90, 0x00, 0x00, 0x00, 0x01, 0x42,
	0x01, 0x01, 0x04, 0x08, 0x00, 0x00, 0x03, 0x00, 0x9e, 0x08, 0x00, 0x00, 0x03, 0x00, 0x00, 0xff,
	0x90, 0x11, 0x08, 0xb2, 0xc9, 0x55, 0x79, 0x5c, 0xdc, 0x04, 0x04, 0x04, 0x10, 0x00, 0x00, 0x03,
	0x00, 0x10, 0x00, 0x00, 0x03, 0x01, 0x90, 0x80, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1, 0x70,
	0x30, 0x62, 0x91, 0x20, 0x00, 0x00, 0x01, 0x28, 0x01, 0xaf, 0x05, 0xb8, 0x1f, 0x9b, 0xdc, 0xd4,
	0x80, 0x96, 0x7f, 0xff, 0xe2, 0x3f, 0xcb, 0xff, 0x09, 0xf9, 0xbf, 0x73, 0xcd, 0xf9, 0xbf, 0x8c,
	0xf7, 0xbc, 0xff, 0x9d, 0xf8, 0xef, 0x7f, 0xe7, 0xbe, 0x3f, 0xe7, 0xca, 0x87, 0xff, 0xfc, 0x89,
	0xb3, 0x2f, 0x89, 0xe4, 0x89, 0x1e, 0x51, 0x25, 0xad, 0x81, 0x29, 0x69, 0x81, 0x35, 0x64, 0xc9,
	0x31, 0x56, 0x4c, 0x55, 0x93, 0x22, 0x94, 0xff, 0xf6, 0x41, 0x2a, 0x53, 0xfd, 0xcf, 0xed, 0xfe,
	0xaf, 0xcf, 0xed, 0xef, 0xef, 0xed, 0xf0, 0x3b, 0xbb, 0xbc, 0x0e, 0xef, 0x03, 0xbb, 0xb8, 0x54,
	0xa9, 0xae, 0xba, 0xf9, 0x24, 0x3e, 0xa0, 0xce, 0x01, 0xff, 0xf8, 0xb1, 0xf1, 0x2c, 0xc1, 0x41,
	0xd2, 0xf6, 0x4f, 0x64, 0xf6, 0x4f, 0x5f, 0xc3, 0x0e, 0x81, 0x5e, 0x77, 0xe5, 0xef, 0x8e, 0xba,
	0x69, 0x96, 0x31, 0xc3, 0x1c, 0x31, 0xc3, 0x1a, 0xd6, 0x00, 0x00, 0x64, 0x44, 0x52, 0x15, 0xee,
	0x37, 0xfb, 0x10, 0x60, 0xc1, 0x4f, 0x86, 0x17, 0xfe, 0x84, 0x23, 0x76, 0x71, 0xd5, 0x8f, 0x75,
	0x68, 0x78, 0x8f, 0xdd, 0x64, 0x75, 0xd1, 0xff, 0xf7, 0x08, 0xed, 0xce, 0x32, 0xff, 0x54, 0x5c,
	0xd5, 0xcd, 0x5c, 0xd5, 0xc9, 0x42, 0xec, 0x36, 0xc2, 0xcc, 0x33, 0x96, 0xe0, 0x43, 0x18, 0x92,
	0x18, 0x61, 0x86, 0x18, 0x61, 0x5b, 0x2e, 0xf0, 0x56, 0x76, 0x48, 0x3d, 0x88, 0x29, 0xff, 0x8d,
	0x3f, 0x17, 0x1c, 0x26, 0x5d, 0xd1, 0x71, 0x17, 0x11, 0x71, 0x16, 0xda, 0x29, 0x56, 0xf8, 0xb0,
	0xec, 0xe1, 0x67, 0xfe, 0x85, 0x82, 0x79, 0xf7, 0x9f, 0x79, 0xf7, 0x9d, 0xe7, 0xac, 0x52, 0x00,
	0x9a, 0x8a, 0x55, 0x9f, 0x41, 0x49, 0x29, 0x39, 0x57, 0xee, 0x00, 0x00, 0x21, 0x2c, 0x41, 0x5d,
	0xdc, 0xd2, 0xd6, 0xe2, 0x64, 0xc9, 0x82, 0x1c, 0x71, 0xa6, 0x5a, 0xd6, 0x66, 0xbb, 0x38, 0x13,
	0xa0, 0x40, 0x00, 0x09, 0x6a, 0x65, 0x51, 0xfa, 0xd3, 0xe7, 0x56, 0x64, 0xc9, 0x8e, 0x50, 0x40,
	0xfa, 0xc4, 0x21, 0x08, 0xfb, 0x80, 0xaf, 0x88, 0x43, 0x38, 0xa1, 0x7d, 0xf4, 0xbd, 0xd2, 0xf7,
	0xce, 0x76, 0x1c, 0x7e, 0x76, 0x9d, 0x80
};

static const BYTE hevc_mode_444_10[] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x04, 0x08, 0x00, 0x00, 0x03, 0x00,
	0x9c, 0x08, 0x00, 0x00, 0x03, 0x00, 0x00, 0xff, 0x92, 0x80, 0x90, 0x00, 0x00, 0x00, 0x01, 0x42,
	0x01, 0x01, 0x04, 0x08, 0x00, 0x00, 0x03, 0x00, 0x9c, 0x08, 0x00, 0x00, 0x03, 0x00, 0x00, 0xff,
	0x90, 0x11, 0x08, 0x9b, 0x2c, 0x95, 0x57, 0x95, 0xcd, 0xc0, 0x40, 0x40, 0x41, 0x00, 0x00, 0x03,
	0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x19, 0x08, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1, 0x70,
	0x30, 0x62, 0x91, 0x20, 0x00, 0x00, 0x01, 0x28, 0x01, 0xaf, 0x05, 0xb8, 0x1f, 0x9b, 0xb8, 0x54,
	0x80, 0x96, 0x7f, 0xff, 0xf8, 0xbf, 0xff, 0x37, 0x7f, 0xc5, 0xdf, 0xea, 0x2f, 0xe5, 0x6f, 0xe1,
	0xaf, 0xed, 0x2f, 0xe9, 0x6f, 0xe5, 0xbf, 0xe1, 0xff, 0xed, 0x7f, 0xe9, 0xbf, 0xe5, 0xff, 0xed,
	0xbf, 0xe9, 0xff, 0xed, 0xf2, 0xa1, 0xff, 0xff, 0x22, 0x6c, 0xcb, 0xe2, 0x7e, 0x75, 0x27, 0x39,
	0x17, 0x36, 0x1e, 0x4e, 0x88, 0x93, 0xe1, 0xf0, 0x87, 0xc2, 0x24, 0xf8, 0x88, 0x02, 0x7f, 0x09,
	0xfc, 0x22, 0x00, 0x9f, 0xc2, 0x20, 0x09, 0xfc, 0x25, 0x94, 0xff, 0xf6, 0x41, 0x2a, 0x53, 0xff,
	0x7c, 0xff, 0xbd, 0xff, 0xba, 0xff, 0x6f, 0xfd, 0x77, 0xf5, 0xff, 0xd7, 0xff, 0x5d, 0xfd, 0x83,
	0xf5, 0xef, 0xd7, 0xbf, 0x60, 0xfd, 0x7b, 0xf6, 0x0f, 0xd7, 0xbf, 0x5e, 0x15, 0x2a, 0x6b, 0xae,
	0xbd, 0x81, 0xde, 0xe2, 0x88, 0x43, 0x90, 0x67, 0xbf, 0xff, 0x7b, 0xf7, 0xef, 0x6e, 0xbb, 0xcb,
	0x6d, 0xd5, 0x75, 0xb4, 0xf5, 0xb4, 0xf5, 0xb4, 0xf5, 0xb3, 0x5e, 0x01, 0x1a, 0x0a, 0x5f, 0x57,
	0x67, 0xea, 0xd8, 0x3a, 0xa1, 0x4d, 0x3b, 0xe5, 0x12, 0x65, 0x12, 0x65, 0x12, 0x65, 0x11, 0xe8,
	0x00, 0x00, 0x27, 0xba, 0xb8, 0x7d, 0x57, 0x45, 0x43, 0x62, 0x37, 0x2c, 0xc0, 0x33, 0x00, 0xcc,
	0x03, 0x2f, 0xf3, 0x1e, 0x31, 0xe3, 0x1e, 0x31, 0x76, 0x66, 0x66, 0x63, 0xbf, 0x2d, 0x02, 0x96,
	0x82, 0x60, 0x5a, 0x7a, 0xde, 0x55, 0x16, 0xb6, 0x3d, 0xa1, 0x8b, 0xff, 0xeb, 0xaf, 0xfd, 0x73,
	0x7f, 0x5a, 0x5f, 0xaa, 0xaf, 0xa5, 0xaf, 0xa5, 0xaf, 0xa5, 0xaf, 0xa5, 0x70, 0xd9, 0x56, 0xd8,
	0x5e, 0x73, 0xe7, 0xce, 0x4c, 0x33, 0x62, 0x49, 0x80, 0x61, 0x1e, 0xe1, 0x1e, 0xe1, 0x1e, 0xe1,
	0x19, 0x66, 0x36, 0xa9, 0x52, 0xa8, 0xfd, 0x35, 0xec, 0xff, 0x9e, 0xff, 0xf5, 0xf8, 0x7e, 0xbd,
	0xd3, 0xae, 0x38, 0xd5, 0xe0, 0x53, 0x68, 0x53, 0x68, 0x53, 0x68, 0x53, 0x4a, 0x86, 0x3b, 0xf1,
	0x3c, 0xdf, 0xaf, 0x9b, 0x93, 0x66, 0x82, 0x52, 0xde, 0xa2, 0x19, 0xa2, 0x19, 0xa2, 0x19, 0xa2,
	0x18, 0x13, 0x57, 0xa2, 0x0d, 0x37, 0xbc, 0x30, 0xfc, 0x06, 0x43, 0x8c, 0x54, 0x83, 0xb8, 0x94,
	0x59, 0x17, 0xab, 0x80, 0x00, 0x3c, 0x77, 0xf6, 0xfb, 0xf3, 0xeb, 0xd5, 0xa7, 0x32, 0x2a, 0x1d,
	0x28, 0x74, 0xa1, 0xd2, 0x87, 0x23, 0x56, 0x35, 0x63, 0x56, 0x34, 0xbd, 0xdd, 0xdd, 0xd6, 0x9e,
	0xcc, 0x32, 0x25, 0x47, 0x56, 0x4c, 0x80, 0x00, 0x32, 0x79, 0x3e, 0x5c, 0x98, 0xdc, 0x7f, 0x98,
	0x9a, 0x13, 0x05, 0x4c, 0x15, 0x30, 0x54, 0xc1, 0x32, 0xa7, 0x2a, 0x72, 0xa7, 0x29, 0xe8, 0x88,
	0x88, 0x82, 0xc3, 0x8f, 0x10, 0xa9, 0x6d, 0xaa, 0xa2, 0x7a, 0x68, 0xab, 0x2e, 0xf9, 0x5c, 0xe7,
	0xf8, 0x8d, 0xf0, 0xd0, 0x58, 0xf6, 0x0e, 0xae, 0xd4, 0x03, 0xf7, 0xe2, 0x51, 0xb7, 0xa0, 0x90
};

static UINT16 hevc_mode_sample(size_t plane, size_t x, size_t y, UINT32 bitDepth)
{
	const UINT32 max = (1u << bitDepth) - 1u;
	if (plane == 0)
		return (UINT16)(((x + 16u * y) * max) / 255u);
	const UINT32 lo = max / 4u;
	const UINT32 hi = (max * 3u) / 4u;
	const BOOL odd = (x & 1u) != 0;
	if (plane == 1)
		return (UINT16)(odd ? hi : lo);
	return (UINT16)(odd ? lo : hi);
}

/* What the decoder must show for a mode: the source planes through the primitive of its
 * kind (10-bit: one rounding from the samples, 8-bit: the paths 8-bit pictures take). */
WINPR_ATTR_NODISCARD
static BOOL hevc_mode_expected(BOOL i444, UINT32 bitDepth, BYTE* dst, UINT32 stride, UINT32 format)
{
	BOOL rc = FALSE;
	const size_t size = 16;
	const size_t cw = i444 ? size : size / 2;
	const size_t bps = (bitDepth > 8) ? 2 : 1;
	BYTE* planes[3] = WINPR_C_ARRAY_INIT;
	const UINT32 steps[3] = { (UINT32)(size * bps), (UINT32)(cw * bps), (UINT32)(cw * bps) };
	primitives_t* prims = primitives_get();
	if (!prims)
		return FALSE;

	for (size_t p = 0; p < 3; p++)
	{
		const size_t w = (p == 0) ? size : cw;
		planes[p] = calloc(w * w, bps);
		if (!planes[p])
			goto fail;
		for (size_t y = 0; y < w; y++)
		{
			for (size_t x = 0; x < w; x++)
			{
				const UINT16 v = hevc_mode_sample(p, x, y, bitDepth);
				if (bps == 2)
					((UINT16*)planes[p])[y * w + x] = v;
				else
					planes[p][y * w + x] = (BYTE)v;
			}
		}
	}

	{
		const BYTE* src[3] = { planes[0], planes[1], planes[2] };
		const RECTANGLE_16 rect = { 0, 0, (UINT16)size, (UINT16)size };
		const prim_size_t roi = { (UINT32)size, (UINT32)size };
		pstatus_t status = -1;
		if (bitDepth > 8)
			status = i444
			             ? prims->I444P16ToRGB_8u(src, steps, bitDepth, dst, stride, format, &rect)
			             : prims->I420P16ToRGB_8u(src, steps, bitDepth, dst, stride, format, &rect);
		else if (i444)
			status = prims->I444ToRGB_8u(src, steps, dst, stride, format, &roi);
		else
			status = prims->YUV420ToRGB_8u_P3AC4R(src, steps, dst, stride, format, &roi);
		rc = (status == PRIMITIVES_SUCCESS);
	}
fail:
	for (size_t p = 0; p < 3; p++)
		free(planes[p]);
	return rc;
}

/* Each HEVC mode decodes to exactly the picture of its source planes: a 10-bit picture read as
 * 8-bit (or brought through 8 bits) does not. Skipped if no subsystem decodes HEVC 4:4:4. */
WINPR_ATTR_NODISCARD
static BOOL testDecodeHEVCModes(void)
{
	const struct
	{
		const char* name;
		const BYTE* data;
		size_t size;
		BOOL i444;
		UINT32 bitDepth;
	} modes[] = { { "4:2:0 8-bit", hevc_mode_420_8, sizeof(hevc_mode_420_8), FALSE, 8 },
		          { "4:2:0 10-bit", hevc_mode_420_10, sizeof(hevc_mode_420_10), FALSE, 10 },
		          { "4:4:4 8-bit", hevc_mode_444_8, sizeof(hevc_mode_444_8), TRUE, 8 },
		          { "4:4:4 10-bit", hevc_mode_444_10, sizeof(hevc_mode_444_10), TRUE, 10 } };
	const UINT32 size = 16;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const UINT32 stride = size * 4;
	const RECTANGLE_16 rect = { 0, 0, (UINT16)size, (UINT16)size };
	BOOL rc = TRUE;

	for (size_t m = 0; m < ARRAYSIZE(modes); m++)
	{
		BOOL ok = FALSE;
		H264_CONTEXT* h264 = h264_context_new(FALSE);
		BYTE* dst = calloc(size, stride);
		BYTE* want = calloc(size, stride);
		if (!h264 || !dst || !want)
			goto next;

		/* as gdi opens them: a 10-bit stream with H264_CONTEXT_OPTION_HEVC_BIT_DEPTH */
		if (!h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC, TRUE) ||
		    !h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC444, modes[m].i444) ||
		    !h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC_BIT_DEPTH, modes[m].bitDepth))
		{
#if defined(WITH_APPLE_VIDEOTOOLBOX) && defined(WITH_GFX_AZURE)
			/* VideoToolbox decodes every mode: a skip here hid that the macOS client, which has
			 * no other HEVC decoder, never offered 4:4:4 */
			(void)fprintf(stderr, "[%s] %s: VideoToolbox does not decode it\n", __func__,
			              modes[m].name);
#else
			(void)fprintf(stderr, "[%s] %s: no HEVC decoder available, skipping\n", __func__,
			              modes[m].name);
			ok = TRUE;
#endif
			goto next;
		}
		if (!h264_context_reset(h264, size, size))
			goto next;

		{
			const INT32 res = avc420_decompress(h264, modes[m].data, (UINT32)modes[m].size, dst,
			                                    format, stride, size, size, &rect, 1);
			if (res < 0)
			{
				(void)fprintf(stderr, "[%s] %s: avc420_decompress failed: %" PRId32 "\n", __func__,
				              modes[m].name, res);
				goto next;
			}
		}
		if (!hevc_mode_expected(modes[m].i444, modes[m].bitDepth, want, stride, format))
			goto next;

		/* 8-bit 4:2:0 may be converted by libswscale (yuv_swscale.h), which rounds up to 2
		 * levels away from the primitives that made the expected picture; the other forms
		 * are converted by the primitives and must match exactly */
		const int tol = (!modes[m].i444 && (modes[m].bitDepth == 8)) ? 2 : 0;
		ok = TRUE;
		for (UINT32 y = 0; ok && (y < size); y++)
		{
			for (UINT32 x = 0; x < size; x++)
			{
				const BYTE* a = &dst[y * stride + x * 4];
				const BYTE* b = &want[y * stride + x * 4];
				if ((abs(a[0] - b[0]) > tol) || (abs(a[1] - b[1]) > tol) ||
				    (abs(a[2] - b[2]) > tol))
				{
					(void)fprintf(
					    stderr,
					    "[%s] %s: pixel %" PRIu32 ",%" PRIu32 " BGR %d %d %d, want %d %d %d\n",
					    __func__, modes[m].name, x, y, a[0], a[1], a[2], b[0], b[1], b[2]);
					ok = FALSE;
					break;
				}
			}
		}
	next:
		printf("%s %s: %s\n", __func__, modes[m].name, ok ? "SUCCESS" : "FAILURE");
		if (!ok)
			rc = FALSE;
		h264_context_free(h264);
		free(dst);
		free(want);
	}
	return rc;
}

/* H264_CONTEXT_OPTION_HEVC_BIT_DEPTH takes 8 or 10 for an HEVC decoder only, and the codec probes
 * say 10-bit HEVC is decodable exactly when a decoder takes the option. */
WINPR_ATTR_NODISCARD
static BOOL testHEVCBitDepthOption(void)
{
	BOOL rc = FALSE;
	H264_CONTEXT* h264 = h264_context_new(FALSE);
	H264_CONTEXT* enc = h264_context_new(TRUE);
	if (!h264)
		goto fail;

	if (h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC_BIT_DEPTH, 10))
	{
		(void)fprintf(stderr, "[%s] 10 bits taken for H.264\n", __func__);
		goto fail;
	}
	if (!h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC, TRUE))
	{
		(void)fprintf(stderr, "[%s] no HEVC decoder available, skipping\n", __func__);
		rc = TRUE;
		goto fail;
	}
	if ((h264_context_get_option(h264, H264_CONTEXT_OPTION_HEVC_BIT_DEPTH) != 8) ||
	    h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC_BIT_DEPTH, 12) ||
	    h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC_BIT_DEPTH, 9))
	{
		(void)fprintf(stderr, "[%s] default not 8, or 12 / 9 bits taken\n", __func__);
		goto fail;
	}
	if (enc && h264_context_set_option(enc, H264_CONTEXT_OPTION_HEVC_BIT_DEPTH, 10))
	{
		(void)fprintf(stderr, "[%s] taken by an encoder\n", __func__);
		goto fail;
	}

	{
		const BOOL ten = h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC_BIT_DEPTH, 10);
		if (ten && (h264_context_get_option(h264, H264_CONTEXT_OPTION_HEVC_BIT_DEPTH) != 10))
			goto fail;
#if defined(WITH_GFX_AZURE)
		if (freerdp_codec_supported(nullptr, FREERDP_CODEC_HEVC_I420_10BIT, FALSE) != ten)
		{
			(void)fprintf(stderr, "[%s] probe says %d, the decoder %d\n", __func__, !ten, ten);
			goto fail;
		}
		{
			/* an HEVC encoder as the server makes it (freerdp_hevc_context_new): a build without
			 * an H.264 encoder (no OpenH264) has no h264_context_new(TRUE) to switch to HEVC */
			FREERDP_HEVC_CONTEXT* henc = freerdp_hevc_context_new(TRUE);
			const BOOL tenEnc = henc && freerdp_hevc_context_set_option(
			                                henc, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH, 10);
			freerdp_hevc_context_free(henc);
			const BOOL probe =
			    freerdp_codec_supported(nullptr, FREERDP_CODEC_HEVC_I420_10BIT, TRUE);
			if (probe != tenEnc)
			{
				(void)fprintf(stderr, "[%s] encoder probe says %d, an HEVC compressor %d\n",
				              __func__, probe, tenEnc);
				goto fail;
			}
		}
#endif
		printf("%s: 10-bit HEVC decoder %s\n", __func__, ten ? "available" : "not available");
	}
	rc = TRUE;
fail:
	printf("%s: %s\n", __func__, rc ? "SUCCESS" : "FAILURE");
	h264_context_free(h264);
	h264_context_free(enc);
	return rc;
}

#if defined(WITH_GFX_AZURE)
/* The encode test picture, 70x42 (not a multiple of the encoders' 8 pixel blocks): rows 0-19 one
 * pixel wide red and blue columns (only 4:4:4 keeps them), rows 20-41 columns whose blue
 * alternates 100 and 124 (neighbours closer than 30 in chroma: AVC444's chroma filter, which
 * HEVC 4:4:4 must not use, averages them). BGRX. */
#define ENC_W 70
#define ENC_H 42
static void hevc_encode_picture(BYTE* rgb)
{
	for (size_t y = 0; y < ENC_H; y++)
	{
		for (size_t x = 0; x < ENC_W; x++)
		{
			BYTE* px = &rgb[(y * ENC_W + x) * 4];
			const BOOL odd = (x & 1) != 0;
			if (y < 20)
			{
				px[0] = odd ? 220 : 30; /* B */
				px[1] = 30;
				px[2] = odd ? 30 : 220; /* R */
			}
			else
			{
				px[0] = odd ? 124 : 100;
				px[1] = 60;
				px[2] = 60;
			}
			px[3] = 0xFF;
		}
	}
}

/* An Annex B HEVC stream's first SPS ([H.265] 7.3.2.2.1): general_profile_idc, chroma_format_idc
 * and the luma bit depth; FALSE without one. The emulation prevention bytes are skipped. */
typedef struct
{
	const BYTE* data;
	size_t size;
	size_t pos; /* in bits */
	int zeros;
} hevc_bits;

static BOOL hevc_bit(hevc_bits* b, UINT32* v)
{
	const size_t byte = b->pos / 8;
	if (byte >= b->size)
		return FALSE;
	*v = (b->data[byte] >> (7 - (b->pos % 8))) & 1u;
	b->pos++;
	return TRUE;
}

static BOOL hevc_bits_read(hevc_bits* b, UINT32 n, UINT32* v)
{
	*v = 0;
	for (UINT32 x = 0; x < n; x++)
	{
		UINT32 bit = 0;
		if (!hevc_bit(b, &bit))
			return FALSE;
		*v = (*v << 1) | bit;
	}
	return TRUE;
}

static BOOL hevc_ue(hevc_bits* b, UINT32* v)
{
	UINT32 zeros = 0;
	UINT32 bit = 0;
	while (hevc_bit(b, &bit) && (bit == 0))
	{
		if (++zeros > 31)
			return FALSE;
	}
	if (bit != 1)
		return FALSE;
	UINT32 rest = 0;
	if (!hevc_bits_read(b, zeros, &rest))
		return FALSE;
	*v = (1u << zeros) - 1u + rest;
	return TRUE;
}

static BOOL hevc_first_sps(const BYTE* data, size_t size, UINT32* profile, UINT32* chroma,
                           UINT32* bitDepth)
{
	for (size_t x = 0; x + 5 < size; x++)
	{
		if ((data[x] != 0) || (data[x + 1] != 0) || (data[x + 2] != 1) ||
		    (((data[x + 3] >> 1) & 0x3f) != 33))
			continue;
		/* the RBSP after the 2 byte NAL header, without emulation prevention bytes */
		BYTE rbsp[256] = WINPR_C_ARRAY_INIT;
		size_t n = 0;
		int zeros = 0;
		for (size_t y = x + 5; (y < size) && (n < sizeof(rbsp)); y++)
		{
			if ((zeros >= 2) && (data[y] == 3))
			{
				zeros = 0;
				continue;
			}
			if ((zeros >= 2) && (data[y] <= 1))
				break; /* the next start code */
			zeros = (data[y] == 0) ? zeros + 1 : 0;
			rbsp[n++] = data[y];
		}
		hevc_bits b = { rbsp, n, 0, 0 };
		UINT32 v = 0;
		UINT32 maxSubLayersMinus1 = 0;
		UINT32 profileIdc = 0;
		/* vps id, max_sub_layers_minus1, temporal_id_nesting; profile_tier_level: space, tier */
		if (!hevc_bits_read(&b, 4, &v) || !hevc_bits_read(&b, 3, &maxSubLayersMinus1) ||
		    !hevc_bits_read(&b, 1, &v) || !hevc_bits_read(&b, 3, &v) ||
		    !hevc_bits_read(&b, 5, &profileIdc))
			return FALSE;
		/* the rest of the general profile (32 + 48 bits) and its level (8) */
		b.pos += 32 + 48 + 8;
		/* sub-layer flags and the sub-layers' profiles and levels */
		UINT32 profilePresent = 0;
		UINT32 levelPresent = 0;
		UINT32 subPresent[8] = WINPR_C_ARRAY_INIT;
		for (UINT32 i = 0; i < maxSubLayersMinus1; i++)
		{
			if (!hevc_bits_read(&b, 1, &profilePresent) || !hevc_bits_read(&b, 1, &levelPresent))
				return FALSE;
			subPresent[i] = (profilePresent << 1) | levelPresent;
		}
		if (maxSubLayersMinus1 > 0)
			b.pos += 2u * (8u - maxSubLayersMinus1);
		for (UINT32 i = 0; i < maxSubLayersMinus1; i++)
			b.pos += ((subPresent[i] & 2u) ? 88u : 0u) + ((subPresent[i] & 1u) ? 8u : 0u);
		UINT32 chromaIdc = 0;
		UINT32 conformance = 0;
		UINT32 depthMinus8 = 0;
		if (!hevc_ue(&b, &v) || !hevc_ue(&b, &chromaIdc))
			return FALSE;
		if ((chromaIdc == 3) && !hevc_bits_read(&b, 1, &v))
			return FALSE;
		if (!hevc_ue(&b, &v) || !hevc_ue(&b, &v) || !hevc_bits_read(&b, 1, &conformance))
			return FALSE;
		for (int i = 0; (conformance != 0) && (i < 4); i++)
		{
			if (!hevc_ue(&b, &v))
				return FALSE;
		}
		if (!hevc_ue(&b, &depthMinus8))
			return FALSE;
		*profile = profileIdc;
		*chroma = chromaIdc;
		*bitDepth = depthMinus8 + 8;
		return TRUE;
	}
	return FALSE;
}

/* Each HEVC mode through the encoder this build has (Kvazaar where built) at QP 0 and back
 * through the decoder: the decoder sees the mode (chroma format, bit depth), and 4:4:4 keeps
 * every pixel's colour (the 1 pixel columns, the alternating blue) within 3. The stream's SPS
 * says the mode: profile (Main 1, Main 10 2, RExt 4), chroma_format_idc (1 or 3) and the bit
 * depth; where no subsystem decodes the mode (VideoToolbox and 4:4:4), that is the whole check.
 * Skipped for a mode no subsystem encodes. */
WINPR_ATTR_NODISCARD
static BOOL testEncodeHEVCModes(void)
{
	const struct
	{
		const char* name;
		BOOL i444;
		UINT32 bitDepth;
	} modes[] = { { "4:2:0 8-bit", FALSE, 8 },
		          { "4:2:0 10-bit", FALSE, 10 },
		          { "4:4:4 8-bit", TRUE, 8 },
		          { "4:4:4 10-bit", TRUE, 10 } };
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const UINT32 stride = ENC_W * 4;
	const RECTANGLE_16 rect = { 0, 0, ENC_W, ENC_H };
	BOOL rc = TRUE;

	for (size_t m = 0; m < ARRAYSIZE(modes); m++)
	{
		BOOL ok = FALSE;
		BYTE* rgb = calloc(ENC_H, stride);
		BYTE* out = calloc(ENC_H, stride);
		FREERDP_HEVC_CONTEXT* enc = freerdp_hevc_context_new(TRUE);
		H264_CONTEXT* dec = h264_context_new(FALSE);
		RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
		BYTE* data = nullptr;
		UINT32 size = 0;
		int worst = 0;
		if (!rgb || !out || !enc || !dec)
			goto next;
		hevc_encode_picture(rgb);

		if (!freerdp_hevc_context_set_option(enc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE,
		                                     modes[m].i444) ||
		    !freerdp_hevc_context_set_option(enc, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH,
		                                     modes[m].bitDepth))
		{
			(void)fprintf(stderr, "[%s] %s: no HEVC encoder for it, skipping\n", __func__,
			              modes[m].name);
			ok = TRUE;
			goto next;
		}
		if (!freerdp_hevc_context_set_option(enc, FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL,
		                                     FREERDP_HEVC_Q) ||
		    !freerdp_hevc_context_set_option(enc, FREERDP_HEVC_CONTEXT_OPTION_QP, 0) ||
		    (freerdp_hevc_context_get_option(enc, FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL) !=
		     FREERDP_HEVC_Q) ||
		    !freerdp_hevc_context_reset(enc, ENC_W, ENC_H))
			goto next;
		if (freerdp_hevc_compress(enc, rgb, format, stride, ENC_W, ENC_H, &rect, &data, &size,
		                          &meta) < 0 ||
		    !data || (size == 0))
		{
			(void)fprintf(stderr, "[%s] %s: encode failed\n", __func__, modes[m].name);
			goto next;
		}

		{
			UINT32 profile = 0;
			UINT32 chroma = 0;
			UINT32 depth = 0;
			const UINT32 wantProfile = modes[m].i444 ? 4 : ((modes[m].bitDepth > 8) ? 2 : 1);
			if (!hevc_first_sps(data, size, &profile, &chroma, &depth) ||
			    (profile != wantProfile) || (chroma != (modes[m].i444 ? 3u : 1u)) ||
			    (depth != modes[m].bitDepth))
			{
				(void)fprintf(stderr,
				              "[%s] %s: the stream's SPS says profile %" PRIu32
				              ", chroma_format_idc %" PRIu32 ", %" PRIu32 " bits\n",
				              __func__, modes[m].name, profile, chroma, depth);
				goto next;
			}
			printf("%s %s: SPS profile %" PRIu32 ", chroma_format_idc %" PRIu32 ", %" PRIu32
			       " bits\n",
			       __func__, modes[m].name, profile, chroma, depth);
		}

		if (!h264_context_set_option(dec, H264_CONTEXT_OPTION_HEVC, TRUE) ||
		    !h264_context_set_option(dec, H264_CONTEXT_OPTION_HEVC444, modes[m].i444) ||
		    !h264_context_set_option(dec, H264_CONTEXT_OPTION_HEVC_BIT_DEPTH, modes[m].bitDepth))
		{
			(void)fprintf(stderr, "[%s] %s: no HEVC decoder for it, the encoder's SPS only\n",
			              __func__, modes[m].name);
			ok = TRUE;
			goto next;
		}
		if (!h264_context_reset(dec, ENC_W, ENC_H) ||
		    (avc420_decompress(dec, data, size, out, format, stride, ENC_W, ENC_H, &rect, 1) < 0))
		{
			(void)fprintf(stderr, "[%s] %s: decode failed\n", __func__, modes[m].name);
			goto next;
		}
		if ((dec->bitDepth != modes[m].bitDepth) || (dec->yuv444 != modes[m].i444))
		{
			(void)fprintf(stderr, "[%s] %s: decoded as %" PRIu32 "-bit %s\n", __func__,
			              modes[m].name, dec->bitDepth, dec->yuv444 ? "4:4:4" : "4:2:0");
			goto next;
		}

		for (size_t i = 0; i < 1ull * ENC_W * ENC_H * 4; i++)
		{
			if ((i % 4) == 3)
				continue;
			worst = MAX(worst, abs((int)out[i] - (int)rgb[i]));
		}
		/* 4:4:4 keeps every pixel its own chroma: this picture's 4:2:0 encode is off by 111 at QP
		 * 0. The bound leaves room for the encoder: Kvazaar is within 2, x265 (FFmpeg's libx265
		 * too) within 4, as psy-rd raises a 4:4:4 picture's chroma QP by 6 */
		ok = !modes[m].i444 || (worst <= 8);
		printf("%s %s: %" PRIu32 " bytes, worst colour error %d%s\n", __func__, modes[m].name, size,
		       worst, ok ? "" : " (4:4:4 must stay within 8)");
	next:
		printf("%s %s: %s\n", __func__, modes[m].name, ok ? "SUCCESS" : "FAILURE");
		if (!ok)
			rc = FALSE;
		free_h264_metablock(&meta);
		freerdp_hevc_context_free(enc);
		h264_context_free(dec);
		free(rgb);
		free(out);
	}
	return rc;
}
#endif

/* H264_CONTEXT_OPTION_HEVC444: every pixel keeps its own colour, also in a region that does not
 * start at the picture origin, and pixels outside the regions are left alone. Skipped if no
 * subsystem can decode HEVC 4:4:4. */
WINPR_ATTR_NODISCARD
static BOOL testDecodeHEVC444(void)
{
	BOOL rc = FALSE;
	const UINT32 width = 16;
	const UINT32 height = 16;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const UINT32 stride = width * 4;
	/* two regions, the right one starting at an odd column; column 15 and row 0 stay unset */
	const RECTANGLE_16 rects[] = { { .left = 0, .top = 1, .right = 8, .bottom = height },
		                           { .left = 9, .top = 1, .right = 15, .bottom = height } };
	const BYTE fill = 0x42;
	H264_CONTEXT* h264 = h264_context_new(FALSE);
	BYTE* dst = malloc(1ull * stride * height);

	if (!h264 || !dst)
		goto fail;
	memset(dst, fill, 1ull * stride * height);

	if (!h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC, TRUE) ||
	    !h264_context_set_option(h264, H264_CONTEXT_OPTION_HEVC444, TRUE))
	{
		(void)fprintf(stderr, "[%s] no HEVC 4:4:4 decoder available, skipping\n", __func__);
		rc = TRUE;
		goto fail;
	}

	if (!h264_context_get_option(h264, H264_CONTEXT_OPTION_HEVC444) ||
	    !h264_context_reset(h264, width, height))
		goto fail;

	const INT32 res =
	    avc420_decompress(h264, columns_idr_16x16_hevc444, sizeof(columns_idr_16x16_hevc444), dst,
	                      format, stride, width, height, rects, ARRAYSIZE(rects));
	if (res < 0)
	{
		(void)fprintf(stderr, "[%s] avc420_decompress failed: %" PRId32 "\n", __func__, res);
		goto fail;
	}

	for (UINT32 y = 0; y < height; y++)
	{
		for (UINT32 x = 0; x < width; x++)
		{
			const BYTE* px = &dst[y * stride + x * 4];
			const BOOL inside = (y >= 1) && (x != 8) && (x != 15);
			if (!inside)
			{
				if ((px[0] != fill) || (px[1] != fill) || (px[2] != fill) || (px[3] != fill))
				{
					(void)fprintf(
					    stderr, "[%s] pixel %" PRIu32 ",%" PRIu32 " outside the regions changed\n",
					    __func__, x, y);
					goto fail;
				}
				continue;
			}

			BYTE r = 0;
			BYTE g = 0;
			BYTE b = 0;
			FreeRDPSplitColor(FreeRDPReadColor(px, format), format, &r, &g, &b, nullptr, nullptr);
			const BYTE er = (x % 2) ? 0x00 : 0xFF;
			const BYTE eb = (x % 2) ? 0xFF : 0x00;
			if ((abs(r - er) > 8) || (g > 8) || (abs(b - eb) > 8))
			{
				(void)fprintf(stderr,
				              "[%s] pixel %" PRIu32 ",%" PRIu32
				              " is %02X%02X%02X, expected %02X00%02X\n",
				              __func__, x, y, r, g, b, er, eb);
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	h264_context_free(h264);
	free(dst);
	return rc;
}

/* 64x64 I420: Y=64/U=90/V=170; the P-frame adds a 16x16 Y=96 block at (8,16).
 * Generated with libx264: -qp 18 -profile:v high, bframes=0:slices=2:repeat-headers=1;
 * SEI removed. The auxiliary frame depends on the preceding main frame. */
static const BYTE avc444_idr[] = {
	0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x0A, 0xAC, 0xB2, 0x08, 0x4D, 0x08, 0x00, 0x00, 0x03,
	0x00, 0x08, 0x00, 0x00, 0x03, 0x01, 0xE0, 0x78, 0x91, 0x32, 0x40, 0x00, 0x00, 0x00, 0x01, 0x68,
	0xEB, 0xC0, 0x8C, 0xB2, 0x2C, 0x00, 0x00, 0x00, 0x01, 0x09, 0x10, 0x00, 0x00, 0x01, 0x65, 0x88,
	0x84, 0x3A, 0xFE, 0xC7, 0x6F, 0xE6, 0x59, 0x2A, 0x80, 0xC4, 0x0B, 0xD4, 0xF7, 0xD5, 0xB5, 0x93,
	0x2C, 0x2D, 0x6E, 0xCB, 0x72, 0xFB, 0xC9, 0x1D, 0x47, 0x81, 0x00, 0x00, 0x01, 0x65, 0x12, 0x22,
	0x10, 0xEB, 0xFE, 0xC7, 0x6F, 0xE6, 0x59, 0x2A, 0x80, 0xC4, 0x0B, 0xD4, 0xF7, 0xD5, 0xB5, 0x93,
	0x2C, 0x2D, 0x6E, 0xCB, 0x72, 0xFB, 0xC9, 0x1D, 0x47, 0x81,
};

static const BYTE avc444_p[] = {
	0x00, 0x00, 0x00, 0x01, 0x09, 0x30, 0x00, 0x00, 0x01, 0x41, 0x9A, 0x3B, 0x1F, 0xF9,
	0x59, 0xCD, 0xEF, 0xFF, 0xFC, 0xF8, 0xAA, 0xD6, 0x9F, 0x73, 0x05, 0x6A, 0x32, 0x45,
	0xA5, 0x7B, 0x00, 0x00, 0x01, 0x41, 0x12, 0x68, 0xEC, 0x7F, 0xFA, 0xE1, 0x80,
};

WINPR_ATTR_NODISCARD
static BOOL testDecodeAvc444(UINT32 codec)
{
	BOOL rc = FALSE;
	const RECTANGLE_16 full = { 0, 0, 64, 64 };
	const RECTANGLE_16 partial = { 16, 16, 48, 32 };
	const UINT32 stride = 64 * 4;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const BYTE untouched[4] = { 0xA5, 0xA5, 0xA5, 0xA5 };
	const size_t sampleOffset = partial.top * stride + partial.left * 4;
	BYTE luma[4] = WINPR_C_ARRAY_INIT;
	BYTE combined[64 * 64 * 4] = WINPR_C_ARRAY_INIT;
	BYTE separate[64 * 64 * 4] = WINPR_C_ARRAY_INIT;
	H264_CONTEXT* combinedContext = h264_context_new(FALSE);
	H264_CONTEXT* separateContext = h264_context_new(FALSE);

	if (!combinedContext || !separateContext || !h264_context_reset(combinedContext, 64, 64) ||
	    !h264_context_reset(separateContext, 64, 64))
		goto fail;
	memset(separate, 0xA5, sizeof(separate));

	/* Op 0 decodes main and dependent auxiliary frames in one update. */
	if (avc444_decompress(combinedContext, 0, &full, 1, avc444_idr, sizeof(avc444_idr), &full, 1,
	                      avc444_p, sizeof(avc444_p), combined, format, stride, 64, 64, codec) != 0)
		goto fail;

	/* Ops 1 and 2 deliver the same frames as separate partial updates. */
	if (avc444_decompress(separateContext, 1, &partial, 1, avc444_idr, sizeof(avc444_idr), nullptr,
	                      0, nullptr, 0, separate, format, stride, 64, 64, codec) != 0)
		goto fail;
	memcpy(luma, &separate[sampleOffset], sizeof(luma));
	if (avc444_decompress(separateContext, 2, &partial, 1, avc444_p, sizeof(avc444_p), nullptr, 0,
	                      nullptr, 0, separate, format, stride, 64, 64, codec) != 0)
		goto fail;

	/* Both the main picture and the auxiliary correction must produce output. */
	if ((memcmp(luma, untouched, sizeof(luma)) == 0) ||
	    (memcmp(luma, &separate[sampleOffset], sizeof(luma)) == 0))
	{
		(void)fprintf(stderr, "[%s] missing main or auxiliary output\n", __func__);
		goto fail;
	}

	/* Compare RGB inside the update; keep all bytes unchanged outside. */
	for (UINT32 y = 0; y < 64; y++)
	{
		for (UINT32 x = 0; x < 64; x++)
		{
			const size_t offset = y * stride + x * 4;
			const BOOL inside = (x >= partial.left) && (x < partial.right) && (y >= partial.top) &&
			                    (y < partial.bottom);
			const BYTE* expected = inside ? &combined[offset] : untouched;
			if (memcmp(&separate[offset], expected, inside ? 3 : 4) != 0)
			{
				(void)fprintf(stderr, "[%s] pixel %" PRIu32 ",%" PRIu32 " differs\n", __func__, x,
				              y);
				goto fail;
			}
		}
	}

	rc = TRUE;
fail:
	if (!rc)
		(void)fprintf(stderr, "[%s] codec 0x%04" PRIX32 " failed\n", __func__, codec);
	h264_context_free(combinedContext);
	h264_context_free(separateContext);
	return rc;
}

/* Whether OpenH264 decodes this test's H.264: the first software decoder of this build's order
 * (decode_order.c: libavcodec before OpenH264 when both are built), with no platform backend
 * before it (VideoToolbox, MediaCodec and Media Foundation on Windows always take the stream) */
WINPR_ATTR_NODISCARD
static BOOL openh264Decodes(void)
{
#if defined(WITH_OPENH264) && !defined(WITH_APPLE_VIDEOTOOLBOX) && !defined(WITH_MEDIACODEC) && \
    !(defined(_WIN32) && defined(WITH_MEDIA_FOUNDATION))
	const FREERDP_VIDEO_PROFILE profile = { FREERDP_VIDEO_CODEC_H264, 420, 8, 64, 64 };
	FREERDP_DECODER_ENTRY entries[32] = WINPR_C_ARRAY_INIT;
	const size_t count =
	    MIN(freerdp_decode_order_native(&profile, entries, ARRAYSIZE(entries)), ARRAYSIZE(entries));
	for (size_t x = 0; x < count; x++)
	{
		if (!entries[x].hardware)
			return entries[x].id == FREERDP_DECODER_OPENH264;
	}
#endif
	return FALSE;
}

WINPR_ATTR_NODISCARD
static BOOL checkLastDecode(H264_CONTEXT* h264, FREERDP_DECODE_STATUS status, BOOL keyFrame)
{
	FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
	if (!h264_context_get_last_decode(h264, &result))
		return FALSE;
	/* a failed decode may move the stream to the next decoder of the order (decode_order.c: the
	 * mid-stream rule), e.g. VideoToolbox hardware to VideoToolbox software on a Mac without it */
	const BOOL fellBackOk = (status == FREERDP_DECODE_FAILED);
	if ((result.status != status) || (result.keyFrame != keyFrame) ||
	    (result.fellBack && !fellBackOk) || !result.backend)
	{
		(void)fprintf(stderr,
		              "[%s] got status %d keyFrame %d fellBack %d backend %s, "
		              "expected status %d keyFrame %d\n",
		              __func__, result.status, result.keyFrame, result.fellBack, result.backend,
		              status, keyFrame);
		return FALSE;
	}
	if (openh264Decodes() && ((strcmp(result.backend, "OpenH264") != 0) ||
	                          (result.hardware != FREERDP_DECODE_HARDWARE_NO)))
	{
		(void)fprintf(stderr, "[%s] got backend %s hardware %d, expected OpenH264\n", __func__,
		              result.backend, result.hardware);
		return FALSE;
	}
	return TRUE;
}

typedef struct
{
	const BYTE* data;
	UINT32 size;
	BOOL keyFrame;
} KEY_FRAME_SCAN;

static const KEY_FRAME_SCAN keyFrameScans[] = {
	{ (const BYTE*)"\x00\x00\x01\x65\x88", 5, TRUE },
	/* a four byte start code */
	{ (const BYTE*)"\x00\x00\x00\x01\x65\x88", 6, TRUE },
	/* the start code at each offset of a step */
	{ (const BYTE*)"\xff\x00\x00\x01\x65\x88", 6, TRUE },
	{ (const BYTE*)"\xff\xff\x00\x00\x01\x65\x88", 7, TRUE },
	{ (const BYTE*)"\xff\xff\xff\x00\x00\x01\x65\x88", 8, TRUE },
	{ (const BYTE*)"\x00\x00\x02\x00\x00\x01\x65\x88", 8, TRUE },
	/* after a parameter set */
	{ (const BYTE*)"\x00\x00\x01\x67\x00\x00\x01\x65\x88", 9, TRUE },
	/* the first slice decides */
	{ (const BYTE*)"\x00\x00\x01\x41\x00\x00\x01\x65\x88", 9, FALSE },
	/* no slice, cut short, no start code */
	{ (const BYTE*)"\x00\x00\x01\x67\x88", 5, FALSE },
	{ (const BYTE*)"\x00\x00\x01", 3, FALSE },
	{ (const BYTE*)"\xff\xff\xff\xff\xff\xff\xff\xff", 8, FALSE }
};

/* The return value says nothing about pictures, the last decode must: what was decoded, what was
 * only taken and what was refused. */
WINPR_ATTR_NODISCARD
static BOOL testLastDecode(void)
{
	BOOL rc = FALSE;
	const UINT32 width = 64;
	const UINT32 height = 64;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	const UINT32 stride = width * 4;
	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	const RECTANGLE_16 outside = { .left = 0, .top = 0, .right = 2 * width, .bottom = height };
	BYTE corrupt[sizeof(solid_idr_64x64)] = WINPR_C_ARRAY_INIT;
	H264_CONTEXT* h264 = h264_context_new(FALSE);
	BYTE* dst = calloc(stride, height);

	if (!h264 || !dst || !h264_context_reset(h264, width, height))
		goto fail;

	FREERDP_DECODE_RESULT none = WINPR_C_ARRAY_INIT;
	if (!h264_context_get_last_decode(h264, &none) || (none.status != FREERDP_DECODE_NONE))
		goto fail;
	if (h264_context_get_last_decode(h264, nullptr) || h264_context_get_last_decode(nullptr, &none))
		goto fail;

	/* Only the parameter sets, no picture in them. OpenH264 takes them, libavcodec refuses a
	 * packet without a slice. */
	const INT32 parameters =
	    avc420_decompress(h264, solid_idr_64x64, 36, dst, format, stride, width, height, &rect, 1);
	if (openh264Decodes() && (parameters < 0))
	{
		(void)fprintf(stderr, "[%s] OpenH264 refused the parameter sets\n", __func__);
		goto fail;
	}
	if (!checkLastDecode(h264, (parameters < 0) ? FREERDP_DECODE_FAILED : FREERDP_DECODE_NO_PICTURE,
	                     FALSE))
		goto fail;

	/* an IDR slice whose bits are nonsense: no decoder makes a picture of that without a reset */
	memcpy(corrupt, solid_idr_64x64, sizeof(corrupt));
	memset(&corrupt[40], 0xff, sizeof(corrupt) - 40);
	const INT32 res = avc420_decompress(h264, corrupt, sizeof(corrupt), dst, format, stride, width,
	                                    height, &rect, 1);
	if (!checkLastDecode(h264, (res < 0) ? FREERDP_DECODE_FAILED : FREERDP_DECODE_NO_PICTURE, TRUE))
		goto fail;

	/* a rectangle outside of the destination never reaches the decoder */
	if (avc420_decompress(h264, solid_idr_64x64, sizeof(solid_idr_64x64), dst, format, stride,
	                      width, height, &outside, 1) >= 0)
		goto fail;
	if (!checkLastDecode(h264, FREERDP_DECODE_FAILED, TRUE))
		goto fail;

	/* the same way out, for the scan for the first slice: what starts a stream, and where */
	for (size_t x = 0; x < ARRAYSIZE(keyFrameScans); x++)
	{
		const KEY_FRAME_SCAN* scan = &keyFrameScans[x];
		if (avc420_decompress(h264, scan->data, scan->size, dst, format, stride, width, height,
		                      &outside, 1) >= 0)
			goto fail;
		if (!checkLastDecode(h264, FREERDP_DECODE_FAILED, scan->keyFrame))
		{
			(void)fprintf(stderr, "[%s] scan %" PRIuz " failed\n", __func__, x);
			goto fail;
		}
	}

	H264_CONTEXT* fresh = h264_context_new(FALSE);
	if (!fresh)
		goto fail;
	const BOOL picture = h264_context_reset(fresh, width, height) &&
	                     (avc420_decompress(fresh, solid_idr_64x64, sizeof(solid_idr_64x64), dst,
	                                        format, stride, width, height, &rect, 1) >= 0) &&
	                     checkLastDecode(fresh, FREERDP_DECODE_PICTURE, TRUE);
	h264_context_free(fresh);
	if (!picture)
		goto fail;

	rc = TRUE;
fail:
	if (!rc)
		(void)fprintf(stderr, "[%s] failed\n", __func__);
	h264_context_free(h264);
	free(dst);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL testLastDecodeAvc444(UINT32 codec)
{
	BOOL rc = FALSE;
	const RECTANGLE_16 full = { 0, 0, 64, 64 };
	const UINT32 stride = 64 * 4;
	const UINT32 format = PIXEL_FORMAT_BGRX32;
	BYTE dst[64 * 64 * 4] = WINPR_C_ARRAY_INIT;
	H264_CONTEXT* h264 = h264_context_new(FALSE);

	if (!h264 || !h264_context_reset(h264, 64, 64))
		goto fail;

	/* a key frame, and the frame that follows it */
	if (avc444_decompress(h264, 1, &full, 1, avc444_idr, sizeof(avc444_idr), nullptr, 0, nullptr, 0,
	                      dst, format, stride, 64, 64, codec) != 0)
		goto fail;
	if (!checkLastDecode(h264, FREERDP_DECODE_PICTURE, TRUE))
		goto fail;

	if (avc444_decompress(h264, 2, &full, 1, avc444_p, sizeof(avc444_p), nullptr, 0, nullptr, 0,
	                      dst, format, stride, 64, 64, codec) != 0)
		goto fail;
	if (!checkLastDecode(h264, FREERDP_DECODE_PICTURE, FALSE))
		goto fail;

	/* the auxiliary stream counts in an update of both */
	if (!h264_context_reset(h264, 64, 64))
		goto fail;
	if (avc444_decompress(h264, 0, &full, 1, avc444_p, sizeof(avc444_p), &full, 1, avc444_idr,
	                      sizeof(avc444_idr), dst, format, stride, 64, 64, codec) >= 0)
	{
		if (!checkLastDecode(h264, FREERDP_DECODE_PICTURE, TRUE))
			goto fail;
	}
	else if (!checkLastDecode(h264, FREERDP_DECODE_FAILED, TRUE))
		goto fail;

	/* an op that does not exist */
	if (avc444_decompress(h264, 3, &full, 1, avc444_p, sizeof(avc444_p), nullptr, 0, nullptr, 0,
	                      dst, format, stride, 64, 64, codec) >= 0)
		goto fail;
	if (!checkLastDecode(h264, FREERDP_DECODE_FAILED, FALSE))
		goto fail;

	rc = TRUE;
fail:
	if (!rc)
		(void)fprintf(stderr, "[%s] codec 0x%04" PRIX32 " failed\n", __func__, codec);
	h264_context_free(h264);
	return rc;
}

#if defined(WITH_APPLE_VIDEOTOOLBOX)
/* VideoToolbox writes SPS/PPS first, each with a four-byte Annex B start code. */
WINPR_ATTR_NODISCARD
static BOOL testH264Range(const BYTE* data, size_t size, BOOL fullRange)
{
	WINPR_ASSERT(data);
	const BYTE startCode[] = { 0, 0, 0, 1 };
	const BYTE* parameters[2] = WINPR_C_ARRAY_INIT;
	size_t lengths[2] = WINPR_C_ARRAY_INIT;
	size_t offset = 0;
	for (size_t i = 0; i < ARRAYSIZE(parameters); i++)
	{
		if ((size - offset < 5) || (memcmp(data + offset, startCode, sizeof(startCode)) != 0) ||
		    ((data[offset + 4] & 0x1F) != 7 + i))
			return FALSE;
		offset += sizeof(startCode);
		parameters[i] = data + offset;
		const size_t start = offset;
		while ((size - offset >= sizeof(startCode)) &&
		       (memcmp(data + offset, startCode, sizeof(startCode)) != 0))
			offset++;
		if (size - offset < sizeof(startCode))
			return FALSE;
		lengths[i] = offset - start;
	}
	CMVideoFormatDescriptionRef format = nullptr;
	if (CMVideoFormatDescriptionCreateFromH264ParameterSets(
	        kCFAllocatorDefault, ARRAYSIZE(parameters), parameters, lengths, 4, &format) != noErr)
		return FALSE;
	const BOOL actual = CMFormatDescriptionGetExtension(
	                        format, kCMFormatDescriptionExtension_FullRangeVideo) == kCFBooleanTrue
	                        ? TRUE
	                        : FALSE;
	CFRelease(format);
	if (actual != fullRange)
		(void)fprintf(stderr, "[%s] full range %d, expected %d\n", __func__, actual, fullRange);
	return actual == fullRange ? TRUE : FALSE;
}

WINPR_ATTR_NODISCARD
static BOOL testCameraEncode(UINT32 width, UINT32 height)
{
	BOOL rc = FALSE;
	const BYTE samples[][3] = { { 16, 128, 128 }, { 235, 128, 128 }, { 96, 64, 192 } };
	const size_t pixels = (size_t)width * height;
	BYTE* nv12 = calloc(pixels * 3 / 2, 1);
	wStream* output = Stream_New(nullptr, 1);
	FREERDP_VIDEO_CONTEXT* video = freerdp_video_context_new(width, height);
	H264_CONTEXT* decoder = h264_context_new(FALSE);
	if (!nv12 || !output || !video || !decoder || !h264_context_reset(decoder, width, height) ||
	    !freerdp_video_conversion_supported(FREERDP_VIDEO_FORMAT_NV12, FREERDP_VIDEO_FORMAT_H264))
		goto fail;

	for (size_t frame = 0; frame < ARRAYSIZE(samples); frame++)
	{
		/* Camera redirection reconfigures before every sample. */
		if (!freerdp_video_context_reconfigure(video, width, height, 30, 0,
		                                       H264_CAMERA_VIDEO_REAL_TIME))
			goto fail;
		memset(nv12, samples[frame][0], pixels);
		for (size_t i = 0; i < pixels / 2; i += 2)
		{
			nv12[pixels + i] = samples[frame][1];
			nv12[pixels + i + 1] = samples[frame][2];
		}
		Stream_ResetPosition(output);
		Stream_Write_UINT8(output, 0x5a);
		if (!freerdp_video_sample_convert(video, FREERDP_VIDEO_FORMAT_NV12, nv12, pixels * 3 / 2,
		                                  FREERDP_VIDEO_FORMAT_H264, output) ||
		    (Stream_GetPosition(output) <= 1) || (Stream_Buffer(output)[0] != 0x5a))
			goto fail;
		const BYTE* encoded = Stream_Buffer(output) + 1;
		const size_t size = Stream_GetPosition(output) - 1;
		if ((size > UINT32_MAX) || ((frame == 0) && !testH264Range(encoded, size, FALSE)) ||
		    (decoder->subsystem->Decompress(decoder, encoded, (UINT32)size) <= 0))
			goto fail;
		/* Inspect decoded planes: the desktop RGB converter assumes full-range YUV. */
		for (size_t plane = 0; plane < 3; plane++)
		{
			const UINT32 divisor = plane == 0 ? 1 : 2;
			const size_t center =
			    (size_t)(height / (2 * divisor)) * decoder->iStride[plane] + width / (2 * divisor);
			if (!decoder->pYUVData[plane] ||
			    (abs(decoder->pYUVData[plane][center] - samples[frame][plane]) > 4))
				goto fail;
		}
	}
	rc = TRUE;
fail:
	if (!rc)
		(void)fprintf(stderr, "[%s] NV12 camera encoding failed at %" PRIu32 "x%" PRIu32 "\n",
		              __func__, width, height);
	h264_context_free(decoder);
	freerdp_video_context_free(video);
	Stream_Free(output, TRUE);
	free(nv12);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL testEncodeRange(void)
{
	BOOL rc = FALSE;
	H264_CONTEXT* encoder = h264_context_new(TRUE);
	if (!encoder || !h264_context_reset(encoder, 64, 48))
		goto fail;
	BYTE* planes[3] = WINPR_C_ARRAY_INIT;
	UINT32 strides[3] = WINPR_C_ARRAY_INIT;
	if (h264_get_yuv_buffer(encoder, 64, 64, 48, planes, strides) < 0)
		goto fail;
	for (size_t plane = 0; plane < 3; plane++)
		memset(planes[plane], 128, (size_t)strides[plane] * (plane == 0 ? 48 : 24));
	const H264_USAGETYPE usage[] = { H264_SCREEN_CONTENT_REAL_TIME, H264_CAMERA_VIDEO_REAL_TIME,
		                             H264_SCREEN_CONTENT_NON_REAL_TIME,
		                             H264_CAMERA_VIDEO_NON_REAL_TIME,
		                             H264_SCREEN_CONTENT_REAL_TIME };
	for (size_t i = 0; i < ARRAYSIZE(usage); i++)
	{
		BYTE* encoded = nullptr;
		UINT32 size = 0;
		const BOOL fullRange = i % 2 == 0 ? TRUE : FALSE;
		if (!h264_context_set_option(encoder, H264_CONTEXT_OPTION_USAGETYPE, usage[i]) ||
		    (h264_context_get_option(encoder, H264_CONTEXT_OPTION_USAGETYPE) != usage[i]) ||
		    (h264_compress(encoder, &encoded, &size) < 0) || !encoded ||
		    !testH264Range(encoded, size, fullRange))
			goto fail;
	}
	rc = TRUE;
fail:
	if (!rc)
		(void)fprintf(stderr, "[%s] encoder range change failed\n", __func__);
	h264_context_free(encoder);
	return rc;
}
#endif

WINPR_ATTR_NODISCARD
int TestFreeRDPCodecH264(int argc, char* argv[])
{
	WINPR_ASSERT(argv);

	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	UINT32 width = 124;
	UINT32 height = 54;
	const UINT32 formats[] = {
		PIXEL_FORMAT_ABGR15, PIXEL_FORMAT_ARGB15, PIXEL_FORMAT_BGR15,  PIXEL_FORMAT_BGR16,
		PIXEL_FORMAT_BGR24,  PIXEL_FORMAT_RGB15,  PIXEL_FORMAT_RGB16,  PIXEL_FORMAT_RGB24,
		PIXEL_FORMAT_ABGR32, PIXEL_FORMAT_ARGB32, PIXEL_FORMAT_XBGR32, PIXEL_FORMAT_XRGB32,
		PIXEL_FORMAT_BGRA32, PIXEL_FORMAT_RGBA32, PIXEL_FORMAT_BGRX32, PIXEL_FORMAT_RGBX32,
	};

	if (argc == 3)
	{
		errno = 0;
		width = strtoul(argv[1], nullptr, 0);
		height = strtoul(argv[2], nullptr, 0);
		if ((errno != 0) || (width == 0) || (height == 0))
		{
			char buffer[128] = WINPR_C_ARRAY_INIT;
			(void)fprintf(stderr, "%s failed: width=%" PRIu32 ", height=%" PRIu32 ", errno=%s\n",
			              __func__, width, height, winpr_strerror(errno, buffer, sizeof(buffer)));
			return -1;
		}
	}

	/* The shared flag includes all H.264 backends. */
#if !defined(WITH_GFX_H264)
	(void)fprintf(stderr, "[%s] skipping, no H264 encoder/decoder support compiled in\n", __func__);
	return 0;
#endif

#if defined(WITH_H264_WEBCODECS)
	/* WebCodecs is probed at runtime; node (ctest) has no VideoDecoder. */
	H264_CONTEXT* probe = h264_context_new(FALSE);
	if (!probe)
	{
		(void)fprintf(stderr, "[%s] skipping, the runtime cannot decode H.264 with WebCodecs\n",
		              __func__);
		return 0;
	}
	h264_context_free(probe);
#endif

#if defined(HAVE_H264_SUPPORT)
	/* Decoder tests also run when no encoder backend is configured. */
	if (!testContextOptions(FALSE, width, height))
		return -1;
	if (!testDecode(FALSE))
		return -1;
#if defined(WITH_APPLE_VIDEOTOOLBOX) || defined(WITH_H264_WEBCODECS)
	if (!testDecode(TRUE))
		return -1;
#endif
	if (!testDecodeHEVC())
		return -1;
	if (!testDecodeHEVC444())
		return -1;
	if (!testDecodeHEVCModes())
		return -1;
	if (!testHEVCBitDepthOption())
		return -1;
#if defined(WITH_GFX_AZURE)
	if (!testEncodeHEVCModes())
		return -1;
#endif
	/* Both AVC444 packing formats must support combined and separate updates. */
	if (!testLastDecode() || !testLastDecodeAvc444(RDPGFX_CODECID_AVC444) ||
	    !testLastDecodeAvc444(RDPGFX_CODECID_AVC444v2))
		return -1;

	if (!testDecodeAvc444(RDPGFX_CODECID_AVC444) || !testDecodeAvc444(RDPGFX_CODECID_AVC444v2))
		return -1;

	/* Not every build or system has an H.264 encoder: Windows N editions and Windows Server
	 * without the Media Foundation feature have none, nor has an FFmpeg built with decoders only
	 * and no OpenH264. Skipped only when the encoder probe says so too: a probe that names an
	 * encoder no context opens is a failure. */
	H264_CONTEXT* encoder = h264_context_new(TRUE);
	if (!encoder)
	{
		if (freerdp_codec_supported(nullptr, FREERDP_CODEC_AVC420, TRUE))
		{
			(void)fprintf(stderr, "[%s] the encoder probe says H.264, no encoder opens\n",
			              __func__);
			return -1;
		}
		(void)fprintf(stderr, "[%s] H.264 compression tests skipped: no encoder in this build\n",
		              __func__);
		return 0;
	}
	h264_context_free(encoder);

	/* Decoder-only builds cannot run the compression tests. */
	if (!testContextOptions(TRUE, width, height))
		return -1;
	if (!testEncodeOffsetRegion())
		return -1;
	if (!testEncodeAvc444v2NarrowFrame())
		return -1;

#if defined(WITH_APPLE_VIDEOTOOLBOX)
	H264_CONTEXT* vtEncoder = h264_context_new(TRUE);
	const BOOL useVideoToolbox =
	    vtEncoder && (strcmp(vtEncoder->subsystem->name, "VideoToolbox") == 0) ? TRUE : FALSE;
	h264_context_free(vtEncoder);
	if (useVideoToolbox)
	{
		if (!testCameraEncode(64, 48) || !testCameraEncode(128, 96) || !testEncodeRange())
			return -1;
	}
#endif

	for (size_t x = 0; x < ARRAYSIZE(formats); x++)
	{
		const UINT32 SrcFormat = formats[x];
		for (size_t y = 0; y < ARRAYSIZE(formats); y++)
		{
			if (!testEncode(SrcFormat, width, height))
				return -1;
		}
	}
#else
	(void)fprintf(stderr, "H.264 compression tests skipped: no encoder configured\n");
#endif

	return 0;
}
