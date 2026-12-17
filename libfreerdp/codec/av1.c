/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * AV1 Bitmap Compression
 *
 * Copyright 2026 Armin Novak <anovak@thincast.com>
 * Copyright 2026 Thincast Technologies GmbH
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

#include <errno.h>
#include <stdlib.h>

#include <winpr/string.h>
#include <winpr/sysinfo.h>
#include <winpr/interlocked.h>

#include <freerdp/codec/encode_floor.h>
#include <freerdp/codec/codec_system.h>
#include "av1_encode_probe.h"
#include "render_node.h"

#include <freerdp/codec/av1.h>
#include <freerdp/codec/decode_order.h>
#include <freerdp/primitives.h>
#include <freerdp/log.h>
#include <freerdp/codec/region.h>

#if defined(WITH_AV1_FFMPEG)
#include "av1_ffmpeg.h"
#endif

#define TAG FREERDP_TAG("codec.av1")

#if defined(WITH_LIBAOM)
#include <aom/aom.h>

#include <aom/aom_decoder.h>
#include <aom/aom_encoder.h>

#include <aom/aom_image.h>
#include <aom/aomcx.h>
#include <aom/aomdx.h>
#endif

#include "h264.h"

#if defined(WITH_DAV1D)
#include <dav1d/dav1d.h>
#endif

#if defined(WITH_AV1_WEBCODECS)
#include "av1_webcodecs.h"
#endif

#if defined(WITH_AV1_VIDEOTOOLBOX)
#include "av1_videotoolbox.h"
#endif

#if defined(WITH_AV1_D3D11VA)
#include "av1_d3d11va.h"
#endif

#if defined(WITH_AV1_VAAPI_DECODE)
#include "av1_vaapi.h"
#endif

#if defined(WITH_AV1_MF)
#include "av1_mf.h"
#endif

#if defined(WITH_AV1_D3D12VA)
#include "av1_d3d12va.h"
#endif

#if defined(WITH_AV1_VAAPI_ENCODE)
#include "av1_vaapi_enc.h"
#endif
#include "yuv_swscale.h"

#if defined(WITH_LIBAOM) || defined(WITH_DAV1D) || defined(WITH_AV1_VIDEOTOOLBOX)

#if defined(WITH_LIBYUV)
#include <libyuv.h>
#endif

struct S_FREERDP_AV1_CONTEXT
{
	wLog* log;
	bool encoder;
	bool initialized;
	UINT32 backend; /* FREERDP_AV1_BACKEND_*, from the next reset on */
	/* the hardware devices of /codec-first, in order; none: the first that takes the stream */
	INT32 devices[FREERDP_CODEC_FIRST_MAX_DEVICES];
	size_t nDevices;
	bool backendLogged; /* the decoder said which one it uses */
	/* the decoder choice (decode_order.h), made at the stream's first key frame: the sequence
	 * header tells the chroma */
	FREERDP_DECODE_CHOICE* choice;
	bool chosen;              /* for the current stream (until the next reset) */
	bool named;               /* its first picture proved and named it */
	bool waitKey;             /* a decoder failed mid-stream: the next one from a key frame */
	bool askKey;              /* it failed on a key frame: the next frame asks for another */
	bool wcStream;            /* the current stream is WebCodecs' */
	bool choiceSoftwareFirst; /* what the choice was made with */
#if defined(WITH_AV1_FFMPEG)
	AV1_FFMPEG* ff; /* FREERDP_AV1_FFMPEG: the whole stream through FFmpeg (av1_ffmpeg.h) */
	bool ffTried;
#endif
#if defined(FREERDP_YUV_SWSCALE)
	YUV_SWSCALE* sws; /* 8-bit 4:2:0 to RGB through libswscale, made at first use */
	bool swsTried;
#endif
#if defined(WITH_LIBAOM)
	aom_codec_ctx_t ctx;
	aom_codec_enc_cfg_t ecfg;
	aom_codec_pts_t pts; /* the next frame's time in ms (AV1_AOM_TIMEBASE) */
	UINT64 lastFrameNS;  /* when the last frame came, 0: none yet */
	aom_enc_frame_flags_t eflags;
	aom_codec_flags_t flags;
	aom_codec_iface_t* iface;
	/* the next frame converts the whole surface to YUV (after a reset or a failure) */
	bool fullFrameNext;
	UINT32 cqLevel;     /* FREERDP_AV1_CONTEXT_OPTION_CQ_LEVEL, 0: libaom's */
	UINT32 bitDepth;    /* FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH, 8 or 10 */
	UINT32 speed;       /* FREERDP_AV1_CONTEXT_OPTION_SPEED */
	UINT32 tileColumns; /* FREERDP_AV1_CONTEXT_OPTION_TILE_COLUMNS, log2 */
#if defined(WITH_AV1_MF)
	AV1_MF* mf; /* the GPU's encoder for this stream, nullptr: libaom */
#endif
#if defined(WITH_AV1_D3D12VA)
	AV1_D3D12VA* d3d12; /* the GPU's encoder through D3D12, before Media Foundation */
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
	AV1_VAAPI_ENC* vaapiEnc; /* the GPU's encoder for this stream, nullptr: libaom */
#endif
	UINT64 framesEncoded;   /* freerdp_av1_context_get_encode_info() */
	UINT64 framesSkipped;   /* frames encoded to nothing */
	UINT32 floorGeneration; /* freerdp_encoder_floor_generation() at the last frame */
	/* encoder statistics, see av1_encoder_stats() */
	struct
	{
		UINT64 startNS;
		UINT64 encodeNS;
		UINT64 maxEncodeNS;
		UINT64 bytes;
		UINT32 frames;
	} stats;
#endif
#if defined(WITH_LIBAOM) && !defined(WITH_DAV1D)
	aom_codec_dec_cfg_t dcfg;
#endif
#if defined(WITH_DAV1D)
	Dav1dContext* dav1d;
#endif
#if defined(WITH_AV1_WEBCODECS)
	int webcodecs; /* VideoDecoder handle, 0 if unused */
#endif
#if defined(WITH_AV1_VIDEOTOOLBOX)
	AV1_VT* vt;    /* nullptr without a hardware AV1 decoder */
	bool vtStream; /* the current stream is VideoToolbox's (else the software decoder's) */
#endif
#if defined(WITH_AV1_D3D11VA)
	AV1_D3D11VA* d3d11va; /* nullptr without a GPU that decodes AV1 */
	bool d3d11vaStream;   /* the current stream is the GPU's (else the software decoder's) */
#endif
#if defined(WITH_AV1_VAAPI_DECODE)
	AV1_VAAPI* vaapi; /* nullptr without a GPU that decodes AV1 */
	bool vaapiStream; /* the current stream is the GPU's (else the software decoder's) */
#endif
	BYTE* yuvdata[3];
	UINT32 yuvWidth;
	UINT32 yuvStride[3];
	UINT32 yuvHeight;
	FREERDP_DECODE_RESULT lastDecode;
	UINT32 chroma; /* of the last sequence header the decoder saw, 0 before one */
	UINT32 depth;  /* its bits per sample, 8 before one */
};

#if defined(WITH_DAV1D)
#define AV1_SOFTWARE_DECODER "dav1d"
#elif defined(WITH_LIBAOM)
#define AV1_SOFTWARE_DECODER "libaom"
#else
#define AV1_SOFTWARE_DECODER nullptr
#endif

/* The values of obu_type this looks at */
#define AV1_OBU_SEQUENCE_HEADER 1
#define AV1_OBU_FRAME_HEADER 3
#define AV1_OBU_FRAME 6

#if defined(WITH_LIBAOM)
static void av1_aom_destroy(FREERDP_AV1_CONTEXT* av1)
{
	const aom_codec_err_t rc = aom_codec_destroy(&av1->ctx);
	if (rc != AOM_CODEC_OK)
		WLog_Print(av1->log, WLOG_WARN, "aom_codec_destroy: %s", aom_codec_err_to_string(rc));
}

/* Speed preset for AOM_USAGE_REALTIME, 0 (slowest) to 12 (fastest). libaom defaults to 0 and
 * raises it to 7 only for frames of 1080 lines or more, so smaller desktops got the slowest
 * search. */
#define AV1_AOM_RT_SPEED 10

/* Rate control gives a frame about target bit rate x the frame's duration, and takes the frame
 * rate from the durations. Frames come on damage, not at a fixed rate, so each frame gets the real
 * time since the last one, in ms, kept between 1/200 s and 1/10 s: a frame after a pause gets at
 * most 100 ms of bits, so it is not one big frame that holds up the next ones. The first frame
 * gets 1/30 s, libaom's own guess. */
#define AV1_AOM_TIMEBASE 1000
#define AV1_AOM_FIRST_FRAME_MS 33
#define AV1_AOM_MIN_FRAME_MS 5
#define AV1_AOM_MAX_FRAME_MS 100

static unsigned long av1_aom_frame_duration(FREERDP_AV1_CONTEXT* av1)
{
	const UINT64 now = winpr_GetTickCount64NS();
	UINT64 ms = AV1_AOM_FIRST_FRAME_MS;
	if (av1->lastFrameNS != 0)
		ms = (now - av1->lastFrameNS) / 1000000ull;
	av1->lastFrameNS = now;
	if (ms < AV1_AOM_MIN_FRAME_MS)
		return AV1_AOM_MIN_FRAME_MS;
	if (ms > AV1_AOM_MAX_FRAME_MS)
		return AV1_AOM_MAX_FRAME_MS;
	return (unsigned long)ms;
}

/* libaom encodes on one thread by default; more than 4 did not make 1080p faster. */
#define AV1_AOM_MAX_THREADS 4

static unsigned int av1_aom_threads(void)
{
	SYSTEM_INFO sysInfo = WINPR_C_ARRAY_INIT;
	GetNativeSystemInfo(&sysInfo);
	if (sysInfo.dwNumberOfProcessors < 1)
		return 1;
	if (sysInfo.dwNumberOfProcessors > AV1_AOM_MAX_THREADS)
		return AV1_AOM_MAX_THREADS;
	return sysInfo.dwNumberOfProcessors;
}

/* libaom 3.15.0 turned intra block copy on for real-time screen content. At cpu-used 10 on frames
 * wider than about 2300 pixels (2560x1080, 2880x1440, 3840x2160; not 2304x1080, not 1920x1440),
 * libaom 3.15.2 writes key frames with invalid block copy vectors: its own decoder reports
 * "Invalid intrabc dv", dav1d and the browsers' decoders reject them, and every frame after the
 * key frame refers to it, so nothing of the stream can be shown. cpu-used 9 and libaom 3.14 are
 * not affected. libaom fixed it in b57fd4438b ("rtc: Fix nonrd IntraBC DV range regression"),
 * which no release has yet; a build linked with a libaom that carries it says so with
 * -DWITH_AOM_INTRABC_DV_FIX=ON and keeps intra block copy, which makes such key frames less
 * than half the size. */
WINPR_ATTR_NODISCARD
static bool av1_aom_intrabc_broken(const FREERDP_AV1_CONTEXT* av1)
{
#if defined(WITH_AOM_INTRABC_DV_FIX)
	WINPR_UNUSED(av1);
	return false;
#else
	const int version = aom_codec_version(); /* the library loaded, not the headers built with */
	return (av1->ecfg.g_usage == AOM_USAGE_REALTIME) && (av1->speed >= 10) &&
	       (version >= ((3 << 16) | (15 << 8)));
#endif
}

/* aom_codec_enc_init() starts from the defaults again, so apply these after every init. */
WINPR_ATTR_NODISCARD
static BOOL av1_aom_apply_controls(FREERDP_AV1_CONTEXT* av1)
{
	const struct
	{
		int id;
		int value;
		const char* name;
	} controls[] = {
		{ AOME_SET_CPUUSED, (int)av1->speed, "AOME_SET_CPUUSED" },
		/* screen content tools (palette, intra block copy): sharp text at a lower bit rate */
		{ AV1E_SET_TUNE_CONTENT, AOM_CONTENT_SCREEN, "AV1E_SET_TUNE_CONTENT" },
		{ AV1E_SET_ROW_MT, 1, "AV1E_SET_ROW_MT" },
		/* with one tile the main thread packs the whole bitstream: the serial part of a frame */
		{ AV1E_SET_TILE_COLUMNS, (int)av1->tileColumns, "AV1E_SET_TILE_COLUMNS" },
		/* the quality the two quality modes keep; the other modes ignore it */
		{ AOME_SET_CQ_LEVEL, (int)av1->cqLevel, "AOME_SET_CQ_LEVEL" },
	};

	const bool quality = (av1->ecfg.rc_end_usage == AOM_Q) || (av1->ecfg.rc_end_usage == AOM_CQ);
	if (av1->bitDepth > 8)
	{
		/* 10-bit samples come from RGBToI420P16_8u / RGBToI444P16_8u, BT.709 full range, and
		 * I420P16ToRGB_8u / I444P16ToRGB_8u take them back the same way; the sequence header
		 * says so, for a decoder that converts on its own (a browser's) */
		const struct
		{
			int id;
			int value;
			const char* name;
		} colour[] = {
			{ AV1E_SET_COLOR_PRIMARIES, AOM_CICP_CP_BT_709, "AV1E_SET_COLOR_PRIMARIES" },
			{ AV1E_SET_TRANSFER_CHARACTERISTICS, AOM_CICP_TC_BT_709,
			  "AV1E_SET_TRANSFER_CHARACTERISTICS" },
			{ AV1E_SET_MATRIX_COEFFICIENTS, AOM_CICP_MC_BT_709, "AV1E_SET_MATRIX_COEFFICIENTS" },
			{ AV1E_SET_COLOR_RANGE, AOM_CR_FULL_RANGE, "AV1E_SET_COLOR_RANGE" },
		};
		for (size_t x = 0; x < ARRAYSIZE(colour); x++)
		{
			const aom_codec_err_t rc = aom_codec_control(&av1->ctx, colour[x].id, colour[x].value);
			if (rc != AOM_CODEC_OK)
			{
				WLog_Print(av1->log, WLOG_WARN, "aom_codec_control(%s, %d): %s", colour[x].name,
				           colour[x].value, aom_codec_err_to_string(rc));
				return FALSE;
			}
		}
	}
	for (size_t x = 0; x < ARRAYSIZE(controls); x++)
	{
		if ((controls[x].id == AOME_SET_CQ_LEVEL) && (!quality || (av1->cqLevel == 0)))
			continue;
		const aom_codec_err_t rc = aom_codec_control(&av1->ctx, controls[x].id, controls[x].value);
		if (rc != AOM_CODEC_OK)
		{
			WLog_Print(av1->log, WLOG_WARN, "aom_codec_control(%s, %d): %s", controls[x].name,
			           controls[x].value, aom_codec_err_to_string(rc));
			return FALSE;
		}
	}

	if (av1_aom_intrabc_broken(av1))
	{
		const aom_codec_err_t rc = aom_codec_control(&av1->ctx, AV1E_SET_ENABLE_INTRABC, 0);
		if (rc != AOM_CODEC_OK)
		{
			WLog_Print(av1->log, WLOG_WARN, "aom_codec_control(AV1E_SET_ENABLE_INTRABC, 0): %s",
			           aom_codec_err_to_string(rc));
			return FALSE;
		}
		WLog_Print(av1->log, WLOG_INFO,
		           "libaom %s at cpu-used %" PRIu32 ": intra block copy off (invalid vectors)",
		           aom_codec_version_str(), av1->speed);
	}
	return TRUE;
}

/* Clip the damaged rectangle to the frame and round it out to even coordinates, so the
 * I420 chroma samples it touches are whole. FALSE: encode the whole frame. */
