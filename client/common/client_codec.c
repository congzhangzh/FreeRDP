/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The codec, colour and depth changed in the running session, the client side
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

#include <string.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/synch.h>

#include <freerdp/codecs.h>
#include <freerdp/freerdp.h>
#include <freerdp/metrics.h>
#include <freerdp/settings.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/gdi/gdi.h>
#include <freerdp/log.h>

#include "client_codec.h"

#define TAG CLIENT_TAG("common.codec")

/* the settings a choice changes: what /gfx:<codec>:<chroma>:<depth> sets. Not RemoteFX and
 * progressive: a login may have changed those with the server, and no set offered depends on them
 */
static const FreeRDP_Settings_Keys_Bool s_bools[] = {
	FreeRDP_GfxH264,       FreeRDP_GfxAVC444,       FreeRDP_GfxAVC444v2,
	FreeRDP_GfxCodecAVCMM, FreeRDP_GfxCodecAV1,     FreeRDP_GfxCodecAV2,
	FreeRDP_GfxCodecHEVC,  FreeRDP_GfxCodecHEVC444, FreeRDP_GfxCodecStrict
};
static const FreeRDP_Settings_Keys_UInt32 s_numbers[] = {
	FreeRDP_GfxCodecOrder,      FreeRDP_GfxCodecChromaNamed, FreeRDP_GfxCodecAV1Profile,
	FreeRDP_GfxCodecAV2Profile, FreeRDP_GfxHEVCBitDepth,     FreeRDP_GfxAV1BitDepth,
	FreeRDP_GfxAV2BitDepth
};

typedef struct
{
	BOOL bools[ARRAYSIZE(s_bools)];
	UINT32 numbers[ARRAYSIZE(s_numbers)];
} CLIENT_CODEC_SETTINGS;

struct rdp_client_codec
{
	/* held while a choice is made and sent, so the channels stay */
	CRITICAL_SECTION channels;
	RdpgfxClientContext* gfx;
	AstatsClientContext* astats;

	/* held for a moment only: the graphics channel's thread takes it too */
	CRITICAL_SECTION lock;
	BOOL ownKnown;
	CLIENT_CODEC_SETTINGS own; /* the connection's own, before the first choice */
	CLIENT_CODEC_SETTINGS next;
	CLIENT_CODEC_SETTINGS before; /* those next replaces */
	FREERDP_CLIENT_FORM formBefore;

	UINT32 number;  /* of the last wish */
	UINT32 pending; /* the wish that is on its way, 0 none */
	UINT32 answersBefore;
	UINT32 confirms; /* the capability confirms since it was sent */

	FREERDP_CLIENT_CODEC_STATE state;
};

WINPR_ATTR_NODISCARD
static rdpClientCodec* client_codec_get(rdpContext* context)
{
	if (!context || !context->instance || !context->instance->pClientEntryPoints ||
	    (context->instance->ContextSize < sizeof(rdpClientContext)))
		return nullptr;
	return ((rdpClientContext*)context)->codec;
}

rdpClientCodec* client_codec_new(void)
{
	rdpClientCodec* codec = calloc(1, sizeof(rdpClientCodec));
	if (!codec)
		return nullptr;
	InitializeCriticalSection(&codec->channels);
	InitializeCriticalSection(&codec->lock);
	return codec;
}

void client_codec_free(rdpClientCodec* codec)
{
	if (!codec)
		return;
	DeleteCriticalSection(&codec->channels);
	DeleteCriticalSection(&codec->lock);
	free(codec);
}

static void client_codec_get_settings(const rdpSettings* settings, CLIENT_CODEC_SETTINGS* values)
{
	for (size_t x = 0; x < ARRAYSIZE(s_bools); x++)
		values->bools[x] = freerdp_settings_get_bool(settings, s_bools[x]);
	for (size_t x = 0; x < ARRAYSIZE(s_numbers); x++)
		values->numbers[x] = freerdp_settings_get_uint32(settings, s_numbers[x]);
}

