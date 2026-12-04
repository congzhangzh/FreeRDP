/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The quality floor of the hardware video encoders, measured once at start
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

/* The decided encode order (Boss Cong, 2026-12-04; the PO's rule in the design, decode-order
 * v12): a hardware encoder goes first only if its picture quality at the bit rate reaches the
 * software encoder's less a margin. Both encode the same desktop-like pictures (text, a gradient,
 * a moving window) at the same TARGET BIT RATE (a QP means different things in each encoder), the
 * pictures are decoded (decoding is exact by the standards, so any decoder measures) and compared
 * in RGB. The encode time per picture is logged as well, for the design's reference only: it is
 * no rule. */

#include <freerdp/config.h>

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/interlocked.h>
#include <winpr/sysinfo.h>

#include <freerdp/codec/color.h>
#include <freerdp/codec/encode_floor.h>
#include <freerdp/codec/h264.h>
#include <freerdp/codec/hevc.h>
#if defined(WITH_GFX_AV1)
#include <freerdp/codec/av1.h>
#endif
#include <freerdp/log.h>

#include "shadow_encode_floor.h"

#define TAG SERVER_TAG("shadow.floor")

#if !defined(__APPLE__)
#define FLOOR_WIDTH 640u
#define FLOOR_HEIGHT 480u
#define FLOOR_FRAMES 30u
/* 1 Mbit/s at 640x480 and 30 fps is about 6.75 Mbit/s at 1920x1080: a desktop at a rate where
 * encoders still differ */
#define FLOOR_KBPS 1000u
/* a hardware encoder under the floor is passed by and the next one measured, at most so often */
#define FLOOR_TRIES 4

typedef struct
{
	BOOL ok;
	const char* why; /* when not ok */
	char backend[64];
	FREERDP_DECODE_HARDWARE hardware;
	double psnr;
	double msPerPicture;
	double kbps;
	UINT32 skipped; /* frames the encoder sent nothing for (its rate control skips them) */
} FLOOR_RUN;

typedef struct
{
	FREERDP_VIDEO_CODEC codec;
	UINT32 chroma;
	UINT32 bitDepth;
	const char* name; /* "HEVC 4:2:0 8-bit" */
} FLOOR_FORM;

/* A desktop: a gradient, a column of text on the left, a window that moves (as
 * TestFreeRDPCodecHevcMf's pictures, which REFERENCE B measured) */
static void floor_draw(BYTE* bgrx, UINT32 w, UINT32 h, UINT32 frame)
{
	for (UINT32 y = 0; y < h; y++)
	{
		BYTE* row = &bgrx[4ull * w * y];
		for (UINT32 x = 0; x < w; x++)
		{
			BYTE* p = &row[4ull * x];
			p[0] = (BYTE)(160 + (x * 60) / w);
			p[1] = (BYTE)(110 + (y * 80) / h);
			p[2] = (BYTE)(40 + ((x + y) * 40) / (w + h));
			p[3] = 0xff;
			if ((x < w / 2) && ((y % 16) < 9) && ((y % 16) > 1))
			{
				const UINT32 glyph = (x / 7) * 2654435761u ^ (y / 16) * 40503u;
				if (((x % 7) < 5) && ((glyph >> 7) % 5 != 0) && (((glyph >> (x % 7)) & 1) != 0))
					p[0] = p[1] = p[2] = 20;
			}
		}
	}
	const UINT32 ww = MIN(w / 3, 480);
	const UINT32 wh = MIN(h / 3, 320);
	const UINT32 wx = (frame * 7) % (w - ww);
	const UINT32 wy = h / 2 - wh / 2 + (UINT32)((frame * 3) % (h / 4));
	for (UINT32 y = 0; y < wh; y++)
	{
		BYTE* row = &bgrx[4ull * w * (wy + y) + 4ull * wx];
		for (UINT32 x = 0; x < ww; x++)
		{
			BYTE* p = &row[4ull * x];
			const BOOL title = (y < 24);
			p[0] = title ? 200 : (BYTE)(255 - ((x + frame) % 64));
			p[1] = title ? 120 : (BYTE)(250 - ((y + 2 * frame) % 48));
			p[2] = title ? 40 : 250;
			if (!title && ((y % 20) == 10) && ((x + frame) % 13 < 9))
				p[0] = p[1] = p[2] = 0;
		}
	}
}

