
#include <stdlib.h>
#include <string.h>

#include <freerdp/freerdp.h>
#include <freerdp/codec/color.h>
#include <freerdp/primitives.h>
#include <freerdp/codec/av1.h>
#include <freerdp/codecs.h>

static void* allocRGB(uint32_t format, uint32_t width, uint32_t height, uint32_t* pstride)
{
	const size_t bpp = FreeRDPGetBytesPerPixel(format);
	const size_t stride = bpp * width + 32;
	WINPR_ASSERT(pstride);
	*pstride = WINPR_ASSERTING_INT_CAST(uint32_t, stride);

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

static BOOL testEncodeDecode(uint32_t format, uint32_t width, uint32_t height)
{
	BOOL rc = FALSE;
	void* src = nullptr;
	void* out = nullptr;
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	if (!enc || !dec)
		goto fail;

	if (!freerdp_av1_context_reset(enc, width, height))
		goto fail;
	if (!freerdp_av1_context_reset(dec, width, height))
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
	if (freerdp_av1_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
	                         &meta) < 0)
		goto fail;
	if ((dstsize == 0) || !dst)
		goto fail;

	/* AV1 is a lossy codec, so this only checks that the bitstream produced by the
	 * encoder (always libaom) round-trips through whichever decoder backend is active
	 * (dav1d or libaom) without error. It does not compare decoded pixels. */
	rc = freerdp_av1_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect, 1) >=
	     0;

fail:
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

/* A short stream at a desktop size, a bar moving over a gradient: every frame decodes, through
 * whichever backend is active (a hardware decoder too: they don't take tiny pictures), and the
 * picture stays close to the source. */
static BOOL testSequence(uint32_t width, uint32_t height, uint32_t profile)
{
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const uint32_t bpp = FreeRDPGetBytesPerPixel(format);
	const uint32_t stride = width * bpp;
	BOOL rc = FALSE;
	uint8_t* src = calloc(stride, height);
	uint8_t* out = calloc(stride, height);
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	if (!src || !out || !enc || !dec)
		goto fail;

	if (!freerdp_av1_context_reset(enc, width, height) ||
	    !freerdp_av1_context_reset(dec, width, height))
		goto fail;
	if (!freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_PROFILE, profile))
		goto fail;

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	for (uint32_t frame = 0; frame < 8; frame++)
	{
		const uint32_t barLeft = frame * (width / 16);
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				const BOOL bar = (x >= barLeft) && (x < barLeft + width / 8);
				const BYTE r = bar ? 0xE0 : (BYTE)(x * 255 / width);
				const BYTE g = bar ? 0x30 : (BYTE)(y * 255 / height);
				const BYTE b = bar ? 0x40 : 0x80;
				if (!FreeRDPWriteColor(&src[y * stride + x * bpp], format,
				                       FreeRDPGetColor(format, r, g, b, 0xFF)))
					goto fail;
			}
		}

		uint8_t* dst = nullptr;
		uint32_t dstsize = 0;
		if (freerdp_av1_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
		                         &meta) < 0)
			goto fail;
		if (freerdp_av1_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect,
		                           1) < 0)
		{
			(void)fprintf(stderr, "[%s] frame %" PRIu32 " did not decode\n", __func__, frame);
			goto fail;
		}

		UINT64 sum = 0;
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
				sum += (UINT64)abs(r1 - r2) + (UINT64)abs(g1 - g2) + (UINT64)abs(b1 - b2);
			}
		}
		const double mean = (double)sum / (3.0 * width * height);
		(void)fprintf(stderr,
		              "[%s] %" PRIu32 "x%" PRIu32 " profile %" PRIu32 " frame %" PRIu32 ": %" PRIu32
		              " bytes, mean colour difference %.2f\n",
		              __func__, width, height, profile, frame, dstsize, mean);
		if (mean > 8.0)
			goto fail;
	}
	rc = TRUE;

fail:
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

/* A running encoder's bit rate changed in place (FREERDP_AV1_CONTEXT_OPTION_BITRATE_LIVE), down
 * at frame 10 and up at 20: it is taken, and no frame after the first is a key frame (the frame
 * header's frame_type, as the decoder reads it), where a reset would have started one. In
 * FREERDP_AV1_Q, which has no target, the change is refused. libaom only (the software backend). */
