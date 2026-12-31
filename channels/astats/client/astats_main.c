/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Advanced Statistics Virtual Channel Extension: the client side
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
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

#include <stdio.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/stream.h>

#include <freerdp/freerdp.h>
#include <freerdp/metrics.h>
#include <freerdp/channels/log.h>
#include <freerdp/client/channels.h>
#include <freerdp/client/astats.h>

#include "../common/astats_common.h"

#define TAG CHANNELS_TAG("astats.client")

WINPR_STATIC_ASSERT(ASTATS_ID_LAST < FREERDP_METRICS_SERVER_STATS);

typedef struct
{
	GENERIC_DYNVC_PLUGIN base;
	rdpContext* rdpcontext;
	AstatsClientContext* context;
	CRITICAL_SECTION lock; /* the channel callback: Pick writes on it from any thread */
} ASTATS_PLUGIN;

/* The server's numbers go where the client's statistics are (rdpMetrics), so the overlay, the
 * stats socket and the web client read them like their own (client_stats.c) */
static UINT astats_on_data_received(IWTSVirtualChannelCallback* pChannelCallback, wStream* data)
{
	GENERIC_CHANNEL_CALLBACK* callback = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;
	WINPR_ASSERT(callback);
	ASTATS_PLUGIN* astats = (ASTATS_PLUGIN*)callback->plugin;
	WINPR_ASSERT(astats);

	ASTATS_PDU* pdu = calloc(1, sizeof(*pdu));
	if (!pdu)
		return CHANNEL_RC_NO_MEMORY;
	if (!astats_read(data, pdu))
	{
		free(pdu);
		return ERROR_INVALID_DATA;
	}

	rdpMetrics* metrics = astats->rdpcontext ? astats->rdpcontext->metrics : nullptr;
	if (metrics)
	{
		switch (pdu->pduType)
		{
			case ASTATS_PDU_HELLO:
				(void)_snprintf(metrics->ServerConnectionId, sizeof(metrics->ServerConnectionId),
				                "%016" PRIx64, pdu->connectionId);
				WLog_DBG(TAG, "connection %s", metrics->ServerConnectionId);
				break;
			case ASTATS_PDU_REPORT:
			{
				UINT64 values[FREERDP_METRICS_SERVER_STATS] = WINPR_C_ARRAY_INIT;
				for (size_t x = 0; x < pdu->count; x++)
				{
					if (pdu->values[x].id < ARRAYSIZE(values))
						values[pdu->values[x].id] = pdu->values[x].value;
				}
				memcpy(metrics->ServerStats, values, sizeof(values));
				/* last: a reader that sees the count go up sees the values of that report */
				metrics->ServerStatsReports++;
				WLog_DBG(TAG, "report %" PRIu64 ": period %" PRIu64 ", sent %" PRIu64
				              ", frames %" PRIu64 "-%" PRIu64,
				         metrics->ServerStatsReports, values[ASTATS_ID_PERIOD_NUMBER],
				         values[ASTATS_ID_SENT], values[ASTATS_ID_FRAME_ID_FIRST],
				         values[ASTATS_ID_FRAME_ID_LAST]);
				break;
			}
			case ASTATS_PDU_ENCODER:
				/* the names first, the numbers last: a reader that sees a bit depth sees its
				 * names */
				(void)_snprintf(metrics->ServerEncoderCodec, sizeof(metrics->ServerEncoderCodec),
				                "%s", pdu->encoder.codec);
				(void)_snprintf(metrics->ServerEncoderBackend,
				                sizeof(metrics->ServerEncoderBackend), "%s",
				                pdu->encoder.backend);
				metrics->ServerEncoderChroma = pdu->encoder.chroma;
				metrics->ServerEncoderHardware = pdu->encoder.hardware;
				metrics->ServerEncoderBitDepth = pdu->encoder.bitDepth;
				WLog_DBG(TAG, "encoder %s %" PRIu16 " %" PRIu8 "-bit: %s (hardware %" PRIu8 ")",
				         pdu->encoder.codec, pdu->encoder.chroma, pdu->encoder.bitDepth,
				         pdu->encoder.backend, pdu->encoder.hardware);
				break;
			case ASTATS_PDU_ABILITIES:
			{
				char line[sizeof(metrics->ServerAbilities)] = WINPR_C_ARRAY_INIT;
				const size_t shown =
				    astats_abilities_text(pdu->abilities, pdu->abilityCount, line, sizeof(line));
				/* the line and count first, the number of lists last: a reader that sees it
				 * go up sees that list */
				(void)_snprintf(metrics->ServerAbilities, sizeof(metrics->ServerAbilities), "%s",
				                line);
				metrics->ServerAbilitiesCount = (UINT32)shown;
				metrics->ServerAbilitiesUpdates++;
				WLog_INFO(TAG, "server can: %s", (shown > 0) ? line : "no video codec");
				break;
			}
			case ASTATS_PDU_WEBTRANSPORT:
			{
				char line[sizeof(metrics->ServerWebTransport)] = WINPR_C_ARRAY_INIT;
				if (!astats_webtransport_text(&pdu->webTransport, line, sizeof(line)))
					break;
				/* the line first, the count last: a reader that sees it go up sees the line */
				(void)_snprintf(metrics->ServerWebTransport, sizeof(metrics->ServerWebTransport),
				                "%s", line);
				metrics->ServerWebTransportUpdates++;
				WLog_INFO(TAG,
				          "the server takes browsers over WebTransport on UDP %" PRIu16 " (%" PRIu8
				          " certificate hashes)",
				          pdu->webTransport.port, pdu->webTransport.count);
				break;
			}
			case ASTATS_PDU_SCREENS:
			{
				char line[sizeof(metrics->ServerScreens)] = WINPR_C_ARRAY_INIT;
				const size_t shown =
				    astats_screens_text(pdu->screens, pdu->screenCount, line, sizeof(line));
				(void)_snprintf(metrics->ServerScreens, sizeof(metrics->ServerScreens), "%s", line);
				metrics->ServerScreensCount = (UINT32)shown;
				/* the list's number: a choice of screens names it */
				metrics->ServerScreensList = pdu->screenList;
				metrics->ServerScreensUpdates++;
				WLog_INFO(TAG, "server screens: %s", (shown > 0) ? line : "none");
				break;
			}
			case ASTATS_PDU_PICKED:
				metrics->ServerPickList = pdu->pickedList;
				metrics->ServerPickResult = pdu->pickedResult;
				metrics->ServerPickAnswers++;
				if (pdu->pickedResult == ASTATS_PICK_DONE)
					WLog_INFO(TAG, "server pick %" PRIu32 ": %s", pdu->pickedList,
					          astats_pick_result_text(pdu->pickedResult));
				else
					WLog_WARN(TAG, "server pick %" PRIu32 ": %s (%" PRIu8 ")", pdu->pickedList,
					          astats_pick_result_text(pdu->pickedResult), pdu->pickedResult);
				break;
			case ASTATS_PDU_SCREENS_DID:
				metrics->ServerScreensDidWish = pdu->did.wish;
				metrics->ServerScreensDidResult = pdu->did.result;
				metrics->ServerScreensDidBefore = pdu->did.before;
				metrics->ServerScreensDidNow = pdu->did.now;
				metrics->ServerScreensDidAnswers++;
				WLog_INFO(TAG,
				          "screens on the server (wish %" PRIu8 "): %s, %" PRIu8 " before, %" PRIu8
				          " now",
				          pdu->did.wish, astats_did_result_text(pdu->did.result), pdu->did.before,
				          pdu->did.now);
				break;
			case ASTATS_PDU_CODEC_ANSWER:
				if (pdu->answerResult == ASTATS_CODEC_READY)
				{
					metrics->ServerCodecReady = TRUE;
					WLog_DBG(TAG, "the server changes the codec in the running session");
					break;
				}
				(void)_snprintf(metrics->ServerCodecText, sizeof(metrics->ServerCodecText), "%s",
				                pdu->answerText);
				metrics->ServerCodecNumber = pdu->answerNumber;
				metrics->ServerCodecResult = pdu->answerResult;
				metrics->ServerCodecConfirms = pdu->answerConfirms;
				metrics->ServerCodecAnswers++;
				WLog_INFO(TAG, "codec wish %" PRIu32 ": %s%s%s", pdu->answerNumber,
				          astats_codec_result_text(pdu->answerResult),
				          pdu->answerText[0] ? ": " : "", pdu->answerText);
				break;
			case ASTATS_PDU_NOTICE:
				(void)_snprintf(metrics->ServerNotice, sizeof(metrics->ServerNotice), "%s",
				                pdu->notice);
				metrics->ServerNoticeArea = pdu->noticeArea;
				metrics->ServerNotices++;
				WLog_WARN(TAG, "server: %s", pdu->notice);
				break;
			default:
				break;
		}
	}
	/* after rdpMetrics has it: a reader may copy it now */
	AstatsClientContext* context = astats->context;
	if (metrics && context && context->Received)
		context->Received(context, pdu->pduType);
	free(pdu);
	return CHANNEL_RC_OK;
}

