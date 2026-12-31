/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Graphics Pipeline Extension
 *
 * Copyright 2013-2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
 * Copyright 2015 Thincast Technologies GmbH
 * Copyright 2015 DI (FH) Martin Haimberger <martin.haimberger@thincast.com>
 * Copyright 2016 Thincast Technologies GmbH
 * Copyright 2016 Armin Novak <armin.novak@thincast.com>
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

#include <winpr/assert.h>
#include <winpr/cast.h>

#include <winpr/crt.h>
#include <winpr/wlog.h>
#include <winpr/print.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/stream.h>
#include <winpr/sysinfo.h>
#include <winpr/cmdline.h>
#include <winpr/collections.h>

#include <freerdp/addin.h>
#include <freerdp/channels/log.h>
#include <freerdp/codec/h264.h>

#include "rdpgfx_common.h"
#include "rdpgfx_codec.h"

#include "rdpgfx_main.h"

#define GFXTAG CHANNELS_TAG("rdpgfx.client")

#define RDPGFX_NUMBER_CAPSETS 0x100

/* AV2's codec ID before the merged wire form, see rdpgfx_recv_wire_to_surface_1_pdu() */
#define RDPGFX_CODECID_AV2_PRE_MERGE 0x0002

/* What a codec's decoder reported, for each codec ID */
enum
{
	RDPGFX_DECODER_PICTURES,
	RDPGFX_DECODER_FAILED,
	RDPGFX_DECODER_NO_PICTURE,
	RDPGFX_DECODER_KEY_FRAMES,
	RDPGFX_DECODER_DECODE_NS_SUM,
	RDPGFX_DECODER_DECODE_NS_MAX,
	RDPGFX_DECODER_LAST_PICTURE_NS, /* a point in time: read as its age */
	RDPGFX_DECODER_HARDWARE,
	RDPGFX_DECODER_FALLBACKS,
	RDPGFX_DECODER_CHROMA,    /* the last one a decoder learnt: 420, 422, 444, 0 unknown */
	RDPGFX_DECODER_BIT_DEPTH, /* of the last picture: 8, 10, 0 unknown */
	RDPGFX_DECODER_STATS
};

typedef struct
{
	uint64_t cntGfxCodecID[RDPGFX_CODECID_MAX];
	uint64_t cntGfxCommandID[RDPGFX_CMDID_MAX + 1];
	uint64_t bytesGfxCodecID[RDPGFX_CODECID_MAX];
	uint64_t framesDecoded;
	uint64_t framesUnacknowledged;
	/* the server's frame ids: a clock both ends share, to line up their statistics */
	uint64_t frameIdLast;      /* of the last frame received whole (its EndFrame) */
	uint64_t frameIdAckedLast; /* of the last frame acknowledged */
	uint64_t framesAcked;      /* acknowledgements sent: 0 = frameIdAckedLast means nothing yet */
	uint64_t decoder[RDPGFX_CODECID_MAX][RDPGFX_DECODER_STATS];
} RdpgfxClientContextStats;

typedef struct
{
	RdpgfxClientContext common;
	RdpgfxClientContextStats stats;
	const char* decoderBackend[RDPGFX_CODECID_MAX];
	const char* decoderNote[RDPGFX_CODECID_MAX];
} RdpgfxClientContextInt;

/* The name of a byte or decoder counter is the name of its codec ID with what it counts added */
static char bytesGfxCodecNames[RDPGFX_CODECID_MAX][64];
static char decoderNames[RDPGFX_CODECID_MAX][RDPGFX_DECODER_STATS][64];
static const char* const decoderStatNames[RDPGFX_DECODER_STATS] = {
	[RDPGFX_DECODER_PICTURES] = "_PICTURES",
	[RDPGFX_DECODER_FAILED] = "_FAILED",
	[RDPGFX_DECODER_NO_PICTURE] = "_NO_PICTURE",
	[RDPGFX_DECODER_KEY_FRAMES] = "_KEY_FRAMES",
	[RDPGFX_DECODER_DECODE_NS_SUM] = "_DECODE_NS_SUM",
	[RDPGFX_DECODER_DECODE_NS_MAX] = "_DECODE_NS_MAX",
	[RDPGFX_DECODER_LAST_PICTURE_NS] = "_LAST_PICTURE_AGE_NS",
	[RDPGFX_DECODER_HARDWARE] = "_HARDWARE",
	[RDPGFX_DECODER_FALLBACKS] = "_FALLBACKS",
	[RDPGFX_DECODER_CHROMA] = "_CHROMA",
	[RDPGFX_DECODER_BIT_DEPTH] = "_BIT_DEPTH",
};
static INIT_ONCE bytesGfxCodecNamesOnce = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK rdpgfx_stats_init_names(WINPR_ATTR_UNUSED PINIT_ONCE once,
                                             WINPR_ATTR_UNUSED PVOID param,
                                             WINPR_ATTR_UNUSED PVOID* context)
{
	for (UINT16 x = 0; x < RDPGFX_CODECID_MAX; x++)
	{
		const char* codec = rdpgfx_get_codec_id_string(x);
		(void)_snprintf(bytesGfxCodecNames[x], sizeof(bytesGfxCodecNames[x]), "%s_BYTES", codec);
		for (size_t y = 0; y < RDPGFX_DECODER_STATS; y++)
			(void)_snprintf(decoderNames[x][y], sizeof(decoderNames[x][y]), "%s%s", codec,
			                decoderStatNames[y]);
	}
	return TRUE;
}

static const UINT32 MAX_SURFACE_SIZE = 32766;
static const UINT32 MAX_MONITOR_COUNT = 16;

size_t rdpgfx_stats_max_index(void)
{
	return sizeof(RdpgfxClientContextStats) / sizeof(uint64_t);
}

const char* rdpgfx_stats_name_for_index(size_t index)
{
	if (index < RDPGFX_CODECID_MAX)
		return rdpgfx_get_codec_id_string(WINPR_ASSERTING_INT_CAST(UINT16, index));

	index -= RDPGFX_CODECID_MAX;
	if (index < RDPGFX_CMDID_MAX)
		return rdpgfx_get_cmd_id_string(WINPR_ASSERTING_INT_CAST(UINT16, index));
	if (index == RDPGFX_CMDID_MAX)
		return "RDPGFX_CMDID_INVALID";

	index -= RDPGFX_CMDID_MAX + 1;
	if (index < RDPGFX_CODECID_MAX)
	{
		if (!InitOnceExecuteOnce(&bytesGfxCodecNamesOnce, rdpgfx_stats_init_names, nullptr,
		                         nullptr))
			return "RDPGFX_STATS_UNUSED";
		return bytesGfxCodecNames[index];
	}

	index -= RDPGFX_CODECID_MAX;
	if (index == 0)
		return "RDPGFX_FRAMES_DECODED";
	if (index == 1)
		return "RDPGFX_FRAMES_UNACKNOWLEDGED";
	if (index == 2)
		return "RDPGFX_FRAME_ID_LAST";
	if (index == 3)
		return "RDPGFX_FRAME_ID_ACKED_LAST";
	if (index == 4)
		return "RDPGFX_FRAMES_ACKED";

	index -= 5;
	if (index < 1ull * RDPGFX_CODECID_MAX * RDPGFX_DECODER_STATS)
	{
		if (!InitOnceExecuteOnce(&bytesGfxCodecNamesOnce, rdpgfx_stats_init_names, nullptr,
		                         nullptr))
			return "RDPGFX_STATS_UNUSED";
		return decoderNames[index / RDPGFX_DECODER_STATS][index % RDPGFX_DECODER_STATS];
	}
	return "RDPGFX_STATS_UNUSED";
}

uint64_t rdpgfx_stats_value_for_index(RdpgfxClientContext* context, size_t index)
{
	WINPR_ASSERT(context);

	RdpgfxClientContextInt* intCtx = (RdpgfxClientContextInt*)context;

	if (index < RDPGFX_CODECID_MAX)
		return intCtx->stats.cntGfxCodecID[WINPR_ASSERTING_INT_CAST(UINT16, index)];

	index -= RDPGFX_CODECID_MAX;
	if (index <= RDPGFX_CMDID_MAX)
		return intCtx->stats.cntGfxCommandID[WINPR_ASSERTING_INT_CAST(UINT16, index)];

	index -= RDPGFX_CMDID_MAX + 1;
	if (index < RDPGFX_CODECID_MAX)
		return intCtx->stats.bytesGfxCodecID[WINPR_ASSERTING_INT_CAST(UINT16, index)];

	index -= RDPGFX_CODECID_MAX;
	if (index == 0)
		return intCtx->stats.framesDecoded;
	if (index == 1)
		return intCtx->stats.framesUnacknowledged;
	if (index == 2)
		return intCtx->stats.frameIdLast;
	if (index == 3)
		return intCtx->stats.frameIdAckedLast;
	if (index == 4)
		return intCtx->stats.framesAcked;

	index -= 5;
	if (index < 1ull * RDPGFX_CODECID_MAX * RDPGFX_DECODER_STATS)
	{
		const size_t stat = index % RDPGFX_DECODER_STATS;
		const uint64_t value = intCtx->stats.decoder[index / RDPGFX_DECODER_STATS][stat];
		if ((stat == RDPGFX_DECODER_LAST_PICTURE_NS) && (value != 0))
			return winpr_GetTickCount64NS() - value;
		return value;
	}
	return 0;
}

const char* rdpgfx_stats_decoder_note(RdpgfxClientContext* context, UINT16 codecId)
{
	if (!context || (codecId >= RDPGFX_CODECID_MAX))
		return nullptr;
	const RdpgfxClientContextInt* intCtx = (const RdpgfxClientContextInt*)context;
	return intCtx->decoderNote[codecId];
}

const char* rdpgfx_stats_decoder_backend(RdpgfxClientContext* context, UINT16 codecId)
{
	if (!context || (codecId >= RDPGFX_CODECID_MAX))
		return nullptr;
	const RdpgfxClientContextInt* intCtx = (const RdpgfxClientContextInt*)context;
	return intCtx->decoderBackend[codecId];
}

static void rdpgfx_stats_decode_result(RdpgfxClientContext* context, UINT16 codecId,
                                       const FREERDP_DECODE_RESULT* result, UINT64 decodeNS)
{
	if (!context || !result || (codecId >= RDPGFX_CODECID_MAX))
		return;

	RdpgfxClientContextInt* intCtx = (RdpgfxClientContextInt*)context;
	uint64_t* stats = intCtx->stats.decoder[codecId];

	switch (result->status)
	{
		case FREERDP_DECODE_PICTURE:
			stats[RDPGFX_DECODER_PICTURES]++;
			stats[RDPGFX_DECODER_LAST_PICTURE_NS] = winpr_GetTickCount64NS();
			break;
		case FREERDP_DECODE_FAILED:
			stats[RDPGFX_DECODER_FAILED]++;
			break;
		case FREERDP_DECODE_NO_PICTURE:
			stats[RDPGFX_DECODER_NO_PICTURE]++;
			break;
		case FREERDP_DECODE_NONE:
		default:
			return;
	}

	if (result->keyFrame)
		stats[RDPGFX_DECODER_KEY_FRAMES]++;
	if (result->fellBack)
		stats[RDPGFX_DECODER_FALLBACKS]++;
	if (result->chroma != 0)
		stats[RDPGFX_DECODER_CHROMA] = result->chroma;
	if (result->bitDepth != 0)
		stats[RDPGFX_DECODER_BIT_DEPTH] = result->bitDepth;
	stats[RDPGFX_DECODER_DECODE_NS_SUM] += decodeNS;
	if (decodeNS > stats[RDPGFX_DECODER_DECODE_NS_MAX])
		stats[RDPGFX_DECODER_DECODE_NS_MAX] = decodeNS;
	stats[RDPGFX_DECODER_HARDWARE] = (uint64_t)result->hardware;
	intCtx->decoderBackend[codecId] = result->backend;
	intCtx->decoderNote[codecId] = result->note;
}

static void rdpgfx_codecid_event(RdpgfxClientContext* context, uint32_t index, uint32_t length)
{
	if (!context)
		return;
	RdpgfxClientContextInt* intCtx = (RdpgfxClientContextInt*)context;
	WINPR_ASSERT(intCtx);
	if (index < RDPGFX_CODECID_MAX)
	{
		intCtx->stats.cntGfxCodecID[index]++;
		intCtx->stats.bytesGfxCodecID[index] += length;
	}
	else
	{
		RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;
		WINPR_ASSERT(gfx);
		WLog_Print(gfx->base.log, WLOG_WARN, "Invalid event index %" PRIu32, index);
	}
}

static void rdpgfx_stats_cmdid_event(RdpgfxClientContext* context, uint32_t index)
{
	if (!context)
		return;
	RdpgfxClientContextInt* intCtx = (RdpgfxClientContextInt*)context;
	WINPR_ASSERT(intCtx);

	if (index >= RDPGFX_CMDID_MAX)
	{
		RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;
		WINPR_ASSERT(gfx);
		WLog_Print(gfx->base.log, WLOG_WARN, "Invalid codecID %" PRIu32, index);
		index = RDPGFX_CMDID_MAX;
	}
	intCtx->stats.cntGfxCommandID[index]++;
}

static void rdpgfx_stats_frame_decoded(RdpgfxClientContext* context, UINT32 frameId)
{
	if (!context)
		return;
	RdpgfxClientContextInt* intCtx = (RdpgfxClientContextInt*)context;
	intCtx->stats.framesDecoded++;
	intCtx->stats.frameIdLast = frameId;
}

static void rdpgfx_stats_frame_acked(RdpgfxClientContext* context, UINT32 frameId)
{
	if (!context)
		return;
	RdpgfxClientContextInt* intCtx = (RdpgfxClientContextInt*)context;
	intCtx->stats.frameIdAckedLast = frameId;
	intCtx->stats.framesAcked++;
}

/* A copy: the plugin's own counter is reset before the stats are dumped on close */
static void rdpgfx_stats_frames_unacknowledged(RdpgfxClientContext* context, UINT32 frames)
{
	if (!context)
		return;
	RdpgfxClientContextInt* intCtx = (RdpgfxClientContextInt*)context;
	intCtx->stats.framesUnacknowledged = frames;
}

static BOOL delete_surface(const void* key, void* value, void* arg)
{
	const ULONG_PTR id = (ULONG_PTR)(key);
	if ((id < 1) || (id - 1 > UINT16_MAX))
		return FALSE;
	const UINT16 uid = WINPR_ASSERTING_INT_CAST(UINT16, id - 1);

	RdpgfxClientContext* context = arg;
	const RDPGFX_DELETE_SURFACE_PDU pdu = { .surfaceId = uid };

	WINPR_UNUSED(value);

	if (context)
	{
		UINT error = CHANNEL_RC_OK;
		IFCALLRET(context->DeleteSurface, error, context, &pdu);

		if (error)
		{
			RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;
			WINPR_ASSERT(gfx);
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->DeleteSurface failed with error %" PRIu32 "", error);
		}
	}
	return TRUE;
}

static void free_surfaces(RdpgfxClientContext* context, wHashTable* SurfaceTable)
{
	ULONG_PTR* pKeys = nullptr;

	WINPR_ASSERT(context);

	/* Do not use HashTable_Foreach here: it keeps the (synchronized) table locked while
	 * context->DeleteSurface is called, which acquires context->mux. All other users
	 * (GetSurfaceData, GetSurfaceIds, SetSurfaceData) take context->mux first and the
	 * table lock second, so iterate over a snapshot of the keys instead. */
	const size_t count = HashTable_GetKeys(SurfaceTable, &pKeys);

	for (size_t index = 0; index < count; index++)
	{
		if (!delete_surface((const void*)pKeys[index], nullptr, context))
		{
			RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;
			WINPR_ASSERT(gfx);
			WLog_Print(gfx->base.log, WLOG_WARN, "delete_surface failed");
			break;
		}
	}

	free(pKeys);
}

