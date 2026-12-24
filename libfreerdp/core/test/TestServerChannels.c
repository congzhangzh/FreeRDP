/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Server side virtual channel unit test
 *
 * Copyright 2026 Sayed Kaif <metsw24@gmail.com>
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

#include <winpr/crt.h>
#include <winpr/wtsapi.h>

#include <freerdp/peer.h>
#include <freerdp/constants.h>
#include <freerdp/channels/channels.h>
#include <freerdp/channels/wtsvc.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/channels/rdpsnd.h>

#include "../mcs.h"
#include "../rdp.h"
#include "../server.h"

#define TEST_SVC_CHANNEL_ID 1004
#define TEST_SND_CHANNEL_ID 1005

static BOOL recv_pdu(freerdp_peer* client, const BYTE* data, size_t size)
{
	return client->ReceiveChannelData(client, TEST_SVC_CHANNEL_ID, data, size,
	                                  CHANNEL_FLAG_FIRST | CHANNEL_FLAG_LAST, size);
}

/* A DYNVC PDU that ends before its ChannelId field must be rejected, see
 * [MS-RDPEDYC] 2.2.2. */
static BOOL test_truncated_dynvc_pdu(void)
{
	BOOL rc = FALSE;
	HANDLE vcm = INVALID_HANDLE_VALUE;

	freerdp_peer* client = calloc(1, sizeof(freerdp_peer));
	if (!client)
		return FALSE;

	client->ContextSize = sizeof(rdpContext);
	if (!freerdp_peer_context_new(client))
		goto fail;

	rdpMcs* mcs = client->context->rdp->mcs;
	mcs->channelCount = 1;
	(void)strncpy(mcs->channels[0].Name, DRDYNVC_SVC_CHANNEL_NAME, CHANNEL_NAME_LEN);
	mcs->channels[0].ChannelId = TEST_SVC_CHANNEL_ID;
	mcs->channels[0].joined = TRUE;

	vcm = WTSOpenServerA((LPSTR)client->context);
	if (!vcm || (vcm == INVALID_HANDLE_VALUE))
		goto fail;

	if (!WTSVirtualChannelManagerOpen(vcm))
		goto fail;

	/* DYNVC_CAPS_RSP, moves the drdynvc channel to DRDYNVC_STATE_READY */
	const BYTE capsRsp[] = { 0x50, 0x00, 0x01, 0x00 };
	if (!recv_pdu(client, capsRsp, sizeof(capsRsp)))
		goto fail;

	HANDLE dvc = WTSVirtualChannelOpenEx(1, "testdvc", WTS_CHANNEL_OPTION_DYNAMIC);
	if (!dvc)
		goto fail;

	/* DYNVC_CREATE_RSP for ChannelId 1, HRESULT 0 */
	const BYTE createRsp[] = { 0x10, 0x01, 0x00, 0x00, 0x00, 0x00 };
	if (!recv_pdu(client, createRsp, sizeof(createRsp)))
		goto fail;

	/* Same PDU truncated to its header byte: the ChannelId is no longer part of
	 * the received data. */
	const BYTE truncated[] = { 0x10 };
	if (recv_pdu(client, truncated, sizeof(truncated)))
	{
		(void)fprintf(stderr, "truncated DYNVC PDU accepted\n");
		goto fail;
	}

	rc = TRUE;
fail:
	if (vcm != INVALID_HANDLE_VALUE)
		WTSCloseServer(vcm);
	freerdp_peer_context_free(client);
	free(client);
	return rc;
}

/* A server that fails to set up a peer frees a context that never got a channel
 * manager, closing that handle must be a no-op. */
static BOOL test_close_unopened_handle(void)
{
	WTSCloseServer(nullptr);
	WTSCloseServer(INVALID_HANDLE_VALUE);
	return TRUE;
}

/* The traffic JSON counts each channel's bytes: the static drdynvc channel every PDU, a dynamic
 * channel its own data, a write what was written. */
