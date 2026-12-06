
#include <stdlib.h>
#include <string.h>

#include <freerdp/freerdp.h>
#include <freerdp/codec/color.h>
#include <freerdp/codec/av2.h>
#include <freerdp/codecs.h>

WINPR_ATTR_MALLOC(free, 1)
static void* allocRGB(uint32_t format, uint32_t width, uint32_t height, uint32_t* pstride)
{
	const size_t bpp = FreeRDPGetBytesPerPixel(format);
	const size_t stride = bpp * width + 32;
	WINPR_ASSERT(pstride);
	*pstride = WINPR_ASSERTING_INT_CAST(uint32_t, stride);

	if ((stride == 0) || (height == 0))
		return nullptr;

	uint8_t* rgb = calloc(stride, height);
	if (!rgb)
		return nullptr;

	for (size_t x = 0; x < height; x++)
	{
		if (winpr_RAND(&rgb[x * stride], width * bpp) < 0)
		{
			free(rgb);
			return nullptr;
		}
	}
	return rgb;
}

WINPR_ATTR_NODISCARD
static BOOL testEncodeDecode(uint32_t format, uint32_t width, uint32_t height)
{
	BOOL rc = FALSE;
	void* src = nullptr;
	void* out = nullptr;
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV2_CONTEXT* enc = freerdp_av2_context_new(TRUE);
	FREERDP_AV2_CONTEXT* dec = freerdp_av2_context_new(FALSE);
	if (!enc || !dec)
		goto fail;

	if (!freerdp_av2_context_reset(enc, width, height))
		goto fail;
	if (!freerdp_av2_context_reset(dec, width, height))
		goto fail;

	uint32_t stride = 0;
	uint32_t ostride = 0;
	src = allocRGB(format, width, height, &stride);
	out = allocRGB(format, width, height, &ostride);
	if (!src || !out || (stride < width) || (stride != ostride))
		goto fail;

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	uint8_t* dst = nullptr;
	uint32_t dstsize = 0;
	if (freerdp_av2_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
	                         &meta) < 0)
		goto fail;
	if ((dstsize == 0) || !dst)
		goto fail;

	/* AV2 is a lossy codec, so this only checks that the bitstream produced by the
	 * encoder (always libavm) round-trips through whichever decoder backend is active
	 * (dav2d or libavm) without error. It does not compare decoded pixels. */
	rc = freerdp_av2_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect, 1) >=
	     0;

fail:
	freerdp_av2_context_free(enc);
	freerdp_av2_context_free(dec);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

/* The chroma subsampling the decoder learnt from its last picture: 420 or 444 */
WINPR_ATTR_NODISCARD
static BOOL checkChroma(const FREERDP_AV2_CONTEXT* dec, UINT32 chroma, UINT32 bitDepth)
{
	FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
	if (!freerdp_av2_context_get_last_decode(dec, &result))
		return FALSE;
	if ((result.chroma != chroma) || (result.bitDepth != bitDepth))
	{
		(void)fprintf(stderr,
		              "[%s] chroma %" PRIu32 " %" PRIu32 "-bit, expected %" PRIu32 " %" PRIu32
		              "-bit\n",
		              __func__, result.chroma, result.bitDepth, chroma, bitDepth);
		return FALSE;
	}
	return TRUE;
}

/* Encodes a picture and checks the colours of the decoded picture.
 * YUV444 (profile option 1): the chroma differs within each 2x2 block. A YUV444 conversion,
 * that treats the first chroma sample of a 2x2 block as the average of the block (as done for
 * AVC444), corrupts the first pixel of each 2x2 block.
 * YUV420 (profile option 0): the colour changes per 8x8 block, which 4:2:0 keeps.
 * bitDepth 10: the stream is 10-bit (16-bit planes into libavm) and the decoder says so. */