static UINT evict_cache_slots(RdpgfxClientContext* context, UINT16 MaxCacheSlots, void** CacheSlots)
{
	UINT error = CHANNEL_RC_OK;

	WINPR_ASSERT(CacheSlots);
	for (UINT16 index = 0; index < MaxCacheSlots; index++)
	{
		if (CacheSlots[index])
		{
			const RDPGFX_EVICT_CACHE_ENTRY_PDU pdu = { .cacheSlot = index + 1 };

			if (context && context->EvictCacheEntry)
			{
				const UINT rc = context->EvictCacheEntry(context, &pdu);
				if (rc != CHANNEL_RC_OK)
					error = rc;
			}

			CacheSlots[index] = nullptr;
		}
	}
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_send_caps_advertise_pdu(RdpgfxClientContext* context,
                                           const RDPGFX_CAPS_ADVERTISE_PDU* pdu)
{
	UINT error = CHANNEL_RC_OK;

	WINPR_ASSERT(pdu);
	WINPR_ASSERT(context);

	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;

	if (!gfx || !gfx->base.listener_callback)
		return ERROR_BAD_ARGUMENTS;

	memset(gfx->allowedCodecs, FALSE, sizeof(gfx->allowedCodecs));

	GENERIC_CHANNEL_CALLBACK* callback = gfx->base.listener_callback->channel_callback;

	RDPGFX_HEADER header = { .flags = 0,
		                     .cmdId = RDPGFX_CMDID_CAPSADVERTISE,
		                     .pduLength = RDPGFX_HEADER_SIZE + 2 };

	for (UINT16 index = 0; index < pdu->capsSetCount; index++)
	{
		const RDPGFX_CAPSET* capsSet = &(pdu->capsSets[index]);
		header.pduLength += RDPGFX_CAPSET_BASE_SIZE + capsSet->length;
	}

	WLog_Print(gfx->base.log, WLOG_DEBUG, "SendCapsAdvertisePdu %" PRIu16 "", pdu->capsSetCount);
	wStream* s = Stream_New(nullptr, header.pduLength);

	if (!s)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "Stream_New failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	if ((error = rdpgfx_write_header(s, &header)))
		goto fail;

	/* RDPGFX_CAPS_ADVERTISE_PDU */
	Stream_Write_UINT16(s, pdu->capsSetCount); /* capsSetCount (2 bytes) */

	for (UINT16 index = 0; index < pdu->capsSetCount; index++)
	{
		const RDPGFX_CAPSET* capsSet = &(pdu->capsSets[index]);

		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_Print(gfx->base.log, WLOG_DEBUG, "Sending %s [0x%08" PRIx32 "] flags=%s",
		           rdpgfx_caps_version_str(capsSet->version), capsSet->version,
		           rdpgfx_caps_flags_str(capsSet->flags, buffer, sizeof(buffer)));

		Stream_Write_UINT32(s, capsSet->version); /* version (4 bytes) */
		Stream_Write_UINT32(s, capsSet->length);  /* capsDataLength (4 bytes) */
		Stream_Write_UINT32(s, capsSet->flags);   /* capsData (4 bytes) */
		if (capsSet->length < 4)
			goto fail;
		Stream_Zero(s, capsSet->length - 4);
	}

	Stream_SealLength(s);
	error = callback->channel->Write(callback->channel, (UINT32)Stream_Length(s), Stream_Buffer(s),
	                                 nullptr);
fail:
	Stream_Free(s, TRUE);
	return error;
}

static BOOL rdpgfx_is_capability_filtered(RDPGFX_PLUGIN* gfx, UINT32 caps)
{
	WINPR_ASSERT(gfx);
	const UINT32 filter =
	    freerdp_settings_get_uint32(gfx->rdpcontext->settings, FreeRDP_GfxCapsFilter);
	const UINT32 capList[] = {
#if defined(WITH_GFX_AV1)
		RDPGFX_CAPVERSION_FRDP_1,
#endif
#if defined(WITH_GFX_AV2)
		RDPGFX_CAPVERSION_FRDP_2,
#endif
		RDPGFX_CAPVERSION_8,
		RDPGFX_CAPVERSION_81,
		RDPGFX_CAPVERSION_10,
		RDPGFX_CAPVERSION_101,
		RDPGFX_CAPVERSION_102,
		RDPGFX_CAPVERSION_103,
		RDPGFX_CAPVERSION_104,
		RDPGFX_CAPVERSION_105,
		RDPGFX_CAPVERSION_106,
		RDPGFX_CAPVERSION_106_ERR,
		RDPGFX_CAPVERSION_107
#if defined(WITH_GFX_AZURE)
		,
		RDPGFX_CAPVERSION_111,
		RDPGFX_CAPVERSION_112,
		RDPGFX_CAPVERSION_113,
		RDPGFX_CAPVERSION_115,
		RDPGFX_CAPVERSION_FRDP_3 /* last: the bits of the other sets keep their meaning */
#endif
	};

	for (size_t x = 0; x < ARRAYSIZE(capList); x++)
	{
		if (caps == capList[x])
			return (filter & (1u << x)) != 0;
	}

	return TRUE;
}

WINPR_ATTR_NODISCARD
static RDPGFX_CAPSET* nextCapset(RDPGFX_CAPS_ADVERTISE_PDU* pdu, size_t count)
{
	WINPR_ASSERT(pdu);
	WINPR_ASSERT(pdu->capsSets);
	WINPR_ASSERT(count > 0);
	WINPR_ASSERT(pdu->capsSetCount < count);
	if (pdu->capsSetCount >= count)
		return nullptr;
	return &pdu->capsSets[pdu->capsSetCount++];
}

/* Where a code stands in FreeRDP_GfxCodecOrder, 0 the most preferred; RDPGFX_CODEC_ORDER_MAX_SLOTS
 * for a codec not in it */
static size_t rdpgfx_codec_rank(UINT32 order, RDPGFX_CODEC_ORDER code)
{
	for (size_t x = 0; x < RDPGFX_CODEC_ORDER_MAX_SLOTS; x++)
	{
		const UINT32 slot = (order >> (4 * x)) & 0x0f;
		if (slot == RDPGFX_CODEC_ORDER_END)
			break;
		if (slot == (UINT32)code)
			return x;
	}
	return RDPGFX_CODEC_ORDER_MAX_SLOTS;
}

/* The rank of a capability set: AV2 and AV1 have one each, HEVC the 11.x ones, the others carry
 * AVC444, AVC420, RemoteFX and progressive, so they rank as the best of these */
static size_t rdpgfx_capset_rank(UINT32 order, UINT32 version)
{
	switch (version)
	{
#if defined(WITH_GFX_AV2)
		case RDPGFX_CAPVERSION_FRDP_2:
			return rdpgfx_codec_rank(order, RDPGFX_CODEC_ORDER_AV2);
#endif
#if defined(WITH_GFX_AV1)
		case RDPGFX_CAPVERSION_FRDP_1:
			return rdpgfx_codec_rank(order, RDPGFX_CODEC_ORDER_AV1);
#endif
#if defined(WITH_GFX_AZURE)
		case RDPGFX_CAPVERSION_111:
		case RDPGFX_CAPVERSION_112:
		case RDPGFX_CAPVERSION_113:
		case RDPGFX_CAPVERSION_115:
			return rdpgfx_codec_rank(order, RDPGFX_CODEC_ORDER_HEVC);
		case RDPGFX_CAPVERSION_FRDP_3:
			/* never confirmed: stays first, where a server that takes the last set it knows
			 * never looks */
			return RDPGFX_CODEC_ORDER_MAX_SLOTS + 1;
#endif
		default:
		{
			const RDPGFX_CODEC_ORDER classic[] = { RDPGFX_CODEC_ORDER_AVC444,
				                                   RDPGFX_CODEC_ORDER_AVC420,
				                                   RDPGFX_CODEC_ORDER_RFX,
				                                   RDPGFX_CODEC_ORDER_PROGRESSIVE };
			size_t rank = RDPGFX_CODEC_ORDER_MAX_SLOTS;
			for (size_t x = 0; x < ARRAYSIZE(classic); x++)
				rank = MIN(rank, rdpgfx_codec_rank(order, classic[x]));
			return rank;
		}
	}
}

/* With FreeRDP_GfxCodecOrder the sets go out with the most preferred last: a server takes the
 * last set it supports (FreeRDP's convention, as today's ascending list ends with FRDP_2). Sets
 * of one rank keep their order. Without an order nothing moves. */
static void rdpgfx_order_capsets(RDPGFX_CAPS_ADVERTISE_PDU* pdu, UINT32 order)
{
	WINPR_ASSERT(pdu);
	if (order == 0)
		return;

	for (size_t x = 1; x < pdu->capsSetCount; x++)
	{
		const RDPGFX_CAPSET set = pdu->capsSets[x];
		const size_t rank = rdpgfx_capset_rank(order, set.version);
		size_t y = x;
		while ((y > 0) && (rdpgfx_capset_rank(order, pdu->capsSets[y - 1].version) < rank))
		{
			pdu->capsSets[y] = pdu->capsSets[y - 1];
			y--;
		}
		pdu->capsSets[y] = set;
	}
}

#if defined(WITH_GFX_AZURE)
/* Only offer HEVC if it can be decoded: a server confirming it sends HEVC420 frames. */
WINPR_ATTR_NODISCARD
static BOOL rdpgfx_hevc_enabled(RDPGFX_PLUGIN* gfx, const rdpSettings* settings)
{
	WINPR_ASSERT(gfx);

	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC))
		return FALSE;
	if (freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_HEVC_I420, FALSE))
		return TRUE;

	WLog_Print(gfx->base.log, WLOG_WARN,
	           "HEVC mode enabled, but decoder does not support it. Disabling.");
	return FALSE;
}

/* HEVC:<chroma>:10 asked (GfxHEVCBitDepth 10) and this computer can't decode it: the session does
 * not start, and the log says which modes it can decode instead. Asked here, on the channel's
 * thread, not while parsing (client/common/test/no-decoder-probe.cmake says why). */
static void rdpgfx_hevc_10bit_refuse(RDPGFX_PLUGIN* gfx, BOOL i444)
{
	WINPR_ASSERT(gfx);
	const FreeRDP_CodecFlags want =
	    i444 ? FREERDP_CODEC_HEVC_I444_10BIT : FREERDP_CODEC_HEVC_I420_10BIT;
	const struct
	{
		FreeRDP_CodecFlags codec;
		const char* name;
	} modes[] = { { FREERDP_CODEC_HEVC_I444, "HEVC:i444:8" },
		          { FREERDP_CODEC_HEVC_I420_10BIT, "HEVC:i420:10" },
		          { FREERDP_CODEC_HEVC_I420, "HEVC:i420:8" } };
	char ask[128] = WINPR_C_ARRAY_INIT;
	size_t used = 0;
	size_t count = 0;
	for (size_t x = 0; x < ARRAYSIZE(modes); x++)
	{
		if ((modes[x].codec == want) ||
		    !freerdp_codec_supported(gfx->rdpcontext, modes[x].codec, FALSE))
			continue;
		const char* sep = (count == 0) ? "Ask for " : ", or ";
		const int rc = _snprintf(&ask[used], sizeof(ask) - used, "%s%s", sep, modes[x].name);
		if ((rc < 0) || ((size_t)rc >= sizeof(ask) - used))
			break;
		used += (size_t)rc;
		count++;
	}
	if (count > 0)
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "This computer can't decode HEVC %s 10-bit, so the client did not start. %s, "
		           "or leave the bit depth out to get the best this computer can decode.",
		           i444 ? "4:4:4" : "4:2:0", ask);
	else
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "This computer can't decode HEVC %s 10-bit, so the client did not start. Leave "
		           "the bit depth out to get the best this computer can decode.",
		           i444 ? "4:4:4" : "4:2:0");
	freerdp_set_last_error_if_not(gfx->rdpcontext, FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT);
	(void)freerdp_abort_connect_context(gfx->rdpcontext);
}
#endif

/* A codec /gfx named, in the form it was named (FreeRDP_GfxCodecChromaNamed: HEVC:i444 is 4:4:4,
 * a bare HEVC either chroma): its name as people read it, and whether this computer decodes it */
static BOOL rdpgfx_named_decodable(RDPGFX_PLUGIN* gfx, UINT32 codec, char* name, size_t size)
{
	WINPR_ASSERT(gfx);
	rdpContext* ctx = gfx->rdpcontext;
	const rdpSettings* settings = ctx->settings;
	const UINT32 named = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecChromaNamed);
	const BOOL chroma = (named & (1u << codec)) != 0;
	BOOL i444 = FALSE;
	const char* what = "";
	FreeRDP_CodecFlags flag = 0;
	switch (codec)
	{
		/* a codec not built in: no flag for it, and nothing decodes it */
		case RDPGFX_CODEC_ORDER_HEVC:
#if defined(WITH_GFX_AZURE)
			i444 = chroma && freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
			what = "HEVC";
			flag = i444 ? FREERDP_CODEC_HEVC_I444 : FREERDP_CODEC_HEVC_I420;
			break;
#else
			(void)_snprintf(name, size, "HEVC");
			return FALSE;
#endif
		case RDPGFX_CODEC_ORDER_AV1:
#if defined(WITH_GFX_AV1)
			i444 =
			    chroma && (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV1Profile) == 1);
			if (freerdp_settings_get_uint32(settings, FreeRDP_GfxAV1BitDepth) == 10)
			{
				(void)_snprintf(name, size, "AV1%s 10-bit", i444 ? " 4:4:4" : " 4:2:0");
				return freerdp_codec_supported(
				    ctx, i444 ? FREERDP_CODEC_AV1_I444_10BIT : FREERDP_CODEC_AV1_I420_10BIT, FALSE);
			}
			what = "AV1";
			flag = i444 ? FREERDP_CODEC_AV1_I444 : FREERDP_CODEC_AV1_I420;
			break;
#else
			(void)_snprintf(name, size, "AV1");
			return FALSE;
#endif
		case RDPGFX_CODEC_ORDER_AV2:
#if defined(WITH_GFX_AV2)
			i444 =
			    chroma && (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV2Profile) == 1);
			if (freerdp_settings_get_uint32(settings, FreeRDP_GfxAV2BitDepth) == 10)
			{
				(void)_snprintf(name, size, "AV2%s 10-bit", i444 ? " 4:4:4" : " 4:2:0");
				return freerdp_codec_supported(
				    ctx, i444 ? FREERDP_CODEC_AV2_I444_10BIT : FREERDP_CODEC_AV2_I420_10BIT, FALSE);
			}
			what = "AV2";
			flag = i444 ? FREERDP_CODEC_AV2_I444 : FREERDP_CODEC_AV2_I420;
			break;
#else
			(void)_snprintf(name, size, "AV2");
			return FALSE;
#endif
		case RDPGFX_CODEC_ORDER_AVC420:
			(void)_snprintf(name, size, "AVC420");
			return freerdp_codec_supported(ctx, FREERDP_CODEC_AVC420, FALSE);
		case RDPGFX_CODEC_ORDER_AVC444:
			(void)_snprintf(name, size, "AVC444");
			return freerdp_codec_supported(ctx, FREERDP_CODEC_AVC444, FALSE);
		case RDPGFX_CODEC_ORDER_RFX:
			(void)_snprintf(name, size, "RemoteFX");
			return TRUE;
		case RDPGFX_CODEC_ORDER_PROGRESSIVE:
			(void)_snprintf(name, size, "progressive");
			return TRUE;
		default:
			(void)_snprintf(name, size, "codec %" PRIu32, codec);
			return TRUE;
	}
	(void)_snprintf(name, size, "%s%s", what, chroma ? (i444 ? " 4:4:4" : " 4:2:0") : "");
	return freerdp_codec_supported(ctx, flag, FALSE);
}

/* The codecs /gfx named, with the strict check on (a codec named): when
 * this computer decodes none of them in the form named, the session does not start and the log
 * says what was asked, what is missing and what it decodes instead. Offering what was not asked
 * for would be a fallback (Boss Cong, 2026-12-02: "once specified, no fallback"). The 10-bit
 * HEVC case is rdpgfx_hevc_10bit_refuse's. TRUE: refused. */
