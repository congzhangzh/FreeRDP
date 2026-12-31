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

#ifndef FREERDP_SERVER_SHADOW_ENCODER_H
#define FREERDP_SERVER_SHADOW_ENCODER_H

#include <winpr/crt.h>
#include <winpr/stream.h>

#include <freerdp/freerdp.h>
#include <freerdp/codecs.h>

#include <freerdp/server/shadow.h>

#include "shadow_gfx_choice.h"
#include "shadow_gfx_stats.h"
#include "shadow_gfx_bytes.h"
#include "shadow_quality.h"
#include "shadow_screens.h"
#include "shadow_encoder_info.h"
#include <freerdp/server/astats.h>

/* the most frames per second a subsystem that paces its capture by
 * shadow_encoder_preferred_fps() is asked for (X11, Windows) */
#define SHADOW_ENCODER_MAX_FPS 60

/* one GFX surface of a client, for one monitor when the server shares all of them */
typedef struct
{
	UINT16 surfaceId;
	RECTANGLE_16 rect;         /* its part of the server's surface */
	rdpShadowEncoder* encoder; /* its codecs, sized to rect */
} SHADOW_GFX_OUTPUT;

#define SHADOW_GFX_OUTPUTS_MAX 16

/* frames whose damage an AV1/AV2 frame names again: the encoder sharpens a changed part over
 * the next frames, and the client must show that */
#ifndef SHADOW_AV_DAMAGE_FRAMES
#define SHADOW_AV_DAMAGE_FRAMES 8
#endif
/* and every so many frames the whole picture, which heals any part a client did not show */
#ifndef SHADOW_AV_FULL_EVERY
#define SHADOW_AV_FULL_EVERY 60
#endif

struct rdp_shadow_encoder
{
	rdpShadowClient* client;
	rdpShadowServer* server;

	UINT32 width;
	UINT32 height;
	UINT32 codecs;

	BYTE** grid;
	UINT32 gridWidth;
	UINT32 gridHeight;
	BYTE* gridBuffer;
	UINT32 maxTileWidth;
	UINT32 maxTileHeight;

	wStream* bs;

	RFX_CONTEXT* rfx;
	NSC_CONTEXT* nsc;
	BITMAP_PLANAR_CONTEXT* planar;
	BITMAP_INTERLEAVED_CONTEXT* interleaved;
	H264_CONTEXT* h264;
	PROGRESSIVE_CONTEXT* progressive;
#if defined(WITH_GFX_AV1)
	FREERDP_AV1_CONTEXT* av1;
#endif
#if defined(WITH_GFX_AV2)
	FREERDP_AV2_CONTEXT* av2;
#endif
#if defined(WITH_GFX_AZURE)
	FREERDP_HEVC_CONTEXT* hevc;
#endif
	/* the video codecs of the old form while a change of the form is tried
	 * (shadow_encoder_park): they take over again when the new ones fail */
	struct
	{
		BOOL used;
		UINT32 codecs;
		H264_CONTEXT* h264;
#if defined(WITH_GFX_AV1)
		FREERDP_AV1_CONTEXT* av1;
#endif
#if defined(WITH_GFX_AV2)
		FREERDP_AV2_CONTEXT* av2;
#endif
#if defined(WITH_GFX_AZURE)
		FREERDP_HEVC_CONTEXT* hevc;
#endif
	} parked;
	/* the client's wish for another form, 0: none (number), taken at its next picture, and
	 * whether the client was told that wishes are taken */
	ASTATS_CODEC_WISH wish;
	BOOL wishesTold;
	/* one of its wishes was done: from then on an encoder that breaks does not end the session
	 * (shadow_client_codec_broke). The codecs that broke (FREERDP_CODEC_*), and what the client
	 * advertised at its login, to choose the next one from */
	BOOL codecChosen;
	UINT32 brokenForms;
	RDPGFX_CAPSET advertised[ASTATS_MAX_CAPSETS];
	UINT32 advertisedCount;
	UINT32 fps;
	UINT32 maxFps;
	BOOL frameAck;
	/* the connection's codec switches before its first capability advertise, once known: the
	 * most any advertise may choose (shadow_gfx_choice.h) */
	SHADOW_GFX_SWITCHES gfxCeiling;
	BOOL gfxCeilingKnown;
	BOOL hevc8BitLogged; /**< "can't decode 10-bit" was said for this client */
	UINT32 frameId;
	UINT32 lastAckframeId;
	UINT32 queueDepth;