/* the squared error of a decoded picture against its source, over B, G and R */
static UINT64 floor_sse(const BYTE* a, const BYTE* b, UINT32 w, UINT32 h)
{
	UINT64 sse = 0;
	for (size_t i = 0; i < 4ull * w * h; i += 4)
	{
		for (size_t c = 0; c < 3; c++)
		{
			const INT64 d = (INT64)a[i + c] - (INT64)b[i + c];
			sse += (UINT64)(d * d);
		}
	}
	return sse;
}

static double floor_psnr(UINT64 sse, UINT64 samples)
{
	if (sse == 0)
		return 99.0;
	return 10.0 * log10((255.0 * 255.0 * (double)samples) / (double)sse);
}

static double floor_margin(void)
{
	const char* text = getenv("FREERDP_SHADOW_QUALITY_FLOOR_DB");
	if (!text || (*text == '\0'))
		return SHADOW_QUALITY_FLOOR_DB_DEFAULT;
	char* end = nullptr;
	errno = 0;
	const double value = strtod(text, &end);
	/* a negative margin asks more than the software encoder gives: a test that every hardware
	 * encoder is passed by */
	if ((errno != 0) || !end || (*end != '\0') || !(value >= -20.0) || (value > 20.0))
	{
		WLog_WARN(TAG,
		          "FREERDP_SHADOW_QUALITY_FLOOR_DB=%s is not a number of dB from -20 to 20: %.1f",
		          text, SHADOW_QUALITY_FLOOR_DB_DEFAULT);
		return SHADOW_QUALITY_FLOOR_DB_DEFAULT;
	}
	return value;
}

/* The encoder side of one run, codec by codec */
typedef struct
{
	void* enc;
	void* dec;
	INT32 (*compress)(void* enc, const BYTE* src, BYTE** dst, UINT32* size);
	INT32 (*decompress)(void* dec, const BYTE* data, UINT32 size, BYTE* out);
	BOOL (*picture)(void* dec);
	BOOL (*info)(void* enc, FREERDP_ENCODE_INFO* info);
	void (*free)(void* enc, void* dec);
} FLOOR_CODEC;

static const RECTANGLE_16 floorRect = { 0, 0, FLOOR_WIDTH, FLOOR_HEIGHT };

#if defined(WITH_GFX_AZURE)
static INT32 floor_hevc_compress(void* enc, const BYTE* src, BYTE** dst, UINT32* size)
{
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	const INT32 rc = freerdp_hevc_compress(enc, src, PIXEL_FORMAT_BGRX32, FLOOR_WIDTH * 4,
	                                       FLOOR_WIDTH, FLOOR_HEIGHT, &floorRect, dst, size, &meta);
	free_h264_metablock(&meta);
	return rc;
}

static INT32 floor_hevc_decompress(void* dec, const BYTE* data, UINT32 size, BYTE* out)
{
	return freerdp_hevc_decompress(dec, data, size, out, PIXEL_FORMAT_BGRX32, FLOOR_WIDTH * 4,
	                               FLOOR_WIDTH, FLOOR_HEIGHT, &floorRect, 1);
}

static BOOL floor_hevc_picture(void* dec)
{
	FREERDP_DECODE_RESULT r = WINPR_C_ARRAY_INIT;
	return freerdp_hevc_context_get_last_decode(dec, &r) && (r.status == FREERDP_DECODE_PICTURE);
}

static BOOL floor_hevc_info(void* enc, FREERDP_ENCODE_INFO* info)
{
	return freerdp_hevc_context_get_encode_info(enc, info);
}

static void floor_hevc_free(void* enc, void* dec)
{
	freerdp_hevc_context_free(enc);
	freerdp_hevc_context_free(dec);
}

#endif

static INT32 floor_h264_compress(void* enc, const BYTE* src, BYTE** dst, UINT32* size)
{
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	const INT32 rc = avc420_compress(enc, src, PIXEL_FORMAT_BGRX32, FLOOR_WIDTH * 4, FLOOR_WIDTH,
	                                 FLOOR_HEIGHT, &floorRect, dst, size, &meta);
	free_h264_metablock(&meta);
	return rc;
}

