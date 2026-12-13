/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * /transport:tcp+udp and the other modes beside a tunnel: names and refusals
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

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/stream.h>

#include <freerdp/freerdp.h>
#include <freerdp/client.h>
#include <freerdp/metrics.h>
#include <freerdp/settings.h>

#include "../rdp.h"
#include "../transport.h"
#include "../multitransport.h"

#define TEST(cond)                                                         \
	do                                                                     \
	{                                                                      \
		if (!(cond))                                                       \
		{                                                                  \
			(void)printf("%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			goto fail;                                                     \
		}                                                                  \
	} while (0)

static rdpContext* new_context(UINT32 mode)
{
	RDP_CLIENT_ENTRY_POINTS ep = WINPR_C_ARRAY_INIT;
	ep.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	ep.Version = RDP_CLIENT_INTERFACE_VERSION;
	ep.ContextSize = sizeof(rdpClientContext);
	rdpContext* context = freerdp_client_context_new(&ep);
	if (!context)
		return nullptr;
	rdpSettings* settings = context->settings;
	if (!freerdp_settings_set_uint32(settings, FreeRDP_TransportMode, mode) ||
	    !freerdp_settings_set_string(settings, FreeRDP_ServerHostname, "192.0.2.5") ||
	    !freerdp_settings_set_uint32(settings, FreeRDP_ServerPort, 3389) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_SupportMultitransport, TRUE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_SupportMultitransportUdp, TRUE))
	{
		freerdp_client_context_free(context);
		return nullptr;
	}
	return context;
}

/* the names and the mode's words: auto, quic, tcp+udp, tcp, unset */
static BOOL test_names(void)
{
	BOOL rc = FALSE;
	const char* modes[] = { "auto", "quic", "tcp+udp", "tcp" };
	for (size_t x = 0; x < ARRAYSIZE(modes); x++)
	{
		UINT32 mode = 0;
		TEST(freerdp_transport_mode_parse(modes[x], &mode));
		TEST(mode != FREERDP_TRANSPORT_MODE_UNSET);
		TEST(strcmp(freerdp_transport_mode_name(mode), modes[x]) == 0);
	}
	{
		UINT32 mode = 0;
		TEST(freerdp_transport_mode_parse("TCP+UDP", &mode));
		TEST(mode == FREERDP_TRANSPORT_MODE_TCP_UDP);
		TEST(!freerdp_transport_mode_parse("udp", &mode));
		TEST(!freerdp_transport_mode_parse("", &mode));
		TEST(!freerdp_transport_mode_parse(nullptr, &mode));
		TEST(strcmp(freerdp_transport_mode_name(FREERDP_TRANSPORT_MODE_UNSET), "") == 0);
		TEST(freerdp_transport_mode_name(99) == nullptr);
	}
	rc = TRUE;
fail:
	return rc;
}

/* the mode's brackets come last, after a tunnel: "TCP + RDP-UDP (UDP ...) (forced)" */
static BOOL test_tunnel_names(void)
{
	BOOL rc = FALSE;
	const struct
	{
		UINT32 mode;
		const char* main;
		const char* withTunnel;
	} cases[] = {
		{ FREERDP_TRANSPORT_MODE_TCP_UDP, "TCP (forced; RDP-UDP not up yet)",
		  "TCP + RDP-UDP (UDP 192.0.2.5:3389) (forced)" },
		{ FREERDP_TRANSPORT_MODE_AUTO, "TCP (auto)", "TCP + RDP-UDP (UDP 192.0.2.5:3389) (auto)" },
		{ FREERDP_TRANSPORT_MODE_UNSET, "TCP", "TCP + RDP-UDP (UDP 192.0.2.5:3389)" },
	};
	rdpContext* context = nullptr;
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		context = new_context(cases[x].mode);
		TEST(context);
		rdpTransport* transport = freerdp_get_transport(context);
		char* name = context->metrics->Transport;
		(void)strcpy(name, cases[x].main);
		transport_set_tunnel_name(transport, "RDP-UDP (UDP 192.0.2.5:3389)");
		(void)printf("tunnel: \"%s\" -> \"%s\"\n", cases[x].main, name);
		TEST(strcmp(name, cases[x].withTunnel) == 0);
		transport_set_tunnel_name(transport, nullptr);
		TEST(strcmp(name, cases[x].main) == 0);
		freerdp_client_context_free(context);
		context = nullptr;
	}
	rc = TRUE;
fail:
	freerdp_client_context_free(context);
	return rc;
}

/* /transport:tcp+udp: a server that offers no RDP-UDP before its Demand Active ends the
 * connection, said; one that announces it but never asks, too */
static BOOL test_no_offer(void)
{
	BOOL rc = FALSE;
	rdpContext* context = nullptr;
	const struct
	{
		UINT32 flags;
		const char* words;
	} cases[] = {
		{ 0, "TCP + RDP-UDP: the server at 192.0.2.5:3389 offers no RDP-UDP (it announces no "
		     "UDP transport)" },
		{ TRANSPORT_TYPE_UDP_FECR | SOFTSYNC_TCP_TO_UDP,
		  "TCP + RDP-UDP: the server at 192.0.2.5:3389 offers no RDP-UDP (it sent no request "
		  "for it before the session started)" },
	};
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		context = new_context(FREERDP_TRANSPORT_MODE_TCP_UDP);
		TEST(context);
		TEST(freerdp_settings_set_uint32(context->settings, FreeRDP_MultitransportFlags,
		                                 cases[x].flags));
		TEST(!multitransport_client_demand_active(context->rdp->multitransport));
		(void)printf("no offer: \"%s\"\n", context->metrics->TransportRefusal);
		TEST(strcmp(context->metrics->TransportRefusal, cases[x].words) == 0);
		TEST(freerdp_get_last_error(context) == FREERDP_ERROR_CONNECT_TRANSPORT_FAILED);
		freerdp_client_context_free(context);
		context = nullptr;
	}

	/* the other modes never ask for it */
	const UINT32 others[] = { FREERDP_TRANSPORT_MODE_UNSET, FREERDP_TRANSPORT_MODE_AUTO,
		                      FREERDP_TRANSPORT_MODE_QUIC, FREERDP_TRANSPORT_MODE_TCP };
	for (size_t x = 0; x < ARRAYSIZE(others); x++)
	{
		context = new_context(others[x]);
		TEST(context);
		TEST(multitransport_client_demand_active(context->rdp->multitransport));
		TEST(context->metrics->TransportRefusal[0] == '\0');
		freerdp_client_context_free(context);
		context = nullptr;
	}
	rc = TRUE;
fail:
	freerdp_client_context_free(context);
	return rc;
}