static BOOL rdpgfx_named_refuse(RDPGFX_PLUGIN* gfx)
{
	WINPR_ASSERT(gfx);
	rdpContext* ctx = gfx->rdpcontext;
	if (!freerdp_settings_get_bool(ctx->settings, FreeRDP_GfxCodecStrict))
		return FALSE;

	char asked[160] = WINPR_C_ARRAY_INIT;
	size_t used = 0;
	size_t named = 0;
	UINT32 order = freerdp_settings_get_uint32(ctx->settings, FreeRDP_GfxCodecOrder);
	for (size_t x = 0; x < RDPGFX_CODEC_ORDER_MAX_SLOTS; x++, order >>= 4)
	{
		const UINT32 codec = order & 0x0F;
		if (codec == RDPGFX_CODEC_ORDER_END)
			break;
		char name[32] = WINPR_C_ARRAY_INIT;
		if (rdpgfx_named_decodable(gfx, codec, name, sizeof(name)))
			return FALSE;
		const int rc =
		    _snprintf(&asked[used], sizeof(asked) - used, "%s%s", (used > 0) ? " or " : "", name);
		if ((rc > 0) && ((size_t)rc < sizeof(asked) - used))
			used += (size_t)rc;
		named++;
	}
	if (used == 0)
		return FALSE; /* nothing named */

	/* what it decodes, as /gfx names it */
	const struct
	{
		FreeRDP_CodecFlags codec;
		const char* name;
	} forms[] = {
#if defined(WITH_GFX_AZURE)
		{ FREERDP_CODEC_HEVC_I444, "HEVC:i444" }, { FREERDP_CODEC_HEVC_I420, "HEVC:i420" },
#endif
#if defined(WITH_GFX_AV1)
		{ FREERDP_CODEC_AV1_I444, "AV1:i444" },   { FREERDP_CODEC_AV1_I420, "AV1:i420" },
#endif
#if defined(WITH_GFX_AV2)
		{ FREERDP_CODEC_AV2_I444, "AV2:i444" },   { FREERDP_CODEC_AV2_I420, "AV2:i420" },
#endif
		{ FREERDP_CODEC_AVC444, "AVC444" },       { FREERDP_CODEC_AVC420, "AVC420" }
	};
	char decodes[160] = WINPR_C_ARRAY_INIT;
	size_t have = 0;
	for (size_t x = 0; x < ARRAYSIZE(forms); x++)
	{
		if (!freerdp_codec_supported(ctx, forms[x].codec, FALSE))
			continue;
		const int rc = _snprintf(&decodes[have], sizeof(decodes) - have, "%s, ", forms[x].name);
		if ((rc > 0) && ((size_t)rc < sizeof(decodes) - have))
			have += (size_t)rc;
	}
	char reason[512] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(
	    reason, sizeof(reason),
	    "This computer can't decode %s, the %s you named with /gfx, so the client did "
	    "not start. It decodes: %sRFX. Name one of those, or leave the codec out to let "
	    "the server choose.",
	    asked, (named > 1) ? "codecs" : "codec", decodes);
	WLog_Print(gfx->base.log, WLOG_ERROR, "%s", reason);
	/* the client's error dialog says it, not only the log (the first reason wins) */
	if (!freerdp_settings_get_string(ctx->settings, FreeRDP_GfxCodecStrictReason) &&
	    !freerdp_settings_set_string(ctx->settings, FreeRDP_GfxCodecStrictReason, reason))
		WLog_Print(gfx->base.log, WLOG_WARN, "the reason was not kept for the error dialog");
	freerdp_set_last_error_if_not(ctx, FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT);
	(void)freerdp_abort_connect_context(ctx);
	return TRUE;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
/* An RDPGFX_CAPVERSION_8 to _115 set: one of Microsoft's, whose server may send AVC, RemoteFX and
 * progressive in it (and HEVC from 11.2 on) */
static BOOL rdpgfx_classic_version(UINT32 version)
{
#if defined(WITH_GFX_AZURE)
	return (version >= RDPGFX_CAPVERSION_8) && (version <= RDPGFX_CAPVERSION_115);
#else
	return (version >= RDPGFX_CAPVERSION_8) && (version <= RDPGFX_CAPVERSION_107);
#endif
}

/* whether a server that confirms this set can send one of the codecs /gfx named (the named
 * chroma included), as the strict check in libfreerdp/gdi/gfx_strict.c reads a confirmed set */
static BOOL rdpgfx_capset_carries_named(const rdpSettings* settings, const RDPGFX_CAPSET* set,
                                        UINT32 named)
{
	const UINT32 chromaNamed = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecChromaNamed);
	const BOOL classic = rdpgfx_classic_version(set->version);
	const BOOL avc = classic && (set->version >= RDPGFX_CAPVERSION_10) &&
	                 ((set->flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0);
	if (((named & (1u << RDPGFX_CODEC_ORDER_AVC444)) != 0) && avc)
		return TRUE;
	if (((named & (1u << RDPGFX_CODEC_ORDER_AVC420)) != 0) &&
	    (avc || ((set->version == RDPGFX_CAPVERSION_81) &&
	             ((set->flags & RDPGFX_CAPS_FLAG_AVC420_ENABLED) != 0))))
		return TRUE;
	if (((named & ((1u << RDPGFX_CODEC_ORDER_RFX) | (1u << RDPGFX_CODEC_ORDER_PROGRESSIVE))) !=
	     0) &&
	    classic)
		return TRUE;
#if defined(WITH_GFX_AZURE)
	if (((named & (1u << RDPGFX_CODEC_ORDER_HEVC)) != 0) && classic &&
	    (set->version >= RDPGFX_CAPVERSION_112) &&
	    ((set->flags & RDPGFX_CAPS_FLAG_HEVC_ENABLE) != 0))
	{
		const BOOL i444 = ((chromaNamed & (1u << RDPGFX_CODEC_ORDER_HEVC)) != 0) &&
		                  freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
		if (!i444 || ((set->version == RDPGFX_CAPVERSION_115) &&
		              ((set->flags & RDPGFX_CAPS_FLAG_HEVC_I444) != 0)))
			return TRUE;
	}
#endif
#if defined(WITH_GFX_AV1)
	if (((named & (1u << RDPGFX_CODEC_ORDER_AV1)) != 0) &&
	    (set->version == RDPGFX_CAPVERSION_FRDP_1))
	{
		const BOOL i444 = ((chromaNamed & (1u << RDPGFX_CODEC_ORDER_AV1)) != 0) &&
		                  (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV1Profile) == 1);
		if (!i444 || ((set->flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0))
			return TRUE;
	}
#endif
#if defined(WITH_GFX_AV2)
	if (((named & (1u << RDPGFX_CODEC_ORDER_AV2)) != 0) &&
	    (set->version == RDPGFX_CAPVERSION_FRDP_2))
	{
		const BOOL i444 = ((chromaNamed & (1u << RDPGFX_CODEC_ORDER_AV2)) != 0) &&
		                  (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV2Profile) == 1);
		if (!i444 || ((set->flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0))
			return TRUE;
	}
#endif
	return FALSE;
}

/* With the strict check on (a codec named with /gfx), the client offers only what it keeps (the
 * owner, 2026-12-02: "once specified, no fallback"): a server confirms one set and may send any
 * codec that set allows, so every set that would let it send a codec not named is changed or left
 * out. MS-RDPEGFX has one way to allow AVC420 without AVC444: the 8.1 set with AVC420_ENABLED. In
 * the 10.x and 11.x sets AVC is one switch (AVC_DISABLED; 10.1 has no flags at all), so without
 * AVC444 named they go with AVC_DISABLED (10.1 not at all), and a set that then carries no named
 * codec is left out: /gfx:AVC420 alone offers 8.1 only, /gfx:HEVC,AVC420 the 11.2+ sets with HEVC
 * and 8.1, and a server without HEVC confirms 8.1 (one that knows no 11.x set can confirm nothing
 * else; FreeRDP's shadow server tries the sets of the codecs it sends first). The 8.1 set allows
 * AVC420 only when it is named. Nothing changes without a named codec, or when no set would be
 * left (the strict check then ends the session with the reason).
 * @return FALSE when no set carries a named codec */
static BOOL rdpgfx_strict_capsets(const rdpSettings* settings, RDPGFX_CAPS_ADVERTISE_PDU* pdu)
{
	WINPR_ASSERT(settings);
	WINPR_ASSERT(pdu);
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecStrict))
		return TRUE;
	UINT32 named = 0;
	UINT32 order = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder);
	for (size_t x = 0; x < RDPGFX_CODEC_ORDER_MAX_SLOTS; x++, order >>= 4)
	{
		const UINT32 codec = order & 0x0F;
		if (codec == RDPGFX_CODEC_ORDER_END)
			break;
		named |= 1u << codec;
	}
	if (named == 0)
		return TRUE;
	const BOOL avc420 = (named & (1u << RDPGFX_CODEC_ORDER_AVC420)) != 0;
	const BOOL avc444 = (named & (1u << RDPGFX_CODEC_ORDER_AVC444)) != 0;

	RDPGFX_CAPSET kept[RDPGFX_NUMBER_CAPSETS] = WINPR_C_ARRAY_INIT;
	UINT16 count = 0;
	UINT16 confirmable = 0;
	for (size_t x = 0; (x < pdu->capsSetCount) && (count < ARRAYSIZE(kept)); x++)
	{
		RDPGFX_CAPSET set = pdu->capsSets[x];
#if defined(WITH_GFX_AZURE)
		/* information only, never confirmed: HEVC 10-bit for the HEVC sets that are kept (the
		 * kit's .6 round: dropped, a server sent 8-bit HEVC to /gfx:HEVC:i444:10 and the
		 * strict check ended the session) */
		if (set.version == RDPGFX_CAPVERSION_FRDP_3)
		{
			kept[count++] = set;
			continue;
		}
#endif
		if ((set.version == RDPGFX_CAPVERSION_81) && !avc420)
			set.flags &= ~RDPGFX_CAPS_FLAG_AVC420_ENABLED;
		if (rdpgfx_classic_version(set.version) && (set.version >= RDPGFX_CAPVERSION_10) && !avc444)
		{
			if (set.version == RDPGFX_CAPVERSION_101)
				continue;
			set.flags |= RDPGFX_CAPS_FLAG_AVC_DISABLED;
			set.flags &= ~RDPGFX_CAPS_FLAG_AVC_THINCLIENT;
#if defined(WITH_GFX_AZURE)
			set.flags &= ~RDPGFX_CAPS_FLAG_AVCMM_ENABLE;
#endif
		}
		if (!rdpgfx_capset_carries_named(settings, &set, named))
			continue;
		kept[count++] = set;
		confirmable++;
	}
	if (confirmable == 0)
		return FALSE;
	for (size_t x = 0; x < count; x++)
		pdu->capsSets[x] = kept[x];
	pdu->capsSetCount = count;
	return TRUE;
}

/* The capability sets of these settings, RDPGFX_NUMBER_CAPSETS at most, the most preferred last.
 * At a login a named codec this computer does not decode ends the session with the reason; else
 * it is ERROR_NOT_SUPPORTED and nothing else happens. */
WINPR_ATTR_NODISCARD
static UINT rdpgfx_supported_caps(RDPGFX_PLUGIN* gfx, const rdpSettings* settings, BOOL login,
                                  RDPGFX_CAPS_ADVERTISE_PDU* pdu)
{
	WINPR_ASSERT(gfx);
	WINPR_ASSERT(settings);
	WINPR_ASSERT(pdu);

#if defined(WITH_GFX_AZURE)
	const BOOL hevc = rdpgfx_hevc_enabled(gfx, settings);
	const BOOL hevc444 = hevc && freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444) &&
	                     freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_HEVC_I444, FALSE);

	/* FreeRDP's HEVC information, first in the list: info only, a server never confirms it */
	const UINT32 hevcDepth = freerdp_settings_get_uint32(settings, FreeRDP_GfxHEVCBitDepth);
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC) && (hevcDepth == 10))
	{
		const BOOL i444 = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
		if (!freerdp_codec_supported(
		        gfx->rdpcontext,
		        i444 ? FREERDP_CODEC_HEVC_I444_10BIT : FREERDP_CODEC_HEVC_I420_10BIT, FALSE))
		{
			if (!login)
				return ERROR_NOT_SUPPORTED;
			rdpgfx_hevc_10bit_refuse(gfx, i444);
			return ERROR_CANCELLED;
		}
	}
	if (hevc && !rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_FRDP_3))
	{
		const BOOL tenBit =
		    (hevcDepth != 8) &&
		    freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_HEVC_I420_10BIT, FALSE) &&
		    (!hevc444 ||
		     freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_HEVC_I444_10BIT, FALSE));
		/* what /gfx named, so a server never has to guess it from the sets offered: a named
		 * form is honoured or the session ends, an open one is the server's choice. Always
		 * with HEVC on, RDPGFX_CAPS_FLAG_HEVC_NAMING saying the naming bits are meaningful
		 * (an FRDP_3 of an older client only said 10-bit) */
		const UINT32 chromaNamed =
		    freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecChromaNamed);
		UINT32 flags = RDPGFX_CAPS_FLAG_HEVC_NAMING;
		if (tenBit)
			flags |= RDPGFX_CAPS_FLAG_HEVC_10BIT;
		if ((chromaNamed & (1u << RDPGFX_CODEC_ORDER_HEVC)) != 0)
			flags |= RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED;
		if (hevcDepth != 0)
			flags |= RDPGFX_CAPS_FLAG_HEVC_DEPTH_NAMED;
		RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
		if (!capsSet)
			return ERROR_BAD_CONFIGURATION;
		capsSet->version = RDPGFX_CAPVERSION_FRDP_3;
		capsSet->length = 0x4;
		capsSet->flags = flags;
	}
#endif
	if (login && rdpgfx_named_refuse(gfx))
		return ERROR_CANCELLED;

	if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_8))
	{
		RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
		if (!capsSet)
			return ERROR_BAD_CONFIGURATION;
		capsSet->version = RDPGFX_CAPVERSION_8;
		capsSet->length = 4;
		capsSet->flags = 0;

		if (freerdp_settings_get_bool(settings, FreeRDP_GfxThinClient))
			capsSet->flags |= RDPGFX_CAPS_FLAG_THINCLIENT;

		/* in CAPVERSION_8 the spec says that we should not have both
		 * thinclient and smallcache (and thinclient implies a small cache)
		 */
		if (freerdp_settings_get_bool(settings, FreeRDP_GfxSmallCache) &&
		    !freerdp_settings_get_bool(settings, FreeRDP_GfxThinClient))
			capsSet->flags |= RDPGFX_CAPS_FLAG_SMALL_CACHE;
	}

	if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_81))
	{
		RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
		if (!capsSet)
			return ERROR_BAD_CONFIGURATION;
		capsSet->version = RDPGFX_CAPVERSION_81;
		capsSet->length = 4;
		capsSet->flags = 0;

		if (freerdp_settings_get_bool(settings, FreeRDP_GfxThinClient))
			capsSet->flags |= RDPGFX_CAPS_FLAG_THINCLIENT;

		if (freerdp_settings_get_bool(settings, FreeRDP_GfxSmallCache))
			capsSet->flags |= RDPGFX_CAPS_FLAG_SMALL_CACHE;

		if (freerdp_settings_get_bool(settings, FreeRDP_GfxH264) &&
		    freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AVC420, FALSE))
			capsSet->flags |= RDPGFX_CAPS_FLAG_AVC420_ENABLED;
	}

	UINT32 caps10Flags = 0;
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxH264) ||
	    freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444))
	{
		if (freerdp_settings_get_bool(settings, FreeRDP_GfxSmallCache))
			caps10Flags |= RDPGFX_CAPS_FLAG_SMALL_CACHE;

		if (!freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444) ||
		    !freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AVC444, FALSE))
			caps10Flags |= RDPGFX_CAPS_FLAG_AVC_DISABLED;
	}

	if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_10))
	{
		RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
		if (!capsSet)
			return ERROR_BAD_CONFIGURATION;
		capsSet->version = RDPGFX_CAPVERSION_10;
		capsSet->length = 4;
		capsSet->flags = caps10Flags;
	}

	if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_101))
	{
		RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
		if (!capsSet)
			return ERROR_BAD_CONFIGURATION;
		capsSet->version = RDPGFX_CAPVERSION_101;
		capsSet->length = 0x10;
		capsSet->flags = 0;
	}

	if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_102))
	{
		RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
		if (!capsSet)
			return ERROR_BAD_CONFIGURATION;
		capsSet->version = RDPGFX_CAPVERSION_102;
		capsSet->length = 0x4;
		capsSet->flags = caps10Flags;
	}

	if (freerdp_settings_get_bool(settings, FreeRDP_GfxThinClient))
	{
		if ((caps10Flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0)
			caps10Flags |= RDPGFX_CAPS_FLAG_AVC_THINCLIENT;
	}

	if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_103))
	{
		RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
		if (!capsSet)
			return ERROR_BAD_CONFIGURATION;
		capsSet->version = RDPGFX_CAPVERSION_103;
		capsSet->length = 0x4;
		capsSet->flags = caps10Flags & ~RDPGFX_CAPS_FLAG_SMALL_CACHE;
	}

	if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_104))
	{
		RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
		if (!capsSet)
			return ERROR_BAD_CONFIGURATION;
		capsSet->version = RDPGFX_CAPVERSION_104;
		capsSet->length = 0x4;
		capsSet->flags = caps10Flags;
	}

	/* The following capabilities expect support for image scaling.
	 * Disable these for builds that do not have support for that.
	 */
	if (freerdp_image_scaling_supported())
	{
		if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_105))
		{
			RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
			if (!capsSet)
				return ERROR_BAD_CONFIGURATION;
			capsSet->version = RDPGFX_CAPVERSION_105;
			capsSet->length = 0x4;
			capsSet->flags = caps10Flags;
		}

		if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_106))
		{
			RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
			if (!capsSet)
				return ERROR_BAD_CONFIGURATION;
			capsSet->version = RDPGFX_CAPVERSION_106;
			capsSet->length = 0x4;
			capsSet->flags = caps10Flags;
		}

		if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_106_ERR))
		{
			RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
			if (!capsSet)
				return ERROR_BAD_CONFIGURATION;
			capsSet->version = RDPGFX_CAPVERSION_106_ERR;
			capsSet->length = 0x4;
			capsSet->flags = caps10Flags;
		}
	}

	if (!rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_107))
	{
		RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
		if (!capsSet)
			return ERROR_BAD_CONFIGURATION;
		capsSet->version = RDPGFX_CAPVERSION_107;
		capsSet->length = 0x4;
		capsSet->flags = caps10Flags;
		if (!freerdp_image_scaling_supported())
			capsSet->flags |= RDPGFX_CAPS_FLAG_SCALEDMAP_DISABLE;
	}

