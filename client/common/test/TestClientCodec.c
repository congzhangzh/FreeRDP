/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Unit test for the codec changed in the running session, the client side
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

#include <winpr/crt.h>

#include <freerdp/freerdp.h>
#include <freerdp/client.h>
#include <freerdp/event.h>
#include <freerdp/metrics.h>
#include <freerdp/client/astats.h>
#include <freerdp/client/codec.h>
#include <freerdp/client/rdpgfx.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/gdi/gdi.h>

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

/* the channels, as the client sees them */
static ASTATS_CODEC_WISH s_wish = WINPR_C_ARRAY_INIT;
static size_t s_wishes = 0;
static UINT s_wishResult = CHANNEL_RC_OK;
static UINT32 s_offeredOrder = 0;
static BOOL s_offeredStrict = FALSE;

static UINT fake_offer(WINPR_ATTR_UNUSED RdpgfxClientContext* context, const rdpSettings* settings,
                       RDPGFX_CAPSET* sets, size_t* count)
{
	s_offeredOrder = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder);
	s_offeredStrict = freerdp_settings_get_bool(settings, FreeRDP_GfxCodecStrict);
	sets[0].version = RDPGFX_CAPVERSION_107;
	sets[0].length = 4;
	sets[0].flags = 0x20;
	*count = 1;
	return CHANNEL_RC_OK;
}

static UINT fake_wish(WINPR_ATTR_UNUSED AstatsClientContext* context, const ASTATS_CODEC_WISH* wish)
{
	s_wish = *wish;
	s_wishes++;
	return s_wishResult;
}

typedef struct
{
	rdpContext* context;
	rdpGdi gdi;
	RdpgfxClientContext gfx;
	AstatsClientContext astats;
} test_client;

static void connected(test_client* client, const char* name, void* iface)
{
	ChannelConnectedEventArgs e = WINPR_C_ARRAY_INIT;
	e.name = name;
	e.pInterface = iface;
	freerdp_client_OnChannelConnectedEventHandler(client->context, &e);
}

static void disconnected(test_client* client, const char* name, void* iface)
{
	ChannelDisconnectedEventArgs e = WINPR_C_ARRAY_INIT;
	e.name = name;
	e.pInterface = iface;
	freerdp_client_OnChannelDisconnectedEventHandler(client->context, &e);
}

static void confirm(test_client* client)
{
	const RDPGFX_CAPSET set = { .version = RDPGFX_CAPVERSION_107, .length = 4, .flags = 0 };
	client->gfx.Confirming(&client->gfx, &set);
}

static void answer(test_client* client, UINT32 result, UINT32 confirms, const char* why)
{
	rdpMetrics* metrics = client->context->metrics;
	(void)_snprintf(metrics->ServerCodecText, sizeof(metrics->ServerCodecText), "%s", why);
	metrics->ServerCodecNumber = s_wish.number;
	metrics->ServerCodecResult = result;
	metrics->ServerCodecConfirms = confirms;
	metrics->ServerCodecAnswers++;
}

static BOOL same(const FREERDP_CLIENT_FORM* a, const FREERDP_CLIENT_FORM* b)
{
	return (a->codec == b->codec) && (a->chroma == b->chroma) && (a->bitDepth == b->bitDepth);
}

static UINT32 order_of(const test_client* client)
{
	return freerdp_settings_get_uint32(client->context->settings, FreeRDP_GfxCodecOrder);
}

/* the wish is sent and nothing has changed yet */
static BOOL choose(test_client* client, const FREERDP_CLIENT_FORM* form)
{
	FREERDP_CLIENT_CODEC_STATE before = WINPR_C_ARRAY_INIT;
	FREERDP_CLIENT_CODEC_STATE state = WINPR_C_ARRAY_INIT;
	const size_t wishes = s_wishes;
	const UINT32 number = s_wish.number;
	const UINT32 order = order_of(client);
	CHECK(freerdp_client_codec_state(client->context, &before));
	CHECK(!before.waiting);
	CHECK(freerdp_client_codec_choose(client->context, form) == CHANNEL_RC_OK);
	CHECK((s_wishes == wishes + 1) && (s_wish.number == number + 1));
	CHECK((s_wish.codec == form->codec) && (s_wish.chroma == form->chroma) &&
	      (s_wish.bitDepth == form->bitDepth));
	CHECK((s_wish.count == 1) && (s_wish.sets[0].version == RDPGFX_CAPVERSION_107) &&
	      (s_wish.sets[0].flags == 0x20));
	CHECK(freerdp_client_codec_state(client->context, &state));
	CHECK(state.live && state.waiting && same(&state.form, &before.form) &&
	      same(&state.wished, form));
	CHECK(order_of(client) == order);
	CHECK(freerdp_client_codec_choose(client->context, form) == ERROR_BUSY);
	CHECK(s_wishes == wishes + 1);
	return TRUE;
}