WINPR_ATTR_NODISCARD
static BOOL testColours(uint32_t profile, uint32_t bitDepth, uint32_t width, uint32_t height)
{
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const uint32_t bpp = FreeRDPGetBytesPerPixel(format);
	const uint32_t stride = width * bpp;
	BOOL rc = FALSE;
	uint8_t* src = calloc(stride, height);
	uint8_t* out = calloc(stride, height);
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV2_CONTEXT* enc = freerdp_av2_context_new(TRUE);
	FREERDP_AV2_CONTEXT* dec = freerdp_av2_context_new(FALSE);
	if (!src || !out || !enc || !dec)
		goto fail;

	if (!freerdp_av2_context_reset(enc, width, height) ||
	    !freerdp_av2_context_reset(dec, width, height))
		goto fail;
	if (!freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_PROFILE, profile) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_BIT_DEPTH, bitDepth) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV2_VBR) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_BITRATE, 100000))
		goto fail;

	for (uint32_t y = 0; y < height; y++)
	{
		for (uint32_t x = 0; x < width; x++)
		{
			const BOOL first =
			    (profile == 1) ? ((x % 2) == 0) && ((y % 2) == 0) : (((x / 8) + (y / 8)) % 2) == 0;
			const uint32_t color = first ? FreeRDPGetColor(format, 0xA0, 0x60, 0x60, 0xFF)
			                             : FreeRDPGetColor(format, 0x60, 0x60, 0xA0, 0xFF);
			if (!FreeRDPWriteColor(&src[y * stride + x * bpp], format, color))
				goto fail;
		}
	}

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	uint8_t* dst = nullptr;
	uint32_t dstsize = 0;
	if (freerdp_av2_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
	                         &meta) < 0)
		goto fail;
	if (freerdp_av2_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect, 1) < 0)
		goto fail;
	if (!checkChroma(dec, (profile == 1) ? 444 : 420, bitDepth))
		goto fail;

	int maxDiff = 0;
	for (uint32_t y = 0; y < height; y++)
	{
		for (uint32_t x = 0; x < width; x++)
		{
			BYTE r1 = 0;
			BYTE g1 = 0;
			BYTE b1 = 0;
			BYTE r2 = 0;
			BYTE g2 = 0;
			BYTE b2 = 0;
			FreeRDPSplitColor(FreeRDPReadColor(&src[y * stride + x * bpp], format), format, &r1,
			                  &g1, &b1, nullptr, nullptr);
			FreeRDPSplitColor(FreeRDPReadColor(&out[y * stride + x * bpp], format), format, &r2,
			                  &g2, &b2, nullptr, nullptr);
			maxDiff = MAX(maxDiff, abs(r1 - r2));
			maxDiff = MAX(maxDiff, abs(g1 - g2));
			maxDiff = MAX(maxDiff, abs(b1 - b2));
		}
	}

	(void)fprintf(stderr,
	              "[%s] %s %" PRIu32 "-bit %" PRIu32 "x%" PRIu32 ": maximum colour difference %d\n",
	              __func__, (profile == 1) ? "YUV444" : "YUV420", bitDepth, width, height, maxDiff);
	rc = maxDiff <= 32;

fail:
	freerdp_av2_context_free(enc);
	freerdp_av2_context_free(dec);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

/* Encodes a few frames of a moving picture into one stream, so that all but the first are inter
 * frames, and checks the colours of each decoded frame. */