#if defined(WITH_GFX_AZURE)
	/* The 11.x sets need image scaling, except when HEVC is asked for and can be decoded: HEVC
	 * comes only in them, so a client that cannot scale (FreeRDP Web) offers them for HEVC too,
	 * with RDPGFX_CAPS_FLAG_SCALEDMAP_DISABLE as 10.7. A client that asks for no HEVC offers
	 * what it did before. */
	if (freerdp_image_scaling_supported() || hevc)
	{
		const UINT32 caps[] = { RDPGFX_CAPVERSION_111, RDPGFX_CAPVERSION_112, RDPGFX_CAPVERSION_113,
			                    RDPGFX_CAPVERSION_115 };

		for (size_t x = 0; x < ARRAYSIZE(caps); x++)
		{
			const UINT32 cap = caps[x];

			if (rdpgfx_is_capability_filtered(gfx, cap))
				continue;

			/* the flags differ between the versions, keep them out of caps10Flags */
			UINT32 flags = caps10Flags;

			/* HEVC420 is valid from RDPGFX_CAPVERSION_112 on. AVC stays enabled: the server
			 * falls back to it if it has no HEVC encoder. */
			if (hevc && (cap >= RDPGFX_CAPVERSION_112))
				flags |= RDPGFX_CAPS_FLAG_HEVC_ENABLE;

			/* HEVC444 is only valid in RDPGFX_CAPVERSION_115 */
			if (hevc444 && (cap >= RDPGFX_CAPVERSION_115))
				flags |= RDPGFX_CAPS_FLAG_HEVC_I444;

			/* AVC mixed mode is valid in RDPGFX_CAPVERSION_113 and RDPGFX_CAPVERSION_115.
			 * The server then mixes AVC420 or AVC444 regions with the other codecs on a
			 * surface, all of which are decoded already, so offer it whenever AVC is. */
			if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAVCMM))
			{
				if ((cap >= RDPGFX_CAPVERSION_113) &&
				    ((flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0))
					flags |= RDPGFX_CAPS_FLAG_AVCMM_ENABLE;
			}

			RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
			if (!capsSet)
				return ERROR_BAD_CONFIGURATION;
			capsSet->version = cap;
			capsSet->length = 0x4;
			capsSet->flags = flags;
			if (!freerdp_image_scaling_supported())
				capsSet->flags |= RDPGFX_CAPS_FLAG_SCALEDMAP_DISABLE;
		}
	}
#endif

#if defined(WITH_GFX_AV1)
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV1))
	{
		if (freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AV1_I420, FALSE) &&
		    !rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_FRDP_1))
		{
			RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
			if (!capsSet)
				return ERROR_BAD_CONFIGURATION;
			capsSet->version = RDPGFX_CAPVERSION_FRDP_1;
			capsSet->length = 0x4;

			/* 4:4:4 only when the decoder has it and the user did not ask for 4:2:0: a server
			 * set for 4:2:0 refuses a set that offers it */
			const BOOL i444 =
			    freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AV1_I444, FALSE) &&
			    (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV1Profile) != 0);
			capsSet->flags = caps10Flags | (i444 ? RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED
			                                     : RDPGFX_CAPS_FLAG_AV1_I444_DISABLED);

			/* 10-bit: offered when every form offered decodes it, unless AV1:<chroma>:8 was
			 * named; named with AV1:<chroma>:10, which a server must send or leave unconfirmed */
			const UINT32 depth = freerdp_settings_get_uint32(settings, FreeRDP_GfxAV1BitDepth);
			const BOOL ten =
			    (depth != 8) &&
			    freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AV1_I420_10BIT, FALSE) &&
			    (!i444 ||
			     freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AV1_I444_10BIT, FALSE));
			if (ten)
				capsSet->flags |= RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED;
			if (ten && (depth == 10))
				capsSet->flags |= RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED;

			if (!freerdp_image_scaling_supported())
				capsSet->flags |= RDPGFX_CAPS_FLAG_SCALEDMAP_DISABLE;
		}
	}
#endif

#if defined(WITH_GFX_AV2)
	/* A capability set of its own: a server that confirms it may send AV2, and one that does
	 * not know it never confirms it. */
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2))
	{
		if (freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AV2_I420, FALSE) &&
		    !rdpgfx_is_capability_filtered(gfx, RDPGFX_CAPVERSION_FRDP_2))
		{
			RDPGFX_CAPSET* capsSet = nextCapset(pdu, RDPGFX_NUMBER_CAPSETS);
			if (!capsSet)
				return ERROR_BAD_CONFIGURATION;
			capsSet->version = RDPGFX_CAPVERSION_FRDP_2;
			capsSet->length = 0x4;

			/* as for AV1; the decoder dav2d has no AV2 4:4:4 */
			const BOOL i444 =
			    freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AV2_I444, FALSE) &&
			    (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV2Profile) != 0);
			capsSet->flags = caps10Flags | (i444 ? RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED
			                                     : RDPGFX_CAPS_FLAG_AV1_I444_DISABLED);

			/* 10-bit, the same three bits as AV1's in their own set: offered when every form
			 * offered decodes it, unless AV2:<chroma>:8 was named; named with AV2:<chroma>:10 */
			const UINT32 depth = freerdp_settings_get_uint32(settings, FreeRDP_GfxAV2BitDepth);
			const BOOL ten =
			    (depth != 8) &&
			    freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AV2_I420_10BIT, FALSE) &&
			    (!i444 ||
			     freerdp_codec_supported(gfx->rdpcontext, FREERDP_CODEC_AV2_I444_10BIT, FALSE));
			if (ten)
				capsSet->flags |= RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED;
			if (ten && (depth == 10))
				capsSet->flags |= RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED;

			if (!freerdp_image_scaling_supported())
				capsSet->flags |= RDPGFX_CAPS_FLAG_SCALEDMAP_DISABLE;
		}
	}
#endif

	if (!rdpgfx_strict_capsets(settings, pdu) && !login)
		return ERROR_NOT_SUPPORTED;
	rdpgfx_order_capsets(pdu, freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder));
	return CHANNEL_RC_OK;
}

static UINT rdpgfx_send_supported_caps(GENERIC_CHANNEL_CALLBACK* callback)
{
	RDPGFX_CAPSET capsSets[RDPGFX_NUMBER_CAPSETS] = WINPR_C_ARRAY_INIT;

	if (!callback)
		return ERROR_BAD_ARGUMENTS;

	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	if (!gfx)
		return ERROR_BAD_CONFIGURATION;

	RdpgfxClientContext* context = gfx->context;

	if (!context)
		return ERROR_BAD_CONFIGURATION;

	RDPGFX_CAPS_ADVERTISE_PDU pdu = { .capsSetCount = 0, .capsSets = capsSets };
	const UINT error = rdpgfx_supported_caps(gfx, gfx->rdpcontext->settings, TRUE, &pdu);
	if (error != CHANNEL_RC_OK)
		return error;
	return IFCALLRESULT(ERROR_BAD_CONFIGURATION, context->CapsAdvertise, context, &pdu);
}

/* RdpgfxClientContext::Offer */
static UINT rdpgfx_offer(RdpgfxClientContext* context, const rdpSettings* settings,
                         RDPGFX_CAPSET* sets, size_t* count)
{
	if (!context || !context->handle || !settings || !sets || !count)
		return ERROR_BAD_ARGUMENTS;

	RDPGFX_CAPSET capsSets[RDPGFX_NUMBER_CAPSETS] = WINPR_C_ARRAY_INIT;
	RDPGFX_CAPS_ADVERTISE_PDU pdu = { .capsSetCount = 0, .capsSets = capsSets };
	const UINT error =
	    rdpgfx_supported_caps((RDPGFX_PLUGIN*)context->handle, settings, FALSE, &pdu);
	if (error != CHANNEL_RC_OK)
		return error;
	if (pdu.capsSetCount > *count)
		return ERROR_INSUFFICIENT_BUFFER;
	memcpy(sets, capsSets, sizeof(RDPGFX_CAPSET) * pdu.capsSetCount);
	*count = pdu.capsSetCount;
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_caps_confirm_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;

	RDPGFX_CAPSET capsSet = WINPR_C_ARRAY_INIT;
	RDPGFX_CAPS_CONFIRM_PDU pdu = { .capsSet = &capsSet };

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 12))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT32(s, capsSet.version); /* version (4 bytes) */
	Stream_Read_UINT32(s, capsSet.length);  /* capsDataLength (4 bytes) */
	Stream_Read_UINT32(s, capsSet.flags);   /* capsData (4 bytes) */
#if defined(WITH_GFX_AZURE)
	if (capsSet.version == RDPGFX_CAPVERSION_FRDP_3)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "the server confirmed RDPGFX_CAPVERSION_FRDP_3, which is information only");
		return ERROR_INVALID_DATA;
	}
#endif
	gfx->TotalDecodedFrames = 0;
	gfx->ConnectionCaps = capsSet;
	if (context)
		context->ConfirmedCaps = capsSet;
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;

		WLog_Print(gfx->base.log, WLOG_DEBUG,
		           "RecvCapsConfirmPdu: version: %s [0x%08" PRIX32 "] flags: %s",
		           rdpgfx_caps_version_str(capsSet.version), capsSet.version,
		           rdpgfx_caps_flags_str(capsSet.flags, buffer, sizeof(buffer)));
	}
	memset(gfx->allowedCodecs, TRUE, sizeof(gfx->allowedCodecs));

	gfx->allowedCodecs[RDPGFX_CODECID_AVC420] = FALSE;
	gfx->allowedCodecs[RDPGFX_CODECID_AVC444] = FALSE;
	gfx->allowedCodecs[RDPGFX_CODECID_AVC444v2] = FALSE;
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
	gfx->allowedCodecs[RDPGFX_CODECID_AV1] = FALSE;