WINPR_ATTR_NODISCARD
static BOOL av1_aom_damage(const FREERDP_AV1_CONTEXT* av1, const RECTANGLE_16* regionRect,
                           UINT32 width, UINT32 height, RECTANGLE_16* damage)
{
	if (av1->fullFrameNext || !regionRect)
		return FALSE;

	const UINT32 left = regionRect->left & ~1u;
	const UINT32 top = regionRect->top & ~1u;
	const UINT32 right = MIN(width, (regionRect->right + 1u) & ~1u);
	const UINT32 bottom = MIN(height, (regionRect->bottom + 1u) & ~1u);
	if ((left >= right) || (top >= bottom))
		return FALSE;
	if ((left == 0) && (top == 0) && (right == width) && (bottom == height))
		return FALSE;

	damage->left = (UINT16)left;
	damage->top = (UINT16)top;
	damage->right = (UINT16)right;
	damage->bottom = (UINT16)bottom;
	return TRUE;
}

#endif

/* A running encoder's target bit rate, changed in place: libaom takes it through
 * aom_codec_enc_config_set() (the way real-time senders follow their link), Media Foundation as
 * a new mean bit rate; neither starts a new key frame, as freerdp_av1_context_reset() would.
 * VA-API's encoder and FREERDP_AV1_Q (a quality, no target) keep what they have. */
WINPR_ATTR_NODISCARD
static BOOL av1_set_bitrate_live(FREERDP_AV1_CONTEXT* av1, UINT32 kbps)
{
	WINPR_ASSERT(av1);
	if (!av1->encoder || !av1->initialized || (kbps == 0))
		return FALSE;
#if defined(WITH_LIBAOM)
#if defined(WITH_AV1_D3D12VA)
	if (av1->d3d12)
		return FALSE;
#endif
#if defined(WITH_AV1_MF)
	if (av1->mf)
		return av1_mf_set_kbps(av1->mf, kbps);
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
	if (av1->vaapiEnc)
		return FALSE;
#endif
	if (av1->ecfg.rc_end_usage == AOM_Q)
		return FALSE;
	const unsigned int old = av1->ecfg.rc_target_bitrate;
	av1->ecfg.rc_target_bitrate = kbps;
	const aom_codec_err_t rc = aom_codec_enc_config_set(&av1->ctx, &av1->ecfg);
	if (rc != AOM_CODEC_OK)
	{
		WLog_Print(av1->log, WLOG_WARN, "aom_codec_enc_config_set: %s",
		           aom_codec_err_to_string(rc));
		av1->ecfg.rc_target_bitrate = old;
		return FALSE;
	}
	return TRUE;
#else
	return FALSE;
#endif
}

BOOL freerdp_av1_context_set_option(FREERDP_AV1_CONTEXT* av1, FREERDP_AV1_CONTEXT_OPTION option,
                                    UINT32 value)
{
	/* for both sides, a decoder without libaom too */
	if (option == FREERDP_AV1_CONTEXT_OPTION_BACKEND)
	{
		if ((value != FREERDP_AV1_BACKEND_HARDWARE) && (value != FREERDP_AV1_BACKEND_SOFTWARE))
		{
			WLog_Print(av1->log, WLOG_WARN,
			           "Unknown FREERDP_AV1_CONTEXT_OPTION_BACKEND value [0x%08" PRIx32 "]", value);
			return FALSE;
		}
		av1->backend = value;
		return TRUE;
	}
	if (option == FREERDP_AV1_CONTEXT_OPTION_BITRATE_LIVE)
		return av1_set_bitrate_live(av1, value);

#if defined(WITH_LIBAOM)
	switch (option)
	{
		case FREERDP_AV1_CONTEXT_OPTION_PROFILE:
			if (!av1->encoder)
				return FALSE;

			av1->ecfg.g_profile = value;
			break;

		case FREERDP_AV1_CONTEXT_OPTION_RATECONTROL:
			if (!av1->encoder)
				return FALSE;
			switch (value)
			{
				case FREERDP_AV1_VBR:
				case FREERDP_AV1_CBR:
				case FREERDP_AV1_CQ:
				case FREERDP_AV1_Q:
					break;
				default:
					WLog_Print(av1->log, WLOG_WARN,
					           "Unknown FREERDP_AV1_CONTEXT_OPTION_RATECONTROL value [0x%08" PRIx32
					           "]",
					           value);
					return FALSE;
			}
			av1->ecfg.rc_end_usage = WINPR_ASSERTING_INT_CAST(enum aom_rc_mode, value);
			break;
		case FREERDP_AV1_CONTEXT_OPTION_BITRATE:
			if (!av1->encoder)
				return FALSE;
			av1->ecfg.rc_target_bitrate = value;
			break;
		case FREERDP_AV1_CONTEXT_OPTION_USAGETYPE:
			if (!av1->encoder)
				return FALSE;
			av1->ecfg.g_usage = value;
			break;
		case FREERDP_AV1_CONTEXT_OPTION_CQ_LEVEL:
			if (!av1->encoder || (value > 63))
				return FALSE;
			av1->cqLevel = value;
			break;
		case FREERDP_AV1_CONTEXT_OPTION_THREADS:
			if (!av1->encoder || (value > 64))
				return FALSE;
			av1->ecfg.g_threads = (value > 0) ? value : av1_aom_threads();
			break;
		case FREERDP_AV1_CONTEXT_OPTION_SPEED:
			if (!av1->encoder || (value > 12))
				return FALSE;
			av1->speed = value;
			break;
		case FREERDP_AV1_CONTEXT_OPTION_TILE_COLUMNS:
			if (!av1->encoder || (value > 6))
				return FALSE;
			av1->tileColumns = value;
			break;
		case FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH:
			if (!av1->encoder || ((value != 8) && (value != 10)))
				return FALSE;
			if ((value == 10) &&
			    ((aom_codec_get_caps(av1->iface) & AOM_CODEC_CAP_HIGHBITDEPTH) == 0))
			{
				WLog_Print(av1->log, WLOG_WARN,
				           "AV1 10-bit: this libaom was built without high bit depth "
				           "(CONFIG_AV1_HIGHBITDEPTH=0)");
				return FALSE;
			}
			if (value == av1->bitDepth)
				return TRUE;
			av1->bitDepth = value;
			break;
		default:
			WLog_Print(av1->log, WLOG_ERROR, "Unknown FREERDP_AV1_CONTEXT_OPTION[0x%08" PRIx32 "]",
			           option);
			return TRUE;
	}
	/* before the first reset only kept: the encoder starts once, with all of them */
	if (!av1->initialized)
		return TRUE;
	return freerdp_av1_context_reset(av1, av1->ecfg.g_w, av1->ecfg.g_h);
#else
	WLog_Print(av1->log, WLOG_WARN, "AV1 encoder requires libaom, recompile with '-DWITH_AOM=ON'");
	WINPR_UNUSED(option);
	WINPR_UNUSED(value);
	return FALSE;
#endif
}

UINT32 freerdp_av1_context_get_option(FREERDP_AV1_CONTEXT* av1, FREERDP_AV1_CONTEXT_OPTION option)
{
	if (option == FREERDP_AV1_CONTEXT_OPTION_BACKEND)
		return av1->backend;

#if defined(WITH_LIBAOM)
	switch (option)
	{
		case FREERDP_AV1_CONTEXT_OPTION_PROFILE:
			if (!av1->encoder)
				return 0;
			return av1->ecfg.g_profile;
		case FREERDP_AV1_CONTEXT_OPTION_RATECONTROL:
			if (!av1->encoder)
				return 0;
			return av1->ecfg.rc_end_usage;
		case FREERDP_AV1_CONTEXT_OPTION_BITRATE:
			if (!av1->encoder)
				return 0;
			return av1->ecfg.rc_target_bitrate;
		case FREERDP_AV1_CONTEXT_OPTION_USAGETYPE:
			if (!av1->encoder)
				return 0;
			return av1->ecfg.g_usage;
		case FREERDP_AV1_CONTEXT_OPTION_CQ_LEVEL:
			if (!av1->encoder)
				return 0;
			return av1->cqLevel;
		case FREERDP_AV1_CONTEXT_OPTION_THREADS:
			if (!av1->encoder)
				return 0;
			return av1->ecfg.g_threads;
		case FREERDP_AV1_CONTEXT_OPTION_SPEED:
			if (!av1->encoder)
				return 0;
			return av1->speed;
		case FREERDP_AV1_CONTEXT_OPTION_TILE_COLUMNS:
			if (!av1->encoder)
				return 0;
			return av1->tileColumns;
		case FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH:
			if (!av1->encoder)
				return 0;
			return av1->bitDepth;
		default:
			WLog_Print(av1->log, WLOG_ERROR, "Unknown FREERDP_AV1_CONTEXT_OPTION[0x%08" PRIx32 "]",
			           option);
			return 0;
	}
#else
	WINPR_UNUSED(option);
	return 0;
#endif
}

#if defined(WITH_LIBAOM)
/* Encoder statistics, logged every few seconds at debug level to com.freerdp.codec.av1
 * (e.g. with WLOG_LEVEL=DEBUG) */
#define AV1_STATS_INTERVAL_NS (5ull * 1000ull * 1000ull * 1000ull)

static void av1_encoder_stats(FREERDP_AV1_CONTEXT* av1, UINT64 startNS, size_t bytes)
{
	WINPR_ASSERT(av1);

	if (!WLog_IsLevelActive(av1->log, WLOG_DEBUG))
		return;

	const UINT64 endNS = winpr_GetTickCount64NS();
	const UINT64 encodeNS = endNS - startNS;
	if (av1->stats.frames == 0)
		av1->stats.startNS = startNS;
	av1->stats.frames++;
	av1->stats.encodeNS += encodeNS;
	av1->stats.bytes += bytes;
	if (encodeNS > av1->stats.maxEncodeNS)
		av1->stats.maxEncodeNS = encodeNS;

	const UINT64 elapsedNS = endNS - av1->stats.startNS;
	if (elapsedNS < AV1_STATS_INTERVAL_NS)
		return;

	const double seconds = (double)elapsedNS / 1e9;
	WLog_Print(av1->log, WLOG_DEBUG,
	           "AV1 %" PRIu32 "x%" PRIu32 " %s: %" PRIu32 " frames in %.1f s (%.1f fps), "
	           "encode avg %.1f ms max %.1f ms, %.0f kbit/s",
	           av1->yuvWidth, av1->yuvHeight, (av1->ecfg.g_profile == 1) ? "I444" : "I420",
	           av1->stats.frames, seconds, av1->stats.frames / seconds,
	           (double)av1->stats.encodeNS / av1->stats.frames / 1e6,
	           (double)av1->stats.maxEncodeNS / 1e6,
	           (double)av1->stats.bytes * 8.0 / 1000.0 / seconds);

	av1->stats.frames = 0;
	av1->stats.encodeNS = 0;
	av1->stats.maxEncodeNS = 0;
	av1->stats.bytes = 0;
}
#endif

#if defined(WITH_AV1_MF) || defined(WITH_AV1_VAAPI_ENCODE)
/* The level of the encoder choice's line: INFO once a process for each form (4:2:0, 4:4:4; one
 * context per monitor and probe, and again after a reset), then DEBUG */
static DWORD av1_encoder_choice_level(const FREERDP_AV1_CONTEXT* av1)
{
	static LONG said[2] = { 0, 0 };
	const size_t i444 = (av1->ecfg.g_profile != 0) ? 1 : 0;
	return (InterlockedCompareExchange(&said[i444], 1, 0) == 0) ? WLOG_INFO : WLOG_DEBUG;
}

/* a GPU's AV1 4:2:0 encoder under the quality floor (encode_floor.h): "under the quality floor:
 * <the measurement>" */
static BOOL av1_encoder_floor_declined(const char* backend, char* why, size_t size)
{
	char measured[192] = WINPR_C_ARRAY_INIT;
	if (!freerdp_encoder_floor_declined(FREERDP_VIDEO_CODEC_AV1, 420, 8, backend, measured,
	                                    sizeof(measured)))
		return FALSE;
	(void)_snprintf(why, size, "%s under the quality floor: %s", backend, measured);
	return TRUE;
}

/* The quality floor passed the stream's GPU encoder by after it was chosen (decode-order v22):
 * libaom from this frame on, a key frame with a sequence header, as when the GPU fails. Asked
 * only when the floor's generation moved. */
static void av1_floor_switch(FREERDP_AV1_CONTEXT* av1)
{
	const UINT32 generation = freerdp_encoder_floor_generation();
	if (generation == av1->floorGeneration)
		return;
	av1->floorGeneration = generation;
	char why[256] = WINPR_C_ARRAY_INIT;
	const char* passed = nullptr;
#if defined(WITH_AV1_D3D12VA)
	if (av1->d3d12 && av1_encoder_floor_declined("D3D12VA", why, sizeof(why)))
	{
		av1_d3d12va_free(av1->d3d12);
		av1->d3d12 = nullptr;
		passed = "D3D12VA";
	}
#endif
#if defined(WITH_AV1_MF)
	if (av1->mf && av1_encoder_floor_declined("Media Foundation", why, sizeof(why)))
	{
		av1_mf_free(av1->mf);
		av1->mf = nullptr;
		passed = "Media Foundation";
	}
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
	if (av1->vaapiEnc && av1_encoder_floor_declined("VA-API", why, sizeof(why)))
	{
		av1_vaapi_enc_free(av1->vaapiEnc);
		av1->vaapiEnc = nullptr;
		passed = "VA-API";
	}
#endif
	if (passed)
		WLog_Print(av1->log, WLOG_INFO,
		           "AV1 encoder: %s passed by (%s), libaom from this frame on (a key frame)",
		           passed, why);
}
#endif

#if defined(WITH_AV1_MF)
/* The GPU's encoder takes the stream when it can: 4:2:0 at a bit rate (CBR, VBR); libaom keeps
 * 4:4:4 and the quality modes (q, cq), and takes over when the GPU refuses or fails.
 * FREERDP_AV1_BACKEND_SOFTWARE keeps libaom. */