static BOOL testLiveBitrate(void)
{
	const uint32_t width = 320;
	const uint32_t height = 180;
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const uint32_t bpp = FreeRDPGetBytesPerPixel(format);
	const uint32_t stride = width * bpp;
	BOOL rc = FALSE;
	uint8_t* src = calloc(stride, height);
	uint8_t* out = calloc(stride, height);
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	FREERDP_AV1_CONTEXT* quality = freerdp_av1_context_new(TRUE);
	if (!src || !out || !enc || !dec || !quality)
		goto fail;
	if (!freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BACKEND,
	                                    FREERDP_AV1_BACKEND_SOFTWARE) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV1_VBR) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BITRATE, 2000))
		goto fail;
	/* not running yet: refused, BITRATE is the way then */
	if (freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BITRATE_LIVE, 500))
		goto fail;
	if (!freerdp_av1_context_reset(enc, width, height) ||
	    !freerdp_av1_context_reset(dec, width, height))
		goto fail;

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	for (uint32_t frame = 0; frame < 30; frame++)
	{
		const uint32_t barLeft = (frame * 8) % width;
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				const BOOL bar = (x >= barLeft) && (x < barLeft + 24);
				if (!FreeRDPWriteColor(&src[y * stride + x * bpp], format,
				                       FreeRDPGetColor(format, bar ? 0xE0 : (BYTE)(x * 255 / width),
				                                       bar ? 0x30 : (BYTE)(y * 255 / height), 0x80,
				                                       0xFF)))
					goto fail;
			}
		}
		const UINT32 kbps = (frame == 10) ? 500 : ((frame == 20) ? 3000 : 0);
		if ((kbps > 0) &&
		    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BITRATE_LIVE, kbps))
		{
			(void)fprintf(stderr, "[%s] frame %" PRIu32 ": %" PRIu32 " kbit/s not taken live\n",
			              __func__, frame, kbps);
			goto fail;
		}
		if ((kbps > 0) &&
		    (freerdp_av1_context_get_option(enc, FREERDP_AV1_CONTEXT_OPTION_BITRATE) != kbps))
			goto fail;

		uint8_t* dst = nullptr;
		uint32_t dstsize = 0;
		if (freerdp_av1_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
		                         &meta) < 0)
			goto fail;
		if (freerdp_av1_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect,
		                           1) < 0)
			goto fail;
		FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
		if (!freerdp_av1_context_get_last_decode(dec, &result))
			goto fail;
		(void)fprintf(stderr, "[%s] frame %" PRIu32 ": %" PRIu32 " bytes%s\n", __func__, frame,
		              dstsize, result.keyFrame ? ", key frame" : "");
		if (result.keyFrame != (frame == 0))
			goto fail;
	}

	/* FREERDP_AV1_Q: no target, the change refused */
	if (!freerdp_av1_context_set_option(quality, FREERDP_AV1_CONTEXT_OPTION_BACKEND,
	                                    FREERDP_AV1_BACKEND_SOFTWARE) ||
	    !freerdp_av1_context_set_option(quality, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV1_Q) ||
	    !freerdp_av1_context_reset(quality, width, height))
		goto fail;
	if (freerdp_av1_context_set_option(quality, FREERDP_AV1_CONTEXT_OPTION_BITRATE_LIVE, 500))
		goto fail;
	rc = TRUE;