WINPR_ATTR_NODISCARD
static BOOL checkLastDecode(const FREERDP_AV2_CONTEXT* dec, FREERDP_DECODE_STATUS status,
                            BOOL keyFrame)
{
	FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
	if (!freerdp_av2_context_get_last_decode(dec, &result))
		return FALSE;
	if ((result.status != status) || (result.keyFrame != keyFrame) || result.fellBack ||
	    (result.hardware != FREERDP_DECODE_HARDWARE_NO) || !result.backend ||
	    (strcmp(result.backend, "libavm") != 0))
	{
		(void)fprintf(stderr,
		              "[%s] got status %d keyFrame %d fellBack %d hardware %d backend %s, "
		              "expected status %d keyFrame %d\n",
		              __func__, result.status, result.keyFrame, result.fellBack, result.hardware,
		              result.backend ? result.backend : "(none)", status, keyFrame);
		return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL testSequence(uint32_t width, uint32_t height, uint32_t frames)
{
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const uint32_t bpp = FreeRDPGetBytesPerPixel(format);
	const uint32_t stride = width * bpp;
	BOOL rc = FALSE;
	uint8_t* src = calloc(stride, height);
	uint8_t* out = calloc(stride, height);
	FREERDP_AV2_CONTEXT* enc = freerdp_av2_context_new(TRUE);
	FREERDP_AV2_CONTEXT* dec = freerdp_av2_context_new(FALSE);
	if (!src || !out || !enc || !dec)
		goto fail;

	if (!freerdp_av2_context_reset(enc, width, height) ||
	    !freerdp_av2_context_reset(dec, width, height))
		goto fail;

	FREERDP_DECODE_RESULT none = WINPR_C_ARRAY_INIT;
	if (!freerdp_av2_context_get_last_decode(dec, &none) || (none.status != FREERDP_DECODE_NONE))
		goto fail;
	if (freerdp_av2_context_get_last_decode(dec, nullptr) ||
	    freerdp_av2_context_get_last_decode(nullptr, &none))
		goto fail;

	if (!freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_PROFILE, 0) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV2_VBR) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_BITRATE, 100000))
		goto fail;

	for (uint32_t f = 0; f < frames; f++)
	{
		/* 8x8 blocks, moving 4 pixels to the right per frame */
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				const BOOL first = ((((x + 4 * f) / 8) + (y / 8)) % 2) == 0;
				const uint32_t color = first ? FreeRDPGetColor(format, 0xA0, 0x60, 0x60, 0xFF)
				                             : FreeRDPGetColor(format, 0x60, 0x60, 0xA0, 0xFF);
				if (!FreeRDPWriteColor(&src[y * stride + x * bpp], format, color))
					goto fail;
			}
		}

		RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
		const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
		uint8_t* dst = nullptr;
		uint32_t dstsize = 0;
		const INT32 crc = freerdp_av2_compress(enc, src, format, stride, width, height, &rect, &dst,
		                                       &dstsize, &meta);
		free_h264_metablock(&meta);
		if ((crc <= 0) || !dst || (dstsize == 0))
			goto fail;
		if (freerdp_av2_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect,
		                           1) < 0)
			goto fail;
		/* the encoder starts with a key frame, the frames after it refer to it */
		if (!checkLastDecode(dec, FREERDP_DECODE_PICTURE, f == 0) || !checkChroma(dec, 420, 8))
			goto fail;

		int maxDiff = 0;
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				BYTE r1 = 0;
				BYTE g1 = 0;
				BYTE b1 = 0;
				BYTE r2 = 0;
				BYTE g2 = 0;
				BYTE b2 = 0;
				FreeRDPSplitColor(FreeRDPReadColor(&src[y * stride + x * bpp], format), format, &r1,
				                  &g1, &b1, nullptr, nullptr);
				FreeRDPSplitColor(FreeRDPReadColor(&out[y * stride + x * bpp], format), format, &r2,
				                  &g2, &b2, nullptr, nullptr);
				maxDiff = MAX(maxDiff, abs(r1 - r2));
				maxDiff = MAX(maxDiff, abs(g1 - g2));
				maxDiff = MAX(maxDiff, abs(b1 - b2));
			}
		}

		(void)fprintf(stderr,
		              "[%s] frame %" PRIu32 " %" PRIu32 "x%" PRIu32 " (%" PRIu32
		              " bytes): maximum colour difference %d\n",
		              __func__, f, width, height, dstsize, maxDiff);
		if (maxDiff > 32)
			goto fail;
	}

	/* an OBU cut off inside of its header: refused, and no key frame */
	{
		static const BYTE cut[] = { 0x12 };
		const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
		if (freerdp_av2_decompress(dec, cut, sizeof(cut), out, format, stride, width, height, &rect,
		                           1) >= 0)
			goto fail;
		if (!checkLastDecode(dec, FREERDP_DECODE_FAILED, FALSE))
			goto fail;
	}
	rc = TRUE;

fail:
	freerdp_av2_context_free(enc);
	freerdp_av2_context_free(dec);
	free(src);
	free(out);
	return rc;
}

/* The tuning options: kept before the first reset, checked, applied by it, and a frame comes
 * out in constant quality; out of range values are refused. */