static UINT astats_on_close(IWTSVirtualChannelCallback* pChannelCallback)
{
	GENERIC_CHANNEL_CALLBACK* callback = (GENERIC_CHANNEL_CALLBACK*)pChannelCallback;
	if (callback)
	{
		ASTATS_PLUGIN* astats = (ASTATS_PLUGIN*)callback->plugin;
		/* Pick writes on it from any thread: no pointer left to the freed callback */
		if (astats)
			EnterCriticalSection(&astats->lock);
		if (astats && astats->base.listener_callback &&
		    (astats->base.listener_callback->channel_callback == callback))
			astats->base.listener_callback->channel_callback = nullptr;
		if (astats)
			LeaveCriticalSection(&astats->lock);
		free(callback);
	}
	return CHANNEL_RC_OK;
}

/* any thread: the lock keeps the channel callback alive for the write */
static UINT astats_send(ASTATS_PLUGIN* astats, wStream* s)
{
	WINPR_ASSERT(astats);
	UINT rc = ERROR_NOT_CONNECTED;
	EnterCriticalSection(&astats->lock);
	GENERIC_CHANNEL_CALLBACK* callback =
	    astats->base.listener_callback ? astats->base.listener_callback->channel_callback : nullptr;
	if (callback && callback->channel && callback->channel->Write)
		rc = callback->channel->Write(callback->channel, (UINT32)Stream_GetPosition(s),
		                              Stream_Buffer(s), nullptr);
	LeaveCriticalSection(&astats->lock);
	return rc;
}

