/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: where a browser reaches this server over WebTransport, told to web clients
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

#include <freerdp/log.h>
#include <freerdp/settings.h>

#if defined(CHANNEL_ASTATS_SERVER)
#include <freerdp/server/astats.h>
#endif
#if defined(WITH_QUIC)
#include <freerdp/webtransport.h>
#endif

#include "shadow.h"
#include "shadow_webtransport.h"

#define TAG SERVER_TAG("shadow")

void shadow_webtransport_check(rdpShadowClient* client)
{
#if defined(CHANNEL_ASTATS_SERVER) && defined(WITH_QUIC)
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;
	rdpShadowServer* server = client->server;
	if (!encoder || !server || encoder->webTransportTold ||
	    !astats_server_context_is_open(encoder->astats))
		return;
	/* QUIC is not served (its port is taken, the session manager's relay ended): a page sent there
	 * would wait for nothing. Told once it is served */
	if (!server->quicOpen)
		return;
	encoder->webTransportTold = TRUE; /* once per connection, said or not */

	const rdpSettings* settings = server->settings;
	const char* origins = freerdp_settings_get_string(settings, FreeRDP_QuicWebTransportOrigins);
	if (!freerdp_settings_get_bool(settings, FreeRDP_QuicTransport) || !origins || !origins[0])
		return;

	/* the port browsers reach: named, else this server's own QUIC port; behind a session
	 * manager only it knows its port, so without /quic-web-port nothing is said (a wrong port
	 * would send the page to nothing) */
	UINT32 port = server->quicWebPort;
	if ((port == 0) && !server->quicSesman)
	{
		port = freerdp_settings_get_uint32(settings, FreeRDP_QuicPort);
		if (port == 0)
			port = server->port;
	}
	if ((port == 0) || (port > UINT16_MAX))
	{
		WLog_WARN(TAG, "WebTransport: no UDP port to tell web clients (/quic-web-port)");
		return;
	}

	ASTATS_WEBTRANSPORT* wt = calloc(1, sizeof(*wt));
	if (!wt)
		return;
	wt->port = (UINT16)port;
	const size_t n = freerdp_webtransport_hashes(
	    freerdp_settings_get_string(settings, FreeRDP_QuicWebTransportCertDir), wt->hashes,
	    ASTATS_MAX_WT_HASHES);
	wt->count = (BYTE)n;
	if (server->quicWebHost)
		(void)_snprintf(wt->host, sizeof(wt->host), "%s", server->quicWebHost);

	BOOL told = FALSE;
	if (n > 0)
	{
		EnterCriticalSection(&client->vcmLock);
		told = astats_server_context_webtransport(encoder->astats, wt);
		LeaveCriticalSection(&client->vcmLock);
	}
	if (told)
		WLog_INFO(TAG, "WebTransport told the client: UDP %" PRIu16 ", %" PRIuz " certificates",
		          wt->port, n);
	else
		WLog_WARN(TAG, "WebTransport: could not tell the client (%" PRIuz " certificates)", n);
	free(wt);
#else
	WINPR_UNUSED(client);
#endif
}