WINPR_ATTR_NODISCARD
static BOOL client_codec_set_settings(rdpSettings* settings, const CLIENT_CODEC_SETTINGS* values)
{
	for (size_t x = 0; x < ARRAYSIZE(s_bools); x++)
	{
		if (!freerdp_settings_set_bool(settings, s_bools[x], values->bools[x]))
			return FALSE;
	}
	for (size_t x = 0; x < ARRAYSIZE(s_numbers); x++)
	{
		if (!freerdp_settings_set_uint32(settings, s_numbers[x], values->numbers[x]))
			return FALSE;
	}
	return TRUE;
}

/* one form, nothing open; H.264 has no 10-bit here */
WINPR_ATTR_NODISCARD
static BOOL client_codec_decodes_one(rdpContext* context, BYTE codec, BOOL i444, BOOL ten)
{
	FreeRDP_CodecFlags flag = 0;
	switch (codec)
	{
		case ASTATS_CODEC_H264:
			if (ten)
				return FALSE;
			flag = i444 ? FREERDP_CODEC_AVC444 : FREERDP_CODEC_AVC420;
			break;
#if defined(WITH_GFX_AZURE)
		case ASTATS_CODEC_HEVC:
			if (i444)
				flag = ten ? FREERDP_CODEC_HEVC_I444_10BIT : FREERDP_CODEC_HEVC_I444;
			else
				flag = ten ? FREERDP_CODEC_HEVC_I420_10BIT : FREERDP_CODEC_HEVC_I420;
			break;
#endif
#if defined(WITH_GFX_AV1)
		case ASTATS_CODEC_AV1:
			if (i444)
				flag = ten ? FREERDP_CODEC_AV1_I444_10BIT : FREERDP_CODEC_AV1_I444;
			else
				flag = ten ? FREERDP_CODEC_AV1_I420_10BIT : FREERDP_CODEC_AV1_I420;
			break;
#endif
#if defined(WITH_GFX_AV2)
		case ASTATS_CODEC_AV2:
			if (i444)
				flag = ten ? FREERDP_CODEC_AV2_I444_10BIT : FREERDP_CODEC_AV2_I444;
			else
				flag = ten ? FREERDP_CODEC_AV2_I420_10BIT : FREERDP_CODEC_AV2_I420;
			break;
#endif
		default:
			return FALSE;
	}
	return freerdp_codec_supported(context, flag, FALSE);
}

BOOL freerdp_client_codec_decodes(rdpContext* context, const FREERDP_CLIENT_FORM* form)
{
	WINPR_ASSERT(form);
	for (BYTE codec = ASTATS_CODEC_H264; codec <= ASTATS_CODEC_AV2; codec++)
	{
		if ((form->codec != ASTATS_CODEC_AUTO) && (form->codec != codec))
			continue;
		for (UINT32 x = 0; x < 4; x++)
		{
			const BOOL i444 = (x & 1) != 0;
			const BOOL ten = (x & 2) != 0;
			if (((form->chroma != 0) && ((form->chroma == 444) != i444)) ||
			    ((form->bitDepth != 0) && ((form->bitDepth == 10) != ten)))
				continue;
			if (client_codec_decodes_one(context, codec, i444, ten))
				return TRUE;
		}
	}
	return FALSE;
}

/* The settings /gfx would set for this form, on a copy that has the connection's own.
 * @return FALSE when this computer decodes nothing of it */