static BOOL test_traffic_json(void)
{
	BOOL rc = FALSE;
	HANDLE vcm = INVALID_HANDLE_VALUE;
	char json[1024] = WINPR_C_ARRAY_INIT;

	freerdp_peer* client = calloc(1, sizeof(freerdp_peer));
	if (!client)
		return FALSE;

	client->ContextSize = sizeof(rdpContext);
	if (!freerdp_peer_context_new(client))
		goto fail;

	rdpMcs* mcs = client->context->rdp->mcs;
	mcs->channelCount = 1;
	(void)strncpy(mcs->channels[0].Name, DRDYNVC_SVC_CHANNEL_NAME, CHANNEL_NAME_LEN);
	mcs->channels[0].ChannelId = TEST_SVC_CHANNEL_ID;
	mcs->channels[0].joined = TRUE;

	vcm = WTSOpenServerA((LPSTR)client->context);
	if (!vcm || (vcm == INVALID_HANDLE_VALUE) || !WTSVirtualChannelManagerOpen(vcm))
		goto fail;

	const BYTE capsRsp[] = { 0x50, 0x00, 0x01, 0x00 };
	if (!recv_pdu(client, capsRsp, sizeof(capsRsp)))
		goto fail;
	/* this manager's own session: an earlier test's manager had another */
	const DWORD session = ((const WTSVirtualChannelManager*)vcm)->SessionId;
	HANDLE dvc = WTSVirtualChannelOpenEx(session, "testdvc", WTS_CHANNEL_OPTION_DYNAMIC);
	if (!dvc)
		goto fail;
	const BYTE createRsp[] = { 0x10, 0x01, 0x00, 0x00, 0x00, 0x00 };
	if (!recv_pdu(client, createRsp, sizeof(createRsp)))
		goto fail;
	/* DYNVC_DATA on ChannelId 1: five bytes of data */
	const BYTE data[] = { 0x30, 0x01, 'h', 'e', 'l', 'l', 'o' };
	if (!recv_pdu(client, data, sizeof(data)))
		goto fail;
	char out[7] = { 'a', 'b', 'c', 'd', 'e', 'f', 'g' };
	ULONG written = 0;
	(void)WTSVirtualChannelWrite(dvc, out, sizeof(out), &written);

	if (!WTSVirtualChannelManagerTrafficJson(vcm, json, sizeof(json)))
		goto fail;
	if (!strstr(json, "\"drdynvc\":{\"rx\":17,") ||
	    !strstr(json, "\"testdvc\":{\"rx\":5,\"tx\":7}") ||
	    (strncmp(json, "{\"channels\":{", 13) != 0) || strstr(json, "\"quic\""))
	{
		(void)fprintf(stderr, "traffic JSON: %s\n", json);
		goto fail;
	}
	/* a name longer than the channel keeps: its first 127 characters, the JSON still whole */
	char longName[200] = WINPR_C_ARRAY_INIT;
	memset(longName, 'n', sizeof(longName) - 1);
	HANDLE longDvc = WTSVirtualChannelOpenEx(session, longName, WTS_CHANNEL_OPTION_DYNAMIC);
	if (!longDvc)
		goto fail;
	char expected[160] = WINPR_C_ARRAY_INIT;
	expected[0] = '"';
	memset(&expected[1], 'n', 127);
	(void)strcat(expected, "\":{\"rx\":0,\"tx\":0}");
	if (!WTSVirtualChannelManagerTrafficJson(vcm, json, sizeof(json)) || !strstr(json, expected) ||
	    (strcmp(&json[strlen(json) - 2], "}}") != 0))
	{
		(void)fprintf(stderr, "traffic JSON with a long name: %s\n", json);
		goto fail;
	}

	/* too small: refused and empty, never cut */
	if (WTSVirtualChannelManagerTrafficJson(vcm, json, 20) || (json[0] != '\0'))
		goto fail;

	rc = TRUE;
fail:
	if (vcm != INVALID_HANDLE_VALUE)
		WTSCloseServer(vcm);
	freerdp_peer_context_free(client);
	free(client);
	return rc;
}

/* What the bulk queue test's peer sent, in order: the channel and the first byte of each PDU */
typedef struct
{
	UINT16 channel[256];
	BYTE first[256];
	size_t count;
	HANDLE sound;     /* written once, when the first graphics chunk goes out */
	BOOL soundWritten;
} BulkRecord;

static BulkRecord g_bulk;

static BOOL bulk_send(WINPR_ATTR_UNUSED freerdp_peer* peer, UINT16 channelId, const BYTE* data,
                      size_t size)
{
	if (g_bulk.count < ARRAYSIZE(g_bulk.channel))
	{
		g_bulk.channel[g_bulk.count] = channelId;
		g_bulk.first[g_bulk.count] = (size > 0) ? data[0] : 0;
		g_bulk.count++;
	}
	/* sound arrives while the frame's first chunk is on the wire */
	if ((channelId == TEST_SVC_CHANNEL_ID) && g_bulk.sound && !g_bulk.soundWritten)
	{
		char wave[4] = { 1, 2, 3, 4 };
		ULONG written = 0;
		g_bulk.soundWritten = TRUE;
		if (!WTSVirtualChannelWrite(g_bulk.sound, wave, sizeof(wave), &written))
			return FALSE;
	}
	return TRUE;
}