fail:
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	freerdp_av1_context_free(quality);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL checkLastDecode(FREERDP_AV1_CONTEXT* dec, FREERDP_DECODE_STATUS status, BOOL keyFrame)
{
	FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
	if (!freerdp_av1_context_get_last_decode(dec, &result))
		return FALSE;
#if defined(WITH_DAV1D)
	const char* backend = "dav1d";
#else
	const char* backend = "libaom";
#endif
	FREERDP_DECODE_HARDWARE hardware = FREERDP_DECODE_HARDWARE_NO;
#if defined(WITH_AV1_VIDEOTOOLBOX)
	/* a Mac with the hardware decodes with VideoToolbox, one without with the software */
	if (result.backend && (strcmp(result.backend, "VideoToolbox") == 0))
	{
		backend = "VideoToolbox";
		hardware = FREERDP_DECODE_HARDWARE_YES;
	}
#endif
#if defined(WITH_AV1_D3D11VA)
	/* a Windows machine with an AV1 GPU decodes with D3D11VA, one without with the software */
	if (result.backend && (strcmp(result.backend, "D3D11VA") == 0))
	{
		backend = "D3D11VA";
		hardware = FREERDP_DECODE_HARDWARE_YES;
	}
#endif
#if defined(WITH_AV1_VAAPI_DECODE)
	/* a Linux machine with an AV1 GPU (and libva) decodes with VA-API, one without with the
	 * software */
	if (result.backend && (strcmp(result.backend, "VA-API") == 0))
	{
		backend = "VA-API";
		hardware = FREERDP_DECODE_HARDWARE_YES;
	}
#endif
	if ((result.status != status) || (result.keyFrame != keyFrame) || result.fellBack ||
	    (result.hardware != hardware) || !result.backend || (strcmp(result.backend, backend) != 0))
	{
		(void)fprintf(stderr,
		              "[%s] got status %d keyFrame %d fellBack %d hardware %d backend %s, "
		              "expected status %d keyFrame %d\n",
		              __func__, result.status, result.keyFrame, result.fellBack, result.hardware,
		              result.backend, status, keyFrame);
		return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL chromaIs(FREERDP_AV1_CONTEXT* dec, UINT32 chroma, const char* what)
{
	FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
	if (!freerdp_av1_context_get_last_decode(dec, &result))
		return FALSE;
	if (result.chroma != chroma)
	{
		(void)fprintf(stderr, "[%s] %s: chroma %" PRIu32 ", expected %" PRIu32 "\n", __func__, what,
		              result.chroma, chroma);
		return FALSE;
	}
	return TRUE;
}

/* The chroma subsampling comes from the stream's sequence header (seq_profile: 0 is 4:2:0, 1 is
 * 4:4:4), whatever the decoder makes of the data, and stays until the next sequence header. */
WINPR_ATTR_NODISCARD
static BOOL testChroma(void)
{
	BOOL rc = FALSE;
	const UINT32 format = PIXEL_FORMAT_BGRA32;
	const UINT32 width = 64;
	const UINT32 height = 64;
	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	void* src = nullptr;
	void* out = nullptr;
	FREERDP_AV1_CONTEXT* enc = nullptr;
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	uint32_t stride = 0;
	uint32_t ostride = 0;
	src = allocRGB(format, width, height, &stride);
	out = allocRGB(format, width, height, &ostride);
	if (!dec || !src || !out || (stride != ostride) ||
	    !freerdp_av1_context_reset(dec, width, height))
		goto fail;

	/* a temporal delimiter, then a sequence header of one byte: seq_profile in its top 3 bits */
	{
		BYTE headers[] = { 0x12, 0x00, 0x0a, 0x01, 0x20 };
		const BYTE delimiter[] = { 0x12, 0x00 };

		if (!chromaIs(dec, 0, "before any stream"))
			goto fail;
		(void)freerdp_av1_decompress(dec, headers, sizeof(headers), out, format, stride, width,
		                             height, &rect, 1);
		if (!chromaIs(dec, 444, "seq_profile 1"))
			goto fail;
		(void)freerdp_av1_decompress(dec, delimiter, sizeof(delimiter), out, format, stride, width,
		                             height, &rect, 1);
		if (!chromaIs(dec, 444, "no sequence header: the last one stays"))
			goto fail;
		headers[4] = 0x00;
		(void)freerdp_av1_decompress(dec, headers, sizeof(headers), out, format, stride, width,
		                             height, &rect, 1);
		if (!chromaIs(dec, 420, "seq_profile 0"))
			goto fail;
		headers[4] = 0x40;
		(void)freerdp_av1_decompress(dec, headers, sizeof(headers), out, format, stride, width,
		                             height, &rect, 1);
		if (!chromaIs(dec, 0, "seq_profile 2, not told by its first byte"))
			goto fail;
	}
	freerdp_av1_context_free(dec);
	dec = nullptr;

	/* real streams: the key frame carries the sequence header, the next frame none */
	for (UINT32 profile = 0; profile <= 1; profile++)
	{
		const UINT32 expected = (profile == 1) ? 444 : 420;
		RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
		uint8_t* dst = nullptr;
		uint32_t dstsize = 0;

		enc = freerdp_av1_context_new(TRUE);
		dec = freerdp_av1_context_new(FALSE);
		if (!enc || !dec || !freerdp_av1_context_reset(enc, width, height) ||
		    !freerdp_av1_context_reset(dec, width, height) ||
		    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_PROFILE, profile))
			goto fail;

		for (size_t frame = 0; frame < 2; frame++)
		{
			if (winpr_RAND(src, 64) < 0)
				goto fail;
			if ((freerdp_av1_compress(enc, src, format, stride, width, height, &rect, &dst,
			                          &dstsize, &meta) < 0) ||
			    !dst || (dstsize == 0))
				goto fail;
			if (freerdp_av1_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect,
			                           1) < 0)
				goto fail;
			if (!chromaIs(dec, expected, (frame == 0) ? "the key frame" : "the next frame"))
				goto fail;
		}
		freerdp_av1_context_free(enc);
		freerdp_av1_context_free(dec);
		enc = nullptr;
		dec = nullptr;
	}

	rc = TRUE;
fail:
	if (!rc)
		(void)fprintf(stderr, "[%s] failed\n", __func__);
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	free(src);
	free(out);
	return rc;
}

/* The return value says nothing about pictures, the last decode must: what was decoded, what was
 * only taken and what was refused. */