WINPR_ATTR_NODISCARD
static BOOL client_codec_name(rdpContext* context, rdpSettings* settings,
                              const FREERDP_CLIENT_FORM* form)
{
	if ((form->codec == ASTATS_CODEC_AUTO) && (form->chroma == 0) && (form->bitDepth == 0))
		return TRUE;

	/* the codecs in question, the preferred one first */
	static const struct
	{
		BYTE codec;
		RDPGFX_CODEC_ORDER order;
		FreeRDP_Settings_Keys_Bool on;
	} known[] = { { ASTATS_CODEC_HEVC, RDPGFX_CODEC_ORDER_HEVC, FreeRDP_GfxCodecHEVC },
		          { ASTATS_CODEC_AV1, RDPGFX_CODEC_ORDER_AV1, FreeRDP_GfxCodecAV1 },
		          { ASTATS_CODEC_AV2, RDPGFX_CODEC_ORDER_AV2, FreeRDP_GfxCodecAV2 },
		          { ASTATS_CODEC_H264, RDPGFX_CODEC_ORDER_AVC444, FreeRDP_GfxAVC444 },
		          { ASTATS_CODEC_H264, RDPGFX_CODEC_ORDER_AVC420, FreeRDP_GfxH264 } };
	size_t picked[ARRAYSIZE(known)] = WINPR_C_ARRAY_INIT;
	size_t count = 0;
	const UINT32 own = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder);
	if ((form->codec == ASTATS_CODEC_AUTO) && (own != 0))
	{
		for (size_t x = 0; x < RDPGFX_CODEC_ORDER_MAX_SLOTS; x++)
		{
			const UINT32 slot = (own >> (4 * x)) & 0x0F;
			if (slot == RDPGFX_CODEC_ORDER_END)
				break;
			for (size_t y = 0; (y < ARRAYSIZE(known)) && (count < ARRAYSIZE(picked)); y++)
			{
				if (((UINT32)known[y].order == slot) &&
				    freerdp_settings_get_bool(settings, known[y].on))
					picked[count++] = y;
			}
		}
	}
	else
	{
		for (size_t y = 0; y < ARRAYSIZE(known); y++)
		{
			if ((form->codec == ASTATS_CODEC_AUTO)
			        ? freerdp_settings_get_bool(settings, known[y].on)
			        : (form->codec == known[y].codec))
				picked[count++] = y;
		}
	}

	CLIENT_CODEC_SETTINGS none = WINPR_C_ARRAY_INIT;
	if (!client_codec_set_settings(settings, &none))
		return FALSE;

	UINT32 order = 0;
	UINT32 chromaNamed = 0;
	size_t slots = 0;
	for (size_t x = 0; x < count; x++)
	{
		const BYTE codec = known[picked[x]].codec;
		const RDPGFX_CODEC_ORDER code = known[picked[x]].order;
		const BOOL ten = form->bitDepth == 10;
		BOOL i444 = FALSE;
		if (codec == ASTATS_CODEC_H264)
		{
			/* its two chromas are two codecs */
			i444 = code == RDPGFX_CODEC_ORDER_AVC444;
			if ((form->chroma != 0) && ((form->chroma == 444) != i444))
				continue;
		}
		else if (form->chroma == 0)
			i444 = client_codec_decodes_one(context, codec, TRUE, ten);
		else
			i444 = form->chroma == 444;
		if (!client_codec_decodes_one(context, codec, i444, ten))
			continue;

		BOOL ok = freerdp_settings_set_bool(settings, known[picked[x]].on, TRUE);
		switch (code)
		{
			case RDPGFX_CODEC_ORDER_HEVC:
				ok = ok && freerdp_settings_set_bool(settings, FreeRDP_GfxCodecHEVC444, i444) &&
				     freerdp_settings_set_uint32(settings, FreeRDP_GfxHEVCBitDepth, form->bitDepth);
				break;
			case RDPGFX_CODEC_ORDER_AV1:
				ok = ok &&
				     freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecAV1Profile,
				                                 i444 ? 1 : 0) &&
				     freerdp_settings_set_uint32(settings, FreeRDP_GfxAV1BitDepth, form->bitDepth);
				break;
			case RDPGFX_CODEC_ORDER_AV2:
				ok = ok &&
				     freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecAV2Profile,
				                                 i444 ? 1 : 0) &&
				     freerdp_settings_set_uint32(settings, FreeRDP_GfxAV2BitDepth, form->bitDepth);
				break;
			case RDPGFX_CODEC_ORDER_AVC444:
				ok = ok && freerdp_settings_set_bool(settings, FreeRDP_GfxAVC444v2, TRUE);
				break;
			default:
				break;
		}
		if (!ok)
			return FALSE;
		if ((codec != ASTATS_CODEC_H264) && (form->chroma != 0))
			chromaNamed |= 1u << code;
		order |= ((UINT32)code) << (4 * slots++);
	}
	/* named: the server gets only what may come, and nothing else is taken from it */
	return (slots > 0) && freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecOrder, order) &&
	       freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecChromaNamed, chromaNamed) &&
	       freerdp_settings_set_bool(settings, FreeRDP_GfxCodecStrict, TRUE);
}