#endif

	if (capsSet.version >= RDPGFX_CAPVERSION_10)
	{
		if ((capsSet.flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0)
		{
			WLog_Print(gfx->base.log, WLOG_INFO, "AVC not disabled by server");
			gfx->allowedCodecs[RDPGFX_CODECID_AVC420] = TRUE;
			gfx->allowedCodecs[RDPGFX_CODECID_AVC444] = TRUE;
		}
	}

	if (capsSet.version >= RDPGFX_CAPVERSION_103)
	{
		if ((capsSet.flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0)
			gfx->allowedCodecs[RDPGFX_CODECID_AVC444v2] = TRUE;
	}

	if (capsSet.version == RDPGFX_CAPVERSION_81)
	{
		if ((capsSet.flags & RDPGFX_CAPS_FLAG_AVC420_ENABLED) != 0)
		{
			WLog_Print(gfx->base.log, WLOG_INFO, "AVC420 enabled by server");
			gfx->allowedCodecs[RDPGFX_CODECID_AVC420] = TRUE;
		}
	}

#if defined(WITH_GFX_AV1)
	if (capsSet.version == RDPGFX_CAPVERSION_FRDP_1)
	{
		gfx->allowedCodecs[RDPGFX_CODECID_AV1] = TRUE;
		WLog_Print(gfx->base.log, WLOG_INFO, "AV1 confirmed by server: %s",
		           ((capsSet.flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0) ? "10-bit"
		                                                                         : "8-bit");
	}
#endif
#if defined(WITH_GFX_AV2)
	if (capsSet.version == RDPGFX_CAPVERSION_FRDP_2)
	{
		gfx->allowedCodecs[RDPGFX_CODECID_AV1] = TRUE;
		WLog_Print(gfx->base.log, WLOG_INFO, "AV2 confirmed by server: %s",
		           ((capsSet.flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0) ? "10-bit"
		                                                                         : "8-bit");
	}
#endif

#if defined(WITH_GFX_AZURE)
	gfx->allowedCodecs[RDPGFX_CODECID_HEVC420] = FALSE;
	gfx->allowedCodecs[RDPGFX_CODECID_HEVC444] = FALSE;

	if (capsSet.version >= RDPGFX_CAPVERSION_112)
	{
		if ((capsSet.flags & RDPGFX_CAPS_FLAG_HEVC_ENABLE) != 0)
		{
			WLog_Print(gfx->base.log, WLOG_INFO, "HEVC confirmed by server");
			gfx->allowedCodecs[RDPGFX_CODECID_HEVC420] = TRUE;

			/* HEVC444 is only valid in RDPGFX_CAPVERSION_115 and needs HEVC enabled */
			if ((capsSet.version >= RDPGFX_CAPVERSION_115) &&
			    ((capsSet.flags & RDPGFX_CAPS_FLAG_HEVC_I444) != 0))
			{
				WLog_Print(gfx->base.log, WLOG_INFO, "HEVC I444 confirmed by server");
				gfx->allowedCodecs[RDPGFX_CODECID_HEVC444] = TRUE;
			}
		}
	}
#endif

	if (!context)
		return ERROR_BAD_CONFIGURATION;

	IFCALL(context->Confirming, context, &capsSet);
	return IFCALLRESULT(CHANNEL_RC_OK, context->CapsConfirm, context, &pdu);
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_send_frame_acknowledge_pdu(RdpgfxClientContext* context,
                                              const RDPGFX_FRAME_ACKNOWLEDGE_PDU* pdu)
{
	UINT error = 0;

	if (!context || !pdu)
		return ERROR_BAD_ARGUMENTS;

	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;

	if (!gfx || !gfx->base.listener_callback)
		return ERROR_BAD_CONFIGURATION;

	GENERIC_CHANNEL_CALLBACK* callback = gfx->base.listener_callback->channel_callback;

	if (!callback)
		return ERROR_BAD_CONFIGURATION;

	const RDPGFX_HEADER header = { .flags = 0,
		                           .cmdId = RDPGFX_CMDID_FRAMEACKNOWLEDGE,
		                           .pduLength = RDPGFX_HEADER_SIZE + 12 };

	WLog_Print(gfx->base.log, WLOG_TRACE, "SendFrameAcknowledgePdu: %" PRIu32 "", pdu->frameId);

	wStream* s = Stream_New(nullptr, header.pduLength);

	if (!s)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "Stream_New failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	if ((error = rdpgfx_write_header(s, &header)))
		goto fail;

	/* RDPGFX_FRAME_ACKNOWLEDGE_PDU */
	Stream_Write_UINT32(s, pdu->queueDepth);         /* queueDepth (4 bytes) */
	Stream_Write_UINT32(s, pdu->frameId);            /* frameId (4 bytes) */
	Stream_Write_UINT32(s, pdu->totalFramesDecoded); /* totalFramesDecoded (4 bytes) */
	error = callback->channel->Write(callback->channel, (UINT32)Stream_Length(s), Stream_Buffer(s),
	                                 nullptr);

	if (error == CHANNEL_RC_OK) /* frame successfully acked */
	{
		gfx->UnacknowledgedFrames--;
		rdpgfx_stats_frames_unacknowledged(context, gfx->UnacknowledgedFrames);
		rdpgfx_stats_frame_acked(context, pdu->frameId);
	}

fail:
	Stream_Free(s, TRUE);
	return error;
}

static UINT rdpgfx_send_qoe_frame_acknowledge_pdu(RdpgfxClientContext* context,
                                                  const RDPGFX_QOE_FRAME_ACKNOWLEDGE_PDU* pdu)
{
	UINT error = CHANNEL_RC_OK;
	const RDPGFX_HEADER header = { .flags = 0,
		                           .cmdId = RDPGFX_CMDID_QOEFRAMEACKNOWLEDGE,
		                           .pduLength = RDPGFX_HEADER_SIZE + 12 };

	if (!context || !pdu)
		return ERROR_BAD_ARGUMENTS;

	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;

	if (!gfx || !gfx->base.listener_callback)
		return ERROR_BAD_CONFIGURATION;

	GENERIC_CHANNEL_CALLBACK* callback = gfx->base.listener_callback->channel_callback;

	if (!callback)
		return ERROR_BAD_CONFIGURATION;

	WLog_Print(gfx->base.log, WLOG_TRACE, "SendQoeFrameAcknowledgePdu: %" PRIu32 "", pdu->frameId);
	wStream* s = Stream_New(nullptr, header.pduLength);

	if (!s)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "Stream_New failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	if ((error = rdpgfx_write_header(s, &header)))
		goto fail;

	/* RDPGFX_FRAME_ACKNOWLEDGE_PDU */
	Stream_Write_UINT32(s, pdu->frameId);
	Stream_Write_UINT32(s, pdu->timestamp);
	Stream_Write_UINT16(s, pdu->timeDiffSE);
	Stream_Write_UINT16(s, pdu->timeDiffEDR);
	error = callback->channel->Write(callback->channel, (UINT32)Stream_Length(s), Stream_Buffer(s),
	                                 nullptr);
fail:
	Stream_Free(s, TRUE);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_reset_graphics_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_RESET_GRAPHICS_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);

	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	WINPR_ASSERT(gfx);

	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;
	GraphicsResetEventArgs graphicsReset = WINPR_C_ARRAY_INIT;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 12))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT32(s, pdu.width);        /* width (4 bytes) */
	Stream_Read_UINT32(s, pdu.height);       /* height (4 bytes) */
	Stream_Read_UINT32(s, pdu.monitorCount); /* monitorCount (4 bytes) */

	if ((pdu.width == 0) || (pdu.height == 0) || (pdu.monitorCount == 0))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->ResetGraphics Width[%" PRIu32 "], Height[%" PRIu32
		           "] or monitorCount[%" PRIu32 " is 0",
		           pdu.width, pdu.height, pdu.monitorCount);
		return ERROR_INVALID_DATA;
	}
	if ((pdu.width > MAX_SURFACE_SIZE) || (pdu.height > MAX_SURFACE_SIZE) ||
	    (pdu.monitorCount > MAX_MONITOR_COUNT))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->ResetGraphics Width[%" PRIu32 "], Height[%" PRIu32 "] > %" PRIu32
		           " or monitorCount[%" PRIu32 " > %" PRIu32,
		           pdu.width, pdu.height, MAX_SURFACE_SIZE, pdu.monitorCount, MAX_MONITOR_COUNT);
		return ERROR_INVALID_DATA;
	}

	if (!Stream_CheckAndLogRequiredLengthOfSizeWLog(gfx->base.log, s, pdu.monitorCount, 20ull))
		return ERROR_INVALID_DATA;

	pdu.monitorDefArray = (MONITOR_DEF*)calloc(pdu.monitorCount, sizeof(MONITOR_DEF));

	if (!pdu.monitorDefArray)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "calloc failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	for (UINT32 index = 0; index < pdu.monitorCount; index++)
	{
		MONITOR_DEF* monitor = &(pdu.monitorDefArray[index]);
		Stream_Read_INT32(s, monitor->left);   /* left (4 bytes) */
		Stream_Read_INT32(s, monitor->top);    /* top (4 bytes) */
		Stream_Read_INT32(s, monitor->right);  /* right (4 bytes) */
		Stream_Read_INT32(s, monitor->bottom); /* bottom (4 bytes) */
		Stream_Read_UINT32(s, monitor->flags); /* flags (4 bytes) */
	}

	const size_t size = (RDPGFX_HEADER_SIZE + 12ULL + (pdu.monitorCount * 20ULL));
	if (size > 340)
	{
		free(pdu.monitorDefArray);
		return CHANNEL_RC_NULL_DATA;
	}
	const size_t pad = 340ULL - size;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, (size_t)pad))
	{
		free(pdu.monitorDefArray);
		return CHANNEL_RC_NO_MEMORY;
	}

	Stream_Seek(s, pad); /* pad (total size is 340 bytes) */
	WLog_Print(gfx->base.log, WLOG_DEBUG,
	           "RecvResetGraphicsPdu: width: %" PRIu32 " height: %" PRIu32 " count: %" PRIu32 "",
	           pdu.width, pdu.height, pdu.monitorCount);

	for (UINT32 index = 0; index < pdu.monitorCount; index++)
	{
		MONITOR_DEF* monitor = &(pdu.monitorDefArray[index]);
		WLog_Print(gfx->base.log, WLOG_TRACE,
		           "RecvResetGraphicsPdu: monitor left:%" PRIi32 " top:%" PRIi32 " right:%" PRIi32
		           " bottom:%" PRIi32 " flags:0x%" PRIx32 "",
		           monitor->left, monitor->top, monitor->right, monitor->bottom, monitor->flags);
	}

	if (context)
	{
		IFCALLRET(context->ResetGraphics, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->ResetGraphics failed with error %" PRIu32 "", error);
	}

	free(pdu.monitorDefArray);

	/* some listeners may be interested (namely the display channel) */
	if (error == CHANNEL_RC_OK)
	{
		EventArgsInit(&graphicsReset, "libfreerdp");
		graphicsReset.width = pdu.width;
		graphicsReset.height = pdu.height;
		if (PubSub_OnGraphicsReset(gfx->rdpcontext->pubSub, gfx->rdpcontext, &graphicsReset) < 0)
			return ERROR_INTERNAL_ERROR;
	}
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_evict_cache_entry_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_EVICT_CACHE_ENTRY_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 2))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.cacheSlot); /* cacheSlot (2 bytes) */
	WLog_Print(gfx->base.log, WLOG_DEBUG, "RecvEvictCacheEntryPdu: cacheSlot: %" PRIu16 "",
	           pdu.cacheSlot);

	if (context)
	{
		IFCALLRET(context->EvictCacheEntry, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->EvictCacheEntry failed with error %" PRIu32 "", error);
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_save_persistent_cache(RDPGFX_PLUGIN* gfx)
{
	UINT error = CHANNEL_RC_OK;

	WINPR_ASSERT(gfx);
	WINPR_ASSERT(gfx->rdpcontext);
	rdpSettings* settings = gfx->rdpcontext->settings;
	RdpgfxClientContext* context = gfx->context;

	WINPR_ASSERT(context);
	WINPR_ASSERT(settings);

	if (!freerdp_settings_get_bool(settings, FreeRDP_BitmapCachePersistEnabled))
		return CHANNEL_RC_OK;

	const char* BitmapCachePersistFile =
	    freerdp_settings_get_string(settings, FreeRDP_BitmapCachePersistFile);
	if (!BitmapCachePersistFile)
		return CHANNEL_RC_OK;

	if (!context->ExportCacheEntry)
		return CHANNEL_RC_INITIALIZATION_ERROR;

	rdpPersistentCache* persistent = persistent_cache_new();

	if (!persistent)
		return CHANNEL_RC_NO_MEMORY;

	if (persistent_cache_open(persistent, BitmapCachePersistFile, TRUE, 3) < 1)
	{
		error = CHANNEL_RC_INITIALIZATION_ERROR;
		goto fail;
	}

	for (UINT16 idx = 0; idx < gfx->MaxCacheSlots; idx++)
	{
		if (gfx->CacheSlots[idx])
		{
			const UINT16 cacheSlot = idx;
			PERSISTENT_CACHE_ENTRY cacheEntry = WINPR_C_ARRAY_INIT;

			if (context->ExportCacheEntry(context, cacheSlot, &cacheEntry) != CHANNEL_RC_OK)
				continue;

			if (persistent_cache_write_entry(persistent, &cacheEntry) < 0)
				goto fail;
		}
	}

	persistent_cache_free(persistent);

	return error;
fail:
	persistent_cache_free(persistent);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_send_cache_import_offer_pdu(RdpgfxClientContext* context,
                                               const RDPGFX_CACHE_IMPORT_OFFER_PDU* pdu)
{
	UINT error = CHANNEL_RC_OK;

	if (!context || !pdu)
		return ERROR_BAD_ARGUMENTS;

	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;

	if (!gfx || !gfx->base.listener_callback)
		return ERROR_BAD_CONFIGURATION;

	GENERIC_CHANNEL_CALLBACK* callback = gfx->base.listener_callback->channel_callback;

	if (!callback)
		return ERROR_BAD_CONFIGURATION;

	const RDPGFX_HEADER header = { .flags = 0,
		                           .cmdId = RDPGFX_CMDID_CACHEIMPORTOFFER,
		                           .pduLength =
		                               RDPGFX_HEADER_SIZE + 2ul + pdu->cacheEntriesCount * 12ul };

	WLog_Print(gfx->base.log, WLOG_DEBUG, "SendCacheImportOfferPdu: cacheEntriesCount: %" PRIu16 "",
	           pdu->cacheEntriesCount);
	wStream* s = Stream_New(nullptr, header.pduLength);

	if (!s)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "Stream_New failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	if ((error = rdpgfx_write_header(s, &header)))
		goto fail;

	if (pdu->cacheEntriesCount <= 0)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "Invalid cacheEntriesCount: %" PRIu16 "",
		           pdu->cacheEntriesCount);
		error = ERROR_INVALID_DATA;
		goto fail;
	}

	/* cacheEntriesCount (2 bytes) */
	Stream_Write_UINT16(s, pdu->cacheEntriesCount);

	for (UINT16 index = 0; index < pdu->cacheEntriesCount; index++)
	{
		const RDPGFX_CACHE_ENTRY_METADATA* cacheEntry = &(pdu->cacheEntries[index]);
		Stream_Write_UINT64(s, cacheEntry->cacheKey);     /* cacheKey (8 bytes) */
		Stream_Write_UINT32(s, cacheEntry->bitmapLength); /* bitmapLength (4 bytes) */
	}

	error = callback->channel->Write(callback->channel, (UINT32)Stream_Length(s), Stream_Buffer(s),
	                                 nullptr);

fail:
	Stream_Free(s, TRUE);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_send_cache_offer(RDPGFX_PLUGIN* gfx)
{
	int count = 0;
	UINT error = CHANNEL_RC_OK;
	PERSISTENT_CACHE_ENTRY entry = WINPR_C_ARRAY_INIT;
	RDPGFX_CACHE_IMPORT_OFFER_PDU* offer = nullptr;

	WINPR_ASSERT(gfx);
	WINPR_ASSERT(gfx->rdpcontext);

	RdpgfxClientContext* context = gfx->context;
	rdpSettings* settings = gfx->rdpcontext->settings;

	if (!freerdp_settings_get_bool(settings, FreeRDP_BitmapCachePersistEnabled))
		return CHANNEL_RC_OK;

	const char* BitmapCachePersistFile =
	    freerdp_settings_get_string(settings, FreeRDP_BitmapCachePersistFile);
	if (!BitmapCachePersistFile)
		return CHANNEL_RC_OK;

	rdpPersistentCache* persistent = persistent_cache_new();

	if (!persistent)
		return CHANNEL_RC_NO_MEMORY;

	if (persistent_cache_open(persistent, BitmapCachePersistFile, FALSE, 3) < 1)
	{
		error = CHANNEL_RC_INITIALIZATION_ERROR;
		goto fail;
	}

	if (persistent_cache_get_version(persistent) != 3)
	{
		error = ERROR_INVALID_DATA;
		goto fail;
	}

	count = persistent_cache_get_count(persistent);
	if (count < 0)
	{
		error = ERROR_INVALID_DATA;
		goto fail;
	}

	if (count >= RDPGFX_CACHE_ENTRY_MAX_COUNT)
		count = RDPGFX_CACHE_ENTRY_MAX_COUNT - 1;

	if (count > gfx->MaxCacheSlots)
		count = gfx->MaxCacheSlots;

	offer = (RDPGFX_CACHE_IMPORT_OFFER_PDU*)calloc(1, sizeof(RDPGFX_CACHE_IMPORT_OFFER_PDU));
	if (!offer)
	{
		error = CHANNEL_RC_NO_MEMORY;
		goto fail;
	}

	WINPR_ASSERT(count <= UINT16_MAX);
	offer->cacheEntriesCount = (UINT16)count;

	WLog_Print(gfx->base.log, WLOG_DEBUG, "Sending Cache Import Offer: %d", count);

	for (int idx = 0; idx < count; idx++)
	{
		if (persistent_cache_read_entry(persistent, &entry) < 1)
		{
			error = ERROR_INVALID_DATA;
			goto fail;
		}

		offer->cacheEntries[idx].cacheKey = entry.key64;
		offer->cacheEntries[idx].bitmapLength = entry.size;
	}

	if (offer->cacheEntriesCount > 0)
	{
		error = rdpgfx_send_cache_import_offer_pdu(context, offer);
		if (error != CHANNEL_RC_OK)
		{
			WLog_Print(gfx->base.log, WLOG_ERROR, "Failed to send cache import offer PDU");
			goto fail;
		}
	}

fail:
	persistent_cache_free(persistent);
	free(offer);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_load_cache_import_reply(RDPGFX_PLUGIN* gfx,
                                           const RDPGFX_CACHE_IMPORT_REPLY_PDU* reply)
{
	UINT error = CHANNEL_RC_OK;
	rdpPersistentCache* persistent = nullptr;
	WINPR_ASSERT(gfx);
	WINPR_ASSERT(gfx->rdpcontext);
	rdpSettings* settings = gfx->rdpcontext->settings;
	RdpgfxClientContext* context = gfx->context;

	WINPR_ASSERT(settings);
	WINPR_ASSERT(reply);
	if (!freerdp_settings_get_bool(settings, FreeRDP_BitmapCachePersistEnabled))
		return CHANNEL_RC_OK;

	const char* BitmapCachePersistFile =
	    freerdp_settings_get_string(settings, FreeRDP_BitmapCachePersistFile);
	if (!BitmapCachePersistFile)
		return CHANNEL_RC_OK;

	persistent = persistent_cache_new();

	if (!persistent)
		return CHANNEL_RC_NO_MEMORY;

	if (persistent_cache_open(persistent, BitmapCachePersistFile, FALSE, 3) < 1)
	{
		error = CHANNEL_RC_INITIALIZATION_ERROR;
		goto fail;
	}

	if (persistent_cache_get_version(persistent) != 3)
	{
		error = ERROR_INVALID_DATA;
		goto fail;
	}

	int count = persistent_cache_get_count(persistent);

	count = (count < reply->importedEntriesCount) ? count : reply->importedEntriesCount;

	WLog_Print(gfx->base.log, WLOG_DEBUG, "Receiving Cache Import Reply: %d", count);

	for (int idx = 0; idx < count; idx++)
	{
		PERSISTENT_CACHE_ENTRY entry = WINPR_C_ARRAY_INIT;
		if (persistent_cache_read_entry(persistent, &entry) < 1)
		{
			error = ERROR_INVALID_DATA;
			goto fail;
		}

		const UINT16 cacheSlot = reply->cacheSlots[idx];
		if (context && context->ImportCacheEntry)
		{
			error = context->ImportCacheEntry(context, cacheSlot, &entry);
			if (error != CHANNEL_RC_OK)
				break;
		}
	}

	persistent_cache_free(persistent);

	return error;
fail:
	persistent_cache_free(persistent);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_cache_import_reply_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_CACHE_IMPORT_REPLY_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 2))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.importedEntriesCount); /* cacheSlot (2 bytes) */

	if (!Stream_CheckAndLogRequiredLengthOfSizeWLog(gfx->base.log, s, pdu.importedEntriesCount,
	                                                2ull))
		return ERROR_INVALID_DATA;

	if (pdu.importedEntriesCount > RDPGFX_CACHE_ENTRY_MAX_COUNT)
		return ERROR_INVALID_DATA;

	for (UINT16 idx = 0; idx < pdu.importedEntriesCount; idx++)
	{
		Stream_Read_UINT16(s, pdu.cacheSlots[idx]); /* cacheSlot (2 bytes) */
	}

	WLog_Print(gfx->base.log, WLOG_TRACE,
	           "RecvCacheImportReplyPdu: importedEntriesCount: %" PRIu16 "",
	           pdu.importedEntriesCount);

	error = rdpgfx_load_cache_import_reply(gfx, &pdu);

	if (error)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "rdpgfx_load_cache_import_reply failed with error %" PRIu32 "", error);
		return error;
	}

	if (context)
	{
		IFCALLRET(context->CacheImportReply, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->CacheImportReply failed with error %" PRIu32 "", error);
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_create_surface_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_CREATE_SURFACE_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 7))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId);  /* surfaceId (2 bytes) */
	Stream_Read_UINT16(s, pdu.width);      /* width (2 bytes) */
	Stream_Read_UINT16(s, pdu.height);     /* height (2 bytes) */
	Stream_Read_UINT8(s, pdu.pixelFormat); /* RDPGFX_PIXELFORMAT (1 byte) */

	if ((pdu.width == 0) || (pdu.height == 0))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->RecvCreateSurfacePdu Width[%" PRIu32 "], Height[%" PRIu32 "] is 0",
		           pdu.width, pdu.height);
		return ERROR_INVALID_DATA;
	}
	if ((pdu.width > MAX_SURFACE_SIZE) || (pdu.height > MAX_SURFACE_SIZE))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->RecvCreateSurfacePdu Width[%" PRIu32 "], Height[%" PRIu32
		           "] > %" PRIu32,
		           pdu.width, pdu.height, MAX_SURFACE_SIZE);
		return ERROR_INVALID_DATA;
	}

	WLog_Print(gfx->base.log, WLOG_DEBUG,
	           "RecvCreateSurfacePdu: surfaceId: %" PRIu16 " width: %" PRIu16 " height: %" PRIu16
	           " pixelFormat: 0x%02" PRIX8 "",
	           pdu.surfaceId, pdu.width, pdu.height, pdu.pixelFormat);

	if (context)
	{
		/* create surface PDU sometimes happens for surface ID that are already in use and have not
		 * been removed yet. Ensure that there is no surface with the new ID by trying to remove it
		 * manually.
		 */
		RDPGFX_DELETE_SURFACE_PDU deletePdu = { pdu.surfaceId };
		const UINT drc = IFCALLRESULT(CHANNEL_RC_OK, context->DeleteSurface, context, &deletePdu);
		if (drc != CHANNEL_RC_OK)
			WLog_Print(gfx->base.log, WLOG_WARN,
			           "context->DeleteSurface failed with error %" PRIu32 ", ignoring", drc);

		IFCALLRET(context->CreateSurface, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->CreateSurface failed with error %" PRIu32 "", error);
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_delete_surface_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_DELETE_SURFACE_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 2))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId); /* surfaceId (2 bytes) */
	WLog_Print(gfx->base.log, WLOG_DEBUG, "RecvDeleteSurfacePdu: surfaceId: %" PRIu16 "",
	           pdu.surfaceId);

	if (context)
	{
		IFCALLRET(context->DeleteSurface, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->DeleteSurface failed with error %" PRIu32 "", error);
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_start_frame_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_START_FRAME_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, RDPGFX_START_FRAME_PDU_SIZE))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT32(s, pdu.timestamp); /* timestamp (4 bytes) */
	Stream_Read_UINT32(s, pdu.frameId);   /* frameId (4 bytes) */
	WLog_Print(gfx->base.log, WLOG_TRACE,
	           "RecvStartFramePdu: frameId: %" PRIu32 " timestamp: 0x%08" PRIX32 "", pdu.frameId,
	           pdu.timestamp);
	gfx->StartDecodingTime = GetTickCount64();

	if (context)
	{
		IFCALLRET(context->StartFrame, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->StartFrame failed with error %" PRIu32 "", error);
	}

	gfx->UnacknowledgedFrames++;
	rdpgfx_stats_frames_unacknowledged(context, gfx->UnacknowledgedFrames);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_end_frame_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_END_FRAME_PDU pdu = WINPR_C_ARRAY_INIT;
	RDPGFX_FRAME_ACKNOWLEDGE_PDU ack = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, RDPGFX_END_FRAME_PDU_SIZE))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT32(s, pdu.frameId); /* frameId (4 bytes) */
	WLog_Print(gfx->base.log, WLOG_TRACE, "RecvEndFramePdu: frameId: %" PRIu32 "", pdu.frameId);

	const UINT64 start = GetTickCount64();
	if (context)
	{
		IFCALLRET(context->EndFrame, error, context, &pdu);

		if (error)
		{
			WLog_Print(gfx->base.log, WLOG_ERROR, "context->EndFrame failed with error %" PRIu32 "",
			           error);
			return error;
		}
	}
	const UINT64 end = GetTickCount64();
	const UINT64 EndFrameTime = end - start;
	gfx->TotalDecodedFrames++;
	rdpgfx_stats_frame_decoded(context, pdu.frameId);

	if (!gfx->sendFrameAcks)
		return error;

	ack.frameId = pdu.frameId;
	ack.totalFramesDecoded = gfx->TotalDecodedFrames;

	if (gfx->suspendFrameAcks)
	{
		ack.queueDepth = SUSPEND_FRAME_ACKNOWLEDGEMENT;

		if (gfx->TotalDecodedFrames == 1)
			if ((error = rdpgfx_send_frame_acknowledge_pdu(context, &ack)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_send_frame_acknowledge_pdu failed with error %" PRIu32 "",
				           error);
	}
	else
	{
		ack.queueDepth = QUEUE_DEPTH_UNAVAILABLE;

		if ((error = rdpgfx_send_frame_acknowledge_pdu(context, &ack)))
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "rdpgfx_send_frame_acknowledge_pdu failed with error %" PRIu32 "", error);
	}

	switch (gfx->ConnectionCaps.version)
	{
#if defined(WITH_GFX_AV1)
		case RDPGFX_CAPVERSION_FRDP_1:
#endif
#if defined(WITH_GFX_AV2)
		case RDPGFX_CAPVERSION_FRDP_2:
#endif
		case RDPGFX_CAPVERSION_10:
		case RDPGFX_CAPVERSION_102:
		case RDPGFX_CAPVERSION_103:
		case RDPGFX_CAPVERSION_104:
		case RDPGFX_CAPVERSION_105:
		case RDPGFX_CAPVERSION_106:
		case RDPGFX_CAPVERSION_106_ERR:
		case RDPGFX_CAPVERSION_107:
#if defined(WITH_GFX_AZURE)
		case RDPGFX_CAPVERSION_111:
		case RDPGFX_CAPVERSION_112:
		case RDPGFX_CAPVERSION_113:
		case RDPGFX_CAPVERSION_115:
#endif
			if (freerdp_settings_get_bool(gfx->rdpcontext->settings, FreeRDP_GfxSendQoeAck))
			{
				RDPGFX_QOE_FRAME_ACKNOWLEDGE_PDU qoe = WINPR_C_ARRAY_INIT;
				UINT64 diff = (GetTickCount64() - gfx->StartDecodingTime);

				if (diff > 65000)
					diff = 0;

				qoe.frameId = pdu.frameId;
				qoe.timestamp = gfx->StartDecodingTime % UINT32_MAX;
				qoe.timeDiffSE = WINPR_ASSERTING_INT_CAST(UINT16, diff);
				qoe.timeDiffEDR = WINPR_ASSERTING_INT_CAST(UINT16, EndFrameTime);

				if ((error = rdpgfx_send_qoe_frame_acknowledge_pdu(context, &qoe)))
					WLog_Print(gfx->base.log, WLOG_ERROR,
					           "rdpgfx_send_qoe_frame_acknowledge_pdu failed with error %" PRIu32
					           "",
					           error);
			}

			break;

		default:
			break;
	}

	return error;
}