static INT32 floor_h264_decompress(void* dec, const BYTE* data, UINT32 size, BYTE* out)
{
	return avc420_decompress(dec, data, size, out, PIXEL_FORMAT_BGRX32, FLOOR_WIDTH * 4,
	                         FLOOR_WIDTH, FLOOR_HEIGHT, &floorRect, 1);
}

static BOOL floor_h264_picture(void* dec)
{
	FREERDP_DECODE_RESULT r = WINPR_C_ARRAY_INIT;
	return h264_context_get_last_decode(dec, &r) && (r.status == FREERDP_DECODE_PICTURE);
}

static BOOL floor_h264_info(void* enc, FREERDP_ENCODE_INFO* info)
{
	return h264_context_get_encode_info(enc, info);
}

static void floor_h264_free(void* enc, void* dec)
{
	h264_context_free(enc);
	h264_context_free(dec);
}

/* H.264 4:2:0 (AVC420): the server's own encoder choice, the GPU's when it asks for one */
static BOOL floor_h264_open(FLOOR_CODEC* c, const rdpShadowServer* server, BOOL software,
                            UINT32 kbps, const char** why)
{
	H264_CONTEXT* enc = h264_context_new(TRUE);
	H264_CONTEXT* dec = h264_context_new(FALSE);
	c->enc = enc;
	c->dec = dec;
	c->compress = floor_h264_compress;
	c->decompress = floor_h264_decompress;
	c->picture = floor_h264_picture;
	c->info = floor_h264_info;
	c->free = floor_h264_free;
	if (!enc)
	{
		*why = "no H.264 encoder in this build";
		return FALSE;
	}
	if (!dec || !h264_context_reset(dec, FLOOR_WIDTH, FLOOR_HEIGHT))
	{
		*why = "no H.264 decoder in this build";
		return FALSE;
	}
	if (!h264_context_set_option(enc, H264_CONTEXT_OPTION_HW_ACCEL,
	                             (server && server->h264HwAccel) ? 1 : 0) ||
	    !h264_context_set_option(enc, H264_CONTEXT_OPTION_SOFTWARE_ENCODER, software ? 1 : 0) ||
	    !h264_context_set_option(enc, H264_CONTEXT_OPTION_RATECONTROL, H264_RATECONTROL_VBR) ||
	    !h264_context_set_option(enc, H264_CONTEXT_OPTION_BITRATE, kbps * 1000u) ||
	    !h264_context_set_option(enc, H264_CONTEXT_OPTION_FRAMERATE, 30) ||
	    !h264_context_reset(enc, FLOOR_WIDTH, FLOOR_HEIGHT))
	{
		*why = software ? "no software encoder for the form" : "no encoder for the form";
		return FALSE;
	}
	return TRUE;
}

#if defined(WITH_GFX_AZURE)
static BOOL floor_hevc_open(FLOOR_CODEC* c, const FLOOR_FORM* form, BOOL software, UINT32 kbps,
                            const char** why)
{
	FREERDP_HEVC_CONTEXT* enc = freerdp_hevc_context_new(TRUE);
	FREERDP_HEVC_CONTEXT* dec = freerdp_hevc_context_new(FALSE);
	c->enc = enc;
	c->dec = dec;
	c->compress = floor_hevc_compress;
	c->decompress = floor_hevc_decompress;
	c->picture = floor_hevc_picture;
	c->info = floor_hevc_info;
	c->free = floor_hevc_free;
	const UINT32 i444 = (form->chroma == 444) ? 1 : 0;
	if (!enc)
	{
		*why = "no HEVC encoder in this build";
		return FALSE;
	}
	if (!dec || !freerdp_hevc_context_set_option(dec, FREERDP_HEVC_CONTEXT_OPTION_PROFILE, i444) ||
	    !freerdp_hevc_context_set_option(dec, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH,
	                                     form->bitDepth) ||
	    !freerdp_hevc_context_reset(dec, FLOOR_WIDTH, FLOOR_HEIGHT))
	{
		*why = "no decoder for the form in this build";
		return FALSE;
	}
	if (!freerdp_hevc_context_set_option(enc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE, i444) ||
	    !freerdp_hevc_context_set_option(enc, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH,
	                                     form->bitDepth) ||
	    !freerdp_hevc_context_set_option(enc, FREERDP_HEVC_CONTEXT_OPTION_SOFTWARE_ENCODER,
	                                     software ? 1 : 0) ||
	    !freerdp_hevc_context_set_option(enc, FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL,
	                                     FREERDP_HEVC_VBR) ||
	    !freerdp_hevc_context_set_option(enc, FREERDP_HEVC_CONTEXT_OPTION_BITRATE, kbps * 1000u) ||
	    !freerdp_hevc_context_reset(enc, FLOOR_WIDTH, FLOOR_HEIGHT))
	{
		*why = software ? "no software encoder for the form" : "no encoder for the form";
		return FALSE;
	}
	return TRUE;
}
#endif