WINPR_ATTR_NODISCARD
static BOOL testLastDecode(void)
{
	BOOL rc = FALSE;
	const UINT32 format = PIXEL_FORMAT_BGRA32;
	const UINT32 width = 64;
	const UINT32 height = 64;
	void* src = nullptr;
	void* out = nullptr;
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	RDPGFX_H264_METABLOCK meta2 = WINPR_C_ARRAY_INIT;
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	if (!enc || !dec || !freerdp_av1_context_reset(enc, width, height) ||
	    !freerdp_av1_context_reset(dec, width, height))
		goto fail;

	FREERDP_DECODE_RESULT none = WINPR_C_ARRAY_INIT;
	if (!freerdp_av1_context_get_last_decode(dec, &none) || (none.status != FREERDP_DECODE_NONE))
		goto fail;
	if (freerdp_av1_context_get_last_decode(dec, nullptr) ||
	    freerdp_av1_context_get_last_decode(nullptr, &none))
		goto fail;

	uint32_t stride = 0;
	uint32_t ostride = 0;
	src = allocRGB(format, width, height, &stride);
	out = allocRGB(format, width, height, &ostride);
	if (!src || !out || (stride != ostride))
		goto fail;

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	uint8_t* dst = nullptr;
	uint32_t dstsize = 0;

	if (freerdp_av1_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
	                         &meta) < 0)
		goto fail;
	if (!dst || (dstsize < 4))
		goto fail;

	/* The stream starts with a temporal delimiter and the sequence header, no picture in them.
	 * dav1d takes that, libaom refuses a temporal unit without a frame. */
	const size_t headers = 4ull + dst[3];
	if ((dst[0] != 0x12) || (dst[1] != 0) || (dst[2] != 0x0a) || (dst[3] >= 0x80) ||
	    (headers >= dstsize))
		goto fail;
	const INT32 res = freerdp_av1_decompress(dec, dst, (UINT32)headers, out, format, stride, width,
	                                         height, &rect, 1);
#if defined(WITH_DAV1D)
	FREERDP_DECODE_STATUS headersStatus = FREERDP_DECODE_NO_PICTURE;
#else
	FREERDP_DECODE_STATUS headersStatus = FREERDP_DECODE_FAILED;
#endif
#if defined(WITH_AV1_VIDEOTOOLBOX)
	/* VideoToolbox opens its session on the sequence header and shows nothing */
	FREERDP_DECODE_RESULT first = WINPR_C_ARRAY_INIT;
	if (!freerdp_av1_context_get_last_decode(dec, &first))
		goto fail;
	if (first.backend && (strcmp(first.backend, "VideoToolbox") == 0))
		headersStatus = FREERDP_DECODE_NO_PICTURE;
#endif
	if (((res >= 0) != (headersStatus == FREERDP_DECODE_NO_PICTURE)) ||
	    !checkLastDecode(dec, headersStatus, FALSE))
		goto fail;

	/* cut inside of the frame, the size of its OBU says more: refused, but still the key frame
	 * it was sent as */
	if (freerdp_av1_decompress(dec, dst, dstsize / 2, out, format, stride, width, height, &rect,
	                           1) >= 0)
		goto fail;
	if (!checkLastDecode(dec, FREERDP_DECODE_FAILED, TRUE))
		goto fail;

	/* cut right after the first header byte */
	if (freerdp_av1_decompress(dec, dst, 1, out, format, stride, width, height, &rect, 1) >= 0)
		goto fail;
	if (!checkLastDecode(dec, FREERDP_DECODE_FAILED, FALSE))
		goto fail;

	if (freerdp_av1_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect, 1) < 0)
		goto fail;
	if (!checkLastDecode(dec, FREERDP_DECODE_PICTURE, TRUE))
		goto fail;

	/* the next frame is predicted from the first one */
	if (winpr_RAND(src, 64) < 0)
		goto fail;
	if (freerdp_av1_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
	                         &meta2) < 0)
		goto fail;
	if (!dst || (dstsize == 0))
		goto fail;
	if (freerdp_av1_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect, 1) < 0)
		goto fail;
	if (!checkLastDecode(dec, FREERDP_DECODE_PICTURE, FALSE))
		goto fail;

	rc = TRUE;
fail:
	if (!rc)
		(void)fprintf(stderr, "[%s] failed\n", __func__);
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	free_h264_metablock(&meta);
	free_h264_metablock(&meta2);
	free(src);
	free(out);
	return rc;
}

/* Encodes a picture, whose chroma differs within each 2x2 block, in YUV444 (AV1 profile 1)
 * and checks the colours of the decoded picture. A YUV444 conversion, that treats the first
 * chroma sample of a 2x2 block as the average of the block (as done for AVC444), corrupts
 * the first pixel of each 2x2 block. */
static BOOL testYUV444Colours(uint32_t width, uint32_t height)
{
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const uint32_t bpp = FreeRDPGetBytesPerPixel(format);
	const uint32_t stride = width * bpp;
	BOOL rc = FALSE;
	uint8_t* src = calloc(stride, height);
	uint8_t* out = calloc(stride, height);
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	if (!src || !out || !enc || !dec)
		goto fail;

	if (!freerdp_av1_context_reset(enc, width, height) ||
	    !freerdp_av1_context_reset(dec, width, height))
		goto fail;
	if (!freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_PROFILE, 1) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV1_VBR) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BITRATE, 100000))
		goto fail;

	for (uint32_t y = 0; y < height; y++)
	{
		for (uint32_t x = 0; x < width; x++)
		{
			const BOOL first = ((x % 2) == 0) && ((y % 2) == 0);
			const uint32_t color = first ? FreeRDPGetColor(format, 0xA0, 0x60, 0x60, 0xFF)
			                             : FreeRDPGetColor(format, 0x60, 0x60, 0xA0, 0xFF);
			if (!FreeRDPWriteColor(&src[y * stride + x * bpp], format, color))
				goto fail;
		}
	}

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	uint8_t* dst = nullptr;
	uint32_t dstsize = 0;
	if (freerdp_av1_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
	                         &meta) < 0)
		goto fail;
	if (freerdp_av1_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect, 1) < 0)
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

	(void)fprintf(stderr, "[%s] %" PRIu32 "x%" PRIu32 ": maximum colour difference %d\n", __func__,
	              width, height, maxDiff);
	rc = maxDiff <= 32;