static BOOL ended(test_client* client, UINT32 result, const FREERDP_CLIENT_FORM* form)
{
	FREERDP_CLIENT_CODEC_STATE state = WINPR_C_ARRAY_INIT;
	CHECK(freerdp_client_codec_state(client->context, &state));
	CHECK(!state.waiting && (state.result == result) && same(&state.form, form));
	return TRUE;
}

static BOOL waits(test_client* client)
{
	FREERDP_CLIENT_CODEC_STATE state = WINPR_C_ARRAY_INIT;
	CHECK(freerdp_client_codec_state(client->context, &state));
	CHECK(state.waiting);
	return TRUE;
}

/* a codec this build decodes, and what /gfx:<it> sets as the order */
static BOOL pick(rdpContext* context, FREERDP_CLIENT_FORM* form, UINT32* order)
{
	const struct
	{
		BYTE codec;
		UINT32 order;
	} all[] = { { ASTATS_CODEC_HEVC, RDPGFX_CODEC_ORDER_HEVC },
		        { ASTATS_CODEC_AV1, RDPGFX_CODEC_ORDER_AV1 },
		        { ASTATS_CODEC_AV2, RDPGFX_CODEC_ORDER_AV2 },
		        { ASTATS_CODEC_H264, RDPGFX_CODEC_ORDER_AVC420 } };
	for (size_t x = 0; x < ARRAYSIZE(all); x++)
	{
		form->codec = all[x].codec;
		form->chroma = 420;
		form->bitDepth = 8;
		*order = all[x].order;
		if (freerdp_client_codec_decodes(context, form))
			return TRUE;
	}
	return FALSE;
}