static UINT astats_codec_wish(AstatsClientContext* context, const ASTATS_CODEC_WISH* wish)
{
	if (!context || !wish)
		return ERROR_INVALID_PARAMETER;
	BYTE buffer[13 + 9 * ASTATS_MAX_CAPSETS] = WINPR_C_ARRAY_INIT;
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticInit(&sbuffer, buffer, sizeof(buffer));
	if (!astats_write_codec_wish(s, wish))
		return ERROR_INVALID_PARAMETER;

	const UINT rc = astats_send((ASTATS_PLUGIN*)context->handle, s);
	if (rc != CHANNEL_RC_OK)
		WLog_WARN(TAG, "codec wish %" PRIu32 " not sent: 0x%08" PRIx32, wish->number, rc);
	return rc;
}

static UINT astats_pick(AstatsClientContext* context, UINT32 list, const BYTE* ids, size_t count)
{
	if (!context || !ids || (count == 0) || (count > ASTATS_MAX_SCREENS))
		return ERROR_INVALID_PARAMETER;
	ASTATS_PLUGIN* astats = (ASTATS_PLUGIN*)context->handle;
	WINPR_ASSERT(astats);

	ASTATS_PICK pick = WINPR_C_ARRAY_INIT;
	pick.list = list;
	pick.count = (BYTE)count;
	memcpy(pick.ids, ids, count);
	BYTE buffer[9 + ASTATS_MAX_SCREENS] = WINPR_C_ARRAY_INIT;
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticInit(&sbuffer, buffer, sizeof(buffer));
	if (!astats_write_pick(s, &pick))
		return ERROR_INVALID_PARAMETER;

	const UINT rc = astats_send(astats, s);
	if (rc == CHANNEL_RC_OK)
		WLog_INFO(TAG, "picked %" PRIuz " screen(s) of server list %" PRIu32, count, list);
	else
		WLog_WARN(TAG, "pick of server list %" PRIu32 " not sent: 0x%08" PRIx32, list, rc);
	return rc;
}

static UINT init_plugin_cb(GENERIC_DYNVC_PLUGIN* base, rdpContext* rcontext,
                           WINPR_ATTR_UNUSED rdpSettings* settings)
{
	ASTATS_PLUGIN* astats = (ASTATS_PLUGIN*)base;
	WINPR_ASSERT(astats);
	astats->rdpcontext = rcontext;
	if (!InitializeCriticalSectionAndSpinCount(&astats->lock, 0))
		return ERROR_INTERNAL_ERROR;

	AstatsClientContext* context = calloc(1, sizeof(*context));
	if (!context)
	{
		DeleteCriticalSection(&astats->lock);
		return CHANNEL_RC_NO_MEMORY;
	}
	context->handle = astats;
	context->rdpcontext = rcontext;
	context->Pick = astats_pick;
	context->CodecWish = astats_codec_wish;
	astats->context = context;
	/* the ChannelConnected event hands it out */
	astats->base.iface.pInterface = context;
	return CHANNEL_RC_OK;
}

static void terminate_plugin_cb(GENERIC_DYNVC_PLUGIN* base)
{
	ASTATS_PLUGIN* astats = (ASTATS_PLUGIN*)base;
	if (!astats)
		return;
	free(astats->context);
	astats->context = nullptr;
	DeleteCriticalSection(&astats->lock);
}

static const IWTSVirtualChannelCallback astats_functions = { astats_on_data_received,
	                                                         nullptr, /* Open */
	                                                         astats_on_close, nullptr };

FREERDP_ENTRY_POINT(UINT VCAPITYPE astats_DVCPluginEntry(IDRDYNVC_ENTRY_POINTS* pEntryPoints))
{
	return freerdp_generic_DVCPluginEntry(pEntryPoints, TAG, ASTATS_DVC_CHANNEL_NAME,
	                                      sizeof(ASTATS_PLUGIN), sizeof(GENERIC_CHANNEL_CALLBACK),
	                                      &astats_functions, init_plugin_cb, terminate_plugin_cb);
}