/* the settings follow the form, for the strict check and for a reconnect. The lock is held. */
static void client_codec_follow(rdpClientCodec* codec, rdpContext* context, BOOL wished)
{
	codec->state.form = wished ? codec->state.wished : codec->formBefore;
	if (!client_codec_set_settings(context->settings, wished ? &codec->next : &codec->before) ||
	    !freerdp_persist_gfx_codecs(context))
		WLog_WARN(TAG, "the codec's settings were not kept for a reconnect");
}

/* The wish is over when its answer is there and the graphics channel has had all of its confirms:
 * the two come in either order. The lock is held. */
static void client_codec_settle(rdpClientCodec* codec, rdpContext* context)
{
	const rdpMetrics* metrics = context->metrics;
	if ((codec->pending == 0) || !metrics ||
	    (metrics->ServerCodecAnswers == codec->answersBefore) ||
	    (metrics->ServerCodecNumber != codec->pending) ||
	    (codec->confirms < metrics->ServerCodecConfirms))
		return;
	/* the answer decides: when the server's encoder broke while the wish was on its way, one of
	 * the confirms counted was not the wish's */
	const BOOL done = metrics->ServerCodecResult == ASTATS_CODEC_DONE;
	if (codec->confirms > metrics->ServerCodecConfirms)
		client_codec_follow(codec, context, done);
	codec->pending = 0;
	codec->state.waiting = FALSE;
	codec->state.result = metrics->ServerCodecResult;
	(void)_snprintf(codec->state.why, sizeof(codec->state.why), "%s", metrics->ServerCodecText);
	codec->state.answers++;
}

/* The channel's thread, before the first picture of what was confirmed: the first confirm of a wish
 * is the new form, a second one the old form again. The settings follow, for the strict check and
 * for a reconnect. A confirm without a wish (the login's) changes nothing. */
static void client_codec_confirming(RdpgfxClientContext* gfx,
                                    WINPR_ATTR_UNUSED const RDPGFX_CAPSET* set)
{
	WINPR_ASSERT(gfx);
	const rdpGdi* gdi = (const rdpGdi*)gfx->custom;
	rdpContext* context = gdi ? gdi->context : nullptr;
	rdpClientCodec* codec = client_codec_get(context);
	if (!codec)
		return;

	EnterCriticalSection(&codec->lock);
	if (codec->pending != 0)
	{
		codec->confirms++;
		client_codec_follow(codec, context, (codec->confirms % 2) != 0);
		client_codec_settle(codec, context);
	}
	LeaveCriticalSection(&codec->lock);
}

/* a channel came or went: a wish on its way gets no answer any more */
static void client_codec_forget(rdpClientCodec* codec)
{
	EnterCriticalSection(&codec->lock);
	codec->pending = 0;
	codec->confirms = 0;
	codec->state.waiting = FALSE;
	LeaveCriticalSection(&codec->lock);
}

void client_codec_set_gfx(rdpContext* context, RdpgfxClientContext* gfx)
{
	rdpClientCodec* codec = client_codec_get(context);
	if (!codec)
		return;
	EnterCriticalSection(&codec->channels);
	codec->gfx = gfx;
	if (gfx)
		gfx->Confirming = client_codec_confirming;
	client_codec_forget(codec);
	LeaveCriticalSection(&codec->channels);
}

void client_codec_set_astats(rdpContext* context, AstatsClientContext* astats)
{
	rdpClientCodec* codec = client_codec_get(context);
	if (!codec)
		return;
	EnterCriticalSection(&codec->channels);
	codec->astats = astats;
	/* the server of a reconnect may be an older one */
	if (context->metrics)
		context->metrics->ServerCodecReady = FALSE;
	client_codec_forget(codec);
	LeaveCriticalSection(&codec->channels);
}