/**
 * The server restarts the graphics pipeline and asks for the capabilities again. It then confirms
 * one, resets the graphics and creates its surfaces anew, so the ones we still hold are dropped
 * here.
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_caps_reset_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);

	/* the PDU has no body, tolerate one */
	if (!Stream_SafeSeek(s, Stream_GetRemainingLength(s)))
		return ERROR_INVALID_DATA;

	WLog_Print(gfx->base.log, WLOG_DEBUG, "RecvCapsResetPdu: sending the capabilities again");

	free_surfaces(gfx->context, gfx->SurfaceTable);
	const UINT error = evict_cache_slots(gfx->context, gfx->MaxCacheSlots, gfx->CacheSlots);
	if (error)
	{
		// print error, but don't consider this a hard failure
		WLog_Print(gfx->base.log, WLOG_ERROR, "evict_cache_slots failed with error %" PRIu32 "",
		           error);
	}
	gfx->UnacknowledgedFrames = 0;
	gfx->TotalDecodedFrames = 0;

	return rdpgfx_send_supported_caps(callback);
}

WINPR_ATTR_NODISCARD
static BOOL rdpgfx_codec_has_region_data_embedded(UINT16 codecId)
{
	switch (codecId)
	{
		case RDPGFX_CODECID_AVC420:
		case RDPGFX_CODECID_AVC444:
		case RDPGFX_CODECID_AVC444v2:
#if defined(WITH_GFX_AZURE)
		case RDPGFX_CODECID_HEVC420:
		case RDPGFX_CODECID_HEVC444:
#endif
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
		case RDPGFX_CODECID_AV1:
#endif
			return TRUE;
		default:
			return FALSE;
	}
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
/* A surface command that was read but could not be decoded (an unknown codec, a broken
 * bitstream, a surface the server never created) costs that command, not the channel: the
 * PDU is fully read, so the next one, and the frame's end, still follow. The server is not
 * told: the frame is still acknowledged, so its flow control goes on, and the area stays as
 * it was until the server updates it again. Running out of memory still ends the channel. */
WINPR_ATTR_NODISCARD
static UINT rdpgfx_surface_command_result(RDPGFX_PLUGIN* gfx, const RDPGFX_SURFACE_COMMAND* cmd,
                                          UINT error)
{
	WINPR_ASSERT(gfx);
	WINPR_ASSERT(cmd);

	switch (error)
	{
		case CHANNEL_RC_OK:
		case CHANNEL_RC_NO_MEMORY:
		case ERROR_NOT_ENOUGH_MEMORY:
		case ERROR_OUTOFMEMORY:
			return error;
		default:
			WLog_Print(gfx->base.log, WLOG_WARN,
			           "dropped a surface command (surface %" PRIu32 ", codec 0x%04" PRIX32
			           "): error %" PRIu32,
			           cmd->surfaceId, cmd->codecId, error);
			return CHANNEL_RC_OK;
	}
}

static UINT rdpgfx_recv_wire_to_surface_1_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_SURFACE_COMMAND cmd = WINPR_C_ARRAY_INIT;
	RDPGFX_WIRE_TO_SURFACE_PDU_1 pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	UINT error = 0;

	WINPR_ASSERT(gfx);
	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, RDPGFX_WIRE_TO_SURFACE_PDU_1_SIZE))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId);  /* surfaceId (2 bytes) */
	Stream_Read_UINT16(s, pdu.codecId);    /* codecId (2 bytes) */
	Stream_Read_UINT8(s, pdu.pixelFormat); /* pixelFormat (1 byte) */

	if ((error = rdpgfx_read_rect16(
	         gfx->base.log, s, &(pdu.destRect),
	         rdpgfx_codec_has_region_data_embedded(pdu.codecId)))) /* destRect (8 bytes) */
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "rdpgfx_read_rect16 failed with error %" PRIu32 "",
		           error);
		return error;
	}

	Stream_Read_UINT32(s, pdu.bitmapDataLength); /* bitmapDataLength (4 bytes) */

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, pdu.bitmapDataLength))
		return ERROR_INVALID_DATA;

	pdu.bitmapData = Stream_Pointer(s);
	Stream_Seek(s, pdu.bitmapDataLength);

	WLog_Print(gfx->base.log, WLOG_TRACE,
	           "RecvWireToSurface1Pdu: surfaceId: %" PRIu16 " codecId: %s (0x%04" PRIX16
	           ") pixelFormat: 0x%02" PRIX8 " "
	           "destRect: left: %" PRIu16 " top: %" PRIu16 " right: %" PRIu16 " bottom: %" PRIu16
	           " bitmapDataLength: %" PRIu32 "",
	           pdu.surfaceId, rdpgfx_get_codec_id_string(pdu.codecId), pdu.codecId, pdu.pixelFormat,
	           pdu.destRect.left, pdu.destRect.top, pdu.destRect.right, pdu.destRect.bottom,
	           pdu.bitmapDataLength);
	cmd.surfaceId = pdu.surfaceId;
	cmd.codecId = pdu.codecId;
	cmd.contextId = 0;

#if defined(WITH_GFX_AV2)
	/* Compatibility for xrdp and FreeRDP hosts on the AV2 wire form from before #13925 was
	 * merged: they send AV2 with codec ID 0x0002, the merged form carries it in
	 * RDPGFX_CODECID_AV1 under RDPGFX_CAPVERSION_FRDP_2. Read 0x0002 as that, and only when
	 * FRDP_2 was confirmed; anywhere else 0x0002 stays an unknown codec. */
	if ((cmd.codecId == RDPGFX_CODECID_AV2_PRE_MERGE) &&
	    (gfx->ConnectionCaps.version == RDPGFX_CAPVERSION_FRDP_2))
		cmd.codecId = RDPGFX_CODECID_AV1;
#endif

	switch (pdu.pixelFormat)
	{
		case GFX_PIXEL_FORMAT_XRGB_8888:
			cmd.format = PIXEL_FORMAT_BGRX32;
			break;

		case GFX_PIXEL_FORMAT_ARGB_8888:
			cmd.format = PIXEL_FORMAT_BGRA32;
			break;

		default:
			return ERROR_INVALID_DATA;
	}

	cmd.left = pdu.destRect.left;
	cmd.top = pdu.destRect.top;
	cmd.right = pdu.destRect.right;
	cmd.bottom = pdu.destRect.bottom;
	cmd.width = cmd.right - cmd.left;
	cmd.height = cmd.bottom - cmd.top;
	cmd.length = pdu.bitmapDataLength;
	cmd.data = pdu.bitmapData;
	cmd.extra = nullptr;

	if (cmd.right < cmd.left)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "RecvWireToSurface1Pdu right=%" PRIu32 " < left=%" PRIu32, cmd.right, cmd.left);
		return ERROR_INVALID_DATA;
	}
	if (cmd.bottom < cmd.top)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "RecvWireToSurface1Pdu bottom=%" PRIu32 " < top=%" PRIu32, cmd.bottom, cmd.top);
		return ERROR_INVALID_DATA;
	}

	if ((error = rdpgfx_decode(gfx, &cmd)))
		WLog_Print(gfx->base.log, WLOG_ERROR, "rdpgfx_decode failed with error %" PRIu32 "!",
		           error);

	return rdpgfx_surface_command_result(gfx, &cmd, error);
}

WINPR_ATTR_NODISCARD
static BOOL checkSurfaceCommand(const RDPGFX_PLUGIN* gfx, const RDPGFX_SURFACE_COMMAND* cmd)
{
	switch (cmd->codecId)
	{
		case RDPGFX_CODECID_UNCOMPRESSED:
		case RDPGFX_CODECID_CAVIDEO:
		case RDPGFX_CODECID_CLEARCODEC:
		case RDPGFX_CODECID_PLANAR:
		case RDPGFX_CODECID_AVC420:
		case RDPGFX_CODECID_ALPHA:
		case RDPGFX_CODECID_AVC444:
		case RDPGFX_CODECID_AVC444v2:
		case RDPGFX_CODECID_CAPROGRESSIVE:
		case RDPGFX_CODECID_CAPROGRESSIVE_V2:
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
		case RDPGFX_CODECID_AV1:
#endif
#if defined(WITH_GFX_AZURE)
		case RDPGFX_CODECID_HEVC420:
		case RDPGFX_CODECID_HEVC444:
#endif
			if (!gfx->allowedCodecs[cmd->codecId])
			{
				char buffer[128] = WINPR_C_ARRAY_INIT;
				WLog_Print(
				    gfx->base.log, WLOG_ERROR,
				    "RDPGFX_SURFACE_COMMAND::codecId %s not allowed with %s [%s]",
				    rdpgfx_get_codec_id_string(WINPR_ASSERTING_INT_CAST(UINT16, cmd->codecId)),
				    rdpgfx_caps_version_str(gfx->ConnectionCaps.version),
				    rdpgfx_caps_flags_str(gfx->ConnectionCaps.flags, buffer, sizeof(buffer)));
				return FALSE;
			}
			return TRUE;
		default:
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "Unknown RDPGFX_SURFACE_COMMAND::codecId %" PRIu32, cmd->codecId);
			return FALSE;
	}
}