/* The graphics pipeline's data waits in the bulk queue: sound written while a frame of 64 KB is
 * being sent goes out right after the chunk on the wire, not after the frame's 40 chunks; and
 * the channel's Close Request still comes after its data. */
static BOOL test_bulk_queue(void)
{
	BOOL rc = FALSE;
	HANDLE vcm = INVALID_HANDLE_VALUE;
	HANDLE gfx = nullptr;
	HANDLE sound = nullptr;
	memset(&g_bulk, 0, sizeof(g_bulk));

	freerdp_peer* client = calloc(1, sizeof(freerdp_peer));
	if (!client)
		return FALSE;

	client->ContextSize = sizeof(rdpContext);
	if (!freerdp_peer_context_new(client))
		goto fail;

	rdpMcs* mcs = client->context->rdp->mcs;
	mcs->channelCount = 2;
	(void)strncpy(mcs->channels[0].Name, DRDYNVC_SVC_CHANNEL_NAME, CHANNEL_NAME_LEN);
	mcs->channels[0].ChannelId = TEST_SVC_CHANNEL_ID;
	mcs->channels[0].joined = TRUE;
	(void)strncpy(mcs->channels[1].Name, RDPSND_CHANNEL_NAME, CHANNEL_NAME_LEN);
	mcs->channels[1].ChannelId = TEST_SND_CHANNEL_ID;
	mcs->channels[1].joined = TRUE;

	vcm = WTSOpenServerA((LPSTR)client->context);
	if (!vcm || (vcm == INVALID_HANDLE_VALUE) || !WTSVirtualChannelManagerOpen(vcm))
		goto fail;
	const BYTE capsRsp[] = { 0x50, 0x00, 0x01, 0x00 };
	if (!recv_pdu(client, capsRsp, sizeof(capsRsp)))
		goto fail;
	const DWORD session = ((const WTSVirtualChannelManager*)vcm)->SessionId;
	sound = WTSVirtualChannelOpen(vcm, session, RDPSND_CHANNEL_NAME);
	gfx = WTSVirtualChannelOpenEx(session, RDPGFX_DVC_CHANNEL_NAME, WTS_CHANNEL_OPTION_DYNAMIC);
	if (!sound || !gfx)
		goto fail;
	/* what opening sent (the Create Request) is not this test's */
	client->SendChannelData = bulk_send;
	if (!WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE))
		goto fail;
	const BYTE createRsp[] = { 0x10, 0x01, 0x00, 0x00, 0x00, 0x00 };
	if (!recv_pdu(client, createRsp, sizeof(createRsp)))
		goto fail;

	/* armed now: the Create Request above went out on drdynvc too */
	memset(&g_bulk, 0, sizeof(g_bulk));
	g_bulk.sound = sound;
	static char frame[64 * 1024];
	memset(frame, 0x5a, sizeof(frame));
	ULONG written = 0;
	if (!WTSVirtualChannelWrite(gfx, frame, sizeof(frame), &written))
		goto fail;
	if (!WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE))
		goto fail;

	size_t soundAt = SIZE_MAX;
	size_t chunks = 0;
	for (size_t x = 0; x < g_bulk.count; x++)
	{
		if (g_bulk.channel[x] == TEST_SND_CHANNEL_ID)
			soundAt = x;
		else
			chunks++;
	}
	if ((chunks < 10) || (soundAt != 1))
	{
		(void)fprintf(stderr, "bulk queue: the sound went out as PDU %" PRIuz " of %" PRIuz
		                      " (expected 1, after the one chunk on the wire)\n",
		              soundAt, g_bulk.count);
		goto fail;
	}

	/* the Close Request after the data still queued */
	memset(&g_bulk, 0, sizeof(g_bulk));
	if (!WTSVirtualChannelWrite(gfx, frame, 8192, &written))
		goto fail;
	(void)WTSVirtualChannelClose(gfx);
	gfx = nullptr;
	if (!WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE) || (g_bulk.count < 2))
		goto fail;
	for (size_t x = 0; x < g_bulk.count; x++)
	{
		const BOOL isClose = ((g_bulk.first[x] >> 4) == CLOSE_REQUEST_PDU);
		if (isClose != (x == g_bulk.count - 1))
		{
			(void)fprintf(stderr, "bulk queue: Close Request at %" PRIuz " of %" PRIuz "\n", x,
			              g_bulk.count);
			goto fail;
		}
	}
	rc = TRUE;
