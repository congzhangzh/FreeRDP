/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#include <errno.h>
#include <stdlib.h>

#include <winpr/assert.h>
#include <winpr/crypto.h>
#include <winpr/interlocked.h>
#include <winpr/sysinfo.h>

#include "shadow_abilities.h"
#include "shadow_screens.h"
#include "shadow_webtransport.h"
#include "shadow.h"

#include "shadow_encoder.h"

#include <freerdp/log.h>
#define TAG CLIENT_TAG("shadow")

/* The encoder's first rate; /framerate (rdpShadowServer::maxFrameRate) replaces the highest,
 * SHADOW_ENCODER_MAX_FPS, and the first is never above it */
#define SHADOW_ENCODER_START_FPS 16

static void shadow_encoder_reset_fps(rdpShadowEncoder* encoder)
{
	WINPR_ASSERT(encoder);

	const UINT32 maxFrameRate = encoder->server ? encoder->server->maxFrameRate : 0;
	encoder->maxFps = (maxFrameRate > 0) ? maxFrameRate : SHADOW_ENCODER_MAX_FPS;
	encoder->fps = MIN(SHADOW_ENCODER_START_FPS, encoder->maxFps);
}

UINT32 shadow_encoder_preferred_fps(rdpShadowEncoder* encoder)
{
	/* Return preferred fps calculated according to the last
	 * sent frame id and last client-acknowledged frame id.
	 */
	return encoder->fps;
}

UINT32 shadow_encoder_inflight_frames(rdpShadowEncoder* encoder)
{
	/* Return in-flight frame count.
	 * If queueDepth is SUSPEND_FRAME_ACKNOWLEDGEMENT, count = 0
	 * Otherwise, calculate count =
	 * <last sent frame id> - <last client-acknowledged frame id>
	 * Note: This function is exported so that subsystem could
	 * implement its own strategy to tune fps.
	 */
	if (encoder->queueDepth == SUSPEND_FRAME_ACKNOWLEDGEMENT)
		return 0;
	if (encoder->lastAckframeId > encoder->frameId)
		return 1;
	return encoder->frameId - encoder->lastAckframeId;
}

/* Sizes the frames in flight to the link, once a second (shadow_gfx_window_next()): it grows
 * while the window is reached and the acknowledgements come as fast as without a queue (a long
 * link: the window, not the link, holds the rate), and drops to what the link carries when they
 * come later (a slow link: more frames would only queue up). The round trip without a queue is
 * the lowest acknowledgement delay of the last one to two minutes. */
#define SHADOW_GFX_ACK_SPAN_MS 60000u
#define SHADOW_GFX_ACK_RATE_MS 1000u

void shadow_encoder_ack_delay(rdpShadowEncoder* encoder, UINT64 delayNs)
{
	WINPR_ASSERT(encoder);
	if (encoder->fixedInFlight)
		return;

	const UINT64 now = GetTickCount64();
	if (delayNs > 0)
	{
		if (now - encoder->ackDelaySpanStart >= SHADOW_GFX_ACK_SPAN_MS)
		{
			encoder->ackDelayPrevMinNs = encoder->ackDelayMinNs;
			encoder->ackDelayMinNs = 0;
			encoder->ackDelaySpanStart = now;
		}
		if ((encoder->ackDelayMinNs == 0) || (delayNs < encoder->ackDelayMinNs))
			encoder->ackDelayMinNs = delayNs;
		encoder->acksDelaySumNs += MIN(delayNs, 10000000000ull);
		encoder->acksDelays++;
	}

	encoder->acksCounted++;
	const UINT64 elapsed = now - encoder->acksSecondStart;
	if (elapsed < SHADOW_GFX_ACK_RATE_MS)
		return;

	const BOOL seen = (encoder->acksSecondStart != 0) && (elapsed < 2 * SHADOW_GFX_ACK_RATE_MS);
	const UINT64 rate = (1000ull * encoder->acksCounted) / elapsed;
	const UINT64 avg = encoder->acksDelays ? encoder->acksDelaySumNs / encoder->acksDelays : 0;
	const UINT32 peak = encoder->inFlightPeak;
	encoder->acksCounted = 0;
	encoder->acksDelaySumNs = 0;
	encoder->acksDelays = 0;
	encoder->inFlightPeak = 0;
	encoder->acksSecondStart = now;
	/* after a pause (no frames, so no acknowledgements) the second says nothing about the link */
	if (!seen)
		return;

	UINT64 base = encoder->ackDelayMinNs;
	if ((encoder->ackDelayPrevMinNs != 0) && ((base == 0) || (encoder->ackDelayPrevMinNs < base)))
		base = encoder->ackDelayPrevMinNs;
	encoder->maxInFlight = shadow_gfx_window_next(encoder->maxInFlight, peak, base, avg,
	                                              (UINT32)MIN(rate, UINT32_MAX));
}

UINT32 shadow_encoder_create_frame_id(rdpShadowEncoder* encoder)
{
	const UINT64 inFlightFrames = shadow_encoder_inflight_frames(encoder);

	/*
	 * Calculate preferred fps according to how much frames are
	 * in-progress. Note that it only works when subsystem implementation
	 * calls shadow_encoder_preferred_fps and takes the suggestion.
	 *
	 * Lower it only when the client is behind: when this frame fills the window of the GFX flow
	 * control (maxInFlight), after which new damage is held. Below that the frames in flight are
	 * the link's delay, not a slow client: one that keeps up with 60 frames per second has 3 in
	 * flight at a round trip of 40 ms, and lowering the rate at 2 held such a client to 20-26.
	 * With the limit off (0) nothing else holds the frames: lower it from 2 in flight, as before.
	 */
	const UINT64 behindAt = (encoder->maxInFlight > 2) ? (encoder->maxInFlight - 1) : 2;
	if (inFlightFrames >= behindAt)
	{
		UINT64 fps = (100 / (inFlightFrames + 1) * encoder->maxFps) / 100;
		if (fps > encoder->maxFps)
			fps = encoder->maxFps;
		encoder->fps = WINPR_ASSERTING_INT_CAST(UINT32, fps);
	}
	else
	{
		encoder->fps += 2;

		if (encoder->fps > encoder->maxFps)
			encoder->fps = encoder->maxFps;
	}

	if (encoder->fps < 1)
		encoder->fps = 1;

	const UINT32 frameId = ++encoder->frameId;
	return frameId;
}

WINPR_ATTR_NODISCARD
static int shadow_encoder_init_grid(rdpShadowEncoder* encoder)
{
	UINT32 tileSize = 0;
	UINT32 tileCount = 0;
	encoder->gridWidth = ((encoder->width + (encoder->maxTileWidth - 1)) / encoder->maxTileWidth);
	encoder->gridHeight =
	    ((encoder->height + (encoder->maxTileHeight - 1)) / encoder->maxTileHeight);
	tileSize = encoder->maxTileWidth * encoder->maxTileHeight * 4;
	tileCount = encoder->gridWidth * encoder->gridHeight;
	encoder->gridBuffer = (BYTE*)calloc(tileSize, tileCount);

	if (!encoder->gridBuffer)
		return -1;

	encoder->grid = (BYTE**)calloc(tileCount, sizeof(BYTE*));

	if (!encoder->grid)
		return -1;

	for (UINT32 i = 0; i < encoder->gridHeight; i++)
	{
		for (UINT32 j = 0; j < encoder->gridWidth; j++)
		{
			const size_t k = (1ULL * i * encoder->gridWidth) + j;
			encoder->grid[k] = &(encoder->gridBuffer[k * tileSize]);
		}
	}

	return 0;
}