static void av1_mf_start(FREERDP_AV1_CONTEXT* av1, UINT32 width, UINT32 height)
{
	av1_mf_free(av1->mf);
	av1->mf = nullptr;

	const DWORD level = av1_encoder_choice_level(av1);
	const char* why = nullptr;
	char floorWhy[256] = WINPR_C_ARRAY_INIT;
	UINT32 quality = 0;
	/* the order line's "passed:" part, the D3D12 encoder's reason */
	char passed[320] = WINPR_C_ARRAY_INIT;
#if defined(WITH_AV1_D3D12VA)
	av1_d3d12va_free(av1->d3d12);
	av1->d3d12 = nullptr;
	/* list 2 (codec_system.c): an override that leaves D3D12VA out passes it by */
	if ((av1->backend != FREERDP_AV1_BACKEND_SOFTWARE) && (av1->ecfg.g_profile == 0) &&
	    (av1->bitDepth == 8) && freerdp_codec_backend_listed(FREERDP_CODEC_ENCODE, "D3D12VA"))
	{
		char d3d12Why[256] = WINPR_C_ARRAY_INIT;
		if (!av1_encoder_floor_declined("D3D12VA", d3d12Why, sizeof(d3d12Why)))
		{
			/* CBR and VBR at the bit rate; CQ and Q at the cq-level's qindex (libaom's
			 * quantizer_to_qindex[]: x 4, 62 is 249, 63 is 255; 0, libaom's own, as its 10) */
			AV1_D3D12VA_RATE rate = AV1_D3D12VA_CQP;
			if (av1->ecfg.rc_end_usage == AOM_CBR)
				rate = AV1_D3D12VA_CBR;
			else if (av1->ecfg.rc_end_usage == AOM_VBR)
				rate = AV1_D3D12VA_VBR;
			const UINT32 cq = (av1->cqLevel > 0) ? MIN(av1->cqLevel, 63u) : 10u;
			const UINT32 qindex = (cq >= 63) ? 255u : ((cq == 62) ? 249u : (cq * 4u));
			av1->d3d12 = av1_d3d12va_new(av1->log, width, height, rate, av1->ecfg.rc_target_bitrate,
			                             qindex, d3d12Why, sizeof(d3d12Why));
		}
		if (av1->d3d12)
		{
			if (av1->ecfg.rc_end_usage == AOM_CBR || av1->ecfg.rc_end_usage == AOM_VBR)
				WLog_Print(av1->log, level,
				           "AV1 encoder: D3D12VA %s (hardware, %" PRIu32
				           " kbit/s), libaom as fallback",
				           av1_d3d12va_name(av1->d3d12), av1->ecfg.rc_target_bitrate);
			else
				WLog_Print(av1->log, level,
				           "AV1 encoder: D3D12VA %s (hardware, constant quantizer for cq-level "
				           "%" PRIu32 "), libaom as fallback",
				           av1_d3d12va_name(av1->d3d12), av1->cqLevel);
			return;
		}
		(void)_snprintf(passed, sizeof(passed), "; passed: D3D12VA (%s)", d3d12Why);
	}
#endif
	if (av1->backend == FREERDP_AV1_BACKEND_SOFTWARE)
		why = "/codec-first:software";
	else if (!freerdp_codec_backend_listed(FREERDP_CODEC_ENCODE, "MediaFoundation-hardware"))
		why = "left out of the encoder order";
	else if (av1->ecfg.g_profile != 0)
		why = "4:4:4";
	else if (av1->bitDepth > 8)
		why = "10-bit";
	else if (av1_encoder_floor_declined("Media Foundation", floorWhy, sizeof(floorWhy)))
		why = floorWhy;
	else
	{
		/* CBR and VBR at the bit rate; CQ and Q at the encoder's quality 100 - cq-level x 5 / 8
		 * (Boss Cong: the shadow's default cq-level 16 is quality 90; 0 is 100, 63 is 61; 0,
		 * libaom's own, counts as its 10: 94) */
		AV1_MF_RATE rate = AV1_MF_QUALITY;
		if (av1->ecfg.rc_end_usage == AOM_CBR)
			rate = AV1_MF_CBR;
		else if (av1->ecfg.rc_end_usage == AOM_VBR)
			rate = AV1_MF_VBR;
		if (rate == AV1_MF_QUALITY)
		{
			const UINT32 cq = (av1->cqLevel > 0) ? av1->cqLevel : 10;
			quality = 100u - ((cq * 5u + 4u) / 8u);
			if (quality < 1)
				quality = 1;
		}

		/* the devices of /codec-first in order, or the first that takes it */
		const size_t tries = av1->nDevices ? av1->nDevices : 1;
		for (size_t x = 0; (x < tries) && !av1->mf; x++)
			av1->mf = av1_mf_new(av1->log, width, height, rate, av1->ecfg.rc_target_bitrate,
			                     quality, av1->nDevices ? av1->devices[x] : -1);
		if (!av1->mf)
			why = av1->nDevices ? "no device of /codec-first takes it"
			                    : "no hardware AV1 encoder takes it";
	}
	if (av1->mf)
	{
		if (quality > 0)
			WLog_Print(av1->log, level,
			           "AV1 encoder: Media Foundation %" PRId32 " %s (hardware, quality %" PRIu32
			           " for cq-level %" PRIu32 "), libaom as fallback%s",
			           av1_mf_device(av1->mf), av1_mf_name(av1->mf), quality, av1->cqLevel, passed);
		else
			WLog_Print(av1->log, level,
			           "AV1 encoder: Media Foundation %" PRId32 " %s (hardware, %" PRIu32
			           " kbit/s), libaom as fallback%s",
			           av1_mf_device(av1->mf), av1_mf_name(av1->mf), av1->ecfg.rc_target_bitrate,
			           passed);
	}
	else
		WLog_Print(av1->log, level, "AV1 encoder: libaom (software; %s)%s", why, passed);
}
#endif

#if defined(WITH_AV1_VAAPI_ENCODE)
/* libaom's cq-level (quantizer 0 to 63) as a qindex: its quantizer_to_qindex[] table */
static UINT32 av1_cq_level_qindex(UINT32 cq)
{
	if (cq >= 63)
		return 255;
	if (cq == 62)
		return 249;
	return cq * 4;
}

/* The GPU's encoder takes the stream when it can: 4:2:0 at a bit rate (CBR, VBR) or at the
 * cq-level's quantizer (CQ and Q, as constant quantizers); libaom keeps 4:4:4 and takes over
 * when the GPU refuses or fails. FREERDP_AV1_BACKEND_SOFTWARE keeps libaom. */
static void av1_vaapi_enc_start(FREERDP_AV1_CONTEXT* av1, UINT32 width, UINT32 height)
{
	char nodeWhy[64] = WINPR_C_ARRAY_INIT;
	av1_vaapi_enc_free(av1->vaapiEnc);
	av1->vaapiEnc = nullptr;

	const DWORD level = av1_encoder_choice_level(av1);
	const char* why = nullptr;
	char floorWhy[256] = WINPR_C_ARRAY_INIT;
	UINT32 qindex = 0;
	AV1_VAAPI_ENC_RATE rate = AV1_VAAPI_ENC_CQP;
	if (av1->backend == FREERDP_AV1_BACKEND_SOFTWARE)
		why = "/codec-first:software";
	else if (!freerdp_codec_backend_listed(FREERDP_CODEC_ENCODE, "VA-API"))
		why = "left out of the encoder order";
	else if (!freerdp_render_node_present(nodeWhy, sizeof(nodeWhy)))
		why = nodeWhy; /* before the form: no GPU, whatever the form */
	else if (av1->ecfg.g_profile != 0)
		why = "4:4:4";
	else if (av1->bitDepth > 8)
		why = "10-bit";
	else if (av1_encoder_floor_declined("VA-API", floorWhy, sizeof(floorWhy)))
		why = floorWhy;
	else
	{
		if (av1->ecfg.rc_end_usage == AOM_CBR)
			rate = AV1_VAAPI_ENC_CBR;
		else if (av1->ecfg.rc_end_usage == AOM_VBR)
			rate = AV1_VAAPI_ENC_VBR;
		else
		{
			/* the quantizer libaom keeps for the cq-level; 0, libaom's own, counts as its 10 */
			qindex = av1_cq_level_qindex((av1->cqLevel > 0) ? av1->cqLevel : 10);
			if (qindex < 1)
				qindex = 1;
		}

		/* the devices of /codec-first in order, or the first that takes it */
		const size_t tries = av1->nDevices ? av1->nDevices : 1;
		for (size_t x = 0; (x < tries) && !av1->vaapiEnc; x++)
			av1->vaapiEnc =
			    av1_vaapi_enc_new(av1->log, width, height, rate, av1->ecfg.rc_target_bitrate,
			                      qindex, av1->nDevices ? av1->devices[x] : -1);
		if (!av1->vaapiEnc)
			why = av1->nDevices ? "no device of /codec-first takes it"
			                    : "no GPU with a VA-API AV1 encoder takes it";
	}
	if (av1->vaapiEnc)
	{
		if (rate == AV1_VAAPI_ENC_CQP)
			WLog_Print(av1->log, level,
			           "AV1 encoder: VA-API %" PRId32 " %s (hardware, qindex %" PRIu32
			           " for cq-level %" PRIu32 "), libaom as fallback",
			           av1_vaapi_enc_device(av1->vaapiEnc), av1_vaapi_enc_name(av1->vaapiEnc),
			           qindex, av1->cqLevel);
		else
			WLog_Print(av1->log, level,
			           "AV1 encoder: VA-API %" PRId32 " %s (hardware, %" PRIu32
			           " kbit/s %s), libaom as fallback",
			           av1_vaapi_enc_device(av1->vaapiEnc), av1_vaapi_enc_name(av1->vaapiEnc),
			           av1->ecfg.rc_target_bitrate, (rate == AV1_VAAPI_ENC_CBR) ? "CBR" : "VBR");
	}
	else
		WLog_Print(av1->log, level, "AV1 encoder: libaom (software; %s)", why);
}
#endif

INT32 freerdp_av1_compress(FREERDP_AV1_CONTEXT* av1, const BYTE* pSrcData, DWORD SrcFormat,
                           UINT32 nSrcStep, UINT32 nSrcWidth, UINT32 nSrcHeight,
                           const RECTANGLE_16* regionRect, BYTE** ppDstData, UINT32* pDstSize,
                           RDPGFX_H264_METABLOCK* meta)
{
	*ppDstData = nullptr;
	*pDstSize = 0;

	if (!av1->encoder)
	{
		WLog_Print(av1->log, WLOG_ERROR, "av1->encoder: %d", av1->encoder);
		return -1;
	}

	if ((nSrcWidth == 0) || (nSrcWidth > UINT16_MAX) || (nSrcHeight == 0) ||
	    (nSrcHeight > UINT16_MAX))
	{
		WLog_Print(av1->log, WLOG_ERROR, "%" PRIu32 "x%" PRIu32 " out of range, maximum %dx%d",
		           nSrcWidth, nSrcHeight, UINT16_MAX, UINT16_MAX);
		return -1;
	}

#if defined(WITH_LIBAOM)
	const UINT64 startNS = winpr_GetTickCount64NS();
	primitives_t* primitives = primitives_get();
	if (!primitives)
	{
		WLog_Print(av1->log, WLOG_ERROR, "primitives_get(): nullptr");
		return -1;
	}

	if (av1->yuvWidth != nSrcWidth)
	{
		WLog_Print(av1->log, WLOG_ERROR, "av1->yuvWidth[%" PRIu32 "] != nSrcWidth[%" PRIu32 "]",
		           av1->yuvWidth, nSrcWidth);
		return -1;
	}

	if (av1->yuvHeight != nSrcHeight)
	{
		WLog_Print(av1->log, WLOG_ERROR, "av1->yuvHeight[%" PRIu32 "] != nSrcHeight[%" PRIu32 "]",
		           av1->yuvHeight, nSrcHeight);
		return -1;
	}

	/* Only the damaged part is converted: the YUV planes still hold the previous frame. */
	RECTANGLE_16 damage = WINPR_C_ARRAY_INIT;
	const BOOL partial = av1_aom_damage(av1, regionRect, nSrcWidth, nSrcHeight, &damage);
	if (!partial)
	{
		damage.left = 0;
		damage.top = 0;
		damage.right = WINPR_ASSERTING_INT_CAST(UINT16, nSrcWidth);
		damage.bottom = WINPR_ASSERTING_INT_CAST(UINT16, nSrcHeight);
	}

	const UINT32 bpp = FreeRDPGetBytesPerPixel(SrcFormat);
	if (bpp == 0)
	{
		WLog_Print(av1->log, WLOG_ERROR, "Unsupported source format %s",
		           FreeRDPGetColorFormatName(SrcFormat));
		return -1;
	}

	const prim_size_t roi = { .width = damage.right - damage.left,
		                      .height = damage.bottom - damage.top };
	const UINT32 chromaShift = (av1->ecfg.g_profile == 0) ? 1 : 0;
	const size_t chromaX = damage.left >> chromaShift;
	const size_t chromaY = damage.top >> chromaShift;
	const BYTE* pSrc = &pSrcData[1ull * damage.top * nSrcStep + 1ull * damage.left * bpp];
	BYTE* pDst[3] = { &av1->yuvdata[0][1ull * damage.top * av1->yuvStride[0] + damage.left],
		              &av1->yuvdata[1][chromaY * av1->yuvStride[1] + chromaX],
		              &av1->yuvdata[2][chromaY * av1->yuvStride[2] + chromaX] };

	aom_image_t buffer = WINPR_C_ARRAY_INIT;

	aom_image_t* img = &buffer;
	pstatus_t rec = -1;
	const BOOL ten = av1->bitDepth > 8;
	if (ten)
	{
		/* 16-bit samples, straight from RGB, rounded once */
		BYTE* pDst16[3] = {
			&av1->yuvdata[0][1ull * damage.top * av1->yuvStride[0] + 2ull * damage.left],
			&av1->yuvdata[1][chromaY * av1->yuvStride[1] + 2ull * chromaX],
			&av1->yuvdata[2][chromaY * av1->yuvStride[2] + 2ull * chromaX]
		};
		const BOOL i444 = (av1->ecfg.g_profile == 1);
		const fn_RGBToYUV16_8u_t convert =
		    i444 ? primitives->RGBToI444P16_8u : primitives->RGBToI420P16_8u;
		img->fmt = i444 ? AOM_IMG_FMT_I44416 : AOM_IMG_FMT_I42016;
		img->x_chroma_shift = i444 ? 0 : 1;
		img->y_chroma_shift = i444 ? 0 : 1;
		if ((av1->ecfg.g_profile > 1) || !convert)
		{
			WLog_Print(av1->log, WLOG_ERROR, "Unsupported AV1 10-bit profile %" PRIu32,
			           av1->ecfg.g_profile);
			return -1;
		}
		rec = convert(pSrc, SrcFormat, nSrcStep, pDst16, av1->yuvStride, av1->bitDepth, &roi);
	}
	else
#if defined(WITH_LIBYUV)
		/* ARGBToI420()/ARGBToI444() always read pSrcData as packed BGRA8888 regardless of
		 * SrcFormat, so the fast path only applies for that layout; anything else must go
		 * through the format-aware primitives conversion below. */
		if ((SrcFormat == PIXEL_FORMAT_BGRA32) || (SrcFormat == PIXEL_FORMAT_BGRX32))
		{
			switch (av1->ecfg.g_profile)
			{
				case 0:
					img->fmt = AOM_IMG_FMT_I420;
					img->x_chroma_shift = 1;
					img->y_chroma_shift = 1;
					rec = ARGBToI420(pSrc, nSrcStep, pDst[0], av1->yuvStride[0], pDst[1],
					                 av1->yuvStride[1], pDst[2],
					                 WINPR_ASSERTING_INT_CAST(int, av1->yuvStride[2]),
					                 WINPR_ASSERTING_INT_CAST(int, roi.width),
					                 WINPR_ASSERTING_INT_CAST(int, roi.height));
					break;
				case 1:
					img->fmt = AOM_IMG_FMT_I444;
					rec = ARGBToI444(pSrc, nSrcStep, pDst[0], av1->yuvStride[0], pDst[1],
					                 av1->yuvStride[1], pDst[2],
					                 WINPR_ASSERTING_INT_CAST(int, av1->yuvStride[2]),
					                 WINPR_ASSERTING_INT_CAST(int, roi.width),
					                 WINPR_ASSERTING_INT_CAST(int, roi.height));
					break;
				default:
					WLog_Print(av1->log, WLOG_ERROR, "Unsupoorted AV1 profile %" PRIu32,
					           av1->ecfg.g_profile);
					return -1;
			}
		}
		else
#endif
		{
			switch (av1->ecfg.g_profile)
			{
				case 0:
					img->fmt = AOM_IMG_FMT_I420;
					img->x_chroma_shift = 1;
					img->y_chroma_shift = 1;
					rec = primitives->RGBToYUV420_8u_P3AC4R(pSrc, SrcFormat, nSrcStep, pDst,
					                                        av1->yuvStride, &roi);
					break;
				case 1:
					img->fmt = AOM_IMG_FMT_I444;
					rec = primitives->RGBToI444_8u(pSrc, SrcFormat, nSrcStep, pDst, av1->yuvStride,
					                               &roi);
					break;
				default:
					WLog_Print(av1->log, WLOG_ERROR, "Unsupoorted AV1 profile %" PRIu32,
					           av1->ecfg.g_profile);
					return -1;
			}
		}
	if (rec != 0)
	{
		WLog_Print(av1->log, WLOG_ERROR, "RGB to YUV conversion failed: %d", rec);
		av1->fullFrameNext = true;
		return -1;
	}
	av1->fullFrameNext = false;
	img->bit_depth = ten ? av1->bitDepth : 8;
	img->d_w = img->r_w = img->w = nSrcWidth;
	img->d_h = img->r_h = img->h = nSrcHeight;
	img->stride[0] = WINPR_ASSERTING_INT_CAST(int, av1->yuvStride[0]);
	img->stride[1] = WINPR_ASSERTING_INT_CAST(int, av1->yuvStride[1]);
	img->stride[2] = WINPR_ASSERTING_INT_CAST(int, av1->yuvStride[2]);
	img->planes[0] = av1->yuvdata[0];
	img->planes[1] = av1->yuvdata[1];
	img->planes[2] = av1->yuvdata[2];

	const unsigned long duration = av1_aom_frame_duration(av1);
#if defined(WITH_AV1_MF) || defined(WITH_AV1_VAAPI_ENCODE)
	av1_floor_switch(av1);
#endif
#if defined(WITH_AV1_D3D12VA)
	if (av1->d3d12)
	{
		const BYTE* const planes[3] = { av1->yuvdata[0], av1->yuvdata[1], av1->yuvdata[2] };
		const BYTE* out = nullptr;
		UINT32 outSize = 0;
		const INT32 drc = av1_d3d12va_encode(av1->d3d12, planes, av1->yuvStride, (UINT32)duration,
		                                     FALSE, &out, &outSize);
		if (drc > 0)
		{
			av1->pts += WINPR_ASSERTING_INT_CAST(aom_codec_pts_t, duration);
			*ppDstData = WINPR_CAST_CONST_PTR_AWAY(out, BYTE*);
			*pDstSize = outSize;
			goto encoded;
		}
		/* libaom has seen no frame of this stream: its first one is a key frame with a sequence
		 * header, so the client starts over with it */
		WLog_Print(av1->log, WLOG_WARN,
		           "AV1 encoder: D3D12VA %s failed (%" PRId32 "), libaom from this frame on (a "
		           "key frame)",
		           av1_d3d12va_name(av1->d3d12), drc);
		av1_d3d12va_free(av1->d3d12);
		av1->d3d12 = nullptr;
	}
#endif
#if defined(WITH_AV1_MF)
	if (av1->mf)
	{
		const BYTE* const planes[3] = { av1->yuvdata[0], av1->yuvdata[1], av1->yuvdata[2] };
		const BYTE* out = nullptr;
		UINT32 outSize = 0;
		const INT32 mrc =
		    av1_mf_encode(av1->mf, planes, av1->yuvStride, (UINT32)duration, FALSE, &out, &outSize);
		if (mrc > 0)
		{
			av1->pts += WINPR_ASSERTING_INT_CAST(aom_codec_pts_t, duration);
			*ppDstData = WINPR_CAST_CONST_PTR_AWAY(out, BYTE*);
			*pDstSize = outSize;
			goto encoded;
		}
		/* libaom has seen no frame of this stream: its first one is a key frame with a sequence
		 * header, so the client starts over with it */
		WLog_Print(av1->log, WLOG_WARN,
		           "AV1 encoder: %s failed (%" PRId32 "), libaom from this frame on (a key frame)",
		           av1_mf_name(av1->mf), mrc);
		av1_mf_free(av1->mf);
		av1->mf = nullptr;
	}
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
	if (av1->vaapiEnc)
	{
		const BYTE* const planes[3] = { av1->yuvdata[0], av1->yuvdata[1], av1->yuvdata[2] };
		const BYTE* out = nullptr;
		UINT32 outSize = 0;
		const INT32 vrc = av1_vaapi_enc_encode(av1->vaapiEnc, planes, av1->yuvStride,
		                                       (UINT32)duration, &out, &outSize);
		if (vrc > 0)
		{
			av1->pts += WINPR_ASSERTING_INT_CAST(aom_codec_pts_t, duration);
			*ppDstData = WINPR_CAST_CONST_PTR_AWAY(out, BYTE*);
			*pDstSize = outSize;
			goto encoded;
		}
		/* libaom has seen no frame of this stream: its first one is a key frame with a sequence
		 * header, so the client starts over with it */
		WLog_Print(av1->log, WLOG_WARN,
		           "AV1 encoder: VA-API %s failed (%" PRId32 "), libaom from this frame on (a key "
		           "frame)",
		           av1_vaapi_enc_name(av1->vaapiEnc), vrc);
		av1_vaapi_enc_free(av1->vaapiEnc);
		av1->vaapiEnc = nullptr;
	}
#endif
	const aom_codec_err_t rc = aom_codec_encode(&av1->ctx, img, av1->pts, duration, av1->eflags);
	aom_img_free(img);
	av1->pts += WINPR_ASSERTING_INT_CAST(aom_codec_pts_t, duration);

	if (rc != AOM_CODEC_OK)
	{
		WLog_Print(av1->log, WLOG_WARN, "aom_codec_encode: %s", aom_codec_err_to_string(rc));
		return -1;
	}

	aom_codec_iter_t iter = nullptr;
	const aom_codec_cx_pkt_t* pkt = nullptr;
	while ((pkt = aom_codec_get_cx_data(&av1->ctx, &iter)) != nullptr)
	{
		if (pkt->kind != AOM_CODEC_CX_FRAME_PKT)
			continue;

		if (pkt->data.frame.sz > UINT32_MAX)
			return -1;
		*ppDstData = pkt->data.frame.buf;
		*pDstSize = WINPR_ASSERTING_INT_CAST(UINT32, pkt->data.frame.sz);
	}
	if (*pDstSize == 0)
	{
		av1->framesSkipped++;
		return 0;
	}
#if defined(WITH_AV1_MF) || defined(WITH_AV1_VAAPI_ENCODE)
encoded:
#endif

	av1->framesEncoded++;
	av1_encoder_stats(av1, startNS, *pDstSize);

	RECTANGLE_16* rect = calloc(1, sizeof(RECTANGLE_16));
	if (rect)
	{
		rect->right = WINPR_ASSERTING_INT_CAST(UINT16, nSrcWidth);
		rect->bottom = WINPR_ASSERTING_INT_CAST(UINT16, nSrcHeight);
	}
	return allocate_h264_metablock(10, rect, meta, 1);
#else
	WLog_Print(av1->log, WLOG_ERROR, "AV1 encoder requires libaom, recompile with '-DWITH_AOM=ON'");
	WINPR_UNUSED(pSrcData);
	WINPR_UNUSED(SrcFormat);
	WINPR_UNUSED(nSrcStep);
	WINPR_UNUSED(nSrcWidth);
	WINPR_UNUSED(nSrcHeight);
	WINPR_UNUSED(regionRect);
	WINPR_UNUSED(meta);
	return -1;
#endif
}