#if defined(WITH_GFX_AV1)
static INT32 floor_av1_compress(void* enc, const BYTE* src, BYTE** dst, UINT32* size)
{
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	const INT32 rc = freerdp_av1_compress(enc, src, PIXEL_FORMAT_BGRX32, FLOOR_WIDTH * 4,
	                                      FLOOR_WIDTH, FLOOR_HEIGHT, &floorRect, dst, size, &meta);
	free_h264_metablock(&meta);
	return rc;
}

static INT32 floor_av1_decompress(void* dec, const BYTE* data, UINT32 size, BYTE* out)
{
	return freerdp_av1_decompress(dec, data, size, out, PIXEL_FORMAT_BGRX32, FLOOR_WIDTH * 4,
	                              FLOOR_WIDTH, FLOOR_HEIGHT, &floorRect, 1);
}

static BOOL floor_av1_picture(void* dec)
{
	FREERDP_DECODE_RESULT r = WINPR_C_ARRAY_INIT;
	return freerdp_av1_context_get_last_decode(dec, &r) && (r.status == FREERDP_DECODE_PICTURE);
}

static BOOL floor_av1_info(void* enc, FREERDP_ENCODE_INFO* info)
{
	return freerdp_av1_context_get_encode_info(enc, info);
}

static void floor_av1_free(void* enc, void* dec)
{
	freerdp_av1_context_free(enc);
	freerdp_av1_context_free(dec);
}

static BOOL floor_av1_open(FLOOR_CODEC* c, const rdpShadowServer* server, BOOL software,
                           UINT32 kbps, const char** why)
{
	FREERDP_AV1_CONTEXT* enc = freerdp_av1_context_new(TRUE);
	FREERDP_AV1_CONTEXT* dec = freerdp_av1_context_new(FALSE);
	c->enc = enc;
	c->dec = dec;
	c->compress = floor_av1_compress;
	c->decompress = floor_av1_decompress;
	c->picture = floor_av1_picture;
	c->info = floor_av1_info;
	c->free = floor_av1_free;
	if (!enc)
	{
		*why = "no AV1 encoder in this build";
		return FALSE;
	}
	if (!dec || !freerdp_av1_context_reset(dec, FLOOR_WIDTH, FLOOR_HEIGHT))
	{
		*why = "no AV1 decoder in this build";
		return FALSE;
	}
	/* the server's /codec-first decides the hardware candidate, as for a client */
	if (!freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_PROFILE, 0) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL,
	                                    FREERDP_AV1_VBR) ||
	    !freerdp_av1_context_set_option(enc, FREERDP_AV1_CONTEXT_OPTION_BITRATE, kbps) ||
	    !freerdp_av1_context_set_codec_first(enc, software ? "software" : server->CodecFirst) ||
	    !freerdp_av1_context_reset(enc, FLOOR_WIDTH, FLOOR_HEIGHT))
	{
		*why = "the encoder does not open";
		return FALSE;
	}
	return TRUE;
}
#endif

/* Encode the pictures, decode them, compare. The N-th decoded picture is compared with the N-th
 * source picture: the encoders send every picture in order (no reordering), and one that holds
 * pictures back still sends them in order. onlyHardware: stop after the first picture when the
 * encoder runs in software (nothing to measure). */