static int shadow_encoder_uninit_grid(rdpShadowEncoder* encoder)
{
	if (encoder->gridBuffer)
	{
		free(encoder->gridBuffer);
		encoder->gridBuffer = nullptr;
	}

	if (encoder->grid)
	{
		free((void*)encoder->grid);
		encoder->grid = nullptr;
	}

	encoder->gridWidth = 0;
	encoder->gridHeight = 0;
	return 0;
}

WINPR_ATTR_NODISCARD
static int shadow_encoder_init_rfx(rdpShadowEncoder* encoder)
{
	if (!encoder->rfx)
		encoder->rfx = rfx_context_new_ex(
		    TRUE, freerdp_settings_get_uint32(encoder->server->settings, FreeRDP_ThreadingFlags));

	if (!encoder->rfx)
		goto fail;

	if (!rfx_context_reset(encoder->rfx, encoder->width, encoder->height))
		goto fail;

	{
		const UINT32 mode =
		    freerdp_settings_get_uint32(encoder->server->settings, FreeRDP_RemoteFxRlgrMode);
		if (!rfx_context_set_mode(encoder->rfx, WINPR_ASSERTING_INT_CAST(RLGR_MODE, mode)))
			goto fail;
	}
	rfx_context_set_pixel_format(encoder->rfx, PIXEL_FORMAT_BGRX32);
	encoder->codecs |= FREERDP_CODEC_REMOTEFX;
	return 1;
fail:
	rfx_context_free(encoder->rfx);
	encoder->rfx = nullptr;
	return -1;
}

WINPR_ATTR_NODISCARD
static int shadow_encoder_init_nsc(rdpShadowEncoder* encoder)
{
	rdpContext* context = (rdpContext*)encoder->client;
	rdpSettings* settings = context->settings;

	if (!encoder->nsc)
		encoder->nsc = nsc_context_new();

	if (!encoder->nsc)
		goto fail;

	if (!nsc_context_reset(encoder->nsc, encoder->width, encoder->height))
		goto fail;

	if (!nsc_context_set_parameters(
	        encoder->nsc, NSC_COLOR_LOSS_LEVEL,
	        freerdp_settings_get_uint32(settings, FreeRDP_NSCodecColorLossLevel)))
		goto fail;
	if (!nsc_context_set_parameters(
	        encoder->nsc, NSC_ALLOW_SUBSAMPLING,
	        freerdp_settings_get_bool(settings, FreeRDP_NSCodecAllowSubsampling) ? 1 : 0))
		goto fail;
	if (!nsc_context_set_parameters(
	        encoder->nsc, NSC_DYNAMIC_COLOR_FIDELITY,
	        !freerdp_settings_get_bool(settings, FreeRDP_NSCodecAllowDynamicColorFidelity)))
		goto fail;
	if (!nsc_context_set_parameters(encoder->nsc, NSC_COLOR_FORMAT, PIXEL_FORMAT_BGRX32))
		goto fail;
	encoder->codecs |= FREERDP_CODEC_NSCODEC;
	return 1;
fail:
	nsc_context_free(encoder->nsc);
	encoder->nsc = nullptr;
	return -1;
}

WINPR_ATTR_NODISCARD
static int shadow_encoder_init_planar(rdpShadowEncoder* encoder)
{
	DWORD planarFlags = 0;
	rdpContext* context = (rdpContext*)encoder->client;
	rdpSettings* settings = context->settings;

	if (freerdp_settings_get_bool(settings, FreeRDP_DrawAllowSkipAlpha))
		planarFlags |= PLANAR_FORMAT_HEADER_NA;

	planarFlags |= PLANAR_FORMAT_HEADER_RLE;

	if (!encoder->planar)
	{
		encoder->planar = freerdp_bitmap_planar_context_new(planarFlags, encoder->maxTileWidth,
		                                                    encoder->maxTileHeight);
	}

	if (!encoder->planar)
		goto fail;

	if (!freerdp_bitmap_planar_context_reset(encoder->planar, encoder->maxTileWidth,
	                                         encoder->maxTileHeight))
		goto fail;

	encoder->codecs |= FREERDP_CODEC_PLANAR;
	return 1;
fail:
	freerdp_bitmap_planar_context_free(encoder->planar);
	encoder->planar = nullptr;
	return -1;
}

WINPR_ATTR_NODISCARD
static int shadow_encoder_init_interleaved(rdpShadowEncoder* encoder)
{
	if (!encoder->interleaved)
		encoder->interleaved = bitmap_interleaved_context_new(TRUE);

	if (!encoder->interleaved)
		goto fail;

	if (!bitmap_interleaved_context_reset(encoder->interleaved))
		goto fail;

	encoder->codecs |= FREERDP_CODEC_INTERLEAVED;
	return 1;
fail:
	bitmap_interleaved_context_free(encoder->interleaved);
	encoder->interleaved = nullptr;
	return -1;
}

WINPR_ATTR_NODISCARD
static int shadow_encoder_init_h264(rdpShadowEncoder* encoder)
{
	if (!encoder->h264)
		encoder->h264 = h264_context_new_hw(TRUE, encoder->server->h264HwAccel);

	if (!encoder->h264)
		goto fail;

	if (!h264_context_reset(encoder->h264, encoder->width, encoder->height))
		goto fail;

	if (!h264_context_set_option(encoder->h264, H264_CONTEXT_OPTION_RATECONTROL,
	                             encoder->server->h264RateControlMode))
		goto fail;
	if (!h264_context_set_option(encoder->h264, H264_CONTEXT_OPTION_BITRATE,
	                             encoder->server->h264BitRate))
		goto fail;
	if (!h264_context_set_option(encoder->h264, H264_CONTEXT_OPTION_FRAMERATE,
	                             encoder->server->h264FrameRate))
		goto fail;
	if (!h264_context_set_option(encoder->h264, H264_CONTEXT_OPTION_QP, encoder->server->h264QP))
		goto fail;
	if (!h264_context_set_option(encoder->h264, H264_CONTEXT_OPTION_HW_ACCEL,
	                             (UINT32)encoder->server->h264HwAccel))
		goto fail;

	encoder->codecs |= FREERDP_CODEC_AVC420 | FREERDP_CODEC_AVC444;
	return 1;
fail:
	h264_context_free(encoder->h264);
	encoder->h264 = nullptr;
	return -1;
}

#if defined(WITH_GFX_AV2)
/* the AV2 forms an encoder is made for: the chroma and the bit depth */
#define SHADOW_AV2_CODECS                                                             \
	(FREERDP_CODEC_AV2_I420 | FREERDP_CODEC_AV2_I444 | FREERDP_CODEC_AV2_I420_10BIT | \
	 FREERDP_CODEC_AV2_I444_10BIT)
#endif

#if defined(WITH_GFX_AV1)
/* the AV1 forms an encoder is made for: the chroma and the bit depth */
#define SHADOW_AV1_CODECS                                                             \
	(FREERDP_CODEC_AV1_I420 | FREERDP_CODEC_AV1_I444 | FREERDP_CODEC_AV1_I420_10BIT | \
	 FREERDP_CODEC_AV1_I444_10BIT)