static BOOL testTuning(uint32_t width, uint32_t height)
{
	BOOL rc = FALSE;
	void* src = nullptr;
	void* out = nullptr;
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV2_CONTEXT* enc = freerdp_av2_context_new(TRUE);
	FREERDP_AV2_CONTEXT* dec = freerdp_av2_context_new(FALSE);
	if (!enc || !dec)
		goto fail;

	const struct
	{
		FREERDP_AV2_CONTEXT_OPTION option;
		UINT32 value;
		UINT32 bad;
	} options[] = {
		{ FREERDP_AV2_CONTEXT_OPTION_QP, 160, 256 },
		{ FREERDP_AV2_CONTEXT_OPTION_THREADS, 2, 65 },
		{ FREERDP_AV2_CONTEXT_OPTION_SPEED, 10, 11 },
		{ FREERDP_AV2_CONTEXT_OPTION_TILE_COLUMNS, 1, 7 },
		{ FREERDP_AV2_CONTEXT_OPTION_DPB_SIZE, 4, 17 },
	};
	if (!freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL, FREERDP_AV2_Q))
		goto fail;
	for (size_t x = 0; x < ARRAYSIZE(options); x++)
	{
		if (freerdp_av2_context_set_option(enc, options[x].option, options[x].bad) ||
		    !freerdp_av2_context_set_option(enc, options[x].option, options[x].value) ||
		    (freerdp_av2_context_get_option(enc, options[x].option) != options[x].value))
			goto fail;
	}

	if (!freerdp_av2_context_reset(enc, width, height) ||
	    !freerdp_av2_context_reset(dec, width, height))
		goto fail;
	if (freerdp_av2_context_get_option(enc, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL) !=
	    FREERDP_AV2_Q)
		goto fail;

	uint32_t stride = 0;
	uint32_t ostride = 0;
	src = allocRGB(PIXEL_FORMAT_BGRA32, width, height, &stride);
	out = allocRGB(PIXEL_FORMAT_BGRA32, width, height, &ostride);
	if (!src || !out || (stride != ostride))
		goto fail;

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	for (size_t frame = 0; frame < 3; frame++)
	{
		/* the next frames after a change once the encoder runs: it starts again, the last one
		 * in constrained quality, the quality up to a bit rate */
		if ((frame == 1) &&
		    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_QP, 120))
			goto fail;
		if ((frame == 2) &&
		    (!freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_BITRATE, 500) ||
		     !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL,
		                                     FREERDP_AV2_CQ) ||
		     (freerdp_av2_context_get_option(enc, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL) !=
		      FREERDP_AV2_CQ)))
			goto fail;
		uint8_t* dst = nullptr;
		uint32_t dstsize = 0;
		if ((freerdp_av2_compress(enc, src, PIXEL_FORMAT_BGRA32, stride, width, height, &rect, &dst,
		                          &dstsize, &meta) < 0) ||
		    (dstsize == 0) || !dst)
			goto fail;
		free_h264_metablock(&meta);
		if (freerdp_av2_decompress(dec, dst, dstsize, out, PIXEL_FORMAT_BGRA32, stride, width,
		                           height, &rect, 1) < 0)
			goto fail;
	}
	rc = TRUE;

fail:
	freerdp_av2_context_free(enc);
	freerdp_av2_context_free(dec);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

/* The quantizer of each frame in constant quality (q), 4:2:0 at 8 bits: without a fixed qp the
 * key frame and the golden frames (every 32nd) are coded finer; with one every frame is at the qp,
 * but those libavm still codes 2 steps coarser (its trellis offset, apply_tcq_qp_offset). frames
 * must reach the first golden frame (33). Fills qps, returns FALSE on an encoder error. */
WINPR_ATTR_NODISCARD
static BOOL encodeQps(BOOL fixed, UINT32 qp, uint32_t width, uint32_t height, UINT32* qps,
                      uint32_t frames)
{
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const uint32_t bpp = FreeRDPGetBytesPerPixel(format);
	const uint32_t stride = width * bpp;
	BOOL rc = FALSE;
	uint8_t* src = calloc(stride, height);
	FREERDP_AV2_CONTEXT* enc = freerdp_av2_context_new(TRUE);
	if (!src || !enc)
		goto fail;

	if (!freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_PROFILE, 0) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV2_Q) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_QP, qp) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_SPEED, 10) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_FIXED_QP, fixed ? 1 : 0) ||
	    (freerdp_av2_context_get_option(enc, FREERDP_AV2_CONTEXT_OPTION_FIXED_QP) !=
	     (fixed ? 1u : 0u)) ||
	    freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_FIXED_QP, 2) ||
	    freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_LAST_QP, 1) ||
	    !freerdp_av2_context_reset(enc, width, height))
		goto fail;

	for (uint32_t f = 0; f < frames; f++)
	{
		/* 8x8 blocks moving 4 pixels a frame, and a bar that changes its colour */
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				const BOOL first = ((((x + 4 * f) / 8) + (y / 8)) % 2) == 0;
				uint32_t color = first ? FreeRDPGetColor(format, 0xA0, 0x60, 0x60, 0xFF)
				                       : FreeRDPGetColor(format, 0x60, 0x60, 0xA0, 0xFF);
				if (y < 8)
					color = FreeRDPGetColor(format, (BYTE)(f * 7), 0x80, 0x20, 0xFF);
				if (!FreeRDPWriteColor(&src[y * stride + x * bpp], format, color))
					goto fail;
			}
		}

		RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
		const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
		uint8_t* dst = nullptr;
		uint32_t dstsize = 0;
		const INT32 crc = freerdp_av2_compress(enc, src, format, stride, width, height, &rect, &dst,
		                                       &dstsize, &meta);
		free_h264_metablock(&meta);
		if ((crc <= 0) || !dst || (dstsize == 0))
			goto fail;
		qps[f] = freerdp_av2_context_get_option(enc, FREERDP_AV2_CONTEXT_OPTION_LAST_QP);
	}
	rc = TRUE;