UINT logSurfaceCommand(RDPGFX_PLUGIN* gfx, const RDPGFX_SURFACE_COMMAND* cmd)
{
	WINPR_ASSERT(gfx);

	WLog_Print(gfx->base.log, WLOG_DEBUG, "Got GFX %s",
	           rdpgfx_get_codec_id_string(WINPR_ASSERTING_INT_CAST(UINT16, cmd->codecId)));

	RdpgfxClientContext* context = gfx->context;
	if (!context)
		return CHANNEL_RC_OK;

	if (!checkSurfaceCommand(gfx, cmd))
		return CHANNEL_RC_NULL_DATA;

	const UINT error = IFCALLRESULT(CHANNEL_RC_OK, context->SurfaceCommand, context, cmd);

	if (error)
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->SurfaceCommand failed with error %" PRIu32 "", error);

	rdpgfx_codecid_event(context, cmd->codecId, cmd->length);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_wire_to_surface_2_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_SURFACE_COMMAND cmd = WINPR_C_ARRAY_INIT;
	RDPGFX_WIRE_TO_SURFACE_PDU_2 pdu = WINPR_C_ARRAY_INIT;

	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, RDPGFX_WIRE_TO_SURFACE_PDU_2_SIZE))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId);        /* surfaceId (2 bytes) */
	Stream_Read_UINT16(s, pdu.codecId);          /* codecId (2 bytes) */
	Stream_Read_UINT32(s, pdu.codecContextId);   /* codecContextId (4 bytes) */
	Stream_Read_UINT8(s, pdu.pixelFormat);       /* pixelFormat (1 byte) */
	Stream_Read_UINT32(s, pdu.bitmapDataLength); /* bitmapDataLength (4 bytes) */
	pdu.bitmapData = Stream_Pointer(s);
	if (!Stream_SafeSeek(s, pdu.bitmapDataLength))
		return ERROR_INVALID_DATA;

	WLog_Print(gfx->base.log, WLOG_TRACE,
	           "RecvWireToSurface2Pdu: surfaceId: %" PRIu16 " codecId: %s (0x%04" PRIX16 ") "
	           "codecContextId: %" PRIu32 " pixelFormat: 0x%02" PRIX8 " bitmapDataLength: %" PRIu32
	           "",
	           pdu.surfaceId, rdpgfx_get_codec_id_string(pdu.codecId), pdu.codecId,
	           pdu.codecContextId, pdu.pixelFormat, pdu.bitmapDataLength);

	cmd.surfaceId = pdu.surfaceId;
	cmd.codecId = pdu.codecId;
	cmd.contextId = pdu.codecContextId;

	switch (pdu.pixelFormat)
	{
		case GFX_PIXEL_FORMAT_XRGB_8888:
			cmd.format = PIXEL_FORMAT_BGRX32;
			break;

		case GFX_PIXEL_FORMAT_ARGB_8888:
			cmd.format = PIXEL_FORMAT_BGRA32;
			break;

		default:
			return ERROR_INVALID_DATA;
	}

	cmd.length = pdu.bitmapDataLength;
	cmd.data = pdu.bitmapData;
	cmd.extra = nullptr;

	if (cmd.codecId != RDPGFX_CODECID_CAPROGRESSIVE)
		return ERROR_INVALID_DATA;

	return rdpgfx_surface_command_result(gfx, &cmd, logSurfaceCommand(gfx, &cmd));
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_delete_encoding_context_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_DELETE_ENCODING_CONTEXT_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 6))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId);      /* surfaceId (2 bytes) */
	Stream_Read_UINT32(s, pdu.codecContextId); /* codecContextId (4 bytes) */

	WLog_Print(gfx->base.log, WLOG_DEBUG,
	           "RecvDeleteEncodingContextPdu: surfaceId: %" PRIu16 " codecContextId: %" PRIu32 "",
	           pdu.surfaceId, pdu.codecContextId);

	if (context)
	{
		IFCALLRET(context->DeleteEncodingContext, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->DeleteEncodingContext failed with error %" PRIu32 "", error);
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_solid_fill_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_SOLID_FILL_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 8))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId); /* surfaceId (2 bytes) */

	UINT error = rdpgfx_read_color32(gfx->base.log, s, &(pdu.fillPixel));
	if (error != CHANNEL_RC_OK) /* fillPixel (4 bytes) */
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "rdpgfx_read_color32 failed with error %" PRIu32 "!",
		           error);
		return error;
	}

	Stream_Read_UINT16(s, pdu.fillRectCount); /* fillRectCount (2 bytes) */

	if (!Stream_CheckAndLogRequiredLengthOfSizeWLog(gfx->base.log, s, pdu.fillRectCount, 8ull))
		return ERROR_INVALID_DATA;

	pdu.fillRects = (RECTANGLE_16*)calloc(pdu.fillRectCount, sizeof(RECTANGLE_16));

	if (!pdu.fillRects)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "calloc failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	for (UINT16 index = 0; index < pdu.fillRectCount; index++)
	{
		RECTANGLE_16* fillRect = &(pdu.fillRects[index]);

		if ((error = rdpgfx_read_rect16(gfx->base.log, s, fillRect, FALSE)))
		{
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "rdpgfx_read_rect16 failed with error %" PRIu32 "!", error);
			free(pdu.fillRects);
			return error;
		}
	}
	WLog_Print(gfx->base.log, WLOG_TRACE,
	           "RecvSolidFillPdu: surfaceId: %" PRIu16 " fillRectCount: %" PRIu16 "", pdu.surfaceId,
	           pdu.fillRectCount);

	if (context)
	{
		IFCALLRET(context->SolidFill, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->SolidFill failed with error %" PRIu32 "", error);
	}

	free(pdu.fillRects);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_surface_to_surface_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_SURFACE_TO_SURFACE_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = 0;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 14))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceIdSrc);  /* surfaceIdSrc (2 bytes) */
	Stream_Read_UINT16(s, pdu.surfaceIdDest); /* surfaceIdDest (2 bytes) */

	if ((error =
	         rdpgfx_read_rect16(gfx->base.log, s, &(pdu.rectSrc), FALSE))) /* rectSrc (8 bytes ) */
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "rdpgfx_read_rect16 failed with error %" PRIu32 "!",
		           error);
		return error;
	}

	Stream_Read_UINT16(s, pdu.destPtsCount); /* destPtsCount (2 bytes) */

	if (!Stream_CheckAndLogRequiredLengthOfSizeWLog(gfx->base.log, s, pdu.destPtsCount, 4ull))
		return ERROR_INVALID_DATA;

	pdu.destPts = (RDPGFX_POINT16*)calloc(pdu.destPtsCount, sizeof(RDPGFX_POINT16));

	if (!pdu.destPts)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "calloc failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	for (UINT16 index = 0; index < pdu.destPtsCount; index++)
	{
		RDPGFX_POINT16* destPt = &(pdu.destPts[index]);

		if ((error = rdpgfx_read_point16(gfx->base.log, s, destPt)))
		{
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "rdpgfx_read_point16 failed with error %" PRIu32 "!", error);
			free(pdu.destPts);
			return error;
		}
	}

	WLog_Print(gfx->base.log, WLOG_TRACE,
	           "RecvSurfaceToSurfacePdu: surfaceIdSrc: %" PRIu16 " surfaceIdDest: %" PRIu16 " "
	           "left: %" PRIu16 " top: %" PRIu16 " right: %" PRIu16 " bottom: %" PRIu16
	           " destPtsCount: %" PRIu16 "",
	           pdu.surfaceIdSrc, pdu.surfaceIdDest, pdu.rectSrc.left, pdu.rectSrc.top,
	           pdu.rectSrc.right, pdu.rectSrc.bottom, pdu.destPtsCount);

	if (context)
	{
		IFCALLRET(context->SurfaceToSurface, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->SurfaceToSurface failed with error %" PRIu32 "", error);
	}

	free(pdu.destPts);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_surface_to_cache_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_SURFACE_TO_CACHE_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 20))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId); /* surfaceId (2 bytes) */
	Stream_Read_UINT64(s, pdu.cacheKey);  /* cacheKey (8 bytes) */
	Stream_Read_UINT16(s, pdu.cacheSlot); /* cacheSlot (2 bytes) */

	UINT error = rdpgfx_read_rect16(gfx->base.log, s, &(pdu.rectSrc), FALSE);
	if (error != CHANNEL_RC_OK) /* rectSrc (8 bytes ) */
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "rdpgfx_read_rect16 failed with error %" PRIu32 "!",
		           error);
		return error;
	}

	WLog_Print(gfx->base.log, WLOG_TRACE,
	           "RecvSurfaceToCachePdu: surfaceId: %" PRIu16 " cacheKey: 0x%016" PRIX64
	           " cacheSlot: %" PRIu16 " "
	           "left: %" PRIu16 " top: %" PRIu16 " right: %" PRIu16 " bottom: %" PRIu16 "",
	           pdu.surfaceId, pdu.cacheKey, pdu.cacheSlot, pdu.rectSrc.left, pdu.rectSrc.top,
	           pdu.rectSrc.right, pdu.rectSrc.bottom);

	if (context)
	{
		IFCALLRET(context->SurfaceToCache, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->SurfaceToCache failed with error %" PRIu32 "", error);
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_cache_to_surface_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_CACHE_TO_SURFACE_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 6))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.cacheSlot);    /* cacheSlot (2 bytes) */
	Stream_Read_UINT16(s, pdu.surfaceId);    /* surfaceId (2 bytes) */
	Stream_Read_UINT16(s, pdu.destPtsCount); /* destPtsCount (2 bytes) */

	if (!Stream_CheckAndLogRequiredLengthOfSizeWLog(gfx->base.log, s, pdu.destPtsCount, 4ull))
		return ERROR_INVALID_DATA;

	pdu.destPts = (RDPGFX_POINT16*)calloc(pdu.destPtsCount, sizeof(RDPGFX_POINT16));

	if (!pdu.destPts)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "calloc failed!");
		return CHANNEL_RC_NO_MEMORY;
	}

	for (UINT16 index = 0; index < pdu.destPtsCount; index++)
	{
		RDPGFX_POINT16* destPt = &(pdu.destPts[index]);

		if ((error = rdpgfx_read_point16(gfx->base.log, s, destPt)))
		{
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "rdpgfx_read_point16 failed with error %" PRIu32 "", error);
			free(pdu.destPts);
			return error;
		}
	}

	WLog_Print(gfx->base.log, WLOG_TRACE,
	           "RdpGfxRecvCacheToSurfacePdu: cacheSlot: %" PRIu16 " surfaceId: %" PRIu16
	           " destPtsCount: %" PRIu16 "",
	           pdu.cacheSlot, pdu.surfaceId, pdu.destPtsCount);

	if (context)
	{
		IFCALLRET(context->CacheToSurface, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->CacheToSurface failed with error %" PRIu32 "", error);
	}

	free(pdu.destPts);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_map_surface_to_output_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_MAP_SURFACE_TO_OUTPUT_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 12))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId);     /* surfaceId (2 bytes) */
	Stream_Read_UINT16(s, pdu.reserved);      /* reserved (2 bytes) */
	Stream_Read_UINT32(s, pdu.outputOriginX); /* outputOriginX (4 bytes) */
	Stream_Read_UINT32(s, pdu.outputOriginY); /* outputOriginY (4 bytes) */

	if ((pdu.outputOriginX > MAX_SURFACE_SIZE) || (pdu.outputOriginY > MAX_SURFACE_SIZE))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->MapSurfaceToOutput outputOriginX[%" PRIu32 "], outputOriginY[%" PRIu32
		           "] > %" PRIu32,
		           pdu.outputOriginX, pdu.outputOriginY, MAX_SURFACE_SIZE);
		return ERROR_INVALID_DATA;
	}

	WLog_Print(gfx->base.log, WLOG_DEBUG,
	           "RecvMapSurfaceToOutputPdu: surfaceId: %" PRIu16 " outputOriginX: %" PRIu32
	           " outputOriginY: %" PRIu32 "",
	           pdu.surfaceId, pdu.outputOriginX, pdu.outputOriginY);

	if (context)
	{
		IFCALLRET(context->MapSurfaceToOutput, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->MapSurfaceToOutput failed with error %" PRIu32 "", error);
	}

	return error;
}

static UINT rdpgfx_recv_map_surface_to_scaled_output_pdu(GENERIC_CHANNEL_CALLBACK* callback,
                                                         wStream* s)
{
	RDPGFX_MAP_SURFACE_TO_SCALED_OUTPUT_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 20))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId);     /* surfaceId (2 bytes) */
	Stream_Read_UINT16(s, pdu.reserved);      /* reserved (2 bytes) */
	Stream_Read_UINT32(s, pdu.outputOriginX); /* outputOriginX (4 bytes) */
	Stream_Read_UINT32(s, pdu.outputOriginY); /* outputOriginY (4 bytes) */
	Stream_Read_UINT32(s, pdu.targetWidth);   /* targetWidth (4 bytes) */
	Stream_Read_UINT32(s, pdu.targetHeight);  /* targetHeight (4 bytes) */

	if ((pdu.outputOriginX > MAX_SURFACE_SIZE) || (pdu.outputOriginY > MAX_SURFACE_SIZE))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->MapSurfaceToScaledOutput outputOriginX[%" PRIu32
		           "], outputOriginY[%" PRIu32 "] > %" PRIu32,
		           pdu.outputOriginX, pdu.outputOriginY, MAX_SURFACE_SIZE);
		return ERROR_INVALID_DATA;
	}
	if ((pdu.targetWidth > MAX_SURFACE_SIZE) || (pdu.targetHeight > MAX_SURFACE_SIZE))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->MapSurfaceToScaledOutput targetWidth[%" PRIu32
		           "], targetHeight[%" PRIu32 "] > %" PRIu32,
		           pdu.targetWidth, pdu.targetHeight, MAX_SURFACE_SIZE);
		return ERROR_INVALID_DATA;
	}

	WLog_Print(gfx->base.log, WLOG_DEBUG,
	           "RecvMapSurfaceToScaledOutputPdu: surfaceId: %" PRIu16 " outputOriginX: %" PRIu32
	           " outputOriginY: %" PRIu32 " targetWidth: %" PRIu32 " targetHeight: %" PRIu32,
	           pdu.surfaceId, pdu.outputOriginX, pdu.outputOriginY, pdu.targetWidth,
	           pdu.targetHeight);

	if (context)
	{
		IFCALLRET(context->MapSurfaceToScaledOutput, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->MapSurfaceToScaledOutput failed with error %" PRIu32 "", error);
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_map_surface_to_window_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* s)
{
	RDPGFX_MAP_SURFACE_TO_WINDOW_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 18))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId);    /* surfaceId (2 bytes) */
	Stream_Read_UINT64(s, pdu.windowId);     /* windowId (8 bytes) */
	Stream_Read_UINT32(s, pdu.mappedWidth);  /* mappedWidth (4 bytes) */
	Stream_Read_UINT32(s, pdu.mappedHeight); /* mappedHeight (4 bytes) */

	if ((pdu.mappedWidth == 0) || (pdu.mappedHeight == 0))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->MapSurfaceToWindow mappedWidth[%" PRIu32 "], mappedHeight[%" PRIu32
		           "] is 0",
		           pdu.mappedWidth, pdu.mappedHeight);
		return ERROR_INVALID_DATA;
	}
	if ((pdu.mappedWidth > MAX_SURFACE_SIZE) || (pdu.mappedHeight > MAX_SURFACE_SIZE))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->MapSurfaceToWindow mappedWidth[%" PRIu32 "], mappedHeight[%" PRIu32
		           "] > %" PRIu32,
		           pdu.mappedWidth, pdu.mappedHeight, MAX_SURFACE_SIZE);
		return ERROR_INVALID_DATA;
	}

	WLog_Print(gfx->base.log, WLOG_DEBUG,
	           "RecvMapSurfaceToWindowPdu: surfaceId: %" PRIu16 " windowId: 0x%016" PRIX64
	           " mappedWidth: %" PRIu32 " mappedHeight: %" PRIu32 "",
	           pdu.surfaceId, pdu.windowId, pdu.mappedWidth, pdu.mappedHeight);

	if (context && context->MapSurfaceToWindow)
	{
		IFCALLRET(context->MapSurfaceToWindow, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->MapSurfaceToWindow failed with error %" PRIu32 "", error);
	}

	return error;
}