fail:
	if (gfx)
		(void)WTSVirtualChannelClose(gfx);
	if (sound)
		(void)WTSVirtualChannelClose(sound);
	if (vcm != INVALID_HANDLE_VALUE)
		WTSCloseServer(vcm);
	freerdp_peer_context_free(client);
	free(client);
	return rc;
}

typedef struct
{
	size_t packets;
	size_t bytes;
	size_t wrong; /* chunks of two messages mixed, or a wrong flag */
	size_t expect;
	size_t messages;
	size_t whole; /* sent by the drain */
} LARGE_SENT;
static LARGE_SENT g_large;

static BOOL large_whole(WINPR_ATTR_UNUSED freerdp_peer* client, WINPR_ATTR_UNUSED UINT16 channelId,
                        WINPR_ATTR_UNUSED const BYTE* data, WINPR_ATTR_UNUSED size_t size)
{
	g_large.whole++;
	return TRUE;
}

static BOOL large_packet(WINPR_ATTR_UNUSED freerdp_peer* client, WINPR_ATTR_UNUSED UINT16 channelId,
                         size_t total, UINT32 flags, WINPR_ATTR_UNUSED const BYTE* data,
                         size_t size)
{
	const BOOL first = (flags & CHANNEL_FLAG_FIRST) != 0;
	const BOOL last = (flags & CHANNEL_FLAG_LAST) != 0;
	if (first != (g_large.expect == 0))
		g_large.wrong++;
	if (first)
		g_large.expect = total;
	if ((size > g_large.expect) || (last != (size == g_large.expect)))
		g_large.wrong++;
	else
		g_large.expect -= size;
	g_large.packets++;
	g_large.bytes += size;
	if (last)
		g_large.messages++;
	return TRUE;
}

/* A 1 MB clipboard answer does not go out in the drain, which then sends everything else; it goes
 * piece by piece, and what its channel writes later comes after it. */
static BOOL test_large_item(void)
{
	BOOL rc = FALSE;
	HANDLE vcm = INVALID_HANDLE_VALUE;
	HANDLE clip = nullptr;
	HANDLE sound = nullptr;
	static char data[1024 * 1024];
	ULONG written = 0;
	size_t sent = 0;
	memset(&g_large, 0, sizeof(g_large));

	freerdp_peer* client = calloc(1, sizeof(freerdp_peer));
	if (!client)
		return FALSE;
	client->ContextSize = sizeof(rdpContext);
	if (!freerdp_peer_context_new(client))
		goto fail;

	rdpMcs* mcs = client->context->rdp->mcs;
	mcs->channelCount = 2;
	(void)strncpy(mcs->channels[0].Name, "cliprdr", CHANNEL_NAME_LEN);
	mcs->channels[0].ChannelId = TEST_SVC_CHANNEL_ID;
	mcs->channels[0].joined = TRUE;
	(void)strncpy(mcs->channels[1].Name, RDPSND_CHANNEL_NAME, CHANNEL_NAME_LEN);
	mcs->channels[1].ChannelId = TEST_SND_CHANNEL_ID;
	mcs->channels[1].joined = TRUE;

	vcm = WTSOpenServerA((LPSTR)client->context);
	if (!vcm || (vcm == INVALID_HANDLE_VALUE))
		goto fail;
	client->SendChannelData = large_whole;
	client->SendChannelPacket = large_packet;
	const DWORD session = ((const WTSVirtualChannelManager*)vcm)->SessionId;
	clip = WTSVirtualChannelOpen(vcm, session, "cliprdr");
	sound = WTSVirtualChannelOpen(vcm, session, RDPSND_CHANNEL_NAME);
	if (!clip || !sound)
		goto fail;

	/* without the call nothing changes: the drain sends it whole */
	if (!WTSVirtualChannelWrite(clip, data, sizeof(data), &written) ||
	    !WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE) || (g_large.whole != 1))
		goto fail;

	if (!WTSVirtualChannelManagerSetLargeItems(vcm, 65536) ||
	    WTSVirtualChannelManagerLargeWaiting(vcm))
		goto fail;
	g_large.whole = 0;
	if (!WTSVirtualChannelWrite(clip, data, 100, &written) ||
	    !WTSVirtualChannelWrite(clip, data, sizeof(data), &written) ||
	    !WTSVirtualChannelWrite(clip, data, 100, &written) ||
	    !WTSVirtualChannelWrite(sound, data, 100, &written))
		goto fail;
	/* not before the drain sent what the channel wrote first: it would land between the chunks */
	if (WTSVirtualChannelManagerLargeWaiting(vcm) ||
	    !WTSVirtualChannelManagerSendLarge(vcm, 16384, &sent) || (sent != 0))
		goto fail;
	/* a write wakes the thread that sends */
	if (WaitForSingleObject(WTSVirtualChannelManagerGetEventHandle(vcm), 0) != WAIT_OBJECT_0)
		goto fail;
	if (!WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE) || (g_large.whole != 2) ||
	    (g_large.packets != 0))
	{
		(void)fprintf(stderr, "large item: the drain sent %" PRIuz " messages\n", g_large.whole);
		goto fail;
	}
	if (!WTSVirtualChannelManagerSendLarge(vcm, 16384, &sent) || (sent < 16384) ||
	    (sent >= 16384 + 1600))
		goto fail;
	while (WTSVirtualChannelManagerLargeWaiting(vcm))
	{
		if (!WTSVirtualChannelManagerSendLarge(vcm, 100000, &sent) || (sent == 0))
			goto fail;
	}
	if ((g_large.wrong != 0) || (g_large.messages != 2) || (g_large.bytes != sizeof(data) + 100))
	{
		(void)fprintf(stderr, "large item: %" PRIuz " wrong, %" PRIuz " messages, %" PRIuz " B\n",
		              g_large.wrong, g_large.messages, g_large.bytes);
		goto fail;
	}

	/* all sent: a small write takes the drain again */
	g_large.whole = 0;
	if (!WTSVirtualChannelWrite(clip, data, 100, &written) ||
	    !WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE) || (g_large.whole != 1))
		goto fail;

	/* closing with one half sent and one waiting frees both (ASan) */
	if (!WTSVirtualChannelWrite(clip, data, sizeof(data), &written) ||
	    !WTSVirtualChannelWrite(clip, data, sizeof(data), &written) ||
	    !WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE) ||
	    !WTSVirtualChannelManagerSendLarge(vcm, 1, &sent) || (sent == 0))
		goto fail;
	rc = TRUE;