fail:
	freerdp_av2_context_free(enc);
	free(src);
	return rc;
}

/* FREERDP_AV2_CONTEXT_OPTION_FIXED_QP: without it the key frame is far finer than the qp; with
 * it every frame is at the qp, or 2 steps coarser (the key and golden frames), none finer */
WINPR_ATTR_NODISCARD
static BOOL testFixedQp(uint32_t width, uint32_t height)
{
	enum
	{
		FRAMES = 40
	};
	const UINT32 qp = 120;
	UINT32 boosted[FRAMES] = WINPR_C_ARRAY_INIT;
	UINT32 fixed[FRAMES] = WINPR_C_ARRAY_INIT;
	if (!encodeQps(FALSE, qp, width, height, boosted, FRAMES) ||
	    !encodeQps(TRUE, qp, width, height, fixed, FRAMES))
		return FALSE;

	size_t atQp = 0;
	BOOL ok = TRUE;
	for (size_t f = 0; f < FRAMES; f++)
	{
		(void)fprintf(stderr, "[%s] frame %" PRIuz ": qp %" PRIu32 ", fixed %" PRIu32 "\n",
		              __func__, f, boosted[f], fixed[f]);
		if ((fixed[f] < qp) || (fixed[f] > qp + 2))
			ok = FALSE;
		if (fixed[f] == qp)
			atQp++;
	}
	/* the key frame and the golden frames are the only ones off the qp */
	if (atQp + 1 + (FRAMES - 2) / 32 < FRAMES)
		ok = FALSE;
	/* without it libavm codes the key frame finer, by far */
	if (boosted[0] + 40 > qp)
		ok = FALSE;
	if (!ok)
		(void)fprintf(stderr, "[%s] the frames' qp are not as a fixed qp has them\n", __func__);
	return ok;
}

/* A running encoder's bit rate changed in place (FREERDP_AV2_CONTEXT_OPTION_BITRATE_LIVE), down
 * at frame 8 and up at 16: it is taken, and no frame after the first is a key frame (libavm's
 * frame flag, as the decoder reads it), where a reset would have started one. In FREERDP_AV2_Q,
 * which has no target, the change is refused. */