WINPR_ATTR_NODISCARD
static int shadow_encoder_init_av1(rdpShadowEncoder* encoder, UINT32 codecs)
{
	WINPR_ASSERT(encoder);

	UINT32 profile = 0;
	if ((codecs & (FREERDP_CODEC_AV1_I444 | FREERDP_CODEC_AV1_I444_10BIT)) != 0)
		profile = 1;
	const UINT32 bitDepth =
	    ((codecs & (FREERDP_CODEC_AV1_I420_10BIT | FREERDP_CODEC_AV1_I444_10BIT)) != 0) ? 10 : 8;

	if (!encoder->av1)
		encoder->av1 = freerdp_av1_context_new(TRUE);

	if (!encoder->av1)
		goto fail;

	if (!freerdp_av1_context_set_option(encoder->av1, FREERDP_AV1_CONTEXT_OPTION_PROFILE,
	                                    profile) ||
	    !freerdp_av1_context_set_option(encoder->av1, FREERDP_AV1_CONTEXT_OPTION_BIT_DEPTH,
	                                    bitDepth))
		goto fail;

	const rdpShadowServer* server = encoder->server;
	if (!freerdp_av1_context_set_option(encoder->av1, FREERDP_AV1_CONTEXT_OPTION_RATECONTROL,
	                                    server->AV1RateControlMode))
		goto fail;
	/* 0: constant quality, the target stays libaom's and goes unused */
	if ((server->AV1BitRate > 0) &&
	    !freerdp_av1_context_set_option(encoder->av1, FREERDP_AV1_CONTEXT_OPTION_BITRATE,
	                                    server->AV1BitRate))
		goto fail;
	if (!freerdp_av1_context_set_option(encoder->av1, FREERDP_AV1_CONTEXT_OPTION_CQ_LEVEL,
	                                    server->AV1CQLevel) ||
	    !freerdp_av1_context_set_option(encoder->av1, FREERDP_AV1_CONTEXT_OPTION_THREADS,
	                                    server->AV1Threads) ||
	    !freerdp_av1_context_set_option(encoder->av1, FREERDP_AV1_CONTEXT_OPTION_SPEED,
	                                    server->AV1Speed) ||
	    !freerdp_av1_context_set_option(encoder->av1, FREERDP_AV1_CONTEXT_OPTION_TILE_COLUMNS,
	                                    server->AV1TileColumns) ||
	    !freerdp_av1_context_set_codec_first(encoder->av1, server->CodecFirst))
		goto fail;

	/* the options first, so the encoder starts once */
	if (!freerdp_av1_context_reset(encoder->av1, encoder->width, encoder->height))
		goto fail;

	encoder->codecs &= ~(SHADOW_AV1_CODECS);
	encoder->codecs |= codecs & (SHADOW_AV1_CODECS);
	return 1;
fail:
	freerdp_av1_context_free(encoder->av1);
	encoder->av1 = nullptr;
	return -1;
}
#endif

#if defined(WITH_GFX_AV2)
WINPR_ATTR_NODISCARD
static int shadow_encoder_init_av2(rdpShadowEncoder* encoder, UINT32 codecs)
{
	WINPR_ASSERT(encoder);

	UINT32 profile = 0;
	if ((codecs & (FREERDP_CODEC_AV2_I444 | FREERDP_CODEC_AV2_I444_10BIT)) != 0)
		profile = 1;
	const UINT32 bitDepth =
	    ((codecs & (FREERDP_CODEC_AV2_I420_10BIT | FREERDP_CODEC_AV2_I444_10BIT)) != 0) ? 10 : 8;

	if (!encoder->av2)
		encoder->av2 = freerdp_av2_context_new(TRUE);

	if (!encoder->av2)
		goto fail;

	if (!freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_PROFILE,
	                                    profile) ||
	    !freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_BIT_DEPTH,
	                                    bitDepth))
		goto fail;

	const rdpShadowServer* server = encoder->server;
	/* a fixed qp is constant quality, whatever the rate control says */
	const FREERDP_AV2_RATECONTROL mode =
	    server->AV2FixedQP ? FREERDP_AV2_Q : server->AV2RateControlMode;
	if (!freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_RATECONTROL,
	                                    mode) ||
	    !freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_FIXED_QP,
	                                    server->AV2FixedQP ? 1 : 0))
		goto fail;
	/* 0: constant quality, the target stays libavm's and goes unused */
	if ((server->AV2BitRate > 0) &&
	    !freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_BITRATE,
	                                    server->AV2BitRate))
		goto fail;
	if (!freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_QP,
	                                    server->AV2QP) ||
	    !freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_THREADS,
	                                    server->AV2Threads) ||
	    !freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_SPEED,
	                                    server->AV2Speed) ||
	    !freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_TILE_COLUMNS,
	                                    server->AV2TileColumns) ||
	    !freerdp_av2_context_set_option(encoder->av2, FREERDP_AV2_CONTEXT_OPTION_DPB_SIZE,
	                                    server->AV2DpbSize))
		goto fail;

	/* the options first, so the encoder starts once */
	if (!freerdp_av2_context_reset(encoder->av2, encoder->width, encoder->height))
		goto fail;

	encoder->codecs &= ~(SHADOW_AV2_CODECS);
	encoder->codecs |= codecs & (SHADOW_AV2_CODECS);
	return 1;
fail:
	freerdp_av2_context_free(encoder->av2);
	encoder->av2 = nullptr;
	return -1;
}
#endif

#if defined(WITH_GFX_AZURE)
BOOL shadow_encoder_hevc_probe(BOOL i444, const char** backend, BOOL* hardware)
{
	WINPR_ASSERT(backend);
	WINPR_ASSERT(hardware);
	*backend = nullptr;
	*hardware = FALSE;

	FREERDP_HEVC_CONTEXT* hevc = freerdp_hevc_context_new(TRUE);
	if (!hevc)
		return FALSE;
	BOOL rc =
	    freerdp_hevc_context_set_option(hevc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE, i444 ? 1 : 0) &&
	    freerdp_hevc_context_reset(hevc, 640, 480);
	FREERDP_ENCODE_INFO info = WINPR_C_ARRAY_INIT;
	if (rc)
		rc = freerdp_hevc_context_get_encode_info(hevc, &info) && info.backend;
	if (rc)
	{
		*backend = info.backend; /* a subsystem's static name */
		*hardware = (info.hardware == FREERDP_DECODE_HARDWARE_YES);
	}
	freerdp_hevc_context_free(hevc);
	return rc;
}
#endif