fail:
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	free_h264_metablock(&meta);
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
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	if (!enc || !dec)
		goto fail;

	const struct
	{
		FREERDP_AV1_CONTEXT_OPTION option;
		UINT32 value;
		UINT32 bad;
	} options[] = {
		{ FREERDP_AV1_CONTEXT_OPTION_CQ_LEVEL, 28, 64 },
		{ FREERDP_AV1_CONTEXT_OPTION_THREADS, 2, 65 },
		{ FREERDP_AV1_CONTEXT_OPTION_SPEED, 10, 13 },
	};
	if (!freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL, FREERDP_AV1_Q))
		goto fail;
	for (size_t x = 0; x < ARRAYSIZE(options); x++)
	{
		if (freerdp_av1_context_set_option(enc, options[x].option, options[x].bad) ||
		    !freerdp_av1_context_set_option(enc, options[x].option, options[x].value) ||
		    (freerdp_av1_context_get_option(enc, options[x].option) != options[x].value))
			goto fail;
	}

	if (!freerdp_av1_context_reset(enc, width, height) ||
	    !freerdp_av1_context_reset(dec, width, height))
		goto fail;
	if (freerdp_av1_context_get_option(enc, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL) !=
	    FREERDP_AV1_Q)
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
		    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_CQ_LEVEL, 32))
			goto fail;
		if ((frame == 2) &&
		    (!freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BITRATE, 500) ||
		     !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL,
		                                     FREERDP_AV1_CQ) ||
		     (freerdp_av1_context_get_option(enc, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL) !=
		      FREERDP_AV1_CQ)))
			goto fail;
		uint8_t* dst = nullptr;
		uint32_t dstsize = 0;
		if ((freerdp_av1_compress(enc, src, PIXEL_FORMAT_BGRA32, stride, width, height, &rect, &dst,
		                          &dstsize, &meta) < 0) ||
		    (dstsize == 0) || !dst)
			goto fail;
		free_h264_metablock(&meta);
		if (freerdp_av1_decompress(dec, dst, dstsize, out, PIXEL_FORMAT_BGRA32, stride, width,
		                           height, &rect, 1) < 0)
			goto fail;
	}
	rc = TRUE;

fail:
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

/* A screen of text, 2880x1440, as wide desktops send it with the default settings: libaom 3.15
 * wrote its key frame with invalid intra block copy vectors, which no decoder accepts. */
WINPR_ATTR_NODISCARD
static BOOL testWideText(void)
{
	const uint32_t width = 2880;
	const uint32_t height = 1440;
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const size_t stride = 4ull * width;
	BOOL rc = FALSE;
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	uint8_t* src = calloc(stride, height);
	uint8_t* out = calloc(stride, height);
	uint8_t* text = calloc(((height - 200) / 17) * ((width - 320) / 8), 1);
	if (!enc || !dec || !src || !out || !text)
		goto fail;
	if (!freerdp_av1_context_reset(enc, width, height) ||
	    !freerdp_av1_context_reset(dec, width, height))
		goto fail;

	/* a label of 8x17 glyph cells (13 px monospace) from 260,100 on, a font of 36 random glyphs
	 * with a one pixel margin, light grey on dark grey; the rest is background */
	uint8_t glyphs[36][17][8] = WINPR_C_ARRAY_INIT;
	if (winpr_RAND(glyphs, sizeof(glyphs)) < 0)
		goto fail;
	for (size_t y = 0; y < height; y++)
	{
		for (size_t x = 0; x < width; x++)
		{
			uint8_t* px = &src[y * stride + 4 * x];
			px[0] = px[1] = px[2] = 0x20;
			px[3] = 0xff;
		}
	}
	const size_t cols = (width - 320) / 8;
	const size_t rows = (height - 200) / 17;
	if (winpr_RAND(text, cols * rows) < 0)
		goto fail;
	for (size_t r = 0; r < rows; r++)
	{
		for (size_t c = 0; c < cols; c++)
		{
			const size_t glyph = text[r * cols + c] % ARRAYSIZE(glyphs);
			for (size_t y = 3; y < 14; y++)
			{
				for (size_t x = 1; x < 7; x++)
				{
					if ((glyphs[glyph][y][x] % 3) != 0)
						continue;
					uint8_t* px = &src[(100 + r * 17 + y) * stride + 4 * (260 + c * 8 + x)];
					px[0] = px[1] = px[2] = 0xdd;
				}
			}
		}
	}

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	uint8_t* dst = nullptr;
	uint32_t dstsize = 0;
	if (freerdp_av1_compress(enc, src, format, (uint32_t)stride, width, height, &rect, &dst,
	                         &dstsize, &meta) < 0)
		goto fail;
	if (freerdp_av1_decompress(dec, dst, dstsize, out, format, (uint32_t)stride, width, height,
	                           &rect, 1) < 0)
	{
		(void)fprintf(
		    stderr, "[%s] the key frame of a %" PRIu32 "x%" PRIu32 " text screen does not decode\n",
		    __func__, width, height);
		goto fail;
	}
	rc = checkLastDecode(dec, FREERDP_DECODE_PICTURE, TRUE);

fail:
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	free(text);
	return rc;
}