static wStream* request_pdu(UINT16 protocol)
{
	wStream* s = Stream_New(nullptr, 24);
	if (!s)
		return nullptr;
	Stream_Write_UINT32(s, 7);        /* requestId */
	Stream_Write_UINT16(s, protocol); /* requestedProtocol */
	Stream_Write_UINT16(s, 0);        /* reserved */
	Stream_Zero(s, 16);               /* securityCookie */
	Stream_SealLength(s);
	Stream_SetPosition(s, 0);
	return s;
}

/* /transport:tcp+udp: an offer this client cannot take ends the connection with the reason,
 * never TCP alone; the offer counts as one at Demand Active */
static BOOL test_offer_refused(void)
{
	BOOL rc = FALSE;
	rdpContext* context = nullptr;
	wStream* s = nullptr;
	const struct
	{
		UINT16 protocol;
		const char* words;
	} cases[] = {
		{ INITIATE_REQUEST_PROTOCOL_UDPFECL,
		  "TCP + RDP-UDP: the server offers RDP-UDP, but this client cannot take it: it asks for "
		  "lossy UDP, only the reliable one is built" },
#if defined(WITH_RDPEUDP)
		{ INITIATE_REQUEST_PROTOCOL_UDPFECR,
		  "TCP + RDP-UDP: the server offers RDP-UDP, but this client cannot take it: the main "
		  "connection does not use TLS" },
#endif
	};
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		context = new_context(FREERDP_TRANSPORT_MODE_TCP_UDP);
		TEST(context);
		TEST(freerdp_settings_set_uint32(context->settings, FreeRDP_MultitransportFlags,
		                                 TRANSPORT_TYPE_UDP_FECR | SOFTSYNC_TCP_TO_UDP));
		s = request_pdu(cases[x].protocol);
		TEST(s);
		const state_run_t st = multitransport_recv_request(context->rdp->multitransport, s);
		(void)printf("offer refused: \"%s\"\n", context->metrics->TransportRefusal);
		TEST(state_run_failed(st));
		TEST(strcmp(context->metrics->TransportRefusal, cases[x].words) == 0);
		/* an offer came: Demand Active itself says nothing more */
		TEST(multitransport_client_demand_active(context->rdp->multitransport));
		Stream_Free(s, TRUE);
		s = nullptr;
		freerdp_client_context_free(context);
		context = nullptr;
	}
	rc = TRUE;
fail:
	Stream_Free(s, TRUE);
	freerdp_client_context_free(context);
	return rc;
}

int TestTransportMode(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	if (!test_names() || !test_tunnel_names() || !test_no_offer() || !test_offer_refused())
		return -1;
	return 0;
}
