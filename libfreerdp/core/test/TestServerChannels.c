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

#include "../mcs.h"
#include "../rdp.h"
#include "../server.h"

#define TEST_SVC_CHANNEL_ID 1004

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

	return 0;
}