/* A screen of text that moves 2 pixels right and 1 down with every picture, so new parts come in
 * over the edge. The key frame uses intra block copy; with 2 or more threads libaom 3.15 then left
 * the borders of that frame undrawn and predicted the next pictures from them, which the decoder
 * can't follow: wrong pixels along the edges until the next key frame, and a magenta block at the
 * top left of a desktop. libaom fixed it in 3ca3bea9a3 ("Extend IntraBC frame borders with 2+
 * threads"). Without intra block copy the pictures are right with any libaom. */
WINPR_ATTR_NODISCARD
static BOOL testMovingText(UINT32 profile, UINT32 bitDepth)
{
	const uint32_t width = 320;
	const uint32_t height = 192;
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const size_t stride = 4ull * width;
	BOOL rc = FALSE;
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	uint8_t* src = calloc(stride, height);
	uint8_t* out = calloc(stride, height);
	if (!enc || !dec || !src || !out)
		goto fail;
	if (!freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_PROFILE, profile) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_THREADS, 2) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV1_CQ) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_CQ_LEVEL, 16) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BITRATE, 12000))
		goto fail;
	if ((bitDepth != 8) &&
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH, bitDepth))
	{
		rc = TRUE; /* this libaom has no high bit depth */
		goto fail;
	}
	if (!freerdp_av1_context_reset(enc, width, height) ||
	    !freerdp_av1_context_reset(dec, width, height))
		goto fail;

	/* 8 glyphs of 6x10 pixels in cells of 8x16, always the same ones */
	uint8_t glyphs[8][10][6] = WINPR_C_ARRAY_INIT;
	uint32_t seed = 7;
	for (size_t g = 0; g < ARRAYSIZE(glyphs); g++)
	{
		for (size_t y = 0; y < 10; y++)
		{
			for (size_t x = 0; x < 6; x++)
			{
				seed = seed * 1103515245u + 12345u;
				glyphs[g][y][x] = (seed >> 16) & 1;
			}
		}
	}

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	for (uint32_t frame = 0; frame < 5; frame++)
	{
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				const uint32_t tx = x + 64 - 2 * frame;
				const uint32_t ty = y + 64 - frame;
				const size_t glyph = ((tx / 8) * 7 + (ty / 16) * 13) % ARRAYSIZE(glyphs);
				const BOOL set = (ty % 16 < 10) && (tx % 8 < 6) && glyphs[glyph][ty % 16][tx % 8];
				uint8_t* px = &src[y * stride + 4ull * x];
				px[0] = px[1] = px[2] = set ? 0xe6 : 0x14;
				px[3] = 0xff;
			}
		}

		uint8_t* dst = nullptr;
		uint32_t dstsize = 0;
		if (freerdp_av1_compress(enc, src, format, (uint32_t)stride, width, height, &rect, &dst,
		                         &dstsize, &meta) < 0)
			goto fail;
		free_h264_metablock(&meta);
		if (freerdp_av1_decompress(dec, dst, dstsize, out, format, (uint32_t)stride, width, height,
		                           &rect, 1) < 0)
			goto fail;

		size_t wrong = 0;
		for (size_t x = 0; x < stride * height; x++)
		{
			if ((x % 4 != 3) && (abs(src[x] - out[x]) > 80))
				wrong++;
		}
		if (wrong > 0)
		{
			(void)fprintf(stderr,
			              "[%s] profile %" PRIu32 ", %" PRIu32 " bits, picture %" PRIu32 ": %" PRIuz
			              " wrong samples; does libaom have 3ca3bea9a3?\n",
			              __func__, profile, bitDepth, frame, wrong);
			goto fail;
		}
	}
	rc = TRUE;

fail:
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

/* A build that decodes in these tests must say so, the client offers AV1 only then */
/* One form (4:2:0 or 4:4:4, 8 or 10 bits) through libaom and back: the picture's depth and chroma
 * as the decoder says them, its backend named (the owner's RTX 5070 showed none in the overlay,
 * 2026-12-05), the encoder's depth, and the mean squared error of a slow grey ramp (where 8
 * bits band) */