static void floor_run(const rdpShadowServer* server, const FLOOR_FORM* form, BOOL software,
                      BOOL onlyHardware, UINT32 kbps, FLOOR_RUN* run)
{
	WINPR_ASSERT(run);
	memset(run, 0, sizeof(*run));
	FLOOR_CODEC c = WINPR_C_ARRAY_INIT;
	const size_t bytes = 4ull * FLOOR_WIDTH * FLOOR_HEIGHT;
	BYTE* src = calloc(1, bytes);
	BYTE* ref = calloc(1, bytes);
	BYTE* out = calloc(1, bytes);
	BOOL opened = FALSE;
	if (!src || !ref || !out)
		run->why = "no memory";
	else if (form->codec == FREERDP_VIDEO_CODEC_H264)
		opened = floor_h264_open(&c, server, software, kbps, &run->why);
#if defined(WITH_GFX_AZURE)
	else if (form->codec == FREERDP_VIDEO_CODEC_HEVC)
		opened = floor_hevc_open(&c, form, software, kbps, &run->why);
#endif
#if defined(WITH_GFX_AV1)
	else if (form->codec == FREERDP_VIDEO_CODEC_AV1)
		opened = floor_av1_open(&c, server, software, kbps, &run->why);
#endif
	else
		run->why = "not measured";
	WINPR_UNUSED(server);

	UINT64 sse = 0;
	UINT64 pictures = 0;
	UINT64 coded = 0;
	UINT64 encodeNs = 0;
	UINT32 lag = 0;   /* frames between a source picture and its decoded one */
	UINT32 empty = 0; /* frames the encoder sent nothing for (skipped) */
	UINT64 shown = 0; /* frames compared: each one's source against the picture on screen */
	for (UINT32 f = 0; opened && (f < FLOOR_FRAMES); f++)
	{
		floor_draw(src, FLOOR_WIDTH, FLOOR_HEIGHT, f);
		BYTE* data = nullptr;
		UINT32 size = 0;
		const UINT64 t0 = winpr_GetTickCount64NS();
		const INT32 rc = c.compress(c.enc, src, &data, &size);
		encodeNs += winpr_GetTickCount64NS() - t0;
		if (rc < 0)
		{
			run->why = "a picture failed to encode";
			opened = FALSE;
			break;
		}
		if (f == 0)
		{
			FREERDP_ENCODE_INFO info = WINPR_C_ARRAY_INIT;
			if (c.info(c.enc, &info) && info.backend)
			{
				(void)_snprintf(run->backend, sizeof(run->backend), "%s", info.backend);
				run->hardware = info.hardware;
			}
			if (onlyHardware && (run->hardware != FREERDP_DECODE_HARDWARE_YES))
				break;
		}
		if (size == 0)
			empty++;
		else
		{
			coded += size;
			const INT32 drc = c.decompress(c.dec, data, size, out);
			if ((drc >= 0) && c.picture(c.dec))
			{
				/* the first decoded picture finds its source among the last three: an encoder
				 * that holds pictures back is compared at its lag (REFERENCE B's first PSNR
				 * checks paired by timestamp and were wrong) */
				if (pictures == 0)
				{
					UINT64 best = UINT64_MAX;
					for (UINT32 o = (f >= 2) ? f - 2 : 0; o <= f; o++)
					{
						floor_draw(ref, FLOOR_WIDTH, FLOOR_HEIGHT, o);
						const UINT64 e = floor_sse(ref, out, FLOOR_WIDTH, FLOOR_HEIGHT);
						WLog_DBG(TAG,
						         "%s: first decoded picture (frame %" PRIu32 ") vs source %" PRIu32
						         ": %.2f dB",
						         form->name, f, o,
						         floor_psnr(e, 3ull * FLOOR_WIDTH * FLOOR_HEIGHT));
						if (e < best)
						{
							best = e;
							lag = f - o;
						}
					}
				}
				pictures++;
			}
		}
		/* from the first decoded picture on, every frame: its source against what the client
		 * shows, the last decoded picture (a skipped frame leaves the one before on screen) */
		if (pictures > 0)
		{
			floor_draw(ref, FLOOR_WIDTH, FLOOR_HEIGHT, f - lag);
			sse += floor_sse(ref, out, FLOOR_WIDTH, FLOOR_HEIGHT);
			shown++;
		}
		/* data is the context's own (its next picture reuses it): never freed here */
	}
	if (opened && (run->hardware == FREERDP_DECODE_HARDWARE_YES || !onlyHardware))
	{
		if (pictures < FLOOR_FRAMES / 2)
			run->why = "too few pictures decoded";
		else
		{
			run->ok = TRUE;
			run->psnr = floor_psnr(sse, shown * 3ull * FLOOR_WIDTH * FLOOR_HEIGHT);
			run->skipped = empty;
			run->msPerPicture = (double)encodeNs / 1000000.0 / FLOOR_FRAMES;
			run->kbps = (double)coded * 8.0 * 30.0 / FLOOR_FRAMES / 1000.0;
		}
	}
	if (c.free)
		c.free(c.enc, c.dec);
	free(src);
	free(ref);
	free(out);
}