fail:
	if (clip)
		(void)WTSVirtualChannelClose(clip);
	if (sound)
		(void)WTSVirtualChannelClose(sound);
	if (vcm != INVALID_HANDLE_VALUE)
		WTSCloseServer(vcm);
	freerdp_peer_context_free(client);
	free(client);
	return rc;
}

#define ORDER_ROUNDS 100000

typedef struct
{
	HANDLE channel;
	size_t index;
	BOOL ok;
} ORDER_WRITER;

static struct
{
	volatile LONG last[2]; /* the last number that came from each channel */
	size_t wrong;
	size_t count;
} g_order;

static void order_seen(UINT16 channelId, const BYTE* data)
{
	LONG number = 0;
	memcpy(&number, data, sizeof(number));
	const size_t x = (channelId == TEST_SVC_CHANNEL_ID) ? 0 : 1;
	if (number != g_order.last[x] + 1)
		g_order.wrong++;
	(void)InterlockedExchange(&g_order.last[x], number);
	g_order.count++;
}

static BOOL order_whole(WINPR_ATTR_UNUSED freerdp_peer* client, UINT16 channelId, const BYTE* data,
                        WINPR_ATTR_UNUSED size_t size)
{
	order_seen(channelId, data);
	return TRUE;
}

static BOOL order_packet(WINPR_ATTR_UNUSED freerdp_peer* client, UINT16 channelId,
                         WINPR_ATTR_UNUSED size_t total, UINT32 flags, const BYTE* data,
                         WINPR_ATTR_UNUSED size_t size)
{
	if (flags & CHANNEL_FLAG_FIRST)
		order_seen(channelId, data);
	return TRUE;
}

static DWORD WINAPI order_writer(LPVOID arg)
{
	ORDER_WRITER* writer = arg;
	char data[64] = WINPR_C_ARRAY_INIT;
	ULONG written = 0;
	for (LONG x = 1; x <= ORDER_ROUNDS; x++)
	{
		/* a small write, then a large one */
		memcpy(data, &x, sizeof(x));
		if (!WTSVirtualChannelWrite(writer->channel, data, (x % 2) ? 8 : sizeof(data), &written))
			return 1;
		/* With something large on its way a channel's small writes wait behind it anyway. So wait
		 * until all came out: the next small one takes the first queue. */
		const UINT64 end = GetTickCount64() + 10000;
		while ((x % 2 == 0) && (InterlockedCompareExchange(&g_order.last[writer->index], 0, 0) < x))
		{
			if (GetTickCount64() > end)
				return 1;
		}
	}
	writer->ok = TRUE;
	return 0;
}