static BOOL testForm(UINT32 profile, UINT32 bitDepth, double* mse)
{
	const uint32_t width = 256;
	const uint32_t height = 64;
	const uint32_t format = PIXEL_FORMAT_BGRX32;
	const uint32_t bpp = FreeRDPGetBytesPerPixel(format);
	const uint32_t stride = width * bpp;
	BOOL rc = FALSE;
	uint8_t* src = calloc(stride, height);
	uint8_t* out = calloc(stride, height);
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	if (!src || !out || !enc || !dec)
		goto fail;

	if (!freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_PROFILE, profile) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH, bitDepth) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV1_Q) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_CQ_LEVEL, 16))
	{
		(void)fprintf(stderr, "[%s] profile %" PRIu32 " %" PRIu32 "-bit refused\n", __func__,
		              profile, bitDepth);
		goto fail;
	}
	if (freerdp_av1_context_get_option(enc, FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH) != bitDepth)
		goto fail;
	if (!freerdp_av1_context_reset(enc, width, height) ||
	    !freerdp_av1_context_reset(dec, width, height))
		goto fail;

	/* a grey ramp a little steeper than one 8-bit step every two pixels, a tint across */
	for (uint32_t y = 0; y < height; y++)
	{
		for (uint32_t x = 0; x < width; x++)
		{
			const BYTE v = (BYTE)(32 + (x * 160) / width);
			const BYTE t = (BYTE)(y / 8);
			if (!FreeRDPWriteColor(&src[y * stride + x * bpp], format,
			                       FreeRDPGetColor(format, v, (BYTE)(v + t), v, 0xFF)))
				goto fail;
		}
	}

	const RECTANGLE_16 rect = { .left = 0, .top = 0, .right = width, .bottom = height };
	uint8_t* dst = nullptr;
	uint32_t dstsize = 0;
	if (freerdp_av1_compress(enc, src, format, stride, width, height, &rect, &dst, &dstsize,
	                         &meta) <= 0)
		goto fail;
	if (freerdp_av1_decompress(dec, dst, dstsize, out, format, stride, width, height, &rect, 1) < 0)
		goto fail;

	FREERDP_ENCODE_INFO info = WINPR_C_ARRAY_INIT;
	FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
	if (!freerdp_av1_context_get_encode_info(enc, &info) ||
	    !freerdp_av1_context_get_last_decode(dec, &result))
		goto fail;
	const UINT32 chroma = profile ? 444 : 420;
	(void)fprintf(stderr,
	              "[%s] AV1 %" PRIu32 " %" PRIu32 "-bit: encoder %s %" PRIu32
	              "-bit; decoded %s, %" PRIu32 "-bit %" PRIu32 ", %" PRIu32 " bytes\n",
	              __func__, chroma, bitDepth, info.backend ? info.backend : "(none)", info.bitDepth,
	              result.backend ? result.backend : "(none)", result.bitDepth, result.chroma,
	              dstsize);
	if ((result.status != FREERDP_DECODE_PICTURE) || !result.backend ||
	    (result.backend[0] == '\0') || (result.bitDepth != bitDepth) || (result.chroma != chroma) ||
	    (info.bitDepth != bitDepth) || (info.chroma != chroma))
		goto fail;

	double se = 0.0;
	for (uint32_t y = 0; y < height; y++)
	{
		for (uint32_t x = 0; x < width; x++)
		{
			BYTE a[3] = WINPR_C_ARRAY_INIT;
			BYTE b[3] = WINPR_C_ARRAY_INIT;
			FreeRDPSplitColor(FreeRDPReadColor(&src[y * stride + x * bpp], format), format, &a[0],
			                  &a[1], &a[2], nullptr, nullptr);
			FreeRDPSplitColor(FreeRDPReadColor(&out[y * stride + x * bpp], format), format, &b[0],
			                  &b[1], &b[2], nullptr, nullptr);
			for (size_t c = 0; c < 3; c++)
				se += 1.0 * (a[c] - b[c]) * (a[c] - b[c]);
		}
	}
	*mse = se / (3.0 * width * height);
	(void)fprintf(stderr, "[%s] AV1 %" PRIu32 " %" PRIu32 "-bit: MSE %.3f\n", __func__, chroma,
	              bitDepth, *mse);
	rc = TRUE;

fail:
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
	free_h264_metablock(&meta);
	free(src);
	free(out);
	return rc;
}

/* Every form, 8 and 10 bits, 4:2:0 and 4:4:4: 10-bit is no worse than 8 on the ramp (the decoded
 * surface is 8-bit RGB either way: 10 bits are fewer rounding steps, not HDR) */