#if defined(WITH_GFX_AZURE)
WINPR_ATTR_NODISCARD
static int shadow_encoder_init_hevc(rdpShadowEncoder* encoder, UINT32 codecs)
{
	WINPR_ASSERT(encoder);

	if (!encoder->hevc)
		encoder->hevc = freerdp_hevc_context_new(TRUE);

	if (!encoder->hevc)
		goto fail;

	/* the stream's chroma format follows the codec the frames are sent as: HEVC420 or HEVC444 */
	if (!freerdp_hevc_context_set_option(encoder->hevc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE,
	                                     ((codecs & FREERDP_CODEC_HEVC_I444) != 0) ? 1 : 0))
		goto fail;

	/* 10-bit to a client that decodes it (its FRDP_3 says so), unless the server sends 8-bit to
	 * everyone; 8-bit to the others, still HEVC. An encoder that cannot make the depth is an
	 * error, never another codec. */
	{
		const BOOL clientTen =
		    encoder->client && ((encoder->client->hevcFlags & RDPGFX_CAPS_FLAG_HEVC_10BIT) != 0);
		const UINT32 bitDepth = ((encoder->server->HEVCBitDepth >= 10) && clientTen) ? 10 : 8;
		if ((encoder->server->HEVCBitDepth >= 10) && !clientTen && !encoder->hevc8BitLogged)
		{
			encoder->hevc8BitLogged = TRUE;
			WLog_INFO(TAG, "HEVC: %s can't decode 10-bit, sending 8-bit",
			          (encoder->client && encoder->client->context.peer &&
			           encoder->client->context.peer->hostname)
			              ? encoder->client->context.peer->hostname
			              : "a client");
		}
		const char* chroma = ((codecs & FREERDP_CODEC_HEVC_I444) != 0) ? "4:4:4" : "4:2:0";
		BOOL depthSet = freerdp_hevc_context_set_option(
		    encoder->hevc, FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH, bitDepth);
		/* no 10-bit encoder here (VideoToolbox is 8-bit, Kvazaar not built in): 8-bit, still HEVC,
		 * when the client left the depth open; a client that named 10-bit was refused when it
		 * advertised (shadow_gfx_hevc_named_refusal), and is never sent 8-bit */
		if (!depthSet && (bitDepth > 8))
		{
			const UINT32 flags = encoder->client ? encoder->client->hevcFlags : 0;
			if (((flags & RDPGFX_CAPS_FLAG_HEVC_NAMING) != 0) &&
			    ((flags & RDPGFX_CAPS_FLAG_HEVC_DEPTH_NAMED) != 0))
			{
				WLog_ERR(TAG, "HEVC: the client named 10-bit, no 10-bit HEVC %s encoder here",
				         chroma);
				goto fail;
			}
			WLog_INFO(TAG,
			          "HEVC: 8-bit %s (the client left the depth open, no 10-bit HEVC %s encoder "
			          "here)",
			          chroma, chroma);
			depthSet = freerdp_hevc_context_set_option(encoder->hevc,
			                                           FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH, 8);
		}
		if (!depthSet)
		{
			WLog_ERR(TAG, "HEVC: no encoder for HEVC %s", chroma);
			goto fail;
		}
	}

	if (!freerdp_hevc_context_reset(encoder->hevc, encoder->width, encoder->height))
		goto fail;

	/* after the reset: the encoders compare rate control, bit rate and QP with what they were
	 * opened with at each frame and open again when they changed (Kvazaar, Media Foundation) */
	if (!freerdp_hevc_context_set_option(encoder->hevc, FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL,
	                                     encoder->server->HEVCRateControlMode))
		goto fail;
	if (!freerdp_hevc_context_set_option(encoder->hevc, FREERDP_HEVC_CONTEXT_OPTION_BITRATE,
	                                     encoder->server->HEVCBitRate))
		goto fail;
	if (!freerdp_hevc_context_set_option(encoder->hevc, FREERDP_HEVC_CONTEXT_OPTION_QP,
	                                     encoder->server->HEVCQP))
		goto fail;
	/* quality within the form: every picture carries its QP offsets, from the stream's first
	 * (an encoder that cannot says so, and its pictures keep the QP) */
	{
		const rdpShadowEncoder* main =
		    (encoder->client && encoder->client->encoder) ? encoder->client->encoder : encoder;
		if (!freerdp_hevc_context_set_option(encoder->hevc, FREERDP_HEVC_CONTEXT_OPTION_QP_OFFSETS,
		                                     (main->quality.frameMs > 0) ? 1 : 0))
			goto fail;
	}

	encoder->codecs &= ~(FREERDP_CODEC_HEVC_I420 | FREERDP_CODEC_HEVC_I444);
	encoder->codecs |= codecs & (FREERDP_CODEC_HEVC_I420 | FREERDP_CODEC_HEVC_I444);
	return 1;
fail:
	freerdp_hevc_context_free(encoder->hevc);
	encoder->hevc = nullptr;
	return -1;
}
#endif

WINPR_ATTR_NODISCARD
static int shadow_encoder_init_progressive(rdpShadowEncoder* encoder)
{
	WINPR_ASSERT(encoder);
	if (!encoder->progressive)
		encoder->progressive = progressive_context_new(TRUE);

	if (!encoder->progressive)
		goto fail;

	if (!progressive_context_reset(encoder->progressive))
		goto fail;

	encoder->codecs |= FREERDP_CODEC_PROGRESSIVE;
	return 1;
fail:
	progressive_context_free(encoder->progressive);
	encoder->progressive = nullptr;
	return -1;
}

WINPR_ATTR_NODISCARD
static int shadow_encoder_init(rdpShadowEncoder* encoder)
{
	/* no screen: a server that waits for a login (shadow_door.h). The size comes with the reset
	 * when the client is activated, the desktop is open then */
	const rdpShadowScreen* screen = encoder->server->screen;
	encoder->width = encoder->outputWidth ? encoder->outputWidth : (screen ? screen->width : 0);
	encoder->height = encoder->outputHeight ? encoder->outputHeight : (screen ? screen->height : 0);
	encoder->maxTileWidth = 64;
	encoder->maxTileHeight = 64;
	if ((encoder->width > 0) && (encoder->height > 0) && (shadow_encoder_init_grid(encoder) < 0))
		return -1;

	if (!encoder->bs)
		encoder->bs = Stream_New(nullptr, 4ULL * encoder->maxTileWidth * encoder->maxTileHeight);

	if (!encoder->bs)
		return -1;

	return 1;
}

static int shadow_encoder_uninit_rfx(rdpShadowEncoder* encoder)
{
	if (encoder->rfx)
	{
		rfx_context_free(encoder->rfx);
		encoder->rfx = nullptr;
	}

	encoder->codecs &= (UINT32)~FREERDP_CODEC_REMOTEFX;
	return 1;
}

static int shadow_encoder_uninit_nsc(rdpShadowEncoder* encoder)
{
	if (encoder->nsc)
	{
		nsc_context_free(encoder->nsc);
		encoder->nsc = nullptr;
	}

	encoder->codecs &= (UINT32)~FREERDP_CODEC_NSCODEC;
	return 1;
}

static int shadow_encoder_uninit_planar(rdpShadowEncoder* encoder)
{
	if (encoder->planar)
	{
		freerdp_bitmap_planar_context_free(encoder->planar);
		encoder->planar = nullptr;
	}

	encoder->codecs &= (UINT32)~FREERDP_CODEC_PLANAR;
	return 1;
}

static int shadow_encoder_uninit_interleaved(rdpShadowEncoder* encoder)
{
	if (encoder->interleaved)
	{
		bitmap_interleaved_context_free(encoder->interleaved);
		encoder->interleaved = nullptr;
	}

	encoder->codecs &= (UINT32)~FREERDP_CODEC_INTERLEAVED;
	return 1;
}

static int shadow_encoder_uninit_h264(rdpShadowEncoder* encoder)
{
	if (encoder->h264)
	{
		h264_context_free(encoder->h264);
		encoder->h264 = nullptr;
	}

	encoder->codecs &= (UINT32) ~(FREERDP_CODEC_AVC420 | FREERDP_CODEC_AVC444);
	return 1;
}

