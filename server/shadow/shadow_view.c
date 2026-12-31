/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: what a client sees, the desktop or the lobby, and what changed of it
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

#include <winpr/assert.h>
#include <winpr/synch.h>

#include <freerdp/settings.h>

#include "shadow_view.h"

BOOL shadow_view_set(rdpShadowClient* client, BOOL inLobby)
{
	WINPR_ASSERT(client);
	const rdpSettings* settings = client->context.settings;
	WINPR_ASSERT(settings);

	const RECTANGLE_16 all = {
		.left = 0,
		.top = 0,
		.right = (UINT16)freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth),
		.bottom = (UINT16)freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight)
	};

	EnterCriticalSection(&client->lock);
	client->inLobby = inLobby;
	const BOOL rc = region16_union_rect(&client->invalidRegion, &client->invalidRegion, &all);
	LeaveCriticalSection(&client->lock);
	return rc;
}

rdpShadowSurface* shadow_view_take(rdpShadowClient* client, REGION16* region)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	WINPR_ASSERT(region);

	EnterCriticalSection(&client->lock);
	rdpShadowSurface* surface = client->inLobby ? client->server->lobby : client->server->surface;
	const BOOL rc = region16_copy(region, &client->invalidRegion);
	region16_clear(&client->invalidRegion);
	LeaveCriticalSection(&client->lock);
	return rc ? surface : nullptr;
}