	/* GFX flow control (shadow_client.c): no new frame while maxInFlight frames are not
	 * acknowledged (0: no limit, nor any wait for a UDP tunnel's queue). gfxHeld: a round's
	 * damage waits in the client's region.
	 * maxInFlight follows the link (shadow_encoder_ack_delay()) unless
	 * FREERDP_SHADOW_GFX_FRAMES_IN_FLIGHT fixes it (fixedInFlight). */
	UINT32 maxInFlight;
	BOOL fixedInFlight;
	UINT64 ackDelayMinNs;     /* the lowest acknowledgement delay of this span, 0: none */
	UINT64 ackDelayPrevMinNs; /* of the span before */
	UINT64 ackDelaySpanStart; /* ms */
	UINT32 acksCounted;       /* acknowledgements in this second */
	UINT64 acksSecondStart;   /* ms */
	UINT64 acksDelaySumNs;    /* their delays, and how many had one */
	UINT32 acksDelays;
	UINT32 inFlightPeak; /* the most frames out in this second (shadow_client_gfx_must_wait) */
	UINT64 lastAckTick;
	BOOL gfxHeld;
	/* the held rounds' start (0: none held), and whether the last wait was the UDP tunnel's
	 * queue (shadow_client_gfx_must_wait) */
	UINT64 heldSince;
	/* AV1's and AV2's bit rate following a UDP tunnel's rate (shadow_client_follow_link): the
	 * targets now (0: the configured ones), the last step and the last wait for the tunnel */
	UINT32 av1LiveKbps;
	UINT32 av2LiveKbps;
	UINT64 linkStepTick;
	UINT64 udpHeldTick;
	BOOL udpQueueHeld;
	BOOL everAcked; /* the client acknowledged a frame at least once */
	/* GFX flow control in bytes (shadow_gfx_bytes.h): the bytes of the frame being sent, summed
	 * over its surface commands; whether the last hold was the bytes' */
	SHADOW_GFX_BYTES bytes;
	UINT64 frameBytes;
	BOOL bytesHeld;
	UINT64 bytesHeldTick; /* the last time the bytes held a frame (GetTickCount64) */
	UINT32 soundBitRate;  /* the sound's bit rate for a slow link, 0: the format's */
	UINT64 bytesLogTick;
	/* quality within the form (shadow_quality.h): the client's encoder keeps the controller and
	 * the frame's plan, each encoder with HEVC codecs (the client's, or an output's) its blocks */
	SHADOW_QUALITY quality;
	SHADOW_QUALITY_GRID qgrid;
	BOOL roundPlanned;       /* this frame's offsets are chosen (at its first HEVC picture) */
	BOOL roundMapped;        /* and went to an encoder */
	BOOL refineRound;        /* this frame sharpens coarse blocks (shadow_client_quality_refine) */
	INT8 roundOffset;        /* the change's offset */
	UINT32 roundBlocks;      /* the blocks it changed (or refines) */
	UINT32 roundTotal;       /* the blocks of every surface */
	const REGION16* qRegion; /* the frame's damage, in the surface's coordinates... */
	INT32 qDx;               /* ...less this, for a single surface (a shared sub rectangle) */
	INT32 qDy;
	UINT64 qCoarseFrames; /* frames sent coarser, refine frames: for the log line */
	UINT64 qRefines;
	UINT64 qLogTick;
	/* the last time anything came from the client (shadow_client_gone): the connection's bytes
	 * read so far then, and when they last grew (ms, 0: not yet looked) */
	UINT64 heardBytes;
	UINT64 heardTick;
	BOOL warnedNoAck;
	UINT64 statsLogged;
	SHADOW_GFX_STATS gfxStats; /* the 5 s line */
	/* who this connection is to a reader of the stats socket and the client (random, not 0),
	 * since when (Unix epoch ms), and the periods it has had */
	UINT64 connectionId;
	UINT64 connectedMs;
	char startedAt[40]; /* the same, ISO 8601 on this machine's clock; "" when it has none */
	char peer[64];      /* the client's address, "ip:port"; "" when not known */
	UINT64 statsPeriods;
	UINT64 roundStartNs; /* this round's capture start (rdpShadowSubsystem::captureStartNs) */
	UINT64 statsCpuNs;   /* the process's CPU time at the last period's end, 0: none yet */
	astats_server_context* astats; /* FreeRDP::Advanced::Stats, nullptr without */
	/* a notice for the user that came before the channel opened (client->vcmLock) */
	BOOL noticePending;
	BYTE noticeArea;
	char notice[256];
	SHADOW_ENCODER_NAMED encoderNamed; /* the encoder named in the log and told the client */
	/* each kind's frames over the connection, summed at every uninit (a reset makes new
	 * contexts), logged once by shadow_encoder_free(): the skipped ones as a fact */
	UINT64 sessionFrames[SHADOW_ENCODER_KINDS];
	UINT64 sessionSkipped[SHADOW_ENCODER_KINDS];
	const char* sessionBackend[SHADOW_ENCODER_KINDS];
	SHADOW_SCREENS_TOLD screensTold; /* the server's screens told the client (shadow_screens.c) */
	UINT64 abilitiesTold;  /* the abilities generation told (shadow_abilities.c), 0 none */
	BOOL webTransportTold; /* WebTransport told, or nothing to tell (shadow_webtransport.c) */
	BOOL gfxFrameOut;      /* the frame being encoded went out */
	BOOL gfxSendFailed;    /* a frame could not be sent: the connection, not the encoder */
	UINT64 gfxSendNs; /* this encode's time in its GFX sends (shadow_client_gfx_frame_command) */