#if defined(WITH_GFX_AV1)
static int shadow_encoder_uninit_av1(rdpShadowEncoder* encoder)
{
	WINPR_ASSERT(encoder);

	freerdp_av1_context_free(encoder->av1);
	encoder->av1 = nullptr;

	encoder->codecs &= (UINT32) ~(SHADOW_AV1_CODECS);
	return 1;
}
#endif

#if defined(WITH_GFX_AV2)
static int shadow_encoder_uninit_av2(rdpShadowEncoder* encoder)
{
	WINPR_ASSERT(encoder);

	freerdp_av2_context_free(encoder->av2);
	encoder->av2 = nullptr;

	encoder->codecs &= (UINT32) ~(SHADOW_AV2_CODECS);
	return 1;
}
#endif

#if defined(WITH_GFX_AZURE)
static int shadow_encoder_uninit_hevc(rdpShadowEncoder* encoder)
{
	WINPR_ASSERT(encoder);

	freerdp_hevc_context_free(encoder->hevc);
	encoder->hevc = nullptr;

	encoder->codecs &= (UINT32) ~(FREERDP_CODEC_HEVC_I420 | FREERDP_CODEC_HEVC_I444);
	return 1;
}
#endif

static int shadow_encoder_uninit_progressive(rdpShadowEncoder* encoder)
{
	WINPR_ASSERT(encoder);
	if (encoder->progressive)
	{
		progressive_context_free(encoder->progressive);
		encoder->progressive = nullptr;
	}

	encoder->codecs &= (UINT32)~FREERDP_CODEC_PROGRESSIVE;
	return 1;
}

/* each kind's encode info of this encoder's contexts, @return valid[] */
static void shadow_encoder_infos(const rdpShadowEncoder* codecs,
                                 FREERDP_ENCODE_INFO infos[SHADOW_ENCODER_KINDS],
                                 BOOL valid[SHADOW_ENCODER_KINDS])
{
#if defined(WITH_GFX_AV2)
	valid[SHADOW_ENCODER_AV2] =
	    codecs->av2 && freerdp_av2_context_get_encode_info(codecs->av2, &infos[SHADOW_ENCODER_AV2]);
#endif
#if defined(WITH_GFX_AV1)
	valid[SHADOW_ENCODER_AV1] =
	    codecs->av1 && freerdp_av1_context_get_encode_info(codecs->av1, &infos[SHADOW_ENCODER_AV1]);
#endif
#if defined(WITH_GFX_AZURE)
	valid[SHADOW_ENCODER_HEVC] = codecs->hevc && freerdp_hevc_context_get_encode_info(
	                                                 codecs->hevc, &infos[SHADOW_ENCODER_HEVC]);
#endif
	valid[SHADOW_ENCODER_H264] =
	    codecs->h264 && h264_context_get_encode_info(codecs->h264, &infos[SHADOW_ENCODER_H264]);
}

/* the contexts' frames into the connection's sums, before they go */
static void shadow_encoder_sum_frames(rdpShadowEncoder* encoder)
{
	FREERDP_ENCODE_INFO infos[SHADOW_ENCODER_KINDS] = WINPR_C_ARRAY_INIT;
	BOOL valid[SHADOW_ENCODER_KINDS] = WINPR_C_ARRAY_INIT;
	shadow_encoder_infos(encoder, infos, valid);
	for (size_t k = 0; k < SHADOW_ENCODER_KINDS; k++)
	{
		if (!valid[k] || (infos[k].frames + infos[k].skipped == 0))
			continue;
		encoder->sessionFrames[k] += infos[k].frames + infos[k].skipped;
		encoder->sessionSkipped[k] += infos[k].skipped;
		if (infos[k].backend)
			encoder->sessionBackend[k] = infos[k].backend;
	}
}

/* once a connection: how many frames each encoder skipped (a fact, the PO's REFERENCE) */
static void shadow_encoder_log_skipped(const rdpShadowEncoder* encoder)
{
	static const char* kinds[SHADOW_ENCODER_KINDS] = { "AV2", "AV1", "HEVC", "H.264" };
	for (size_t k = 0; k < SHADOW_ENCODER_KINDS; k++)
	{
		if (encoder->sessionFrames[k] == 0)
			continue;
		WLog_INFO(TAG, "%s encoder %s: %" PRIu64 " of %" PRIu64 " frames skipped", kinds[k],
		          encoder->sessionBackend[k] ? encoder->sessionBackend[k] : "?",
		          encoder->sessionSkipped[k], encoder->sessionFrames[k]);
	}
}

#define SHADOW_VIDEO_H264 (FREERDP_CODEC_AVC420 | FREERDP_CODEC_AVC444)
#if defined(WITH_GFX_AV1)
#define SHADOW_VIDEO_AV1 (SHADOW_AV1_CODECS)
#else
#define SHADOW_VIDEO_AV1 0u
#endif
#if defined(WITH_GFX_AV2)
#define SHADOW_VIDEO_AV2 (SHADOW_AV2_CODECS)
#else
#define SHADOW_VIDEO_AV2 0u
#endif
#if defined(WITH_GFX_AZURE)
#define SHADOW_VIDEO_HEVC (FREERDP_CODEC_HEVC_I420 | FREERDP_CODEC_HEVC_I444)
#else
#define SHADOW_VIDEO_HEVC 0u
#endif

/* the video codecs in use and the parked ones change places */
static void shadow_encoder_swap_parked(rdpShadowEncoder* encoder)
{
	const UINT32 video =
	    (UINT32)(SHADOW_VIDEO_H264 | SHADOW_VIDEO_AV1 | SHADOW_VIDEO_AV2 | SHADOW_VIDEO_HEVC);
	const UINT32 codecs = encoder->codecs & video;
	encoder->codecs = (encoder->codecs & ~video) | encoder->parked.codecs;
	encoder->parked.codecs = codecs;

	H264_CONTEXT* h264 = encoder->h264;
	encoder->h264 = encoder->parked.h264;
	encoder->parked.h264 = h264;
#if defined(WITH_GFX_AV1)
	FREERDP_AV1_CONTEXT* av1 = encoder->av1;
	encoder->av1 = encoder->parked.av1;
	encoder->parked.av1 = av1;
#endif
#if defined(WITH_GFX_AV2)
	FREERDP_AV2_CONTEXT* av2 = encoder->av2;
	encoder->av2 = encoder->parked.av2;
	encoder->parked.av2 = av2;
#endif
#if defined(WITH_GFX_AZURE)
	FREERDP_HEVC_CONTEXT* hevc = encoder->hevc;
	encoder->hevc = encoder->parked.hevc;
	encoder->parked.hevc = hevc;
#endif
}

/* their pictures go into the session's sums first */
static void shadow_encoder_uninit_video(rdpShadowEncoder* encoder)
{
	shadow_encoder_sum_frames(encoder);
	shadow_encoder_uninit_h264(encoder);
#if defined(WITH_GFX_AV1)
	shadow_encoder_uninit_av1(encoder);
#endif
#if defined(WITH_GFX_AV2)
	shadow_encoder_uninit_av2(encoder);
#endif
#if defined(WITH_GFX_AZURE)
	shadow_encoder_uninit_hevc(encoder);
#endif
}