static BOOL isRectValid(UINT32 width, UINT32 height, const RECTANGLE_16* rect)
{
	WINPR_ASSERT(rect);
	if (rect->left > width)
		return FALSE;
	if (rect->right > width)
		return FALSE;
	if (rect->left >= rect->right)
		return FALSE;
	if (rect->top > height)
		return FALSE;
	if (rect->bottom > height)
		return FALSE;
	if (rect->top >= rect->bottom)
		return FALSE;
	return TRUE;
}

static BOOL areRectsValid(wLog* log, UINT32 width, UINT32 height, const RECTANGLE_16* rects,
                          UINT32 count)
{
	WINPR_ASSERT(rects || (count == 0));
	for (size_t x = 0; x < count; x++)
	{
		const RECTANGLE_16* rect = &rects[x];
		if (!isRectValid(width, height, rect))
		{
			char buffer[64] = WINPR_C_ARRAY_INIT;
			WLog_Print(log, WLOG_WARN,
			           "Rectangle %" PRIuz " %s outside of bounding frame %" PRIu32 "x%" PRIu32, x,
			           rectangle_to_string(rect, buffer, sizeof(buffer)), width, height);
			return FALSE;
		}
	}
	return TRUE;
}

#if defined(WITH_DAV1D) || defined(WITH_AV1_VIDEOTOOLBOX)
/* Convert a decoded 8 bit 4:2:0 or 4:4:4 picture to RGB, bounded to the destination surface */
/* 16-bit planes to the surface: @p sampleBits is the samples' scale, 10 for dav1d's (the value in
 * the low 10 bits), 16 for P010 (in the high 10 bits; the conversion scales by it, so no pass
 * shifts them down). The whole picture, bounded to the surface. */
WINPR_ATTR_UNUSED
static INT32 av1_convert_planar16(FREERDP_AV1_CONTEXT* av1, BOOL i444, const BYTE* const planes[3],
                                  const UINT32 strides[3], UINT32 sampleBits, UINT32 dw, UINT32 dh,
                                  BYTE* pDstData, DWORD DstFormat, UINT32 nDstStep,
                                  UINT32 nDstWidth, UINT32 nDstHeight,
                                  const RECTANGLE_16* regionRects, UINT32 numRegionRect)
{
	const RECTANGLE_16 rect = { 0, 0, WINPR_ASSERTING_INT_CAST(UINT16, MIN(dw, nDstWidth)),
		                        WINPR_ASSERTING_INT_CAST(UINT16, MIN(dh, nDstHeight)) };
	if (!areRectsValid(av1->log, rect.right, rect.bottom, regionRects, numRegionRect))
		return -2;
	const primitives_t* prims = primitives_get();
	const fn_YUV16ToRGB_8u_t convert =
	    !prims ? nullptr : (i444 ? prims->I444P16ToRGB_8u : prims->I420P16ToRGB_8u);
	const BYTE* p[] = { planes[0], planes[1], planes[2] };
	if (!convert || (convert(p, strides, sampleBits, pDstData, nDstStep, DstFormat, &rect) !=
	                 PRIMITIVES_SUCCESS))
	{
		WLog_Print(av1->log, WLOG_ERROR, "10-bit YUV to RGB conversion failed");
		return -1;
	}
	return TRUE;
}

static INT32 av1_convert_planar(FREERDP_AV1_CONTEXT* av1, BOOL i444, const BYTE* const planes[3],
                                const UINT32 strides[3], UINT32 dw, UINT32 dh, BYTE* pDstData,
                                DWORD DstFormat, UINT32 nDstStep, UINT32 nDstWidth,
                                UINT32 nDstHeight, const RECTANGLE_16* regionRects,
                                UINT32 numRegionRect)
{
	/* The decoded frame may be smaller than the destination surface, so
	 * bound the converted region to it. Otherwise the colour conversion
	 * reads past the decoded image planes. */
	const UINT32 nWidth = (dw < nDstWidth) ? dw : nDstWidth;
	const UINT32 nHeight = (dh < nDstHeight) ? dh : nDstHeight;
	const prim_size_t roi = { .width = nWidth, .height = nHeight };

	if (!areRectsValid(av1->log, roi.width, roi.height, regionRects, numRegionRect))
		return -2;

	pstatus_t rec = -1;
#if defined(FREERDP_YUV_SWSCALE)
	/* 4:2:0: libswscale, about 4 times as fast as the primitives on this one thread
	 * (yuv_swscale.h); 4:4:4 stays with the primitives, twice as fast as swscale there */
	if (!i444 && yuv_swscale_takes(DstFormat))
	{
		if (!av1->swsTried)
		{
			av1->swsTried = true;
			av1->sws = yuv_swscale_new();
		}
		const RECTANGLE_16 full = { 0, 0, WINPR_ASSERTING_INT_CAST(UINT16, nWidth),
			                        WINPR_ASSERTING_INT_CAST(UINT16, nHeight) };
		if (yuv_swscale_420(av1->sws, planes, strides, &full, pDstData, nDstStep, DstFormat))
			return TRUE;
	}
#endif
#if defined(WITH_LIBYUV)
	/* J420ToARGB()/J444ToARGB() always write pDstData as packed BGRA8888 regardless of
	 * DstFormat, so the fast path only applies for that layout; anything else must go
	 * through the format-aware primitives conversion below. */
	if ((DstFormat == PIXEL_FORMAT_BGRA32) || (DstFormat == PIXEL_FORMAT_BGRX32))
	{
		const int stride0 = WINPR_ASSERTING_INT_CAST(int, strides[0]);
		const int stride1 = WINPR_ASSERTING_INT_CAST(int, strides[1]);
		const int stride2 = WINPR_ASSERTING_INT_CAST(int, strides[2]);
		const int iWidth = WINPR_ASSERTING_INT_CAST(int, nWidth);
		const int iHeight = WINPR_ASSERTING_INT_CAST(int, nHeight);
		const int iDstStep = WINPR_ASSERTING_INT_CAST(int, nDstStep);

		if (i444)
			rec = J444ToARGB(planes[0], stride0, planes[1], stride1, planes[2], stride2, pDstData,
			                 iDstStep, iWidth, iHeight);
		else
			rec = J420ToARGB(planes[0], stride0, planes[1], stride1, planes[2], stride2, pDstData,
			                 iDstStep, iWidth, iHeight);
	}
	else
#endif
	{
		primitives_t* primitives = primitives_get();
		if (!primitives)
		{
			WLog_Print(av1->log, WLOG_ERROR, "primitives_get(): nullptr");
			return -1;
		}

		const BYTE* pSrc[] = { planes[0], planes[1], planes[2] };
		if (i444)
			rec = primitives->I444ToRGB_8u(pSrc, strides, pDstData, nDstStep, DstFormat, &roi);
		else
			rec = primitives->YUV420ToRGB_8u_P3AC4R(pSrc, strides, pDstData, nDstStep, DstFormat,
			                                        &roi);
	}
	if (rec != 0)
	{
		WLog_Print(av1->log, WLOG_ERROR, "YUV to RGB conversion failed: %d", rec);
		return -1;
	}
	return TRUE;
}
#endif

#if defined(WITH_DAV1D)
static INT32 av1_dav1d_convert(FREERDP_AV1_CONTEXT* av1, const Dav1dPicture* pic, BYTE* pDstData,
                               DWORD DstFormat, UINT32 nDstStep, UINT32 nDstWidth,
                               UINT32 nDstHeight, const RECTANGLE_16* regionRects,
                               UINT32 numRegionRect)
{
	if ((pic->p.bpc != 8) && (pic->p.bpc != 10))
	{
		WLog_Print(av1->log, WLOG_ERROR, "dav1d picture bpc %d not supported", pic->p.bpc);
		return -1;
	}
	if ((pic->p.layout != DAV1D_PIXEL_LAYOUT_I420) && (pic->p.layout != DAV1D_PIXEL_LAYOUT_I444))
	{
		WLog_Print(av1->log, WLOG_ERROR, "dav1d picture layout %u not supported", pic->p.layout);
		return -1;
	}
	av1->lastDecode.bitDepth = WINPR_ASSERTING_INT_CAST(UINT32, pic->p.bpc);
	if (pic->p.bpc == 10)
	{
		/* 16-bit words, the value in the low 10 bits: as the 10-bit HEVC decoders hand out */
		const BYTE* const planes16[] = { pic->data[0], pic->data[1], pic->data[2] };
		const UINT32 strides16[] = { WINPR_ASSERTING_INT_CAST(UINT32, pic->stride[0]),
			                         WINPR_ASSERTING_INT_CAST(UINT32, pic->stride[1]),
			                         WINPR_ASSERTING_INT_CAST(UINT32, pic->stride[1]) };
		return av1_convert_planar16(av1, pic->p.layout == DAV1D_PIXEL_LAYOUT_I444, planes16,
		                            strides16, 10, WINPR_ASSERTING_INT_CAST(UINT32, pic->p.w),
		                            WINPR_ASSERTING_INT_CAST(UINT32, pic->p.h), pDstData, DstFormat,
		                            nDstStep, nDstWidth, nDstHeight, regionRects, numRegionRect);
	}

	const BYTE* const planes[] = { pic->data[0], pic->data[1], pic->data[2] };
	const UINT32 strides[] = { WINPR_ASSERTING_INT_CAST(UINT32, pic->stride[0]),
		                       WINPR_ASSERTING_INT_CAST(UINT32, pic->stride[1]),
		                       WINPR_ASSERTING_INT_CAST(UINT32, pic->stride[1]) };
	return av1_convert_planar(av1, pic->p.layout == DAV1D_PIXEL_LAYOUT_I444, planes, strides,
	                          WINPR_ASSERTING_INT_CAST(UINT32, pic->p.w),
	                          WINPR_ASSERTING_INT_CAST(UINT32, pic->p.h), pDstData, DstFormat,
	                          nDstStep, nDstWidth, nDstHeight, regionRects, numRegionRect);
}

