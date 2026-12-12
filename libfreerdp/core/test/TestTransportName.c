/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * rdpMetrics::Transport with a multitransport tunnel beside the main connection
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

#include <freerdp/freerdp.h>
#include <freerdp/client.h>
#include <freerdp/metrics.h>

#include "../transport.h"

#define TEST(cond)                                                         \
	do                                                                     \
	{                                                                      \
		if (!(cond))                                                       \
		{                                                                  \
			(void)printf("%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			goto fail;                                                     \
		}                                                                  \
	} while (0)

int TestTransportName(int argc, char* argv[])
{
	int rc = -1;
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	RDP_CLIENT_ENTRY_POINTS clientEntryPoints = WINPR_C_ARRAY_INIT;
	clientEntryPoints.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	clientEntryPoints.Version = RDP_CLIENT_INTERFACE_VERSION;
	clientEntryPoints.ContextSize = sizeof(rdpClientContext);

	rdpContext* context = freerdp_client_context_new(&clientEntryPoints);
	if (!context)
		return -1;
	rdpTransport* transport = freerdp_get_transport(context);
	TEST(transport);
	TEST(context->metrics);
	char* name = context->metrics->Transport;

	/* going back without a tunnel named leaves the main connection's name alone */
	(void)strcpy(name, "TCP");
	transport_set_tunnel_name(transport, nullptr);
	TEST(strcmp(name, "TCP") == 0);

	/* the tunnel is up: it is named beside the main connection */
	transport_set_tunnel_name(transport, "RDP-UDP (UDP 192.0.2.5:3389)");
	TEST(strcmp(name, "TCP + RDP-UDP (UDP 192.0.2.5:3389)") == 0);

	/* Soft-Sync moved channels onto it: renamed, the main name is not repeated */
	transport_set_tunnel_name(transport, "RDP-UDP (UDP 192.0.2.5:3389, dynamic channels)");
	TEST(strcmp(name, "TCP + RDP-UDP (UDP 192.0.2.5:3389, dynamic channels)") == 0);

	/* the tunnel went away: the main connection's name comes back, once */
	transport_set_tunnel_name(transport, nullptr);
	TEST(strcmp(name, "TCP") == 0);
	transport_set_tunnel_name(transport, nullptr);
	TEST(strcmp(name, "TCP") == 0);

	/* a later tunnel starts from the main name again, also a main name that changed */
	(void)strcpy(name, "WebSocket");
	transport_set_tunnel_name(transport, "RDP-UDP (UDP 192.0.2.5:3389)");
	TEST(strcmp(name, "WebSocket + RDP-UDP (UDP 192.0.2.5:3389)") == 0);
	transport_set_tunnel_name(transport, nullptr);
	TEST(strcmp(name, "WebSocket") == 0);

	/* a main connection without a name: the tunnel alone, never a guessed main name */
	name[0] = '\0';
	transport_set_tunnel_name(transport, "RDP-UDP (UDP 192.0.2.5:3389)");
	TEST(strcmp(name, "RDP-UDP (UDP 192.0.2.5:3389)") == 0);
	transport_set_tunnel_name(transport, nullptr);
	TEST(strcmp(name, "") == 0);

	/* a long main name is cut to the metrics field, never past it */
	char longName[300] = WINPR_C_ARRAY_INIT;
	memset(longName, 'a', sizeof(context->metrics->Transport) - 1);
	(void)strcpy(name, longName);
	transport_set_tunnel_name(transport, "RDP-UDP (UDP 192.0.2.5:3389)");
	TEST(strlen(name) == sizeof(context->metrics->Transport) - 1);
	transport_set_tunnel_name(transport, nullptr);
	TEST(strlen(name) <= sizeof(context->metrics->Transport) - 1);

	rc = 0;
fail:
	freerdp_client_context_free(context);
	return rc;
}