/* FREERDP_SHADOW_ENCODE_REFERENCE=1: the software encoder of a form without a hardware one is
 * measured too, its numbers logged for the design's reference (it decides nothing) */
static BOOL floor_reference_wanted(void)
{
	const char* text = getenv("FREERDP_SHADOW_ENCODE_REFERENCE");
	return text && (strcmp(text, "1") == 0);
}

/* the two real rates are the same within 5 % */
static BOOL floor_same_rate(double a, double b)
{
	return (a > 0.0) && (b > 0.0) && (fabs(a - b) <= 0.05 * a);
}

/* The software reference at the hardware's REAL rate (the PO's rule, decode-order v15): its target
 * is the hardware's real rate; when it misses that by more than 5 %, once more with the target
 * corrected by its own miss; when it still misses, compared as it is and both rates are said.
 * @return the words for the log line: "same real rate" or "rates differ" */
static const char* floor_software_at_rate(const rdpShadowServer* server, const FLOOR_FORM* form,
                                          double hwKbps, FLOOR_RUN* sw)
{
	UINT32 target = (UINT32)(hwKbps + 0.5);
	if (target < 50)
		target = 50;
	floor_run(server, form, TRUE, FALSE, target, sw);
	if (!sw->ok || floor_same_rate(hwKbps, sw->kbps))
		return "same real rate";
	const double corrected = (double)target * hwKbps / sw->kbps;
	WLog_DBG(TAG, "%s: %s at %" PRIu32 " kbit/s made %.0f kbit/s, again at %.0f", form->name,
	         sw->backend, target, sw->kbps, corrected);
	FLOOR_RUN again = WINPR_C_ARRAY_INIT;
	floor_run(server, form, TRUE, FALSE, (UINT32)(corrected + 0.5), &again);
	if (again.ok && (fabs(again.kbps - hwKbps) <= fabs(sw->kbps - hwKbps)))
		*sw = again;
	return floor_same_rate(hwKbps, sw->kbps) ? "same real rate" : "rates differ";
}