/* the channels' lock is held */
WINPR_ATTR_NODISCARD
static UINT client_codec_send(rdpContext* context, rdpClientCodec* codec,
                              const FREERDP_CLIENT_FORM* form)
{
	if (!codec->gfx || !codec->gfx->Offer || !codec->astats || !codec->astats->CodecWish ||
	    !context->metrics || !context->metrics->ServerCodecReady)
		return ERROR_NOT_CONNECTED;

	EnterCriticalSection(&codec->lock);
	client_codec_settle(codec, context);
	const BOOL busy = codec->pending != 0;
	if (!busy && !codec->ownKnown)
	{
		client_codec_get_settings(context->settings, &codec->own);
		codec->ownKnown = TRUE;
	}
	const CLIENT_CODEC_SETTINGS own = codec->own;
	LeaveCriticalSection(&codec->lock);
	if (busy)
		return ERROR_BUSY;

	rdpSettings* settings = freerdp_settings_clone(context->settings);
	if (!settings)
		return ERROR_NOT_ENOUGH_MEMORY;
	RDPGFX_CAPSET sets[ASTATS_MAX_CAPSETS] = WINPR_C_ARRAY_INIT;
	size_t count = ARRAYSIZE(sets);
	CLIENT_CODEC_SETTINGS next = WINPR_C_ARRAY_INIT;
	UINT rc = ERROR_NOT_SUPPORTED;
	if (client_codec_set_settings(settings, &own) && client_codec_name(context, settings, form))
		rc = codec->gfx->Offer(codec->gfx, settings, sets, &count);
	/* strict for the offer only: from the first choice made in the session on, no codec ends it,
	 * not when the server falls back later either */
	if (!freerdp_settings_set_bool(settings, FreeRDP_GfxCodecStrict, FALSE))
		rc = ERROR_INTERNAL_ERROR;
	client_codec_get_settings(settings, &next);
	freerdp_settings_free(settings);
	if (rc != CHANNEL_RC_OK)
		return rc;

	ASTATS_CODEC_WISH wish = { .codec = form->codec,
		                       .chroma = form->chroma,
		                       .bitDepth = form->bitDepth,
		                       .count = (BYTE)count };
	for (size_t x = 0; x < count; x++)
	{
		wish.sets[x].version = sets[x].version;
		wish.sets[x].flags = sets[x].flags;
	}

	/* before it is sent: the confirm may be here before the call returns */
	EnterCriticalSection(&codec->lock);
	codec->number++;
	if (codec->number == 0)
		codec->number++;
	wish.number = codec->number;
	codec->pending = codec->number;
	codec->confirms = 0;
	codec->answersBefore = context->metrics->ServerCodecAnswers;
	client_codec_get_settings(context->settings, &codec->before);
	codec->formBefore = codec->state.form;
	codec->next = next;
	codec->state.wished = *form;
	codec->state.waiting = TRUE;
	LeaveCriticalSection(&codec->lock);

	rc = codec->astats->CodecWish(codec->astats, &wish);
	if (rc != CHANNEL_RC_OK)
		client_codec_forget(codec);
	return rc;
}

UINT freerdp_client_codec_choose(rdpContext* context, const FREERDP_CLIENT_FORM* form)
{
	rdpClientCodec* codec = client_codec_get(context);
	if (!codec || !form)
		return ERROR_INVALID_PARAMETER;
	EnterCriticalSection(&codec->channels);
	const UINT rc = client_codec_send(context, codec, form);
	LeaveCriticalSection(&codec->channels);
	return rc;
}

BOOL freerdp_client_codec_state(rdpContext* context, FREERDP_CLIENT_CODEC_STATE* state)
{
	rdpClientCodec* codec = client_codec_get(context);
	if (!codec || !state)
		return FALSE;
	EnterCriticalSection(&codec->lock);
	client_codec_settle(codec, context);
	*state = codec->state;
	LeaveCriticalSection(&codec->lock);
	state->live = context->metrics && context->metrics->ServerCodecReady;
	return TRUE;
}