/* Return: TRUE if a picture was converted, FALSE if none was ready (EAGAIN), <0 on error. */
static INT32 av1_dav1d_drain_one(FREERDP_AV1_CONTEXT* av1, BYTE* pDstData, DWORD DstFormat,
                                 UINT32 nDstStep, UINT32 nDstWidth, UINT32 nDstHeight,
                                 const RECTANGLE_16* regionRects, UINT32 numRegionRect)
{
	Dav1dPicture pic = WINPR_C_ARRAY_INIT;
	const int prc = dav1d_get_picture(av1->dav1d, &pic);
	if (prc == DAV1D_ERR(EAGAIN))
		return FALSE;
	if (prc < 0)
	{
		WLog_Print(av1->log, WLOG_WARN, "dav1d_get_picture: %d", prc);
		return -1;
	}

	const INT32 rc = av1_dav1d_convert(av1, &pic, pDstData, DstFormat, nDstStep, nDstWidth,
	                                   nDstHeight, regionRects, numRegionRect);
	dav1d_picture_unref(&pic);
	return (rc == TRUE) ? TRUE : rc;
}
#endif

/* The bits per sample of the sequence header in a temporal unit, @p had when it has none (or
 * nothing here reads it: without dav1d, 8). dav1d's parser reads the whole header (high_bitdepth
 * comes after the timing and operating point fields). */
static UINT32 av1_sequence_depth(const BYTE* data, size_t size, UINT32 had)
{
#if defined(WITH_DAV1D)
	Dav1dSequenceHeader seq = WINPR_C_ARRAY_INIT;
	if (!data || (size == 0) || (dav1d_parse_sequence_header(&seq, data, size) != 0))
		return had;
	return (seq.hbd == 0) ? 8 : ((seq.hbd == 1) ? 10 : 12);
#else
	WINPR_UNUSED(data);
	WINPR_UNUSED(size);
	WINPR_UNUSED(had);
	return 8;
#endif
}

/* seq_profile, the first 3 bits of a sequence header: 0 is 4:2:0 (or monochrome), 1 is 4:4:4;
 * 2 ("Professional") is 4:2:2 or 12 bit 4:2:0 / 4:4:4, which only deeper fields tell */
static UINT32 av1_profile_chroma(BYTE first)
{
	switch (first >> 5)
	{
		case 0:
			return 420;
		case 1:
			return 444;
		default:
			return 0;
	}
}

/* Walks the OBUs of a temporal unit up to its first frame. A frame shown again from the reference
 * frames (show_existing_frame) decodes nothing, so it is no key frame here. A sequence header on
 * the way sets *chroma. */
WINPR_ATTR_NODISCARD
static BOOL av1_is_key_frame(const BYTE* data, size_t size, UINT32* chroma)
{
	if (!data)
		return FALSE;

	BOOL reducedStillPicture = FALSE;
	size_t pos = 0;
	while (pos < size)
	{
		const BYTE header = data[pos];
		const BYTE type = (header >> 3) & 0x0f;
		pos += 1u + ((header >> 2) & 1u); /* obu_extension_flag */
		if (pos >= size)
			return FALSE;

		size_t length = size - pos; /* without obu_has_size_field it fills the rest */
		if (header & 0x02)
		{
			UINT64 value = 0;
			BOOL more = TRUE;
			for (size_t x = 0; more && (x < 8); x++)
			{
				if (pos >= size)
					return FALSE;
				const BYTE b = data[pos++];
				value |= (UINT64)(b & 0x7f) << (7 * x);
				more = (b & 0x80) != 0;
			}
			if (more || (pos >= size) || (value > SIZE_MAX))
				return FALSE;
			length = (size_t)value;
		}

		/* the first bytes tell, a frame cut short later on is still the frame it was sent as */
		if ((type == AV1_OBU_SEQUENCE_HEADER) && (length > 0))
		{
			reducedStillPicture = (data[pos] & 0x08) != 0;
			*chroma = av1_profile_chroma(data[pos]);
		}
		else if ((type == AV1_OBU_FRAME_HEADER) || (type == AV1_OBU_FRAME))
		{
			if (length == 0)
				return FALSE;
			if (reducedStillPicture)
				return TRUE;
			/* show_existing_frame f(1), frame_type f(2), KEY_FRAME is 0 */
			return (data[pos] & 0xe0) == 0;
		}

		if (length > size - pos)
			return FALSE;
		pos += length;
	}
	return FALSE;
}

BOOL freerdp_av1_context_get_encode_info(const FREERDP_AV1_CONTEXT* av1, FREERDP_ENCODE_INFO* info)
{
	if (!av1 || !info || !av1->encoder)
		return FALSE;
	FREERDP_ENCODE_INFO i = { .backend = nullptr,
		                      .hardware = FREERDP_DECODE_HARDWARE_UNKNOWN,
		                      .chroma = 420,
		                      .bitDepth = 8,
		                      .frames = 0 };
#if defined(WITH_LIBAOM)
	if (av1->initialized)
	{
		i.backend = "libaom";
		i.hardware = FREERDP_DECODE_HARDWARE_NO;
#if defined(WITH_AV1_MF)
		if (av1->mf)
		{
			i.backend = "Media Foundation";
			i.hardware = FREERDP_DECODE_HARDWARE_YES;
		}
#endif
#if defined(WITH_AV1_D3D12VA)
		if (av1->d3d12)
		{
			i.backend = "D3D12VA";
			i.hardware = FREERDP_DECODE_HARDWARE_YES;
		}
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
		if (av1->vaapiEnc)
		{
			i.backend = "VA-API";
			i.hardware = FREERDP_DECODE_HARDWARE_YES;
		}
#endif
	}
	i.chroma = (av1->ecfg.g_profile == 1) ? 444 : 420;
	i.bitDepth = av1->bitDepth;
	i.frames = av1->framesEncoded;
	i.skipped = av1->framesSkipped;
#endif
	*info = i;
	return TRUE;
}

static BOOL av1_decoder_probe(void* context, const FREERDP_DECODER_ENTRY* entry,
                              const FREERDP_VIDEO_PROFILE* profile, char* text, size_t size);

size_t freerdp_av1_decoder_probe_all(UINT32 chroma, FREERDP_DECODE_PROBE_RESULT* results,
                                     size_t max)
{
	return freerdp_av1_decoder_probe_depth(chroma, 8, results, max);
}

size_t freerdp_av1_decoder_probe_depth(UINT32 chroma, UINT32 bitDepth,
                                       FREERDP_DECODE_PROBE_RESULT* results, size_t max)
{
	FREERDP_AV1_CONTEXT* av1 = freerdp_av1_context_new(FALSE);
	if (!av1)
		return 0;
	size_t n = 0;
	if (freerdp_av1_context_reset(av1, 1920, 1080))
	{
		const FREERDP_VIDEO_PROFILE profile = { .codec = FREERDP_VIDEO_CODEC_AV1,
			                                    .chroma = (chroma == 444) ? 444 : 420,
			                                    .bitDepth = (bitDepth > 8) ? 10 : 8,
			                                    .width = 1920,
			                                    .height = 1080 };
		n = freerdp_decode_order_probe_all(&profile, av1_decoder_probe, av1, results, max);
	}
	freerdp_av1_context_free(av1);
	return n;
}

BOOL freerdp_av1_context_get_last_decode(const FREERDP_AV1_CONTEXT* av1,
                                         FREERDP_DECODE_RESULT* result)
{
	if (!av1 || !result)
		return FALSE;
	*result = av1->lastDecode;
	return TRUE;
}

/* freerdp_decode_probe_fn: a backend of this context takes the stream's profile */
static BOOL av1_decoder_probe(void* context, const FREERDP_DECODER_ENTRY* entry,
                              const FREERDP_VIDEO_PROFILE* profile, char* text, size_t size)
{
	FREERDP_AV1_CONTEXT* av1 = context;
	WINPR_ASSERT(av1);
	WINPR_ASSERT(entry);
	WINPR_ASSERT(profile);
	WINPR_UNUSED(profile);
	switch (entry->id)
	{
#if defined(WITH_AV1_D3D11VA)
		case FREERDP_DECODER_D3D11VA:
			if (!av1->d3d11va)
			{
				(void)_snprintf(text, size, "no GPU with a D3D11VA AV1 decoder");
				return FALSE;
			}
			if (!av1_d3d11va_takes(av1->d3d11va, profile->chroma, profile->bitDepth, text, size))
				return FALSE;
			/* "D3D11VA 1 AMD Radeon(TM) 610M (hardware)": the device id of /codec-list first */
			(void)_snprintf(text, size, "%" PRId32 " %s", av1_d3d11va_device(av1->d3d11va),
			                av1_d3d11va_adapter_name(av1->d3d11va));
			av1->d3d11vaStream = true;
			return TRUE;
#endif
#if defined(WITH_AV1_VAAPI_DECODE)
		case FREERDP_DECODER_VAAPI:
			if (!av1->vaapi)
			{
				/* no GPU at all, or none that decodes AV1 */
				if (freerdp_render_node_present(text, size))
					(void)_snprintf(text, size, "no VA-API device with an AV1 decoder");
				return FALSE;
			}
			if (profile->chroma != 420)
			{
				(void)_snprintf(text, size, "this path decodes AV1 4:2:0 only");
				return FALSE;
			}
			if (profile->bitDepth > 8)
			{
				(void)_snprintf(text, size, "this path decodes AV1 8-bit only");
				return FALSE;
			}
			(void)_snprintf(text, size, "%" PRId32 " %s", av1_vaapi_device(av1->vaapi),
			                av1_vaapi_name(av1->vaapi));
			av1->vaapiStream = true;
			return TRUE;
#endif
#if defined(WITH_AV1_VIDEOTOOLBOX)
		case FREERDP_DECODER_VIDEOTOOLBOX:
			if (!av1->vt)
			{
				(void)_snprintf(text, size, "no VideoToolbox AV1 decoder");
				return FALSE;
			}
			if (profile->bitDepth > 8)
			{
				(void)_snprintf(text, size, "this path decodes AV1 8-bit only");
				return FALSE;
			}
			av1->vtStream = true;
			return TRUE;
#endif
#if defined(WITH_AV1_WEBCODECS)
		case FREERDP_DECODER_WEBCODECS:
			if (av1->webcodecs <= 0)
			{
				(void)_snprintf(text, size, "no WebCodecs AV1 decoder");
				return FALSE;
			}
			if (profile->bitDepth > 8)
			{
				(void)_snprintf(text, size, "this path decodes AV1 8-bit only");
				return FALSE;
			}
			av1->wcStream = true;
			return TRUE;
#endif
#if defined(WITH_DAV1D)
		case FREERDP_DECODER_DAV1D:
			return av1->initialized;
#elif defined(WITH_LIBAOM)
		case FREERDP_DECODER_LIBAOM:
			return av1->initialized;
#endif
		default:
			(void)_snprintf(text, size, "not in this build");
			return FALSE;
	}
}

static void av1_backends_off(FREERDP_AV1_CONTEXT* av1)
{
#if defined(WITH_AV1_VIDEOTOOLBOX)
	av1->vtStream = false;
#endif
#if defined(WITH_AV1_D3D11VA)
	av1->d3d11vaStream = false;
#endif
#if defined(WITH_AV1_VAAPI_DECODE)
	av1->vaapiStream = false;
#endif
	av1->wcStream = false;
}

/* The decoder of the stream, in the order of decode_order.c, at its first key frame: the
 * sequence header tells the chroma and the bit depth. The same chroma and depth keep their choice
 * over a reset, without the decoders that failed mid-stream. */
static BOOL av1_choose(FREERDP_AV1_CONTEXT* av1, UINT32 chroma, UINT32 depth)
{
	const BOOL softwareFirst = (av1->backend == FREERDP_AV1_BACKEND_SOFTWARE);
	const FREERDP_VIDEO_PROFILE profile = { .codec = FREERDP_VIDEO_CODEC_AV1,
		                                    .chroma = (chroma == 444) ? 444 : 420,
		                                    .bitDepth = (depth > 8) ? depth : 8,
		                                    .width = av1->yuvWidth,
		                                    .height = av1->yuvHeight };
	const FREERDP_VIDEO_PROFILE* had = freerdp_decode_choice_profile(av1->choice);
	if (had && (had->chroma == profile.chroma) && (had->bitDepth == profile.bitDepth) &&
	    (av1->choiceSoftwareFirst == softwareFirst))
		freerdp_decode_choice_restart(av1->choice);
	else
	{
		freerdp_decode_choice_free(av1->choice);
		av1->choice = freerdp_decode_choice_new(av1->log, &profile, softwareFirst);
		av1->choiceSoftwareFirst = softwareFirst;
		if (!av1->choice)
			return FALSE;
	}
	av1_backends_off(av1);
	av1->chosen = true;
	av1->named = false;
	return freerdp_decode_choice_select(av1->choice, av1_decoder_probe, av1) != nullptr;
}

/* The chosen decoder failed: the next one of the order, with this temporal unit when it starts
 * the stream (@p startsHere), else from the next key frame. @return TRUE when the next decoder
 * takes this temporal unit */
static BOOL av1_backend_failed(FREERDP_AV1_CONTEXT* av1, BOOL startsHere, const char* why)
{
	freerdp_decode_choice_failed(av1->choice, why);
	av1_backends_off(av1);
	av1->lastDecode.fellBack = TRUE;
	av1->lastDecode.hardware = FREERDP_DECODE_HARDWARE_NO; /* the next one proves its own */
	av1->named = false;
	if (!freerdp_decode_choice_select(av1->choice, av1_decoder_probe, av1))
		return FALSE;
	if (!startsHere)
	{
		av1->waitKey = true;
		return FALSE;
	}
	return TRUE;
}

static INT32 av1_decompress_chosen(FREERDP_AV1_CONTEXT* av1, BOOL keyFrame, const BYTE* pSrcData,
                                   UINT32 SrcSize, BYTE* pDstData, DWORD DstFormat, UINT32 nDstStep,
                                   UINT32 nDstWidth, UINT32 nDstHeight,
                                   const RECTANGLE_16* regionRects, UINT32 numRegionRect);

#if defined(WITH_AV1_FFMPEG)
/* FREERDP_AV1_FFMPEG=<sw|vaapi|d3d11va|...> sends the whole stream through av1_ffmpeg.c, before
 * the decode order, with the same conversion to the surface as the other backends. The user named
 * it: a decoder that cannot open or decode fails the frame, no fallback. Without the variable the
 * decode order is unchanged (FreeRDP's own backends, then dav1d). */