void shadow_encoder_park(rdpShadowEncoder* encoder)
{
	WINPR_ASSERT(encoder);
	shadow_encoder_drop_parked(encoder);
	shadow_encoder_swap_parked(encoder);
	encoder->parked.used = TRUE;
}

void shadow_encoder_drop_parked(rdpShadowEncoder* encoder)
{
	WINPR_ASSERT(encoder);
	if (!encoder->parked.used)
		return;
	shadow_encoder_swap_parked(encoder);
	shadow_encoder_uninit_video(encoder);
	shadow_encoder_swap_parked(encoder);
	encoder->parked.used = FALSE;
}

void shadow_encoder_unpark(rdpShadowEncoder* encoder)
{
	WINPR_ASSERT(encoder);
	if (!encoder->parked.used)
		return;
	shadow_encoder_uninit_video(encoder);
	shadow_encoder_swap_parked(encoder);
	encoder->parked.used = FALSE;
}

BOOL shadow_encoder_form(const rdpShadowEncoder* encoder, UINT32 codecs, BYTE* codec,
                         UINT32* chroma, UINT32* bitDepth)
{
	WINPR_ASSERT(encoder);
	WINPR_ASSERT(codec);
	WINPR_ASSERT(chroma);
	WINPR_ASSERT(bitDepth);

	FREERDP_ENCODE_INFO infos[SHADOW_ENCODER_KINDS] = WINPR_C_ARRAY_INIT;
	BOOL valid[SHADOW_ENCODER_KINDS] = WINPR_C_ARRAY_INIT;
	shadow_encoder_infos(encoder, infos, valid);

	SHADOW_ENCODER_KIND kind = SHADOW_ENCODER_KINDS;
	if ((codecs & SHADOW_VIDEO_H264) != 0)
	{
		kind = SHADOW_ENCODER_H264;
		*codec = ASTATS_CODEC_H264;
	}
	else if ((codecs & SHADOW_VIDEO_AV1) != 0)
	{
		kind = SHADOW_ENCODER_AV1;
		*codec = ASTATS_CODEC_AV1;
	}
	else if ((codecs & SHADOW_VIDEO_AV2) != 0)
	{
		kind = SHADOW_ENCODER_AV2;
		*codec = ASTATS_CODEC_AV2;
	}
	else if ((codecs & SHADOW_VIDEO_HEVC) != 0)
	{
		kind = SHADOW_ENCODER_HEVC;
		*codec = ASTATS_CODEC_HEVC;
	}
	if ((kind == SHADOW_ENCODER_KINDS) || !valid[kind])
		return FALSE;
	*chroma = infos[kind].chroma;
	*bitDepth = infos[kind].bitDepth;
	/* H.264 knows its chroma only after a picture: two streams make the 4:4:4 */
	if (kind == SHADOW_ENCODER_H264)
		*chroma = ((codecs & FREERDP_CODEC_AVC444) != 0) ? 444 : 420;
	return TRUE;
}

static int shadow_encoder_uninit(rdpShadowEncoder* encoder)
{
	shadow_encoder_drop_parked(encoder);
	shadow_encoder_sum_frames(encoder);
	shadow_encoder_uninit_grid(encoder);

	if (encoder->bs)
	{
		Stream_Free(encoder->bs, TRUE);
		encoder->bs = nullptr;
	}

	shadow_encoder_uninit_rfx(encoder);

	shadow_encoder_uninit_nsc(encoder);

	shadow_encoder_uninit_planar(encoder);

	shadow_encoder_uninit_interleaved(encoder);
	shadow_encoder_uninit_h264(encoder);
#if defined(WITH_GFX_AV1)
	shadow_encoder_uninit_av1(encoder);
#endif
#if defined(WITH_GFX_AV2)
	shadow_encoder_uninit_av2(encoder);
#endif
#if defined(WITH_GFX_AZURE)
	shadow_encoder_uninit_hevc(encoder);
#endif

	shadow_encoder_uninit_progressive(encoder);

	/* Release the RFX dirty tile skip snapshot. shadow_encoder_reset also
	 * routes through here, so after a reset/free the next frame is always
	 * encoded in full. */
	free(encoder->gfxSnapshot);
	encoder->gfxSnapshot = nullptr;
	free(encoder->gfxTileEncoded);
	encoder->gfxTileEncoded = nullptr;
	encoder->gfxSnapshotValid = FALSE;
	encoder->gfxSnapshotWidth = 0;
	encoder->gfxSnapshotHeight = 0;
	encoder->gfxSnapshotStep = 0;

	/* a new AV1/AV2 stream starts from a whole picture */
	for (size_t x = 0; x < ARRAYSIZE(encoder->avDamage); x++)
		region16_uninit(&encoder->avDamage[x]);
	encoder->avDamageNext = 0;
	encoder->avFramesToFull = 0;
	encoder->avFullNext = TRUE;

	return 1;
}

int shadow_encoder_reset(rdpShadowEncoder* encoder)
{
	int status = 0;
	UINT32 codecs = encoder->codecs;
	rdpContext* context = (rdpContext*)encoder->client;
	rdpSettings* settings = context->settings;
	status = shadow_encoder_uninit(encoder);

	if (status < 0)
		return -1;

	status = shadow_encoder_init(encoder);

	if (status < 0)
		return -1;

	status = shadow_encoder_prepare(encoder, codecs);

	if (status < 0)
		return -1;

	shadow_encoder_reset_fps(encoder);
	encoder->frameId = 0;
	encoder->lastAckframeId = 0;
	shadow_gfx_stats_forget_frames(&encoder->gfxStats);
	encoder->lastAckTick = GetTickCount64();
	encoder->gfxHeld = FALSE;
	encoder->frameAck = freerdp_settings_get_bool(settings, FreeRDP_SurfaceFrameMarkerEnabled);
	return 1;
}

