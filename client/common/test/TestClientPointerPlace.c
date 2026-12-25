/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A pointer beside the desktop is sent at its nearest edge, never at the other side.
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
#include <winpr/crt.h>
#include <freerdp/client.h>
#include <freerdp/input.h>

#include "../../../libfreerdp/core/connection.h"

static UINT16 g_x = 0;
static UINT16 g_y = 0;
static size_t g_count = 0;

static BOOL record(WINPR_ATTR_UNUSED rdpInput* input, WINPR_ATTR_UNUSED UINT16 flags, UINT16 x,
                   UINT16 y)
{
	g_x = x;
	g_y = y;
	g_count++;
	return TRUE;
}

static BOOL is_at(const char* what, BOOL sent, UINT16 x, UINT16 y)
{
	const BOOL ok = sent && (g_count == 1) && (g_x == x) && (g_y == y);
	if (!ok)
		(void)fprintf(stderr,
		              "%s: sent %d, %" PRIuz " events, at %" PRIu16 ",%" PRIu16 ", want %" PRIu16
		              ",%" PRIu16 "\n",
		              what, sent, g_count, g_x, g_y, x, y);
	g_count = 0;
	return ok;
}

int TestClientPointerPlace(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = -1;
	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.Size = sizeof(entry);
	entry.ContextSize = sizeof(rdpClientContext);

	rdpContext* context = freerdp_client_context_new(&entry);
	if (!context)
		goto fail;
	rdpClientContext* cctx = (rdpClientContext*)context;
	if (!rdp_client_transition_to_state(context->rdp, CONNECTION_STATE_ACTIVE))
		goto fail;
	context->input->MouseEvent = record;
	context->input->ExtendedMouseEvent = record;

	{
		const struct
		{
			const char* what;
			INT32 x;
			INT32 y;
			UINT16 wantX;
			UINT16 wantY;
		} places[] = { { "inside", 100, 200, 100, 200 },
			           { "the first pixel", 0, 0, 0, 0 },
			           { "left of the desktop", -1, 200, 0, 200 },
			           { "above the desktop", 100, -57, 100, 0 },
			           { "beside its corner", -300, -57, 0, 0 },
			           { "past 16 bits", 65536, 70000, UINT16_MAX, UINT16_MAX } };
		const UINT16 press = PTR_FLAGS_DOWN | PTR_FLAGS_BUTTON1;
		const UINT16 side = PTR_XFLAGS_DOWN | PTR_XFLAGS_BUTTON1;
		for (size_t i = 0; i < ARRAYSIZE(places); i++)
		{
			const INT32 x = places[i].x;
			const INT32 y = places[i].y;
			const UINT16 wantX = places[i].wantX;
			const UINT16 wantY = places[i].wantY;
			BOOL ok = is_at(places[i].what,
			                freerdp_client_send_button_event(cctx, FALSE, PTR_FLAGS_MOVE, x, y),
			                wantX, wantY);
			ok = is_at(places[i].what, freerdp_client_send_button_event(cctx, FALSE, press, x, y),
			           wantX, wantY) &&
			     ok;
			ok = is_at(places[i].what,
			           freerdp_client_send_extended_button_event(cctx, FALSE, side, x, y), wantX,
			           wantY) &&
			     ok;
			if (!ok)
				goto fail;
		}
	}

	/* steps, to a server that takes only places: pushed past the edge, the first step back moves */
	if (!freerdp_settings_set_bool(context->settings, FreeRDP_HasRelativeMouseEvent, FALSE))
		goto fail;
	if (!is_at("a place", freerdp_client_send_button_event(cctx, FALSE, PTR_FLAGS_MOVE, 10, 10), 10,
	           10) ||
	    !is_at("a step past the edge",
	           freerdp_client_send_button_event(cctx, TRUE, PTR_FLAGS_MOVE, -500, 5), 0, 15) ||
	    !is_at("a step back", freerdp_client_send_button_event(cctx, TRUE, PTR_FLAGS_MOVE, 7, -20),
	           7, 0))
		goto fail;

	rc = 0;
fail:
	freerdp_client_context_free(context);
	return rc;
}