/* Two threads write small and large items to a channel each while a third one sends: what a
 * channel wrote comes out in its order, whatever the other channel does in between. */
static BOOL test_large_order(void)
{
	BOOL rc = FALSE;
	HANDLE vcm = INVALID_HANDLE_VALUE;
	HANDLE threads[2] = WINPR_C_ARRAY_INIT;
	ORDER_WRITER writers[2] = WINPR_C_ARRAY_INIT;
	memset(&g_order, 0, sizeof(g_order));

	freerdp_peer* client = calloc(1, sizeof(freerdp_peer));
	if (!client)
		return FALSE;
	client->ContextSize = sizeof(rdpContext);
	if (!freerdp_peer_context_new(client))
		goto fail;

	rdpMcs* mcs = client->context->rdp->mcs;
	mcs->channelCount = 2;
	(void)strncpy(mcs->channels[0].Name, "cliprdr", CHANNEL_NAME_LEN);
	mcs->channels[0].ChannelId = TEST_SVC_CHANNEL_ID;
	mcs->channels[0].joined = TRUE;
	(void)strncpy(mcs->channels[1].Name, RDPSND_CHANNEL_NAME, CHANNEL_NAME_LEN);
	mcs->channels[1].ChannelId = TEST_SND_CHANNEL_ID;
	mcs->channels[1].joined = TRUE;

	vcm = WTSOpenServerA((LPSTR)client->context);
	if (!vcm || (vcm == INVALID_HANDLE_VALUE))
		goto fail;
	client->SendChannelData = order_whole;
	client->SendChannelPacket = order_packet;
	if (!WTSVirtualChannelManagerSetLargeItems(vcm, 16))
		goto fail;
	const DWORD session = ((const WTSVirtualChannelManager*)vcm)->SessionId;
	writers[0].channel = WTSVirtualChannelOpen(vcm, session, "cliprdr");
	writers[1].channel = WTSVirtualChannelOpen(vcm, session, RDPSND_CHANNEL_NAME);
	if (!writers[0].channel || !writers[1].channel)
		goto fail;
	for (size_t x = 0; x < ARRAYSIZE(threads); x++)
	{
		writers[x].index = x;
		threads[x] = CreateThread(nullptr, 0, order_writer, &writers[x], 0, nullptr);
		if (!threads[x])
			goto fail;
	}

	const UINT64 end = GetTickCount64() + 60000;
	while ((g_order.count < 2ull * ORDER_ROUNDS) && (GetTickCount64() < end))
	{
		size_t sent = 0;
		if (!WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE) ||
		    !WTSVirtualChannelManagerSendLarge(vcm, 256, &sent))
			goto fail;
	}
	if ((g_order.wrong != 0) || (g_order.count != 2ull * ORDER_ROUNDS))
	{
		(void)fprintf(stderr, "large order: %" PRIuz " of %" PRIuz " out of order\n", g_order.wrong,
		              g_order.count);
		goto fail;
	}
	rc = TRUE;
fail:
	for (size_t x = 0; x < ARRAYSIZE(threads); x++)
	{
		if (!threads[x])
			continue;
		(void)WaitForSingleObject(threads[x], INFINITE);
		(void)CloseHandle(threads[x]);
		rc = rc && writers[x].ok;
	}
	for (size_t x = 0; x < ARRAYSIZE(writers); x++)
	{
		if (writers[x].channel)
			(void)WTSVirtualChannelClose(writers[x].channel);
	}
	if (vcm != INVALID_HANDLE_VALUE)
		WTSCloseServer(vcm);
	freerdp_peer_context_free(client);
	free(client);
	return rc;
}

/* what the client gets in a replace case: a message per FIRST, with how much of it came */
typedef struct
{
	size_t total;
	size_t got;
	BYTE type; /* its first byte */
	BOOL done;
	BOOL cut; /* a FIRST came before its LAST */
} REPLACE_MESSAGE;

static struct
{
	REPLACE_MESSAGE messages[16];
	size_t count;
	size_t wrong;
} g_replace;