int shadow_encoder_prepare(rdpShadowEncoder* encoder, UINT32 codecs)
{
	int status = 0;

	if ((codecs & FREERDP_CODEC_REMOTEFX) && !(encoder->codecs & FREERDP_CODEC_REMOTEFX))
	{
		WLog_DBG(TAG, "initializing RemoteFX encoder");
		status = shadow_encoder_init_rfx(encoder);

		if (status < 0)
			return -1;
	}

	if ((codecs & FREERDP_CODEC_NSCODEC) && !(encoder->codecs & FREERDP_CODEC_NSCODEC))
	{
		WLog_DBG(TAG, "initializing NSCodec encoder");
		status = shadow_encoder_init_nsc(encoder);

		if (status < 0)
			return -1;
	}

	if ((codecs & FREERDP_CODEC_PLANAR) && !(encoder->codecs & FREERDP_CODEC_PLANAR))
	{
		WLog_DBG(TAG, "initializing planar bitmap encoder");
		status = shadow_encoder_init_planar(encoder);

		if (status < 0)
			return -1;
	}

	if ((codecs & FREERDP_CODEC_INTERLEAVED) && !(encoder->codecs & FREERDP_CODEC_INTERLEAVED))
	{
		WLog_DBG(TAG, "initializing interleaved bitmap encoder");
		status = shadow_encoder_init_interleaved(encoder);

		if (status < 0)
			return -1;
	}

	if ((codecs & (FREERDP_CODEC_AVC420 | FREERDP_CODEC_AVC444)) &&
	    !(encoder->codecs & (FREERDP_CODEC_AVC420 | FREERDP_CODEC_AVC444)))
	{
		WLog_DBG(TAG, "initializing H.264 encoder");
		status = shadow_encoder_init_h264(encoder);

		if (status < 0)
			return -1;
	}

	if ((codecs & FREERDP_CODEC_PROGRESSIVE) && !(encoder->codecs & FREERDP_CODEC_PROGRESSIVE))
	{
		WLog_DBG(TAG, "initializing progressive encoder");
		status = shadow_encoder_init_progressive(encoder);

		if (status < 0)
			return -1;
	}

#if defined(WITH_GFX_AV1)
	const UINT32 cmask = codecs & (SHADOW_AV1_CODECS);
	const UINT32 emask = encoder->codecs & (SHADOW_AV1_CODECS);
	/* only when AV1 is asked for: preparing another codec must not touch it */
	if ((cmask != 0) && (cmask != emask))
	{
		WLog_DBG(TAG, "initializing AV1 encoder");
		status = shadow_encoder_init_av1(encoder, codecs);

		if (status < 0)
			return -1;
	}
#endif

#if defined(WITH_GFX_AV2)
	{
		const UINT32 cmask2 = codecs & (SHADOW_AV2_CODECS);
		const UINT32 emask2 = encoder->codecs & (SHADOW_AV2_CODECS);
		if ((cmask2 != 0) && (cmask2 != emask2))
		{
			WLog_DBG(TAG, "initializing AV2 encoder");
			status = shadow_encoder_init_av2(encoder, codecs);

			if (status < 0)
				return -1;
		}
	}
#endif

#if defined(WITH_GFX_AZURE)
	{
		const UINT32 cmask2 = codecs & (FREERDP_CODEC_HEVC_I420 | FREERDP_CODEC_HEVC_I444);
		const UINT32 emask2 = encoder->codecs & (FREERDP_CODEC_HEVC_I420 | FREERDP_CODEC_HEVC_I444);
		if ((cmask2 != 0) && (cmask2 != emask2))
		{
			WLog_DBG(TAG, "initializing HEVC encoder");
			status = shadow_encoder_init_hevc(encoder, codecs);

			if (status < 0)
				return -1;
		}
	}
#endif

	return 1;
}

rdpShadowEncoder* shadow_encoder_new(rdpShadowClient* client)
{
	rdpShadowEncoder* encoder = nullptr;
	rdpShadowServer* server = client->server;
	encoder = (rdpShadowEncoder*)calloc(1, sizeof(rdpShadowEncoder));

	if (!encoder)
		return nullptr;

	encoder->client = client;
	encoder->server = server;
	shadow_encoder_reset_fps(encoder);
	encoder->lastAckTick = GetTickCount64();
	encoder->connectedMs = winpr_GetUnixTimeNS() / 1000000ull;
	if (!shadow_gfx_stats_local_time(encoder->connectedMs, encoder->startedAt,
	                                 sizeof(encoder->startedAt)))
		encoder->startedAt[0] = '\0';
	while (encoder->connectionId == 0)
	{
		if (winpr_RAND(&encoder->connectionId, sizeof(encoder->connectionId)) < 0)
		{
			shadow_encoder_free(encoder);
			return nullptr;
		}
	}
	{
		/* the queue budget of the GFX flow control in bytes, in ms: 1000 by default, 0 off */
		// NOLINTNEXTLINE(concurrency-mt-unsafe)
		const char* env = getenv("FREERDP_SHADOW_GFX_QUEUE_MS");
		UINT32 queueMs = SHADOW_GFX_BYTES_QUEUE_MS_DEFAULT;
		if (env && *env)
		{
			char* end = nullptr;
			errno = 0;
			const unsigned long value = strtoul(env, &end, 10);
			if ((errno == 0) && end && (*end == '\0') && (value <= 60000))
				queueMs = (UINT32)value;
			else
				WLog_WARN(TAG, "FREERDP_SHADOW_GFX_QUEUE_MS=%s ignored: 0 to 60000", env);
		}
		shadow_gfx_bytes_init(&encoder->bytes, queueMs);
	}
	{
		/* a frame's own time on the link with quality within the form (shadow_quality.h), in ms:
		 * 500 by default, 0 off (every picture at the configured quality, as before) */
		// NOLINTNEXTLINE(concurrency-mt-unsafe)
		const char* env = getenv("FREERDP_SHADOW_GFX_FRAME_MS");
		const UINT32 frameMs = shadow_quality_frame_ms_env(env);
		if (env && *env && (frameMs == SHADOW_QUALITY_FRAME_MS_DEFAULT) &&
		    (strcmp(env, "500") != 0))
			WLog_WARN(TAG, "FREERDP_SHADOW_GFX_FRAME_MS=%s ignored: 0 to 60000", env);
		shadow_quality_init(&encoder->quality, frameMs);
	}
	{
		/* like xrdp's XRDP_GFX_FRAMES_IN_FLIGHT, but sized to the link by default; the
		 * variable fixes it, 0 turns the limit off, and with it the wait for a UDP tunnel's
		 * queue (shadow_client_gfx_must_wait): there is one flow control */
		// NOLINTNEXTLINE(concurrency-mt-unsafe)
		const char* env = getenv("FREERDP_SHADOW_GFX_FRAMES_IN_FLIGHT");
		encoder->maxInFlight = SHADOW_GFX_WINDOW_MIN;
		if (env && *env)
		{
			char* end = nullptr;
			errno = 0;
			const unsigned long value = strtoul(env, &end, 10);
			if ((errno == 0) && end && (*end == '\0') && (value <= 1000))
			{
				encoder->maxInFlight = (UINT32)value;
				encoder->fixedInFlight = TRUE;
			}
			else
				WLog_WARN(TAG, "FREERDP_SHADOW_GFX_FRAMES_IN_FLIGHT=%s ignored: 0 to 1000", env);
		}
	}

	if (shadow_encoder_init(encoder) < 0)
	{
		shadow_encoder_free(encoder);
		return nullptr;
	}

	return encoder;
}

rdpShadowEncoder* shadow_encoder_new_output(rdpShadowClient* client, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(client);
	if ((width == 0) || (height == 0))
		return nullptr;

	rdpShadowEncoder* encoder = (rdpShadowEncoder*)calloc(1, sizeof(rdpShadowEncoder));
	if (!encoder)
		return nullptr;

	encoder->client = client;
	encoder->server = client->server;
	encoder->outputWidth = width;
	encoder->outputHeight = height;
	shadow_encoder_reset_fps(encoder);
	if (shadow_encoder_init(encoder) < 0)
	{
		shadow_encoder_free(encoder);
		return nullptr;
	}
	return encoder;
}

void shadow_encoder_free(rdpShadowEncoder* encoder)
{
	if (!encoder)
		return;

	for (size_t x = 0; x < ARRAYSIZE(encoder->outputs); x++)
	{
		shadow_encoder_free(encoder->outputs[x].encoder);
		encoder->outputs[x].encoder = nullptr;
	}
	shadow_encoder_uninit(encoder);
	shadow_encoder_log_skipped(encoder);
	shadow_quality_grid_free(&encoder->qgrid);
	free(encoder);
}