static UINT rdpgfx_recv_map_surface_to_scaled_window_pdu(GENERIC_CHANNEL_CALLBACK* callback,
                                                         wStream* s)
{
	RDPGFX_MAP_SURFACE_TO_SCALED_WINDOW_PDU pdu = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;

	if (!Stream_CheckAndLogRequiredLengthWLog(gfx->base.log, s, 26))
		return ERROR_INVALID_DATA;

	Stream_Read_UINT16(s, pdu.surfaceId);    /* surfaceId (2 bytes) */
	Stream_Read_UINT64(s, pdu.windowId);     /* windowId (8 bytes) */
	Stream_Read_UINT32(s, pdu.mappedWidth);  /* mappedWidth (4 bytes) */
	Stream_Read_UINT32(s, pdu.mappedHeight); /* mappedHeight (4 bytes) */
	Stream_Read_UINT32(s, pdu.targetWidth);  /* targetWidth (4 bytes) */
	Stream_Read_UINT32(s, pdu.targetHeight); /* targetHeight (4 bytes) */

	if ((pdu.mappedWidth == 0) || (pdu.mappedHeight == 0))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->RecvMapSurfaceToScaledWindowPdu mappedWidth[%" PRIu32
		           "], mappedHeight[%" PRIu32 "] is 0",
		           pdu.mappedWidth, pdu.mappedHeight);
		return ERROR_INVALID_DATA;
	}
	if ((pdu.targetWidth == 0) || (pdu.targetHeight == 0))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->RecvMapSurfaceToScaledWindowPdu targetWidth[%" PRIu32
		           "], targetHeight[%" PRIu32 "] is 0",
		           pdu.targetWidth, pdu.targetHeight);
		return ERROR_INVALID_DATA;
	}

	if ((pdu.mappedWidth > MAX_SURFACE_SIZE) || (pdu.mappedHeight > MAX_SURFACE_SIZE))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->RecvMapSurfaceToScaledWindowPdu mappedWidth[%" PRIu32
		           "], mappedHeight[%" PRIu32 "] > %" PRIu32,
		           pdu.mappedWidth, pdu.mappedHeight, MAX_SURFACE_SIZE);
		return ERROR_INVALID_DATA;
	}
	if ((pdu.targetWidth > MAX_SURFACE_SIZE) || (pdu.targetHeight > MAX_SURFACE_SIZE))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "context->RecvMapSurfaceToScaledWindowPdu targetWidth[%" PRIu32
		           "], targetHeight[%" PRIu32 "] > %" PRIu32,
		           pdu.targetWidth, pdu.targetHeight, MAX_SURFACE_SIZE);
		return ERROR_INVALID_DATA;
	}

	WLog_Print(gfx->base.log, WLOG_DEBUG,
	           "RecvMapSurfaceToScaledWindowPdu: surfaceId: %" PRIu16 " windowId: 0x%016" PRIX64
	           " mappedWidth: %" PRIu32 " mappedHeight: %" PRIu32 " targetWidth: %" PRIu32
	           " targetHeight: %" PRIu32 "",
	           pdu.surfaceId, pdu.windowId, pdu.mappedWidth, pdu.mappedHeight, pdu.targetWidth,
	           pdu.targetHeight);

	if (context && context->MapSurfaceToScaledWindow)
	{
		IFCALLRET(context->MapSurfaceToScaledWindow, error, context, &pdu);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR,
			           "context->MapSurfaceToScaledWindow failed with error %" PRIu32 "", error);
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_recv_pdu(GENERIC_CHANNEL_CALLBACK* callback, wStream* data)
{
	RDPGFX_HEADER header = WINPR_C_ARRAY_INIT;
	wStream sbuffer = WINPR_C_ARRAY_INIT;

	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	WINPR_ASSERT(gfx);

	size_t packetlen = 0;
	UINT error = rdpgfx_read_header(gfx->base.log, data, &header, &packetlen);
	if (error != CHANNEL_RC_OK)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "rdpgfx_read_header failed with error %" PRIu32 "!",
		           error);
		return error;
	}

	/* Limit the PDU parsers to the data of this PDU, the stream might contain more of them */
	wStream* s = Stream_StaticConstInit(&sbuffer, Stream_ConstPointer(data), packetlen);
	Stream_Seek(data, packetlen);

	WLog_Print(gfx->base.log, WLOG_TRACE,
	           "cmdId: %s (0x%04" PRIX16 ") flags: 0x%04" PRIX16 " pduLength: %" PRIu32 "",
	           rdpgfx_get_cmd_id_string(header.cmdId), header.cmdId, header.flags,
	           header.pduLength);

	rdpgfx_stats_cmdid_event(gfx->context, header.cmdId);
	switch (header.cmdId)
	{
		case RDPGFX_CMDID_WIRETOSURFACE_1:
			if ((error = rdpgfx_recv_wire_to_surface_1_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_wire_to_surface_1_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_WIRETOSURFACE_2:
			if ((error = rdpgfx_recv_wire_to_surface_2_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_wire_to_surface_2_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_DELETEENCODINGCONTEXT:
			if ((error = rdpgfx_recv_delete_encoding_context_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_delete_encoding_context_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_SOLIDFILL:
			if ((error = rdpgfx_recv_solid_fill_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_solid_fill_pdu failed with error %" PRIu32 "!", error);

			break;

		case RDPGFX_CMDID_SURFACETOSURFACE:
			if ((error = rdpgfx_recv_surface_to_surface_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_surface_to_surface_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_SURFACETOCACHE:
			if ((error = rdpgfx_recv_surface_to_cache_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_surface_to_cache_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_CACHETOSURFACE:
			if ((error = rdpgfx_recv_cache_to_surface_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_cache_to_surface_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_EVICTCACHEENTRY:
			if ((error = rdpgfx_recv_evict_cache_entry_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_evict_cache_entry_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_CREATESURFACE:
			if ((error = rdpgfx_recv_create_surface_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_create_surface_pdu failed with error %" PRIu32 "!", error);

			break;

		case RDPGFX_CMDID_DELETESURFACE:
			if ((error = rdpgfx_recv_delete_surface_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_delete_surface_pdu failed with error %" PRIu32 "!", error);

			break;

		case RDPGFX_CMDID_STARTFRAME:
			if ((error = rdpgfx_recv_start_frame_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_start_frame_pdu failed with error %" PRIu32 "!", error);

			break;

		case RDPGFX_CMDID_ENDFRAME:
			if ((error = rdpgfx_recv_end_frame_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_end_frame_pdu failed with error %" PRIu32 "!", error);

			break;

		case RDPGFX_CMDID_RESETGRAPHICS:
			if ((error = rdpgfx_recv_reset_graphics_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_reset_graphics_pdu failed with error %" PRIu32 "!", error);

			break;

		case RDPGFX_CMDID_MAPSURFACETOOUTPUT:
			if ((error = rdpgfx_recv_map_surface_to_output_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_map_surface_to_output_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_CACHEIMPORTREPLY:
			if ((error = rdpgfx_recv_cache_import_reply_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_cache_import_reply_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_CAPSCONFIRM:
			/* without a confirmed set nothing is agreed: no cache offer, the error stays */
			if ((error = rdpgfx_recv_caps_confirm_pdu(callback, s)))
			{
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_caps_confirm_pdu failed with error %" PRIu32 "!", error);
				break;
			}

			if ((error = rdpgfx_send_cache_offer(gfx)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_send_cache_offer failed with error %" PRIu32 "!", error);

			break;

		case RDPGFX_CMDID_MAPSURFACETOWINDOW:
			if ((error = rdpgfx_recv_map_surface_to_window_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_map_surface_to_window_pdu failed with error %" PRIu32 "!",
				           error);

			break;

		case RDPGFX_CMDID_MAPSURFACETOSCALEDWINDOW:
			if ((error = rdpgfx_recv_map_surface_to_scaled_window_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_map_surface_to_scaled_window_pdu failed with error %" PRIu32
				           "!",
				           error);

			break;

		case RDPGFX_CMDID_MAPSURFACETOSCALEDOUTPUT:
			if ((error = rdpgfx_recv_map_surface_to_scaled_output_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_map_surface_to_scaled_output_pdu failed with error %" PRIu32
				           "!",
				           error);

			break;

		case RDPGFX_CMDID_PROTECT_SURFACE:
		case RDPGFX_CMDID_WATERMARK:
			WLog_Print(gfx->base.log, WLOG_WARN,
			           "Command %s not implemented, skipping %" PRIu32 " bytes",
			           rdpgfx_get_cmd_id_string(header.cmdId), header.pduLength);
			if (!Stream_SafeSeek(s, packetlen))
				error = ERROR_INVALID_DATA;
			break;

		case RDPGFX_CMDID_UNUSED_0014:
			/* servers send diagnostic information with this command, it carries no graphics */
			WLog_Print(gfx->base.log, WLOG_DEBUG,
			           "Diagnostic information from the server, skipping %" PRIu32 " bytes",
			           header.pduLength);
			if (!Stream_SafeSeek(s, packetlen))
				error = ERROR_INVALID_DATA;
			break;

		case RDPGFX_CMDID_CAPSRESET:
			if ((error = rdpgfx_recv_caps_reset_pdu(callback, s)))
				WLog_Print(gfx->base.log, WLOG_ERROR,
				           "rdpgfx_recv_caps_reset_pdu failed with error %" PRIu32 "!", error);
			break;

		default:
			error = CHANNEL_RC_BAD_PROC;
			break;
	}

	if (error)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "Error while processing GFX cmdId: %s (0x%04" PRIX16 ")",
		           rdpgfx_get_cmd_id_string(header.cmdId), header.cmdId);
		return error;
	}

	const size_t end = Stream_GetPosition(s);

	if (end != packetlen)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "Unexpected gfx pdu end: Actual: %" PRIuz ", Expected: %" PRIuz, end, packetlen);
	}

	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_on_data_received(IWTSVirtualChannelCallback* pChannelCallback, wStream* data)
{
	UINT32 DstSize = 0;
	BYTE* pDstData = nullptr;
	GENERIC_CHANNEL_CALLBACK* callback = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	UINT error = CHANNEL_RC_OK;

	WINPR_ASSERT(gfx);
	int status = zgfx_decompress(gfx->zgfx, Stream_ConstPointer(data),
	                             (UINT32)Stream_GetRemainingLength(data), &pDstData, &DstSize, 0);

	if ((status < 0) || (DstSize == 0))
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "zgfx_decompress failure! status: %d, DstSize=%" PRIu32, status, DstSize);
		free(pDstData);
		return ERROR_INTERNAL_ERROR;
	}

	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticConstInit(&sbuffer, pDstData, DstSize);

	if (!s)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "calloc failed!");
		free(pDstData);
		return CHANNEL_RC_NO_MEMORY;
	}

	while (Stream_GetPosition(s) < Stream_Length(s))
	{
		if ((error = rdpgfx_recv_pdu(callback, s)))
		{
			WLog_Print(gfx->base.log, WLOG_ERROR, "rdpgfx_recv_pdu failed with error %" PRIu32 "!",
			           error);
			break;
		}
	}

	free(pDstData);
	return error;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_on_open(IWTSVirtualChannelCallback* pChannelCallback)
{
	GENERIC_CHANNEL_CALLBACK* callback = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;
	UINT error = CHANNEL_RC_OK;
	BOOL do_caps_advertise = TRUE;

	gfx->sendFrameAcks = TRUE;

	if (context)
	{
		IFCALLRET(context->OnOpen, error, context, &do_caps_advertise, &gfx->sendFrameAcks);

		if (error)
			WLog_Print(gfx->base.log, WLOG_ERROR, "context->OnOpen failed with error %" PRIu32 "",
			           error);

		RdpgfxClientContextInt* ctx = (RdpgfxClientContextInt*)context;
		const RdpgfxClientContextStats empty = WINPR_C_ARRAY_INIT;
		ctx->stats = empty;
		for (size_t x = 0; x < ARRAYSIZE(ctx->decoderBackend); x++)
			ctx->decoderBackend[x] = nullptr;
		for (size_t x = 0; x < ARRAYSIZE(ctx->decoderNote); x++)
			ctx->decoderNote[x] = nullptr;
	}

	if (do_caps_advertise)
		error = rdpgfx_send_supported_caps(callback);

	return error;
}

static void rdpgfx_dump_stats(RdpgfxClientContext* context)
{
	WINPR_ASSERT(context);

	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;
	WINPR_ASSERT(gfx);

	wLog* log = gfx->base.log;
	const DWORD level = WLOG_TRACE;
	if (!WLog_IsLevelActive(log, level))
		return;

	WLog_Print(log, level, "RdpgfxClientContextStats");
	for (size_t x = 0; x < rdpgfx_stats_max_index(); x++)
	{
		const char* name = rdpgfx_stats_name_for_index(x);
		const uint64_t val = rdpgfx_stats_value_for_index(context, x);
		WLog_Print(log, level, "%s: %" PRIu64, name, val);
	}
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_on_close(IWTSVirtualChannelCallback* pChannelCallback)
{
	UINT error = CHANNEL_RC_OK;
	GENERIC_CHANNEL_CALLBACK* callback = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;
	WINPR_ASSERT(callback);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)callback->plugin;

	if (!gfx)
		goto fail;

	RdpgfxClientContext* context = gfx->context;

	WLog_Print(gfx->base.log, WLOG_DEBUG, "OnClose");
	error = rdpgfx_save_persistent_cache(gfx);

	if (error)
	{
		// print error, but don't consider this a hard failure
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "rdpgfx_save_persistent_cache failed with error %" PRIu32 "", error);
	}

	free_surfaces(context, gfx->SurfaceTable);
	error = evict_cache_slots(context, gfx->MaxCacheSlots, gfx->CacheSlots);
	if (error)
	{
		// print error, but don't consider this a hard failure
		WLog_Print(gfx->base.log, WLOG_ERROR, "evict_cache_slots failed with error %" PRIu32 "",
		           error);
	}

	free(callback);
	gfx->UnacknowledgedFrames = 0;
	gfx->TotalDecodedFrames = 0;

	if (context)
	{
		error = IFCALLRESULT(CHANNEL_RC_OK, context->OnClose, context);
		if (error)
		{
			// print error, but don't consider this a hard failure
			WLog_Print(gfx->base.log, WLOG_ERROR, "context->OnClose failed with error %" PRIu32 "",
			           error);
		}
		rdpgfx_dump_stats(context);
	}

fail:
	return CHANNEL_RC_OK;
}

static void terminate_plugin_cb(GENERIC_DYNVC_PLUGIN* base)
{
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)base;
	WINPR_ASSERT(gfx);
	RdpgfxClientContext* context = gfx->context;

	WLog_Print(gfx->base.log, WLOG_DEBUG, "Terminated");
	rdpgfx_client_context_free(context);
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_set_surface_data(RdpgfxClientContext* context, UINT16 surfaceId, void* pData)
{
	WINPR_ASSERT(context);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;
	WINPR_ASSERT(gfx);
	ULONG_PTR key = ((ULONG_PTR)surfaceId) + 1;

	if (pData)
	{
		if (!HashTable_Insert(gfx->SurfaceTable, (void*)key, pData))
			return ERROR_BAD_ARGUMENTS;
	}
	else
		HashTable_Remove(gfx->SurfaceTable, (void*)key);

	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_get_surface_ids(RdpgfxClientContext* context, UINT16** ppSurfaceIds,
                                   UINT16* count_out)
{
	ULONG_PTR* pKeys = nullptr;
	WINPR_ASSERT(context);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;
	WINPR_ASSERT(gfx);
	size_t count = HashTable_GetKeys(gfx->SurfaceTable, &pKeys);

	WINPR_ASSERT(ppSurfaceIds);
	WINPR_ASSERT(count_out);
	if (count < 1)
	{
		*count_out = 0;
		return CHANNEL_RC_OK;
	}

	UINT16* pSurfaceIds = (UINT16*)calloc(count, sizeof(UINT16));

	if (!pSurfaceIds)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "calloc failed!");
		free(pKeys);
		return CHANNEL_RC_NO_MEMORY;
	}

	for (size_t index = 0; index < count; index++)
	{
		pSurfaceIds[index] = (UINT16)(pKeys[index] - 1);
	}

	free(pKeys);
	*ppSurfaceIds = pSurfaceIds;
	*count_out = (UINT16)count;
	return CHANNEL_RC_OK;
}

static void* rdpgfx_get_surface_data(RdpgfxClientContext* context, UINT16 surfaceId)
{
	WINPR_ASSERT(context);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;
	WINPR_ASSERT(gfx);
	ULONG_PTR key = ((ULONG_PTR)surfaceId) + 1;
	return HashTable_GetItemValue(gfx->SurfaceTable, (void*)key);
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
static UINT rdpgfx_set_cache_slot_data(RdpgfxClientContext* context, UINT16 cacheSlot, void* pData)
{
	WINPR_ASSERT(context);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;

	WINPR_ASSERT(gfx);
	/* Microsoft uses 1-based indexing for the egfx bitmap cache ! */
	if (cacheSlot == 0 || cacheSlot > gfx->MaxCacheSlots)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "invalid cache slot %" PRIu16 ", must be between 1 and %" PRIu16 "", cacheSlot,
		           gfx->MaxCacheSlots);
		return ERROR_INVALID_INDEX;
	}

	gfx->CacheSlots[cacheSlot - 1] = pData;
	return CHANNEL_RC_OK;
}

static void* rdpgfx_get_cache_slot_data(RdpgfxClientContext* context, UINT16 cacheSlot)
{
	WINPR_ASSERT(context);
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;
	WINPR_ASSERT(gfx);
	/* Microsoft uses 1-based indexing for the egfx bitmap cache ! */
	if (cacheSlot == 0 || cacheSlot > gfx->MaxCacheSlots)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR,
		           "invalid cache slot %" PRIu16 ", must be between 1 and %" PRIu16 "", cacheSlot,
		           gfx->MaxCacheSlots);
		return nullptr;
	}

	return gfx->CacheSlots[cacheSlot - 1];
}

static UINT init_plugin_cb(GENERIC_DYNVC_PLUGIN* base, rdpContext* rcontext,
                           WINPR_ATTR_UNUSED rdpSettings* settings)
{
	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)base;

	WINPR_ASSERT(base);
	gfx->rdpcontext = rcontext;

	gfx->SurfaceTable = HashTable_New(TRUE);
	if (!gfx->SurfaceTable)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "HashTable_New for surfaces failed !");
		return CHANNEL_RC_NO_MEMORY;
	}

	gfx->suspendFrameAcks =
	    freerdp_settings_get_bool(gfx->rdpcontext->settings, FreeRDP_GfxSuspendFrameAck);
	gfx->MaxCacheSlots =
	    freerdp_settings_get_bool(gfx->rdpcontext->settings, FreeRDP_GfxSmallCache) ? 4096 : 25600;

	RdpgfxClientContextInt* context =
	    (RdpgfxClientContextInt*)calloc(1, sizeof(RdpgfxClientContextInt));
	if (!context)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "context calloc failed!");
		HashTable_Free(gfx->SurfaceTable);
		gfx->SurfaceTable = nullptr;
		return CHANNEL_RC_NO_MEMORY;
	}

	gfx->zgfx = zgfx_context_new(FALSE);
	if (!gfx->zgfx)
	{
		WLog_Print(gfx->base.log, WLOG_ERROR, "zgfx_context_new failed!");
		HashTable_Free(gfx->SurfaceTable);
		gfx->SurfaceTable = nullptr;
		free(context);
		return CHANNEL_RC_NO_MEMORY;
	}

	context->common.handle = (void*)gfx;
	context->common.DecodeResult = rdpgfx_stats_decode_result;
	context->common.GetSurfaceIds = rdpgfx_get_surface_ids;
	context->common.SetSurfaceData = rdpgfx_set_surface_data;
	context->common.GetSurfaceData = rdpgfx_get_surface_data;
	context->common.SetCacheSlotData = rdpgfx_set_cache_slot_data;
	context->common.GetCacheSlotData = rdpgfx_get_cache_slot_data;
	context->common.CapsAdvertise = rdpgfx_send_caps_advertise_pdu;
	context->common.Offer = rdpgfx_offer;
	context->common.FrameAcknowledge = rdpgfx_send_frame_acknowledge_pdu;
	context->common.CacheImportOffer = rdpgfx_send_cache_import_offer_pdu;
	context->common.QoeFrameAcknowledge = rdpgfx_send_qoe_frame_acknowledge_pdu;

	gfx->base.iface.pInterface = (void*)context;
	gfx->context = &context->common;
	return CHANNEL_RC_OK;
}

void rdpgfx_client_context_free(RdpgfxClientContext* context)
{
	if (!context)
		return;

	RDPGFX_PLUGIN* gfx = (RDPGFX_PLUGIN*)context->handle;

	free_surfaces(context, gfx->SurfaceTable);
	evict_cache_slots(context, gfx->MaxCacheSlots, gfx->CacheSlots);

	if (gfx->zgfx)
	{
		zgfx_context_free(gfx->zgfx);
		gfx->zgfx = nullptr;
	}

	HashTable_Free(gfx->SurfaceTable);
	free(context);
}

static const IWTSVirtualChannelCallback rdpgfx_callbacks = { rdpgfx_on_data_received,
	                                                         rdpgfx_on_open, rdpgfx_on_close,
	                                                         nullptr };

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
FREERDP_ENTRY_POINT(UINT VCAPITYPE rdpgfx_DVCPluginEntry(IDRDYNVC_ENTRY_POINTS* pEntryPoints))
{
	return freerdp_generic_DVCPluginEntry(pEntryPoints, GFXTAG, RDPGFX_DVC_CHANNEL_NAME,
	                                      sizeof(RDPGFX_PLUGIN), sizeof(GENERIC_CHANNEL_CALLBACK),
	                                      &rdpgfx_callbacks, init_plugin_cb, terminate_plugin_cb);
}