static BOOL replace_packet(WINPR_ATTR_UNUSED freerdp_peer* client,
                           WINPR_ATTR_UNUSED UINT16 channelId, size_t total, UINT32 flags,
                           const BYTE* data, size_t size)
{
	REPLACE_MESSAGE* last = (g_replace.count > 0) ? &g_replace.messages[g_replace.count - 1] : nullptr;
	if (flags & CHANNEL_FLAG_FIRST)
	{
		if (last && !last->done)
			last->cut = TRUE;
		if (g_replace.count >= ARRAYSIZE(g_replace.messages))
			return FALSE;
		last = &g_replace.messages[g_replace.count++];
		memset(last, 0, sizeof(*last));
		last->total = total;
		last->type = (size > 0) ? data[0] : 0;
	}
	else if (!last || last->done || (last->total != total))
	{
		g_replace.wrong++;
		return TRUE;
	}
	last->got += size;
	if (flags & CHANNEL_FLAG_LAST)
	{
		last->done = TRUE;
		if (last->got != last->total)
			g_replace.wrong++;
	}
	return TRUE;
}

static BOOL replace_whole(WINPR_ATTR_UNUSED freerdp_peer* client,
                          WINPR_ATTR_UNUSED UINT16 channelId, const BYTE* data, size_t size)
{
	return replace_packet(client, channelId, size, CHANNEL_FLAG_FIRST | CHANNEL_FLAG_LAST, data,
	                      size);
}

/* a clipboard answer (CB_FORMAT_DATA_RESPONSE, 5) may be replaced, a part of a file (9) not */
static BOOL replace_answers(const BYTE* data, size_t length)
{
	return (length > 0) && (data[0] == 5);
}

typedef struct
{
	const char* what;
	BYTE firstType;   /* the large one */
	BOOL secondLarge; /* a second large answer waits behind it */
	size_t beforeCall; /* sent of it before the call: 0 not begun */
	BOOL cutBegun;
	BOOL afterCall; /* the large one written after the call */
	BYTE expect[4]; /* the types the client gets, all whole: 'F' the message, 'C' cut */
	size_t expectCount;
} REPLACE_CASE;

static BOOL replace_check(const REPLACE_CASE* c)
{
	BOOL rc = FALSE;
	HANDLE vcm = INVALID_HANDLE_VALUE;
	HANDLE clip = nullptr;
	static BYTE big[256 * 1024];
	static BYTE second[128 * 1024];
	static BYTE list[100] = { 2 }; /* a Format List */
	static const BYTE fail[8] = { 5, 0, 2, 0, 0, 0, 0, 0 };
	ULONG written = 0;
	size_t sent = 0;
	memset(&g_replace, 0, sizeof(g_replace));
	memset(big, 0, sizeof(big));
	big[0] = c->firstType;
	memset(second, 0, sizeof(second));
	second[0] = 5;

	freerdp_peer* client = calloc(1, sizeof(freerdp_peer));
	if (!client)
		return FALSE;
	client->ContextSize = sizeof(rdpContext);
	if (!freerdp_peer_context_new(client))
		goto fail;
	rdpMcs* mcs = client->context->rdp->mcs;
	mcs->channelCount = 1;
	(void)strncpy(mcs->channels[0].Name, "cliprdr", CHANNEL_NAME_LEN);
	mcs->channels[0].ChannelId = TEST_SVC_CHANNEL_ID;
	mcs->channels[0].joined = TRUE;
	vcm = WTSOpenServerA((LPSTR)client->context);
	if (!vcm || (vcm == INVALID_HANDLE_VALUE))
		goto fail;
	client->SendChannelData = replace_whole;
	client->SendChannelPacket = replace_packet;
	clip = WTSVirtualChannelOpen(vcm, ((const WTSVirtualChannelManager*)vcm)->SessionId, "cliprdr");
	if (!clip || !WTSVirtualChannelManagerSetLargeItems(vcm, 65536))
		goto fail;
	/* no such channel, a wrong message */
	if (WTSVirtualChannelManagerReplaceLarge(vcm, "nochan", TRUE, fail, sizeof(fail), nullptr) ||
	    WTSVirtualChannelManagerReplaceLarge(vcm, "cliprdr", TRUE, fail, 0, nullptr))
		goto fail;

	if (!c->afterCall)
	{
		if (!WTSVirtualChannelWrite(clip, (PCHAR)big, sizeof(big), &written) ||
		    (c->secondLarge &&
		     !WTSVirtualChannelWrite(clip, (PCHAR)second, sizeof(second), &written)) ||
		    !WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE))
			goto fail;
		if ((c->beforeCall > 0) &&
		    (!WTSVirtualChannelManagerSendLarge(vcm, c->beforeCall, &sent) || (sent == 0)))
			goto fail;
	}
	if (!WTSVirtualChannelManagerReplaceLarge(vcm, "cliprdr", c->cutBegun, fail, sizeof(fail),
	                                          replace_answers))
		goto fail;
	if (c->afterCall && !WTSVirtualChannelWrite(clip, (PCHAR)big, sizeof(big), &written))
		goto fail;
	if (!WTSVirtualChannelWrite(clip, (PCHAR)list, sizeof(list), &written) ||
	    !WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE))
		goto fail;
	for (size_t x = 0; WTSVirtualChannelManagerLargeWaiting(vcm) && (x < 10000); x++)
	{
		if (!WTSVirtualChannelManagerSendLarge(vcm, 16384, &sent))
			goto fail;
		if (!WTSVirtualChannelManagerCheckFileDescriptorEx(vcm, FALSE))
			goto fail;
	}

	BOOL ok = !WTSVirtualChannelManagerLargeWaiting(vcm) && (g_replace.wrong == 0) &&
	          (g_replace.count == c->expectCount);
	for (size_t x = 0; ok && (x < c->expectCount); x++)
	{
		const REPLACE_MESSAGE* m = &g_replace.messages[x];
		switch (c->expect[x])
		{
			case 'F':
				ok = m->done && !m->cut && (m->total == sizeof(fail)) && (m->type == 5);
				break;
			case 'C':
				ok = m->cut && !m->done && (m->got > 0) && (m->got < m->total);
				break;
			default:
				ok = m->done && !m->cut && (m->type == c->expect[x]) && (m->got == m->total);
				break;
		}
	}
	if (!ok)
	{
		(void)fprintf(stderr, "replace, %s: %" PRIuz " messages, %" PRIuz " wrong\n", c->what,
		              g_replace.count, g_replace.wrong);
		for (size_t x = 0; x < g_replace.count; x++)
			(void)fprintf(stderr, "  type %u total %" PRIuz " got %" PRIuz " done %d cut %d\n",
			              g_replace.messages[x].type, g_replace.messages[x].total,
			              g_replace.messages[x].got, g_replace.messages[x].done,
			              g_replace.messages[x].cut);
		goto fail;
	}
	rc = TRUE;