/* the encoder of this connection's frames, named in the log and told the client
 * (shadow_encoder_info.h) */
void shadow_encoder_info_check(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;
	if (!encoder)
		return;

	/* with a surface per monitor the codecs are the outputs'; they all choose alike */
	const rdpShadowEncoder* codecs = encoder;
	if ((encoder->outputCount > 1) && encoder->outputs[0].encoder)
		codecs = encoder->outputs[0].encoder;

	FREERDP_ENCODE_INFO infos[SHADOW_ENCODER_KINDS] = WINPR_C_ARRAY_INIT;
	BOOL valid[SHADOW_ENCODER_KINDS] = WINPR_C_ARRAY_INIT;
	shadow_encoder_infos(codecs, infos, valid);

	SHADOW_ENCODER_NAMED* state = &encoder->encoderNamed;
	char line[192] = WINPR_C_ARRAY_INIT;
	if (shadow_encoder_info_update(state, infos, valid, line, sizeof(line)))
		WLog_INFO(TAG, "%s", line);

#if defined(CHANNEL_ASTATS_SERVER)
	if (state->known && !state->told && astats_server_context_is_open(encoder->astats))
	{
		EnterCriticalSection(&client->vcmLock);
		state->told = astats_server_context_encoder(encoder->astats, &state->named);
		LeaveCriticalSection(&client->vcmLock);
	}
#endif
	/* and what the server can encode, from the probe thread, and its screens */
	shadow_abilities_check(client);
	shadow_screens_check(client);
	shadow_webtransport_check(client);
}

/* The server's screens as the subsystem lists them now, told when the channel opens and again
 * when they change. The subsystem writes its list on its own thread without a lock, as every
 * reader of it does here: a list read mid-change differs from the next pass's, which is told
 * then. */
#if defined(CHANNEL_ASTATS_SERVER)
static void shadow_screens_picked(rdpShadowClient* client, UINT32 list, BYTE result)
{
	EnterCriticalSection(&client->vcmLock);
	const BOOL sent = astats_server_context_picked(client->encoder->astats, list, result);
	LeaveCriticalSection(&client->vcmLock);
	WLog_DBG(TAG, "pick of list %" PRIu32 " answered %" PRIu8 "%s", list, result,
	         sent ? "" : " (not sent: the channel is gone)");
}

/* what the server did with its screens for this client, when there is something to say; FALSE: not
 * sent, again at the next pass */
static BOOL shadow_screens_did_check(rdpShadowClient* client)
{
	const LONG packed = InterlockedExchange(&client->screensDid, 0);
	if (packed == 0)
		return TRUE;
	const ASTATS_SCREENS_DID did = shadow_screens_did_unpack(packed);
	EnterCriticalSection(&client->vcmLock);
	const BOOL sent = astats_server_context_screens_did(client->encoder->astats, &did);
	LeaveCriticalSection(&client->vcmLock);
	/* a newer answer may have come meanwhile: that one stays */
	if (!sent)
	{
		const LONG newer = InterlockedCompareExchange(&client->screensDid, packed, 0);
		WINPR_UNUSED(newer);
	}
	return sent;
}

/* a pick waiting for the subsystem answered once applied; a new pick read and decided */
static void shadow_screens_pick_check(rdpShadowClient* client, SHADOW_SCREENS_TOLD* told)
{
	rdpShadowEncoder* encoder = client->encoder;
	rdpShadowServer* server = client->server;
	const rdpShadowSubsystem* subsystem = server->subsystem;

	if (told->pickWaiting != 0)
	{
		BOOL ok = FALSE;
		if (!shadow_screens_pick_applied(server, told->pickWaiting, &ok))
			return; /* one at a time: the next pick waits in the channel */
		told->pickWaiting = 0;
		/* on success the new list (the shared flags) follows from the caller */
		shadow_screens_picked(client, told->pickList, ok ? ASTATS_PICK_DONE : ASTATS_PICK_NOT_LIVE);
	}

	ASTATS_PICK pick = WINPR_C_ARRAY_INIT;
	EnterCriticalSection(&client->vcmLock);
	const BOOL found = astats_server_context_read_pick(encoder->astats, &pick);
	LeaveCriticalSection(&client->vcmLock);
	if (!found)
		return;

	SHADOW_PICK_LIMITS limits = WINPR_C_ARRAY_INIT;
	limits.list = told->told ? told->list : 0;
	limits.screens = told->count;
	shadow_screens_pick_admin(server, &limits.adminChoice, &limits.adminSelected);
	limits.subRect = server->shareSubRect;
	limits.live = subsystem->LivePick;
	limits.allPossible = subsystem->allMonitors != SHADOW_ALL_MONITORS_NONE;
	limits.clients = ArrayList_Count(server->clients);

	UINT32 mask = 0;
	BOOL all = FALSE;
	const BYTE result = shadow_screens_pick_decide(&pick, &limits, &mask, &all);
	WLog_INFO(TAG,
	          "a client picks %" PRIu8 " screen(s) of its list %" PRIu32 " (told %" PRIu32
	          "): result %" PRIu8 " (0 taken, 1 stale list, 2 no such screen, 3 over the "
	          "admin's /monitors, 4 not live here, 5 another client)",
	          pick.count, pick.list, limits.list, result);
	if (result == ASTATS_PICK_DONE)
	{
		told->pickWaiting = shadow_screens_pick_request(server, mask, all);
		told->pickList = pick.list;
		if (told->pickWaiting != 0)
			return;
		shadow_screens_picked(client, pick.list, ASTATS_PICK_NOT_LIVE);
		return;
	}
	shadow_screens_picked(client, pick.list, result);
	/* a stale list: the client gets the current one again, a new number */
	if (result == ASTATS_PICK_STALE)
		told->told = FALSE;
}
#endif

void shadow_screens_check(rdpShadowClient* client)
{
#if defined(CHANNEL_ASTATS_SERVER)
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;
	const rdpShadowServer* server = client->server;
	if (!encoder || !server || !server->subsystem ||
	    !astats_server_context_is_open(encoder->astats))
		return;
	const rdpShadowSubsystem* subsystem = server->subsystem;

	ASTATS_SCREEN now[ASTATS_MAX_SCREENS] = WINPR_C_ARRAY_INIT;
	const size_t count = shadow_screens_list(
	    subsystem->monitors, MIN(subsystem->numMonitors, ARRAYSIZE(subsystem->monitors)),
	    shadow_screen_shared_mask(server), now, ARRAYSIZE(now));
	SHADOW_SCREENS_TOLD* told = &encoder->screensTold;
	/* before the first list: a client with a wish that gets a list first takes the server for one
	 * that does not know it */
	if (!shadow_screens_did_check(client))
		return;
	shadow_screens_pick_check(client, told);
	if (told->told && shadow_screens_same(told->screens, told->count, now, count))
		return;

	EnterCriticalSection(&client->vcmLock);
	const BOOL sent = astats_server_context_screens(encoder->astats, told->list + 1, now, count);
	LeaveCriticalSection(&client->vcmLock);
	if (!sent)
		return;
	told->list++;
	told->told = TRUE;
	told->count = count;
	memcpy(told->screens, now, sizeof(now));
	WLog_DBG(TAG, "screens told the client: list %" PRIu32 ", %" PRIuz " screen(s)", told->list,
	         count);
#else
	WINPR_UNUSED(client);
#endif
}