static BOOL testTenBit(void)
{
#if !defined(WITH_DAV1D)
	(void)fprintf(stderr, "[%s] skipping, 10-bit AV1 decodes with dav1d only\n", __func__);
	return TRUE;
#else
	if (!freerdp_codec_supported(nullptr, FREERDP_CODEC_AV1_I420_10BIT, TRUE))
	{
		(void)fprintf(stderr, "[%s] skipping, this libaom has no high bit depth\n", __func__);
		return TRUE;
	}
	if (!freerdp_codec_supported(nullptr, FREERDP_CODEC_AV1_I420_10BIT, FALSE) ||
	    !freerdp_codec_supported(nullptr, FREERDP_CODEC_AV1_I444_10BIT, FALSE) ||
	    !freerdp_codec_supported(nullptr, FREERDP_CODEC_AV1_I444_10BIT, TRUE))
	{
		(void)fprintf(stderr, "[%s] a 10-bit form reported as not supported\n", __func__);
		return FALSE;
	}
	for (UINT32 profile = 0; profile <= 1; profile++)
	{
		double mse8 = 0.0;
		double mse10 = 0.0;
		if (!testForm(profile, 8, &mse8) || !testForm(profile, 10, &mse10))
			return FALSE;
		/* no worse: at most 0.5 dB of PSNR below (x 1.122 of the error), some slack for the
		 * encoder's own choices */
		if (mse10 > (mse8 * 1.122) + 0.01)
		{
			(void)fprintf(stderr, "[%s] profile %" PRIu32 ": 10-bit MSE %.3f over 8-bit %.3f\n",
			              __func__, profile, mse10, mse8);
			return FALSE;
		}
	}
	/* and an encoder refuses another depth */
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	if (!enc)
		return FALSE;
	const BOOL refused =
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH, 12) &&
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH, 9);
	freerdp_av1_context_free(enc);
	return refused;
#endif
}

/* D3D11VA hands 10-bit AV1 out as P010 (the value in the high 10 bits of each word) and calls
 * the P16 conversion with 16 bits rather than shifting every sample down: the same picture as
 * the value in the low bits with 10, within one step */
static BOOL testP010Scale(void)
{
	enum
	{
		W = 64,
		H = 16
	};
	static UINT16 lo[3][W * H];
	static UINT16 hi[3][W * H];
	for (size_t i = 0; i < W * H; i++)
	{
		const UINT16 y = (UINT16)(64 + (i * 7) % 877);
		const UINT16 u = (UINT16)(512 + ((i * 13) % 300) - 150);
		const UINT16 v = (UINT16)(512 - ((i * 11) % 300) + 150);
		const UINT16 val[3] = { y, u, v };
		for (size_t p = 0; p < 3; p++)
		{
			lo[p][i] = val[p];
			hi[p][i] = (UINT16)(val[p] << 6);
		}
	}
	BYTE a[W * H * 4] = WINPR_C_ARRAY_INIT;
	BYTE b[W * H * 4] = WINPR_C_ARRAY_INIT;
	const BYTE* pl[3] = { (const BYTE*)lo[0], (const BYTE*)lo[1], (const BYTE*)lo[2] };
	const BYTE* ph[3] = { (const BYTE*)hi[0], (const BYTE*)hi[1], (const BYTE*)hi[2] };
	/* 4:2:0 reads the chroma planes at half the width: their strides are those of a W/2 row */
	const UINT32 stride[3] = { W * 2, W, W };
	const RECTANGLE_16 rect = { 0, 0, W, H };
	const primitives_t* prims = primitives_get();
	if (!prims ||
	    (prims->I420P16ToRGB_8u(pl, stride, 10, a, W * 4, PIXEL_FORMAT_BGRX32, &rect) !=
	     PRIMITIVES_SUCCESS) ||
	    (prims->I420P16ToRGB_8u(ph, stride, 16, b, W * 4, PIXEL_FORMAT_BGRX32, &rect) !=
	     PRIMITIVES_SUCCESS))
		return FALSE;
	int maxDiff = 0;
	for (size_t i = 0; i < sizeof(a); i++)
		maxDiff = MAX(maxDiff, abs((int)a[i] - (int)b[i]));
	(void)fprintf(stderr, "[%s] P010 as 16 bits vs 10 bits: maximum difference %d\n", __func__,
	              maxDiff);
	return maxDiff <= 1;
}

static BOOL testSupported(void)
{
	const FreeRDP_CodecFlags codecs[] = { FREERDP_CODEC_AV1_I420, FREERDP_CODEC_AV1_I444 };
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

int TestFreeRDPCodecAV1(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

#if !defined(WITH_LIBAOM)
	(void)fprintf(stderr, "[%s] skipping, no AV1 encoder support compiled in\n", __func__);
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

	if (!testYUV444Colours(64, 64))
		return -1;

	if (!testSequence(1280, 720, 0) || !testSequence(1280, 720, 1))
		return -1;

	if (!testTuning(128, 64))
		return -1;

	if (!testLiveBitrate())
		return -1;

	if (!testLastDecode())
		return -1;

	if (!testChroma())
		return -1;

	if (!testWideText())
		return -1;

	for (UINT32 profile = 0; profile < 2; profile++)
	{
		if (!testMovingText(profile, 8) || !testMovingText(profile, 10))
			return -1;
	}

	if (!testTenBit())
		return -1;

	if (!testP010Scale())
		return -1;

	return 0;
#endif
}