static BOOL run(test_client* client)
{
	const FREERDP_CLIENT_FORM automatic = WINPR_C_ARRAY_INIT;
	const FREERDP_CLIENT_FORM never = { .codec = ASTATS_CODEC_H264, .chroma = 420, .bitDepth = 10 };
	FREERDP_CLIENT_FORM named = WINPR_C_ARRAY_INIT;
	UINT32 namedOrder = 0;
	rdpContext* context = client->context;
	const UINT32 own = order_of(client);
	const BOOL ownStrict = freerdp_settings_get_bool(context->settings, FreeRDP_GfxCodecStrict);

	/* no channels, or a server that does not say it takes wishes */
	CHECK(freerdp_client_codec_choose(context, &automatic) == ERROR_NOT_CONNECTED);
	connected(client, RDPGFX_DVC_CHANNEL_NAME, &client->gfx);
	client->gfx.custom = &client->gdi;
	connected(client, ASTATS_DVC_CHANNEL_NAME, &client->astats);
	CHECK(client->gfx.Confirming);
	CHECK(freerdp_client_codec_choose(context, &automatic) == ERROR_NOT_CONNECTED);
	confirm(client); /* the login's */
	CHECK((order_of(client) == own) && (s_wishes == 0));
	context->metrics->ServerCodecReady = TRUE;

	CHECK(!freerdp_client_codec_decodes(context, &never));
	CHECK(freerdp_client_codec_choose(context, &never) == ERROR_NOT_SUPPORTED);
	CHECK(s_wishes == 0);

	/* Automatic is what the connection offers itself */
	CHECK(choose(client, &automatic));
	CHECK((s_offeredOrder == own) && (s_offeredStrict == ownStrict));
	confirm(client);
	answer(client, ASTATS_CODEC_DONE, 1, "");
	CHECK(ended(client, ASTATS_CODEC_DONE, &automatic));

	if (!pick(context, &named, &namedOrder))
	{
		(void)printf("this build decodes no video codec: the rest is skipped\n");
		return TRUE;
	}

	/* refused: nothing changes, the server's words are there */
	CHECK(choose(client, &named));
	CHECK((s_offeredOrder == namedOrder) && s_offeredStrict);
	answer(client, ASTATS_CODEC_CANT, 0, "no encoder");
	CHECK(ended(client, ASTATS_CODEC_CANT, &automatic));
	CHECK(order_of(client) == own);
	FREERDP_CLIENT_CODEC_STATE state = WINPR_C_ARRAY_INIT;
	CHECK(freerdp_client_codec_state(context, &state));
	CHECK((strcmp(state.why, "no encoder") == 0) && (state.answers == 2));

	/* the first picture failed: two confirms, the answer after, between or before them */
	for (UINT32 at = 0; at <= 2; at++)
	{
		CHECK(choose(client, &named));
		for (UINT32 x = 0; x <= 2; x++)
		{
			if (x == at)
				answer(client, ASTATS_CODEC_FAILED, 2, "the encoder failed");
			if (x == 2)
				break;
			CHECK(waits(client));
			confirm(client);
			CHECK(order_of(client) == ((x == 0) ? namedOrder : own));
		}
		CHECK(ended(client, ASTATS_CODEC_FAILED, &automatic));
		CHECK(!freerdp_settings_get_bool(context->settings, FreeRDP_GfxCodecStrict));
	}

	/* done: the confirm first, then the answer first */
	CHECK(choose(client, &named));
	confirm(client);
	CHECK(waits(client));
	CHECK(order_of(client) == namedOrder);
	/* never strict: the server may fall back later, and the session goes on */
	CHECK(!freerdp_settings_get_bool(context->settings, FreeRDP_GfxCodecStrict));
	answer(client, ASTATS_CODEC_DONE, 1, "");
	CHECK(ended(client, ASTATS_CODEC_DONE, &named));

	/* back to Automatic: the connection's own, not what the last choice left */
	CHECK(choose(client, &automatic));
	CHECK((s_offeredOrder == own) && (s_offeredStrict == ownStrict));
	answer(client, ASTATS_CODEC_DONE, 1, "");
	CHECK(waits(client));
	CHECK(order_of(client) == namedOrder);
	confirm(client);
	CHECK(ended(client, ASTATS_CODEC_DONE, &automatic));
	CHECK(order_of(client) == own);
	CHECK(!freerdp_settings_get_bool(context->settings, FreeRDP_GfxCodecStrict));

	/* the server's encoder broke while the wish was on its way: a confirm more than the wish's,
	 * and the answer decides what a reconnect asks for */
	CHECK(choose(client, &named));
	confirm(client);
	confirm(client);
	CHECK(order_of(client) == own);
	answer(client, ASTATS_CODEC_DONE, 1, "");
	CHECK(ended(client, ASTATS_CODEC_DONE, &named));
	CHECK(order_of(client) == namedOrder);
	CHECK(choose(client, &automatic));
	confirm(client);
	answer(client, ASTATS_CODEC_CANT, 0, "no encoder");
	CHECK(ended(client, ASTATS_CODEC_CANT, &named));
	CHECK(order_of(client) == namedOrder);

	/* the server took another codec by itself, no wish on its way: the choice stays the user's */
	confirm(client);
	CHECK(ended(client, ASTATS_CODEC_CANT, &named));
	CHECK(order_of(client) == namedOrder);
	CHECK(choose(client, &automatic));
	confirm(client);
	answer(client, ASTATS_CODEC_DONE, 1, "");
	CHECK(ended(client, ASTATS_CODEC_DONE, &automatic));

	/* not sent: the next one can be made */
	s_wishResult = ERROR_NOT_CONNECTED;
	CHECK(freerdp_client_codec_choose(context, &named) == ERROR_NOT_CONNECTED);
	s_wishResult = CHANNEL_RC_OK;

	/* the line drops during a wish: no answer comes, the new connection takes the next one */
	CHECK(choose(client, &named));
	disconnected(client, RDPGFX_DVC_CHANNEL_NAME, &client->gfx);
	disconnected(client, ASTATS_DVC_CHANNEL_NAME, &client->astats);
	CHECK(freerdp_client_codec_state(context, &state));
	CHECK(!state.live && !state.waiting && same(&state.form, &automatic));
	CHECK(freerdp_client_codec_choose(context, &named) == ERROR_NOT_CONNECTED);
	connected(client, RDPGFX_DVC_CHANNEL_NAME, &client->gfx);
	client->gfx.custom = &client->gdi;
	connected(client, ASTATS_DVC_CHANNEL_NAME, &client->astats);
	confirm(client);
	CHECK(order_of(client) == own);
	context->metrics->ServerCodecReady = TRUE;
	CHECK(choose(client, &named));
	confirm(client);
	answer(client, ASTATS_CODEC_DONE, 1, "");
	CHECK(ended(client, ASTATS_CODEC_DONE, &named));
	return TRUE;
}

int TestClientCodec(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.ContextSize = sizeof(rdpClientContext);

	test_client client = WINPR_C_ARRAY_INIT;
	client.context = freerdp_client_context_new(&entry);
	if (!client.context)
		return -1;
	client.gdi.context = client.context;
	client.gfx.Offer = fake_offer;
	client.astats.CodecWish = fake_wish;
	/* as with /gfx:<codec>: the connection's own form is strict */
	const BOOL ok =
	    client.context->metrics &&
	    freerdp_settings_set_bool(client.context->settings, FreeRDP_GfxCodecStrict, TRUE) &&
	    run(&client);
	freerdp_client_context_free(client.context);
	return ok ? 0 : -1;
}