static BOOL testLiveBitrate(uint32_t width, uint32_t height)
{
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const uint32_t bpp = FreeRDPGetBytesPerPixel(format);
	const uint32_t stride = width * bpp;
	BOOL rc = FALSE;
	uint8_t* src = calloc(stride, height);
	uint8_t* out = calloc(stride, height);
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV2_CONTEXT* enc = freerdp_av2_context_new(TRUE);
	FREERDP_AV2_CONTEXT* dec = freerdp_av2_context_new(FALSE);
	FREERDP_AV2_CONTEXT* quality = freerdp_av2_context_new(TRUE);
	if (!src || !out || !enc || !dec || !quality)
		goto fail;
	if (!freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV2_VBR) ||
	    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_BITRATE, 1000))
		goto fail;
	/* not running yet: refused, BITRATE is the way then */
	if (freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_BITRATE_LIVE, 300))
		goto fail;
	if (!freerdp_av2_context_reset(enc, width, height) ||
	    !freerdp_av2_context_reset(dec, width, height))
		goto fail;

	const RECTANGLE_16 rect = {
		.left = 0, .top = 0, .right = (UINT16)width, .bottom = (UINT16)height
	};
	for (uint32_t frame = 0; frame < 24; frame++)
	{
		const uint32_t barLeft = (frame * 4) % width;
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				const BOOL bar = (x >= barLeft) && (x < barLeft + 12);
				if (!FreeRDPWriteColor(&src[y * stride + x * bpp], format,
				                       FreeRDPGetColor(format, bar ? 0xE0 : (BYTE)(x * 255 / width),
				                                       bar ? 0x30 : (BYTE)(y * 255 / height), 0x80,
				                                       0xFF)))
					goto fail;
			}
		}
		const UINT32 kbps = (frame == 8) ? 300 : ((frame == 16) ? 2000 : 0);
		if ((kbps > 0) &&
		    !freerdp_av2_context_set_option(enc, FREERDP_AV2_CONTEXT_OPTION_BITRATE_LIVE, kbps))
		{
			(void)fprintf(stderr, "[%s] frame %" PRIu32 ": %" PRIu32 " kbit/s not taken live\n",
			              __func__, frame, kbps);
			goto fail;
		}

		uint8_t* dst = nullptr;
		uint32_t dstsize = 0;
		if (freerdp_av2_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
		                         &meta) < 0)
			goto fail;
		if (freerdp_av2_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect,
		                           1) < 0)
			goto fail;
		FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
		if (!freerdp_av2_context_get_last_decode(dec, &result))
			goto fail;
		(void)fprintf(stderr, "[%s] frame %" PRIu32 ": %" PRIu32 " bytes%s\n", __func__, frame,
		              dstsize, result.keyFrame ? ", key frame" : "");
		if (result.keyFrame != (frame == 0))
			goto fail;
	}

	/* FREERDP_AV2_Q: no target, the change refused */
	if (!freerdp_av2_context_set_option(quality, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV2_Q) ||
	    !freerdp_av2_context_reset(quality, width, height))
		goto fail;
	if (freerdp_av2_context_set_option(quality, FREERDP_AV2_CONTEXT_OPTION_BITRATE_LIVE, 300))
		goto fail;
	rc = TRUE;

fail:
	freerdp_av2_context_free(enc);
	freerdp_av2_context_free(dec);
	freerdp_av2_context_free(quality);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

/* A build that decodes in these tests must say so, the client offers AV2 only then */
static BOOL testSupported(void)
{
	const FreeRDP_CodecFlags codecs[] = { FREERDP_CODEC_AV2_I420, FREERDP_CODEC_AV2_I444,
		                                  FREERDP_CODEC_AV2_I420_10BIT,
		                                  FREERDP_CODEC_AV2_I444_10BIT };
	for (size_t x = 0; x < ARRAYSIZE(codecs); x++)
	{
		for (BOOL encoder = FALSE; encoder <= TRUE; encoder++)
		{
			if (!freerdp_codec_supported(nullptr, codecs[x], encoder))
			{
				(void)fprintf(stderr, "[%s] codec 0x%08x %s reported as not supported\n", __func__,
				              codecs[x], encoder ? "encoder" : "decoder");
				return FALSE;
			}
		}
	}
	return TRUE;
}

int TestFreeRDPCodecAV2(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

#if !defined(WITH_LIBAVM)
	(void)fprintf(stderr, "[%s] skipping, no AV2 encoder support compiled in\n", __func__);
	return 0;
#else
	if (!testSupported())
		return -1;

	const UINT32 width = 124;
	const UINT32 height = 54;
	const UINT32 formats[] = { PIXEL_FORMAT_BGRA32, PIXEL_FORMAT_RGB16 };

	for (size_t x = 0; x < ARRAYSIZE(formats); x++)
	{
		if (!testEncodeDecode(formats[x], width, height))
			return -1;
	}

	for (UINT32 depth = 8; depth <= 10; depth += 2)
	{
		if (!testColours(0, depth, 64, 64) || !testColours(1, depth, 64, 64))
			return -1;
	}
	if (!testSequence(64, 64, 4))
		return -1;
	if (!testTuning(128, 64))
		return -1;
	if (!testLiveBitrate(128, 64))
		return -1;
	if (!testFixedQp(128, 64))
		return -1;

	return 0;
#endif
}