fail:
	if (clip)
		(void)WTSVirtualChannelClose(clip);
	if (vcm != INVALID_HANDLE_VALUE)
		WTSCloseServer(vcm);
	freerdp_peer_context_free(client);
	free(client);
	return rc;
}

/* A newer copy makes the clipboard answers on their way old (WTSVirtualChannelManagerReplaceLarge):
 * one not begun goes as the message, one begun is cut only when the client takes that, a part of a
 * file and what the channel wrote after the call go whole, the Format List behind them comes next. */
static BOOL test_large_replace(void)
{
	const REPLACE_CASE cases[] = {
		{ "not begun", 5, FALSE, 0, FALSE, FALSE, { 'F', 2 }, 2 },
		{ "begun, the client takes a cut", 5, FALSE, 16384, TRUE, FALSE, { 'C', 'F', 2 }, 3 },
		{ "begun, an old client: whole", 5, FALSE, 16384, FALSE, FALSE, { 5, 2 }, 2 },
		{ "begun, two waiting", 5, TRUE, 16384, TRUE, FALSE, { 'C', 'F', 'F', 2 }, 4 },
		{ "not begun, two waiting, an old client", 5, TRUE, 0, FALSE, FALSE, { 'F', 'F', 2 }, 3 },
		{ "a part of a file", 9, FALSE, 16384, TRUE, FALSE, { 9, 2 }, 2 },
		{ "written after the call", 5, FALSE, 0, TRUE, TRUE, { 5, 2 }, 2 },
	};
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		if (!replace_check(&cases[x]))
			return FALSE;
	}
	return TRUE;
}

int TestServerChannels(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	if (!WTSRegisterWtsApiFunctionTable(FreeRDP_InitWtsApi()))
		return -1;

	/* Must run first: no handle was opened yet. */
	if (!test_close_unopened_handle())
		return -1;

	if (!test_truncated_dynvc_pdu())
		return -1;

	if (!test_traffic_json())
		return -1;

	if (!test_bulk_queue())
		return -1;

	if (!test_large_item())
		return -1;

	if (!test_large_order())
		return -1;

	if (!test_large_replace())
		return -1;

	return 0;
}