static INT32 av1_ff_decompress(FREERDP_AV1_CONTEXT* av1, const BYTE* pSrcData, UINT32 SrcSize,
                               BYTE* pDstData, DWORD DstFormat, UINT32 nDstStep, UINT32 nDstWidth,
                               UINT32 nDstHeight, const RECTANGLE_16* regionRects,
                               UINT32 numRegionRect)
{
	if (!av1->ff)
		return -1;
	av1->lastDecode.backend = av1_ffmpeg_name(av1->ff);
	AV1_FFMPEG_PICTURE pic = WINPR_C_ARRAY_INIT;
	const INT32 drc = av1_ffmpeg_decode(av1->ff, pSrcData, SrcSize, &pic);
	if (drc < 0)
		return -1;
	if (drc == FALSE)
	{
		av1->lastDecode.status = FREERDP_DECODE_NO_PICTURE;
		return TRUE;
	}
	av1->lastDecode.hardware =
	    pic.hardware ? FREERDP_DECODE_HARDWARE_YES : FREERDP_DECODE_HARDWARE_NO;
	av1->lastDecode.bitDepth = pic.bitDepth;
	const INT32 crc =
	    (pic.sampleBits > 8)
	        ? av1_convert_planar16(av1, pic.i444, pic.planes, pic.strides, pic.sampleBits,
	                               pic.width, pic.height, pDstData, DstFormat, nDstStep, nDstWidth,
	                               nDstHeight, regionRects, numRegionRect)
	        : av1_convert_planar(av1, pic.i444, pic.planes, pic.strides, pic.width, pic.height,
	                             pDstData, DstFormat, nDstStep, nDstWidth, nDstHeight, regionRects,
	                             numRegionRect);
	if (crc >= 0)
		av1->lastDecode.status = FREERDP_DECODE_PICTURE;
	return crc;
}
#endif

INT32 freerdp_av1_decompress(FREERDP_AV1_CONTEXT* av1, const BYTE* pSrcData, UINT32 SrcSize,
                             BYTE* pDstData, DWORD DstFormat, UINT32 nDstStep, UINT32 nDstWidth,
                             UINT32 nDstHeight, const RECTANGLE_16* regionRects,
                             UINT32 numRegionRect)
{
	WINPR_ASSERT(av1);

	/* the chroma of the stream: the last sequence header seen, as only key frames carry one */
	UINT32 chroma = av1->chroma;
	const BOOL keyFrame = av1_is_key_frame(pSrcData, SrcSize, &chroma);
	av1->chroma = chroma;
	if (keyFrame)
		av1->depth = av1_sequence_depth(pSrcData, SrcSize, av1->depth);

	/* A failure is what remains unless the decode gets to its end */
	const FREERDP_DECODE_RESULT start = { .status = FREERDP_DECODE_FAILED,
		                                  .keyFrame = keyFrame,
		                                  .fellBack = FALSE,
		                                  .hardware = FREERDP_DECODE_HARDWARE_NO,
		                                  .backend = AV1_SOFTWARE_DECODER,
		                                  .chroma = chroma,
		                                  .bitDepth = av1->depth };
	av1->lastDecode = start;

	if (av1->encoder)
	{
		WLog_Print(av1->log, WLOG_ERROR, "av1->encoder: %d", av1->encoder);
		return -1;
	}

	if (!areRectsValid(av1->log, nDstWidth, nDstHeight, regionRects, numRegionRect))
		return -2;

#if defined(WITH_AV1_FFMPEG)
	{
		const char* spec = getenv("FREERDP_AV1_FFMPEG");
		if (spec && *spec)
		{
			if (!av1->ffTried)
			{
				av1->ffTried = true;
				av1->ff = av1_ffmpeg_new(av1->log, spec);
			}
			return av1_ff_decompress(av1, pSrcData, SrcSize, pDstData, DstFormat, nDstStep,
			                         nDstWidth, nDstHeight, regionRects, numRegionRect);
		}
	}
#endif

	/* the decoder is chosen at a key frame, and one that took over mid-stream starts at one */
	if ((!av1->chosen || av1->waitKey) && !keyFrame)
	{
		av1->lastDecode.status = FREERDP_DECODE_NO_PICTURE;
		av1->lastDecode.fellBack = av1->askKey;
		av1->askKey = false;
		return TRUE;
	}
	av1->waitKey = false;
	av1->askKey = false;
	if (!av1->chosen && !av1_choose(av1, chroma, av1->depth))
		return -1;
	const FREERDP_DECODER_ENTRY* entry = freerdp_decode_choice_current(av1->choice);
	if (!entry)
		return -1;

	const INT32 rc =
	    av1_decompress_chosen(av1, keyFrame, pSrcData, SrcSize, pDstData, DstFormat, nDstStep,
	                          nDstWidth, nDstHeight, regionRects, numRegionRect);

	/* the first picture proves where the chosen decoder ran and names it once, in one line for
	 * every codec: "AV1 4:4:4 8-bit decoder: dav1d (software; D3D11VA: <GPU> has no AV1
	 * Profile 1 (4:4:4) decoder)" */
	entry = freerdp_decode_choice_current(av1->choice);
	if (entry)
	{
		if ((av1->lastDecode.status == FREERDP_DECODE_PICTURE) && !av1->named &&
		    (entry->id != FREERDP_DECODER_WEBCODECS)) /* the browser does not say */
		{
			av1->named = true;
			freerdp_decode_choice_proven(
			    av1->choice,
			    entry->hardware && (av1->lastDecode.hardware == FREERDP_DECODE_HARDWARE_YES));
		}
		av1->lastDecode.backend = entry->name;
		av1->lastDecode.hardware = freerdp_decode_choice_hardware(av1->choice);
		av1->lastDecode.note = freerdp_decode_choice_note(av1->choice);
	}
	return rc;
}

static INT32 av1_decompress_chosen(FREERDP_AV1_CONTEXT* av1, BOOL keyFrame, const BYTE* pSrcData,
                                   UINT32 SrcSize, BYTE* pDstData, DWORD DstFormat, UINT32 nDstStep,
                                   UINT32 nDstWidth, UINT32 nDstHeight,
                                   const RECTANGLE_16* regionRects, UINT32 numRegionRect)
{
	WINPR_ASSERT(av1);
	WINPR_UNUSED(keyFrame);

#if defined(WITH_AV1_VIDEOTOOLBOX)
	if (av1->vt && av1->vtStream)
	{
		av1->lastDecode.backend = "VideoToolbox";
		AV1_VT_PICTURE pic = WINPR_C_ARRAY_INIT;
		INT32 vrc = av1_vt_decode(av1->vt, pSrcData, SrcSize, &pic);
		/* a key frame starts the stream again by itself */
		if ((vrc == AV1_VT_LOST) && keyFrame)
			vrc = av1_vt_decode(av1->vt, pSrcData, SrcSize, &pic);
		if (vrc != AV1_VT_UNSUPPORTED)
		{
			/* VideoToolbox has the stream, whatever became of this decode */
			av1->lastDecode.hardware = FREERDP_DECODE_HARDWARE_YES;
			av1->lastDecode.backend = "VideoToolbox";
		}
		if (vrc == TRUE)
		{
			const INT32 crc = av1_convert_planar(av1, pic.i444, pic.planes, pic.strides, pic.width,
			                                     pic.height, pDstData, DstFormat, nDstStep,
			                                     nDstWidth, nDstHeight, regionRects, numRegionRect);
			if (crc >= 0)
				av1->lastDecode.status = FREERDP_DECODE_PICTURE;
			return crc;
		}
		if (vrc == FALSE)
		{
			av1->lastDecode.status = FREERDP_DECODE_NO_PICTURE;
			return TRUE;
		}
		/* bad input: refused, the stream stays with VideoToolbox */
		if (vrc == AV1_VT_INVALID)
			return -1;
		/* the stream stays too, but the references went with the decoder: gdi asks the server for a
		 * key frame (gfx_key.h) */
		if (vrc == AV1_VT_LOST)
		{
			av1->waitKey = true;
			av1->askKey = keyFrame; /* gdi takes a key frame for the answer, not for a question */
			av1->lastDecode.fellBack = TRUE;
			return -1;
		}

		/* The next decoder of the order takes the rest of this stream (until the next reset):
		 * with this temporal unit when it starts the stream (no frame of it was decoded), else
		 * from the next key frame, as it has none of the references. */
		char why[64] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(why, sizeof(why), "decode %s (%" PRId32 ")",
		                (vrc == AV1_VT_UNSUPPORTED) ? "unsupported" : "error", vrc);
		if (!av1_backend_failed(av1, keyFrame || (vrc == AV1_VT_UNSUPPORTED), why))
			return (vrc == AV1_VT_UNSUPPORTED) ? -1 : vrc;
	}
#endif

#if defined(WITH_AV1_D3D11VA)
	if (av1->d3d11va && av1->d3d11vaStream)
	{
		av1->lastDecode.backend = "D3D11VA";
		AV1_D3D11VA_PICTURE pic = WINPR_C_ARRAY_INIT;
		const INT32 drc = av1_d3d11va_decode(av1->d3d11va, pSrcData, SrcSize, &pic);
		if (drc != AV1_D3D11VA_UNSUPPORTED)
		{
			/* the GPU has the stream, whatever became of this decode */
			av1->lastDecode.hardware = FREERDP_DECODE_HARDWARE_YES;
		}
		if (drc == TRUE)
		{
			av1->lastDecode.bitDepth = pic.bitDepth;
			const INT32 crc =
			    (pic.bitDepth > 8)
			        ? av1_convert_planar16(av1, FALSE, pic.planes, pic.strides, pic.sampleBits,
			                               pic.width, pic.height, pDstData, DstFormat, nDstStep,
			                               nDstWidth, nDstHeight, regionRects, numRegionRect)
			        : av1_convert_planar(av1, FALSE, pic.planes, pic.strides, pic.width, pic.height,
			                             pDstData, DstFormat, nDstStep, nDstWidth, nDstHeight,
			                             regionRects, numRegionRect);
			if (crc >= 0)
				av1->lastDecode.status = FREERDP_DECODE_PICTURE;
			return crc;
		}
		if (drc == FALSE)
		{
			av1->lastDecode.status = FREERDP_DECODE_NO_PICTURE;
			return TRUE;
		}
		/* bad input: refused, the stream stays with the GPU */
		if (drc == AV1_D3D11VA_INVALID)
			return -1;

		/* The next decoder of the order takes the rest of this stream (until the next reset):
		 * with this temporal unit when it starts the stream (no frame of it was decoded), else
		 * from the next key frame, as it has none of the references. */
		char why[64] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(why, sizeof(why), "decode %s (%" PRId32 ")",
		                (drc == AV1_D3D11VA_UNSUPPORTED) ? "unsupported" : "error", drc);
		if (!av1_backend_failed(av1, keyFrame || (drc == AV1_D3D11VA_UNSUPPORTED), why))
			return (drc == AV1_D3D11VA_UNSUPPORTED) ? -1 : drc;
	}
#endif

#if defined(WITH_AV1_VAAPI_DECODE)
	if (av1->vaapi && av1->vaapiStream)
	{
		av1->lastDecode.backend = "VA-API";
		AV1_VAAPI_PICTURE pic = WINPR_C_ARRAY_INIT;
		const INT32 drc = av1_vaapi_decode(av1->vaapi, pSrcData, SrcSize, &pic);
		if (drc != AV1_VAAPI_UNSUPPORTED)
		{
			/* the GPU has the stream, whatever became of this decode */
			av1->lastDecode.hardware = FREERDP_DECODE_HARDWARE_YES;
		}
		if (drc == TRUE)
		{
			const INT32 crc = av1_convert_planar(av1, FALSE, pic.planes, pic.strides, pic.width,
			                                     pic.height, pDstData, DstFormat, nDstStep,
			                                     nDstWidth, nDstHeight, regionRects, numRegionRect);
			if (crc >= 0)
				av1->lastDecode.status = FREERDP_DECODE_PICTURE;
			return crc;
		}
		if (drc == FALSE)
		{
			av1->lastDecode.status = FREERDP_DECODE_NO_PICTURE;
			return TRUE;
		}
		/* bad input: refused, the stream stays with the GPU */
		if (drc == AV1_VAAPI_INVALID)
			return -1;

		/* The next decoder of the order takes the rest of this stream (until the next reset):
		 * with this temporal unit when it starts the stream (no frame of it was decoded), else
		 * from the next key frame, as it has none of the references. */
		char why[64] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(why, sizeof(why), "decode %s (%" PRId32 ")",
		                (drc == AV1_VAAPI_UNSUPPORTED) ? "unsupported" : "error", drc);
		if (!av1_backend_failed(av1, keyFrame || (drc == AV1_VAAPI_UNSUPPORTED), why))
			return (drc == AV1_VAAPI_UNSUPPORTED) ? -1 : drc;
	}
#endif

#if defined(WITH_AV1_WEBCODECS)
	if ((av1->webcodecs > 0) && av1->wcStream)
	{
		const INT32 wrc = av1_wc_decode(av1->webcodecs, pSrcData, SrcSize, pDstData, DstFormat,
		                                nDstStep, nDstWidth, nDstHeight);
		if (wrc >= 0)
		{
			av1->lastDecode.hardware = FREERDP_DECODE_HARDWARE_UNKNOWN;
			av1->lastDecode.backend = "WebCodecs";
			av1->lastDecode.status = (wrc > 0) ? FREERDP_DECODE_PICTURE : FREERDP_DECODE_NO_PICTURE;
			return TRUE;
		}
		/* the next decoder of the order for the rest of the session, from this temporal unit */
		if (!av1_backend_failed(av1, TRUE,
		                        (wrc == AV1_WC_UNSUPPORTED) ? "surface format" : "decode error"))
		{
			av1_wc_close(av1->webcodecs);
			av1->webcodecs = 0;
			return -1;
		}
		if (wrc == AV1_WC_UNSUPPORTED)
			WLog_Print(av1->log, WLOG_DEBUG, "surface format needs dav1d instead of WebCodecs");
		else
			WLog_Print(av1->log, WLOG_WARN,
			           "WebCodecs AV1 decode failed (%" PRId32 "), using dav1d", wrc);
		av1_wc_close(av1->webcodecs);
		av1->webcodecs = 0;
	}
#endif

#if defined(WITH_DAV1D)
	/* dav1d holds on to its input beyond this call (the OBUs behind a picture that was refused,
	 * the tile groups of a frame that is not complete yet), but pSrcData is owned by the caller
	 * and only valid until we return: the decoder gets its own, reference counted copy. */
	BOOL picture = FALSE;
	Dav1dData data = WINPR_C_ARRAY_INIT;
	uint8_t* copy = dav1d_data_create(&data, SrcSize);
	if (!copy)
	{
		WLog_Print(av1->log, WLOG_WARN, "dav1d_data_create: %" PRIu32 " bytes failed", SrcSize);
		return -1;
	}
	if (SrcSize > 0)
		memcpy(copy, pSrcData, SrcSize);

	while (data.sz > 0)
	{
		const int src = dav1d_send_data(av1->dav1d, &data);
		if ((src < 0) && (src != DAV1D_ERR(EAGAIN)))
		{
			WLog_Print(av1->log, WLOG_WARN, "dav1d_send_data: %d", src);
			dav1d_data_unref(&data);
			return -1;
		}

		const INT32 rc = av1_dav1d_drain_one(av1, pDstData, DstFormat, nDstStep, nDstWidth,
		                                     nDstHeight, regionRects, numRegionRect);
		if ((rc != TRUE) && (rc != FALSE))
		{
			dav1d_data_unref(&data);
			return rc;
		}
		if (rc == TRUE)
			picture = TRUE;
	}
	dav1d_data_unref(&data);

	/* Drain any picture the decoder buffered internally before it consumed the last input. */
	for (;;)
	{
		const INT32 rc = av1_dav1d_drain_one(av1, pDstData, DstFormat, nDstStep, nDstWidth,
		                                     nDstHeight, regionRects, numRegionRect);
		if (rc == FALSE)
			break;
		if (rc != TRUE)
			return rc;
		picture = TRUE;
	}

	av1->lastDecode.status = picture ? FREERDP_DECODE_PICTURE : FREERDP_DECODE_NO_PICTURE;
	return TRUE;
#elif defined(WITH_LIBAOM)
	BOOL picture = FALSE;
	const aom_codec_err_t rc = aom_codec_decode(&av1->ctx, pSrcData, SrcSize, nullptr);
	if (rc != AOM_CODEC_OK)
	{
		WLog_Print(av1->log, WLOG_WARN, "aom_codec_decode: %s", aom_codec_err_to_string(rc));
		return -1;
	}

	aom_image_t* img = nullptr;
	aom_codec_iter_t iter = nullptr;
	while ((img = aom_codec_get_frame(&av1->ctx, &iter)) != nullptr)
	{
		/* The decoded frame may be smaller than the destination surface, so
		 * bound the converted region to it. Otherwise the colour conversion
		 * reads past the decoded image planes. */
		const UINT32 nWidth = (img->d_w < nDstWidth) ? img->d_w : nDstWidth;
		const UINT32 nHeight = (img->d_h < nDstHeight) ? img->d_h : nDstHeight;
		const prim_size_t roi = { .width = nWidth, .height = nHeight };

		if (!areRectsValid(av1->log, roi.width, roi.height, regionRects, numRegionRect))
			return -2;

		pstatus_t rec = -1;
#if defined(WITH_LIBYUV)
		/* J420ToARGB()/J444ToARGB() always write pDstData as packed BGRA8888 regardless of
		 * DstFormat, so the fast path only applies for that layout; anything else must go
		 * through the format-aware primitives conversion below. */
		if ((DstFormat == PIXEL_FORMAT_BGRA32) || (DstFormat == PIXEL_FORMAT_BGRX32))
		{
			switch (img->fmt)
			{
				case AOM_IMG_FMT_I420:
					rec = J420ToARGB(img->planes[0], img->stride[0], img->planes[1], img->stride[1],
					                 img->planes[2], img->stride[2], pDstData, nDstStep, nWidth,
					                 nHeight);
					break;
				case AOM_IMG_FMT_I444:
					rec = J444ToARGB(img->planes[0], img->stride[0], img->planes[1], img->stride[1],
					                 img->planes[2], img->stride[2], pDstData, nDstStep, nWidth,
					                 nHeight);
					break;
				default:
					WLog_Print(av1->log, WLOG_ERROR, "img->fmt %d not supported", img->fmt);
					return -1;
			}
		}
		else
#endif
		{
			const BYTE* pSrc[] = { img->planes[0], img->planes[1], img->planes[2] };
			const UINT32 strides[] = { img->stride[0], img->stride[1], img->stride[2] };

			primitives_t* primitives = primitives_get();
			if (!primitives)
			{
				WLog_Print(av1->log, WLOG_ERROR, "primitives_get(): nullptr");
				return FALSE;
			}

			switch (img->fmt)
			{
				case AOM_IMG_FMT_I420:
					rec = primitives->YUV420ToRGB_8u_P3AC4R(pSrc, strides, pDstData, nDstStep,
					                                        DstFormat, &roi);
					break;
				case AOM_IMG_FMT_I444:
					rec = primitives->I444ToRGB_8u(pSrc, strides, pDstData, nDstStep, DstFormat,
					                               &roi);
					break;
				default:
					WLog_Print(av1->log, WLOG_ERROR, "img->fmt %d not supported", img->fmt);
					return -1;
			}
		}
		if (rec != 0)
		{
			WLog_Print(av1->log, WLOG_ERROR, "RGB to YUV conversion failed: %d", rec);
			return -1;
		}
		picture = TRUE;
	}

	av1->lastDecode.status = picture ? FREERDP_DECODE_PICTURE : FREERDP_DECODE_NO_PICTURE;
	return TRUE;
#else
	return -1; /* no software decoder to go on with */
#endif
}