static void floor_measure_form(const rdpShadowServer* server, const FLOOR_FORM* form, double margin)
{
	for (size_t t = 0; t < FLOOR_TRIES; t++)
	{
		FLOOR_RUN hw = WINPR_C_ARRAY_INIT;
		floor_run(server, form, FALSE, TRUE, FLOOR_KBPS, &hw);
		if ((hw.hardware != FREERDP_DECODE_HARDWARE_YES) && floor_reference_wanted())
		{
			FLOOR_RUN sw = WINPR_C_ARRAY_INIT;
			floor_run(server, form, TRUE, FALSE, FLOOR_KBPS, &sw);
			if (sw.ok)
				WLog_INFO(TAG,
				          "encode reference: %s at %" PRIu32 " kbit/s: %s %.2f dB, %.2f "
				          "ms/picture, %.0f kbit/s, %" PRIu32 " of %" PRIu32
				          " frames skipped (no hardware encoder to compare)",
				          form->name, FLOOR_KBPS, sw.backend, sw.psnr, sw.msPerPicture, sw.kbps,
				          sw.skipped, FLOOR_FRAMES);
			else
				WLog_INFO(TAG, "encode reference: %s not measured (%s)", form->name,
				          sw.why ? sw.why : "?");
			return;
		}
		if (hw.hardware != FREERDP_DECODE_HARDWARE_YES)
		{
			if (hw.why)
				WLog_DBG(TAG, "%s: no hardware encoder to measure (%s)", form->name, hw.why);
			else
				WLog_DBG(TAG, "%s: %s runs in software, nothing to measure", form->name,
				         hw.backend[0] ? hw.backend : "the encoder");
			return;
		}
		if (!hw.ok)
		{
			WLog_INFO(TAG, "quality floor: %s: %s not measured (%s), used as it is", form->name,
			          hw.backend, hw.why);
			return;
		}
		/* again for each hardware candidate: its real rate is the target */
		FLOOR_RUN sw = WINPR_C_ARRAY_INIT;
		const char* rates = floor_software_at_rate(server, form, hw.kbps, &sw);
		if (!sw.ok)
		{
			WLog_INFO(TAG,
			          "quality floor: %s: %s %.2f dB, %.2f ms/picture, %.0f kbit/s; no software "
			          "reference (%s): used as it is",
			          form->name, hw.backend, hw.psnr, hw.msPerPicture, hw.kbps,
			          sw.why ? sw.why : "?");
			return;
		}
		const double floor = sw.psnr - margin;
		const BOOL passes = hw.psnr >= floor;
		WLog_INFO(TAG,
		          "quality floor: %s, %s: %s %.2f dB, %.2f ms/picture, %.0f kbit/s (target %" PRIu32
		          "), %" PRIu32 " of %" PRIu32 " frames skipped; %s %.2f dB, %.2f ms/picture, %.0f "
		          "kbit/s, %" PRIu32 " skipped; floor %.2f dB (%.1f under %s): %s",
		          form->name, rates, hw.backend, hw.psnr, hw.msPerPicture, hw.kbps, FLOOR_KBPS,
		          hw.skipped, FLOOR_FRAMES, sw.backend, sw.psnr, sw.msPerPicture, sw.kbps,
		          sw.skipped, floor, margin, sw.backend, passes ? "passes" : "under it, passed by");
		if (passes)
			return;
		char why[192] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(why, sizeof(why), "%.2f dB < floor %.2f dB (%s %.2f dB, margin %.1f)",
		                hw.psnr, floor, sw.backend, sw.psnr, margin);
		if (!freerdp_encoder_floor_decline(form->codec, form->chroma, form->bitDepth, hw.backend,
		                                   why))
		{
			WLog_WARN(TAG, "quality floor: %s: %s could not be passed by", form->name, hw.backend);
			return;
		}
		/* the next hardware encoder of the order, if any, is measured in turn */
	}
}
#endif /* !__APPLE__ */

void shadow_encode_floor_measure(const rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	static LONG measured = 0;
	if (InterlockedCompareExchange(&measured, 1, 0) != 0)
		return;

#if defined(__APPLE__)
	/* v1: VideoToolbox runs only in hardware (the encoder requires it); its quality is not
	 * measured yet */
	WLog_INFO(TAG, "no quality floor on macOS yet");
#else
	const double margin = floor_margin();
	const UINT64 start = GetTickCount64();
	static const FLOOR_FORM forms[] = {
#if defined(WITH_GFX_AV1)
		{ FREERDP_VIDEO_CODEC_AV1, 420, 8, "AV1 4:2:0 8-bit" },
#endif
#if defined(WITH_GFX_AZURE)
		{ FREERDP_VIDEO_CODEC_HEVC, 420, 8, "HEVC 4:2:0 8-bit" },
		{ FREERDP_VIDEO_CODEC_HEVC, 444, 8, "HEVC 4:4:4 8-bit" },
		{ FREERDP_VIDEO_CODEC_HEVC, 420, 10, "HEVC 4:2:0 10-bit" },
		{ FREERDP_VIDEO_CODEC_HEVC, 444, 10, "HEVC 4:4:4 10-bit" },
#endif
		{ FREERDP_VIDEO_CODEC_H264, 420, 8, "H.264 4:2:0" },
		{ FREERDP_VIDEO_CODEC_NONE, 0, 0, nullptr }
	};
	for (size_t x = 0; forms[x].name; x++)
		floor_measure_form(server, &forms[x], margin);
	WLog_DBG(TAG, "quality floor: measured in %" PRIu64 " ms (margin %.1f dB)",
	         GetTickCount64() - start, margin);
#endif
}