	/* GFX RFX dirty tile skipping (shadow_rfx_dirty.c): snapshot of the last
	 * encoded content (BGRX copy sharing the surface geometry) plus per tile
	 * encoded flags. Only used by the GFX RFX path; a missing or mismatching
	 * snapshot encodes the frame in full. */
	BYTE* gfxSnapshot;
	BOOL* gfxTileEncoded;
	UINT32 gfxSnapshotWidth;
	UINT32 gfxSnapshotHeight;
	UINT32 gfxSnapshotStep;
	BOOL gfxSnapshotValid;

	/* An output's encoder holds codecs only, sized outputWidth x outputHeight (0: the
	 * screen's). The client's encoder keeps the frames (ids, flow control, counters) and, with
	 * more than one GFX surface (one per monitor), the outputs and the frame being sent over
	 * them: one StartFrame, a surface command per changed output, one EndFrame. */
	UINT32 outputWidth;
	UINT32 outputHeight;
	UINT32 outputCount;   /* > 1: the surfaces of outputs[] */
	UINT32 layoutVersion; /* the screen's layout the client's last Reset Graphics described */
	SHADOW_GFX_OUTPUT outputs[SHADOW_GFX_OUTPUTS_MAX];
	BOOL roundOpen;               /* a frame over the outputs is being sent */
	BOOL roundStarted;            /* its StartFrame went out */
	UINT32 roundFrameId;          /* its id */
	UINT16 roundSurfaceId;        /* the output being encoded */
	rdpShadowEncoder* roundCodec; /* and its encoder */
	/* AV1 and AV2 encode the whole picture, and the client redraws what a frame's metablock
	 * names: the damage of the last SHADOW_AV_DAMAGE_FRAMES frames (the encoder goes on
	 * sharpening a changed part in the frames after it), see shadow_client_av_region() */
	REGION16 avDamage[SHADOW_AV_DAMAGE_FRAMES];
	size_t avDamageNext;
	UINT32 avFramesToFull; /* frames until the metablock names the whole picture again */
	BOOL avFullNext;       /* the next one names the whole picture (a new client surface) */
	/* the client asked for a refresh (Refresh Rect, Suppress Output on): the next frame starts
	 * the video codecs again, a key picture (a decoder that fell back mid-stream waits for one).
	 * Set by the thread that reads the connection, taken by the one that encodes. */
	volatile LONG keyNext;
	/* the picture the client sees is another one (shadow_client_set_lobby): the next frame starts
	 * every codec again. Set by any thread, taken by the one that encodes. */
	volatile LONG resetNext;
	UINT64 keyAskedTick; /* the last refresh that asked for one, at most one a second */
};

#ifdef __cplusplus
extern "C"
{
#endif

	WINPR_ATTR_NODISCARD int shadow_encoder_reset(rdpShadowEncoder* encoder);
	WINPR_ATTR_NODISCARD int shadow_encoder_prepare(rdpShadowEncoder* encoder, UINT32 codecs);

	/** A change of the video codecs' form: sets the ones in use aside, so shadow_encoder_prepare()
	 *  opens new ones beside them. Then either the new ones stay (shadow_encoder_drop_parked) or
	 *  the old ones come back (shadow_encoder_unpark); the others are freed. */
	void shadow_encoder_park(rdpShadowEncoder* encoder);
	void shadow_encoder_drop_parked(rdpShadowEncoder* encoder);
	void shadow_encoder_unpark(rdpShadowEncoder* encoder);

	/** What the prepared video codec of codecs (FREERDP_CODEC_*) makes: ASTATS_CODEC_*, 420 or
	 *  444, 8 or 10. FALSE without one. */
	WINPR_ATTR_NODISCARD BOOL shadow_encoder_form(const rdpShadowEncoder* encoder, UINT32 codecs,
	                                              BYTE* codec, UINT32* chroma, UINT32* bitDepth);

	WINPR_ATTR_NODISCARD UINT32 shadow_encoder_create_frame_id(rdpShadowEncoder* encoder);

#if defined(WITH_GFX_AZURE)
	/** Which encoder makes HEVC in this chroma (4:4:4 when i444), and whether in hardware: an
	 *  encoder is opened at 640x480 and asked (freerdp_hevc_context_get_encode_info).
	 *  @return FALSE when no encoder makes it; then *backend is nullptr */
	WINPR_ATTR_NODISCARD BOOL shadow_encoder_hevc_probe(BOOL i444, const char** backend,
	                                                    BOOL* hardware);
#endif

	/** an acknowledgement's delay (send to acknowledgement, ns): sizes the frames in flight */
	void shadow_encoder_ack_delay(rdpShadowEncoder* encoder, UINT64 delayNs);

	void shadow_encoder_free(rdpShadowEncoder* encoder);

	WINPR_ATTR_MALLOC(shadow_encoder_free, 1)
	rdpShadowEncoder* shadow_encoder_new(rdpShadowClient* client);

	/** the codecs of one GFX surface of width x height (one monitor's), no frames of its own */
	WINPR_ATTR_MALLOC(shadow_encoder_free, 1)
	rdpShadowEncoder* shadow_encoder_new_output(rdpShadowClient* client, UINT32 width,
	                                            UINT32 height);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_ENCODER_H */