BOOL freerdp_av1_context_reset(FREERDP_AV1_CONTEXT* av1, UINT32 width, UINT32 height)
{
	if (av1->encoder)
	{
#if defined(WITH_LIBAOM)
		av1->ecfg.g_w = width;
		av1->ecfg.g_h = height;

		if (av1->initialized)
		{
			const aom_codec_err_t rc = aom_codec_destroy(&av1->ctx);
			av1->initialized = false;
			if (rc != AOM_CODEC_OK)
			{
				WLog_Print(av1->log, WLOG_WARN, "aom_codec_destroy: %s",
				           aom_codec_err_to_string(rc));
				return FALSE;
			}
		}

		/* 10-bit: libaom's high bit depth path takes 16-bit samples (AOM_IMG_FMT_I42016) */
		const BOOL ten = av1->bitDepth > 8;
		av1->ecfg.g_bit_depth = ten ? AOM_BITS_10 : AOM_BITS_8;
		av1->ecfg.g_input_bit_depth = ten ? 10 : 8;
		av1->flags = ten ? (av1->flags | AOM_CODEC_USE_HIGHBITDEPTH)
		                 : (av1->flags & ~(aom_codec_flags_t)AOM_CODEC_USE_HIGHBITDEPTH);
		const aom_codec_err_t rc =
		    aom_codec_enc_init(&av1->ctx, av1->iface, &av1->ecfg, av1->flags);
		if (rc != AOM_CODEC_OK)
		{
			WLog_Print(av1->log, WLOG_WARN, "aom_codec_enc_init: %s", aom_codec_err_to_string(rc));
			return FALSE;
		}

		av1->pts = 0;
		av1->lastFrameNS = 0;
		av1->eflags = 0; // AOM_EFLAG_FORCE_KF;
		av1->initialized = true;
		av1->fullFrameNext = true;

		if (!av1_aom_apply_controls(av1))
			return FALSE;

#if defined(WITH_AV1_MF)
		av1_mf_start(av1, width, height);
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
		av1_vaapi_enc_start(av1, width, height);
#endif

		static const char* const modes[] = { "vbr", "cbr", "cq", "q" };
		const UINT32 mode = (UINT32)av1->ecfg.rc_end_usage;
		WLog_Print(av1->log, WLOG_DEBUG,
		           "AV1 encoder %" PRIu32 "x%" PRIu32 ": %s, cq-level %" PRIu32 ", %" PRIu32
		           " kbit/s, cpu-used %" PRIu32 ", %u thread(s), %u tile column(s)",
		           width, height, (mode < ARRAYSIZE(modes)) ? modes[mode] : "?", av1->cqLevel,
		           av1->ecfg.rc_target_bitrate, av1->speed, av1->ecfg.g_threads,
		           1u << av1->tileColumns);
#else
		WLog_Print(av1->log, WLOG_ERROR,
		           "AV1 encoder requires libaom, recompile with '-DWITH_AOM=ON'");
		return FALSE;
#endif
	}
	else
	{
		/* the decoder choice is made again at the stream's first key frame (decode_order.c
		 * names the decoder once, at its first picture) */
		av1->chosen = false;
		av1->waitKey = false;
		av1->askKey = false;
#if defined(WITH_AV1_VIDEOTOOLBOX)
		if (av1->backend == FREERDP_AV1_BACKEND_SOFTWARE)
		{
			/* the software decoder is always there with VideoToolbox, but on iOS (CMake) */
			av1_vt_free(av1->vt);
			av1->vt = nullptr;
			if (!av1->backendLogged)
				WLog_Print(av1->log, WLOG_DEBUG, "AV1 decoder: software (/codec-first:software)");
			av1->backendLogged = true;
		}
		else if (!av1->vt)
		{
			av1->vt = av1_vt_new(av1->log);
			WLog_Print(av1->log, WLOG_DEBUG, "AV1 decoder: %s",
			           av1->vt
			               ? (AV1_SOFTWARE_DECODER ? "VideoToolbox (hardware), software as fallback"
			                                       : "VideoToolbox (hardware)")
			               : (AV1_SOFTWARE_DECODER ? "software (no VideoToolbox AV1 decoder)"
			                                       : "none (no VideoToolbox AV1 decoder)"));
			av1->backendLogged = true;
		}
		else
			av1_vt_reset(av1->vt);
		av1->vtStream = (av1->vt != nullptr);
#endif
#if defined(WITH_AV1_D3D11VA)
		if (av1->backend == FREERDP_AV1_BACKEND_SOFTWARE)
		{
			/* the software decoder is always there with D3D11VA (CMake: dav1d) */
			av1_d3d11va_free(av1->d3d11va);
			av1->d3d11va = nullptr;
			if (!av1->backendLogged)
				WLog_Print(av1->log, WLOG_DEBUG,
				           "AV1 decoder: " AV1_SOFTWARE_DECODER
				           " (software; /codec-first:software)");
			av1->backendLogged = true;
		}
		else if (!av1->d3d11va)
		{
			/* the devices of /codec-first in order, or the first with an AV1 decoder */
			const size_t tries = av1->nDevices ? av1->nDevices : 1;
			for (size_t x = 0; (x < tries) && !av1->d3d11va; x++)
				av1->d3d11va = av1_d3d11va_new(av1->log, av1->nDevices ? av1->devices[x]
				                                                       : AV1_D3D11VA_ANY_ADAPTER);
			if (av1->d3d11va)
				WLog_Print(av1->log, WLOG_DEBUG,
				           "AV1 decoder: D3D11VA %" PRId32 " %s (hardware), " AV1_SOFTWARE_DECODER
				           " as fallback",
				           av1_d3d11va_device(av1->d3d11va),
				           av1_d3d11va_adapter_name(av1->d3d11va));
			else if (av1->nDevices)
				WLog_Print(av1->log, WLOG_WARN,
				           "AV1 decoder: " AV1_SOFTWARE_DECODER
				           " (software; no device of /codec-first, /codec-list lists them)");
			else
				WLog_Print(av1->log, WLOG_DEBUG,
				           "AV1 decoder: " AV1_SOFTWARE_DECODER
				           " (software, no GPU with a D3D11VA AV1 decoder)");
			av1->backendLogged = true;
		}
		else
			av1_d3d11va_reset(av1->d3d11va);
		av1->d3d11vaStream = (av1->d3d11va != nullptr);
#endif
#if defined(WITH_AV1_VAAPI_DECODE)
		if (av1->backend == FREERDP_AV1_BACKEND_SOFTWARE)
		{
			/* the software decoder is always there with VA-API (CMake: dav1d) */
			av1_vaapi_free(av1->vaapi);
			av1->vaapi = nullptr;
			if (!av1->backendLogged)
				WLog_Print(av1->log, WLOG_DEBUG,
				           "AV1 decoder: " AV1_SOFTWARE_DECODER
				           " (software; /codec-first:software)");
			av1->backendLogged = true;
		}
		else if (!av1->vaapi)
		{
			/* the devices of /codec-first in order, or the first with an AV1 decoder */
			const size_t tries = av1->nDevices ? av1->nDevices : 1;
			for (size_t x = 0; (x < tries) && !av1->vaapi; x++)
				av1->vaapi =
				    av1_vaapi_new(av1->log, av1->nDevices ? av1->devices[x] : AV1_VAAPI_ANY_DEVICE);
			if (av1->vaapi)
				WLog_Print(av1->log, WLOG_DEBUG,
				           "AV1 decoder: VA-API %" PRId32 " %s (hardware), " AV1_SOFTWARE_DECODER
				           " as fallback",
				           av1_vaapi_device(av1->vaapi), av1_vaapi_name(av1->vaapi));
			else if (av1->nDevices)
				WLog_Print(av1->log, WLOG_WARN,
				           "AV1 decoder: " AV1_SOFTWARE_DECODER
				           " (software; no device of /codec-first, /codec-list lists them)");
			else
				WLog_Print(av1->log, WLOG_DEBUG,
				           "AV1 decoder: " AV1_SOFTWARE_DECODER
				           " (software, no GPU with a VA-API AV1 decoder)");
			av1->backendLogged = true;
		}
		else
			av1_vaapi_reset(av1->vaapi);
		av1->vaapiStream = (av1->vaapi != nullptr);
#endif
#if defined(WITH_AV1_WEBCODECS)
		if (av1->webcodecs == 0)
		{
			av1->webcodecs = av1_wc_open();
			WLog_Print(av1->log, WLOG_DEBUG, "AV1 decoder: %s",
			           av1->webcodecs > 0 ? "WebCodecs (browser), dav1d as fallback" : "dav1d");
		}
#endif
#if defined(WITH_DAV1D)
		if (av1->initialized)
		{
			dav1d_close(&av1->dav1d);
			av1->initialized = false;
		}

		Dav1dSettings settings = WINPR_C_ARRAY_INIT;
		dav1d_default_settings(&settings);
		/* Single-threaded: freerdp_av1_decompress() needs its picture back synchronously,
		 * not held back by frame-parallel decoding. */
		settings.n_threads = 1;
		settings.max_frame_delay = 1;

		const int rc = dav1d_open(&av1->dav1d, &settings);
		if (rc < 0)
		{
			WLog_Print(av1->log, WLOG_WARN, "dav1d_open: %d", rc);
			return FALSE;
		}
		av1->initialized = true;
#elif defined(WITH_LIBAOM)
		av1->dcfg.w = width;
		av1->dcfg.h = height;
		av1->dcfg.allow_lowbitdepth = 1;
		const aom_codec_err_t rc =
		    aom_codec_dec_init(&av1->ctx, av1->iface, &av1->dcfg, av1->flags);
		if (rc != AOM_CODEC_OK)
		{
			WLog_Print(av1->log, WLOG_WARN, "aom_codec_dec_init: %s", aom_codec_err_to_string(rc));
			return FALSE;
		}
		av1->initialized = true;
#elif defined(WITH_AV1_VIDEOTOOLBOX)
		if (!av1->vt)
		{
			/* not offered to the server then: only every surface's context says it */
			WLog_Print(av1->log, WLOG_DEBUG, "no AV1 decoder: this device has none in hardware");
			return FALSE;
		}
#else
		WLog_Print(av1->log, WLOG_WARN,
		           "This build does not support AV1 decoding. Recompile with '-DWITH_DAV1D=ON' "
		           "or '-DWITH_AOM=ON'");
		return FALSE;
#endif
	}

	av1->yuvWidth = width;
	av1->yuvStride[0] = width;

	const size_t pad = av1->yuvStride[0] % 16;
	if (pad != 0)
		av1->yuvStride[0] += 16 - pad;
	av1->yuvStride[0] *= 3;
	av1->yuvStride[1] = width;
	av1->yuvStride[2] = width;
#if defined(WITH_LIBAOM)
	/* 10-bit: two bytes a sample, a whole chroma row of 4:4:4 too (the luma stride has room) */
	if (av1->encoder && (av1->bitDepth > 8))
	{
		av1->yuvStride[1] = 2 * width + 2;
		av1->yuvStride[2] = 2 * width + 2;
	}
#endif

	av1->yuvHeight = height;
	winpr_aligned_free(av1->yuvdata[0]);
	winpr_aligned_free(av1->yuvdata[1]);
	winpr_aligned_free(av1->yuvdata[2]);
	av1->yuvdata[0] = winpr_aligned_malloc(1ull * av1->yuvStride[0] * av1->yuvHeight, 64);
	av1->yuvdata[1] = winpr_aligned_malloc(1ull * av1->yuvStride[1] * av1->yuvHeight, 64);
	av1->yuvdata[2] = winpr_aligned_malloc(1ull * av1->yuvStride[2] * av1->yuvHeight, 64);
	return av1->yuvdata[0] != nullptr;
}

