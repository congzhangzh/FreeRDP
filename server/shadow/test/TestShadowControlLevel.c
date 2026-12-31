/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * What a client may do: it asks, the server's options are the limit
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

#include "../shadow.h"
#include "../shadow_client.h"

static int resets = 0;

static BOOL test_set_lobby(rdpShadowClient* client, BOOL inLobby)
{
	resets++;
	client->inLobby = inLobby;
	return TRUE;
}

/* The state machine is library-internal: compile it into the test, without a real encoder. */
#define shadow_client_set_lobby test_set_lobby
// NOLINTNEXTLINE(bugprone-suspicious-include)
#include "../shadow_encomsp.c"

/* One request of a client that has the rights `view` and `interact` now; TRUE when it then has
 * exactly the rights expected. */
static BOOL request(const char* what, rdpShadowClient* client, UINT16 flags, BOOL view,
                    BOOL interact)
{
	EncomspServerContext context = WINPR_C_ARRAY_INIT;
	context.custom = client;
	ENCOMSP_CHANGE_PARTICIPANT_CONTROL_LEVEL_PDU pdu = WINPR_C_ARRAY_INIT;
	pdu.ParticipantId = 1;
	pdu.Flags = flags;

	const UINT rc = encomsp_change_participant_control_level(&context, &pdu);
	if ((rc == CHANNEL_RC_OK) && (client->mayView == view) && (client->mayInteract == interact) &&
	    (client->inLobby == !view))
		return TRUE;

	(void)fprintf(stderr, "%s: rc=%" PRIu32 ", view %d (expected %d), interact %d (expected %d)\n",
	              what, rc, client->mayView, view, client->mayInteract, interact);
	return FALSE;
}

static BOOL test_view_only(void)
{
	rdpShadowServer server = WINPR_C_ARRAY_INIT;
	server.mayView = TRUE;
	server.mayInteract = FALSE;
	rdpShadowClient client = WINPR_C_ARRAY_INIT;
	client.server = &server;
	client.mayView = TRUE;

	return request("view only, asks to interact", &client, ENCOMSP_REQUEST_INTERACT, TRUE, FALSE) &&
	       request("view only, asks for both", &client,
	               ENCOMSP_REQUEST_VIEW | ENCOMSP_REQUEST_INTERACT, TRUE, FALSE) &&
	       request("view only, asks to view", &client, ENCOMSP_REQUEST_VIEW, TRUE, FALSE) &&
	       (resets == 0) && request("view only, gives up viewing", &client, 0, FALSE, FALSE) &&
	       request("view only, asks for both from the lobby", &client,
	               ENCOMSP_REQUEST_VIEW | ENCOMSP_REQUEST_INTERACT, TRUE, FALSE);
}

static BOOL test_nothing_allowed(void)
{
	rdpShadowServer server = WINPR_C_ARRAY_INIT;
	rdpShadowClient client = WINPR_C_ARRAY_INIT;
	client.server = &server;
	client.inLobby = TRUE;

	return request("nothing allowed, asks for both", &client,
	               ENCOMSP_REQUEST_VIEW | ENCOMSP_REQUEST_INTERACT, FALSE, FALSE);
}

static BOOL test_ordinary(void)
{
	rdpShadowServer server = WINPR_C_ARRAY_INIT;
	server.mayView = TRUE;
	server.mayInteract = TRUE;
	rdpShadowClient client = WINPR_C_ARRAY_INIT;
	client.server = &server;
	client.mayView = TRUE;
	client.mayInteract = TRUE;

	return request("gives up control", &client, ENCOMSP_REQUEST_VIEW, TRUE, FALSE) &&
	       request("takes control back", &client, ENCOMSP_REQUEST_VIEW | ENCOMSP_REQUEST_INTERACT,
	               TRUE, TRUE) &&
	       request("gives up everything", &client, 0, FALSE, FALSE) &&
	       request("comes back with one flag", &client, ENCOMSP_REQUEST_INTERACT, TRUE, TRUE);
}

int TestShadowControlLevel(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	if (!test_view_only() || !test_nothing_allowed() || !test_ordinary())
		return -1;
	return 0;
}