void freerdp_av1_context_free(FREERDP_AV1_CONTEXT* av1)
{
	if (!av1)
		return;
#if defined(FREERDP_YUV_SWSCALE)
	yuv_swscale_free(av1->sws);
#endif

#if defined(WITH_AV1_FFMPEG)
	av1_ffmpeg_free(av1->ff);
#endif

	if (av1->initialized)
	{
		if (av1->encoder)
		{
#if defined(WITH_LIBAOM)
			av1_aom_destroy(av1);
#endif
		}
		else
		{
#if defined(WITH_DAV1D)
			dav1d_close(&av1->dav1d);
#elif defined(WITH_LIBAOM)
			av1_aom_destroy(av1);
#endif
		}
	}
#if defined(WITH_AV1_MF)
	av1_mf_free(av1->mf);
#endif
#if defined(WITH_AV1_D3D12VA)
	av1_d3d12va_free(av1->d3d12);
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
	av1_vaapi_enc_free(av1->vaapiEnc);
#endif
#if defined(WITH_AV1_WEBCODECS)
	av1_wc_close(av1->webcodecs);
#endif
#if defined(WITH_AV1_VIDEOTOOLBOX)
	av1_vt_free(av1->vt);
#endif
#if defined(WITH_AV1_D3D11VA)
	av1_d3d11va_free(av1->d3d11va);
#endif
#if defined(WITH_AV1_VAAPI_DECODE)
	av1_vaapi_free(av1->vaapi);
#endif
	freerdp_decode_choice_free(av1->choice);
	winpr_aligned_free(av1->yuvdata[0]);
	winpr_aligned_free(av1->yuvdata[1]);
	winpr_aligned_free(av1->yuvdata[2]);
	free(av1);
}

FREERDP_AV1_CONTEXT* freerdp_av1_context_new(BOOL Compressor)
{
	FREERDP_AV1_CONTEXT* ctx = calloc(1, sizeof(FREERDP_AV1_CONTEXT));
	if (!ctx)
		return nullptr;
	ctx->encoder = Compressor;
	ctx->depth = 8;
	ctx->log = WLog_Get(TAG);
	if (!ctx->log)
		goto fail;

	if (Compressor)
	{
#if defined(WITH_LIBAOM)
		ctx->iface = aom_codec_av1_cx();
		if (!ctx->iface)
		{
			WLog_Print(ctx->log, WLOG_ERROR, "aom_codec_av1_cx() nullptr");
			goto fail;
		}

		const aom_codec_err_t rc =
		    aom_codec_enc_config_default(ctx->iface, &ctx->ecfg, AOM_USAGE_REALTIME);
		if (rc != AOM_CODEC_OK)
		{
			WLog_Print(ctx->log, WLOG_ERROR, "aom_codec_enc_config_default() %s",
			           aom_codec_err_to_string(rc));
			goto fail;
		}
		ctx->ecfg.g_threads = av1_aom_threads();
		ctx->ecfg.g_timebase.num = 1;
		ctx->ecfg.g_timebase.den = AV1_AOM_TIMEBASE;
		ctx->speed = AV1_AOM_RT_SPEED;
		ctx->bitDepth = 8;
#else
		WLog_Print(ctx->log, WLOG_ERROR,
		           "AV1 encoder requires libaom, recompile with '-DWITH_AOM=ON'");
		goto fail;
#endif
	}
#if defined(WITH_LIBAOM) && !defined(WITH_DAV1D)
	else
	{
		ctx->iface = aom_codec_av1_dx();
		if (!ctx->iface)
		{
			WLog_Print(ctx->log, WLOG_ERROR, "aom_codec_av1_dx() nullptr");
			goto fail;
		}
	}
#endif

	return ctx;

fail:
	freerdp_av1_context_free(ctx);
	return nullptr;
}
#else

struct S_FREERDP_AV1_CONTEXT
{
	BOOL Compressor;
	wLog* log;
};

BOOL freerdp_av1_context_set_option(WINPR_ATTR_UNUSED FREERDP_AV1_CONTEXT* av1,
                                    WINPR_ATTR_UNUSED FREERDP_AV1_CONTEXT_OPTION option,
                                    WINPR_ATTR_UNUSED UINT32 value)
{
	return FALSE;
}

UINT32 freerdp_av1_context_get_option(WINPR_ATTR_UNUSED FREERDP_AV1_CONTEXT* av1,
                                      WINPR_ATTR_UNUSED FREERDP_AV1_CONTEXT_OPTION option)
{
	return 0;
}

BOOL freerdp_av1_context_get_encode_info(WINPR_ATTR_UNUSED const FREERDP_AV1_CONTEXT* av1,
                                         WINPR_ATTR_UNUSED FREERDP_ENCODE_INFO* info)
{
	return FALSE;
}

INT32 freerdp_av1_compress(WINPR_ATTR_UNUSED FREERDP_AV1_CONTEXT* av1,
                           WINPR_ATTR_UNUSED const BYTE* pSrcData,
                           WINPR_ATTR_UNUSED DWORD SrcFormat, WINPR_ATTR_UNUSED UINT32 nSrcStep,
                           WINPR_ATTR_UNUSED UINT32 nSrcWidth, WINPR_ATTR_UNUSED UINT32 nSrcHeight,
                           WINPR_ATTR_UNUSED const RECTANGLE_16* regionRect,
                           WINPR_ATTR_UNUSED BYTE** ppDstData, WINPR_ATTR_UNUSED UINT32* pDstSize,
                           WINPR_ATTR_UNUSED RDPGFX_H264_METABLOCK* meta)
{
	WINPR_ASSERT(av1);
	WLog_Print(av1->log, WLOG_ERROR,
	           "This build does not support AV1 codec. Recompile with '-DWITH_AOM=ON' or "
	           "'-DWITH_DAV1D=ON'");
	return -1;
}

size_t freerdp_av1_decoder_probe_all(WINPR_ATTR_UNUSED UINT32 chroma,
                                     WINPR_ATTR_UNUSED FREERDP_DECODE_PROBE_RESULT* results,
                                     WINPR_ATTR_UNUSED size_t max)
{
	return 0;
}

size_t freerdp_av1_decoder_probe_depth(WINPR_ATTR_UNUSED UINT32 chroma,
                                       WINPR_ATTR_UNUSED UINT32 bitDepth,
                                       WINPR_ATTR_UNUSED FREERDP_DECODE_PROBE_RESULT* results,
                                       WINPR_ATTR_UNUSED size_t max)
{
	return 0;
}

INT32 freerdp_av1_decompress(WINPR_ATTR_UNUSED FREERDP_AV1_CONTEXT* av1,
                             WINPR_ATTR_UNUSED const BYTE* pSrcData,
                             WINPR_ATTR_UNUSED UINT32 SrcSize, WINPR_ATTR_UNUSED BYTE* pDstData,
                             WINPR_ATTR_UNUSED DWORD DstFormat, WINPR_ATTR_UNUSED UINT32 nDstStep,
                             WINPR_ATTR_UNUSED UINT32 nDstWidth,
                             WINPR_ATTR_UNUSED UINT32 nDstHeight,
                             WINPR_ATTR_UNUSED const RECTANGLE_16* regionRects,
                             WINPR_ATTR_UNUSED UINT32 numRegionRect)
{
	WINPR_ASSERT(av1);
	WLog_Print(av1->log, WLOG_ERROR,
	           "This build does not support AV1 codec. Recompile with '-DWITH_AOM=ON' or "
	           "'-DWITH_DAV1D=ON'");
	return -1;
}

BOOL freerdp_av1_context_reset(WINPR_ATTR_UNUSED FREERDP_AV1_CONTEXT* av1,
                               WINPR_ATTR_UNUSED UINT32 width, WINPR_ATTR_UNUSED UINT32 height)
{
	WINPR_ASSERT(av1);
	WLog_Print(av1->log, WLOG_WARN,
	           "This build does not support AV1 codec. Recompile with '-DWITH_AOM=ON' or "
	           "'-DWITH_DAV1D=ON'");
	return FALSE;
}

void freerdp_av1_context_free(WINPR_ATTR_UNUSED FREERDP_AV1_CONTEXT* av1)
{
	free(av1);
}

FREERDP_AV1_CONTEXT* freerdp_av1_context_new(BOOL Compressor)
{
	FREERDP_AV1_CONTEXT* ctx = calloc(1, sizeof(FREERDP_AV1_CONTEXT));
	if (!ctx)
		return nullptr;
	ctx->Compressor = Compressor;
	ctx->log = WLog_Get(TAG);
	return ctx;
}
#endif

/* ---- /codec-first and /codec-list, the same on the client and the shadow server ---- */

/* "hardware", "hardware:<id>[,<id>...]" or "software" */
static BOOL codec_first_parse(const char* value, UINT32* backend, INT32* devices, size_t* nDevices)
{
	*nDevices = 0;
	if (!value || (_stricmp(value, "hardware") == 0))
	{
		*backend = FREERDP_AV1_BACKEND_HARDWARE;
		return TRUE;
	}
	if (_stricmp(value, "software") == 0)
	{
		*backend = FREERDP_AV1_BACKEND_SOFTWARE;
		return TRUE;
	}
	if (_strnicmp(value, "hardware:", 9) != 0)
		return FALSE;
	const char* p = &value[9];
	for (;;)
	{
		if ((*p < '0') || (*p > '9') || (*nDevices >= FREERDP_CODEC_FIRST_MAX_DEVICES))
			return FALSE;
		errno = 0;
		char* end = nullptr;
		const unsigned long id = strtoul(p, &end, 10);
		if ((errno != 0) || !end || (id > 255))
			return FALSE;
		devices[(*nDevices)++] = (INT32)id;
		if (*end == '\0')
			break;
		if (*end != ',')
			return FALSE;
		p = end + 1;
	}
	*backend = FREERDP_AV1_BACKEND_HARDWARE;
	return TRUE;
}

BOOL freerdp_codec_first_valid(const char* value)
{
	UINT32 backend = 0;
	INT32 devices[FREERDP_CODEC_FIRST_MAX_DEVICES] = WINPR_C_ARRAY_INIT;
	size_t n = 0;
	return value && codec_first_parse(value, &backend, devices, &n);
}

BOOL freerdp_av1_context_set_codec_first(FREERDP_AV1_CONTEXT* av1, const char* value)
{
	if (!av1)
		return FALSE;
	UINT32 backend = 0;
	INT32 devices[FREERDP_CODEC_FIRST_MAX_DEVICES] = WINPR_C_ARRAY_INIT;
	size_t n = 0;
	if (!codec_first_parse(value, &backend, devices, &n))
		return FALSE;
	if (!freerdp_av1_context_set_option(av1, FREERDP_AV1_CONTEXT_OPTION_BACKEND, backend))
		return FALSE;
#if defined(WITH_LIBAOM) || defined(WITH_DAV1D)
	memcpy(av1->devices, devices, sizeof(av1->devices));
	av1->nDevices = n;
#endif
	return TRUE;
}

void freerdp_av1_hardware_list_free(char** list, size_t count)
{
	if (!list)
		return;
	for (size_t x = 0; x < count; x++)
		free(list[x]);
	free((void*)list);
}

char** freerdp_av1_hardware_list(BOOL encoder, size_t* count)
{
	if (!count)
		return nullptr;
	*count = 0;
	char names[16][256] = WINPR_C_ARRAY_INIT;
	size_t n = 0;
	const char* api = "";
#if defined(WITH_AV1_MF)
	if (encoder)
	{
		n = av1_mf_list(names, ARRAYSIZE(names));
		api = "Media Foundation";
	}
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
	if (encoder)
	{
		n = av1_vaapi_enc_list(names, ARRAYSIZE(names));
		api = "VA-API";
	}
#endif
#if defined(WITH_AV1_VIDEOTOOLBOX)
	if (!encoder)
	{
		n = av1_vt_list(names, ARRAYSIZE(names));
		api = "VideoToolbox";
	}
#endif
#if defined(WITH_AV1_D3D11VA)
	if (!encoder)
	{
		n = av1_d3d11va_list(names, ARRAYSIZE(names));
		api = "D3D11VA";
	}
#endif
#if defined(WITH_AV1_VAAPI_DECODE)
	if (!encoder)
	{
		n = av1_vaapi_list(names, ARRAYSIZE(names));
		api = "VA-API";
	}
#endif
	char** list = calloc(n + 1, sizeof(char*));
	if (!list)
		return nullptr;
	for (size_t x = 0; x < n; x++)
	{
		size_t len = 0;
		if (winpr_asprintf(&list[x], &len, "%" PRIuz " %s %s (AV1 4:2:0 %s)", x, api, names[x],
		                   encoder ? "encode" : "decode") < 0)
		{
			freerdp_av1_hardware_list_free(list, x);
			return nullptr;
		}
	}
	*count = n;
	return list;
}

/* /codec-list: one AV1 GPU encoder about one form, by the conditions a session's start uses
 * (av1_mf_start, av1_vaapi_enc_start): VA-API's render node first (no GPU, whatever the form),
 * then 4:2:0 8-bit only, the quality floor, then a device */
BOOL av1_encoder_probe_backend(const char* backend, UINT32 chroma, UINT32 bitDepth, BOOL* takes,
                               char* text, size_t size)
{
	WINPR_ASSERT(backend);
	WINPR_ASSERT(takes);
	WINPR_ASSERT(text);
	*takes = FALSE;
	text[0] = '\0';
	const char* floorName = nullptr;
	BOOL built = FALSE;
#if defined(WITH_AV1_D3D12VA)
	if (_stricmp(backend, "D3D12VA") == 0)
	{
		built = TRUE;
		floorName = "D3D12VA";
	}
#endif
#if defined(WITH_AV1_MF)
	if (_stricmp(backend, "MediaFoundation-hardware") == 0)
	{
		built = TRUE;
		floorName = "Media Foundation";
	}
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
	if (_stricmp(backend, "VA-API") == 0)
	{
		built = TRUE;
		floorName = "VA-API";
	}
#endif
	if (!built)
		return FALSE;
#if defined(WITH_AV1_VAAPI_ENCODE)
	if ((_stricmp(backend, "VA-API") == 0) && !freerdp_render_node_present(text, size))
		return TRUE;
#endif
	if ((chroma != 420) || (bitDepth != 8))
	{
		(void)_snprintf(text, size, "4:2:0 8-bit only");
		return TRUE;
	}
	char measured[192] = WINPR_C_ARRAY_INIT;
	if (freerdp_encoder_floor_declined(FREERDP_VIDEO_CODEC_AV1, 420, 8, floorName, measured,
	                                   sizeof(measured)))
	{
		(void)_snprintf(text, size, "under the quality floor: %s", measured);
		return TRUE;
	}
#if defined(WITH_AV1_D3D12VA)
	if (_stricmp(backend, "D3D12VA") == 0)
	{
		char why[192] = WINPR_C_ARRAY_INIT;
		AV1_D3D12VA* enc =
		    av1_d3d12va_new(WLog_Get(TAG), 1920, 1080, AV1_D3D12VA_CBR, 4000, 0, why, sizeof(why));
		*takes = enc != nullptr;
		(void)_snprintf(text, size, "%s", enc ? av1_d3d12va_name(enc) : why);
		av1_d3d12va_free(enc);
		return TRUE;
	}
#endif
	char names[16][256] = WINPR_C_ARRAY_INIT;
	size_t n = 0;
#if defined(WITH_AV1_MF)
	if (_stricmp(backend, "MediaFoundation-hardware") == 0)
		n = av1_mf_list(names, ARRAYSIZE(names));
#endif
#if defined(WITH_AV1_VAAPI_ENCODE)
	if (_stricmp(backend, "VA-API") == 0)
		n = av1_vaapi_enc_list(names, ARRAYSIZE(names));
#endif
	*takes = n > 0;
	if (n > 0)
		(void)_snprintf(text, size, "%s%s", names[0], (n > 1) ? " (and more devices above)" : "");
	else
		(void)_snprintf(text, size, "no device with an AV1 encoder");
	return TRUE;
}
