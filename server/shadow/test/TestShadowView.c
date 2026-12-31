/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: the right to see taken away while a picture is made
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

#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/thread.h>

#include <freerdp/settings.h>

#include "../shadow_view.h"

#define WIDTH 640
#define HEIGHT 480

#define CHECK(cond)                                                               \
	do                                                                            \
	{                                                                             \
		if (!(cond))                                                              \
		{                                                                         \
			(void)fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #cond); \
			return FALSE;                                                         \
		}                                                                         \
	} while (0)

static BOOL is_whole(const REGION16* region)
{
	const RECTANGLE_16* r = region16_extents(region);
	return (region16_n_rects(region) == 1) && (r->left == 0) && (r->top == 0) &&
	       (r->right == WIDTH) && (r->bottom == HEIGHT);
}

/* another thread than the one that made the picture */
static DWORD WINAPI lock_is_free(LPVOID arg)
{
	rdpShadowClient* client = arg;
	if (!TryEnterCriticalSection(&client->lock))
		return 1;
	LeaveCriticalSection(&client->lock);
	return 0;
}

static BOOL test_view(rdpShadowClient* client, REGION16* damage)
{
	rdpShadowServer* server = client->server;
	const RECTANGLE_16 part = { .left = 10, .top = 10, .right = 20, .bottom = 20 };

	/* a change of the desktop */
	CHECK(region16_union_rect(&client->invalidRegion, &client->invalidRegion, &part));
	CHECK(shadow_view_take(client, damage) == server->surface);
	CHECK(!region16_is_empty(damage) && !is_whole(damage));
	CHECK(region16_is_empty(&client->invalidRegion));

	/* the frame has looked at the desktop, the right goes, the frame takes the damage: no
	 * desktop, and all of the lobby */
	const rdpShadowSurface* looked = client->inLobby ? server->lobby : server->surface;
	CHECK(looked == server->surface);
	CHECK(shadow_view_set(client, TRUE));
	CHECK(shadow_view_take(client, damage) == server->lobby);
	CHECK(is_whole(damage));

	/* the lock is not held while that picture is encoded */
	HANDLE thread = CreateThread(nullptr, 0, lock_is_free, client, 0, nullptr);
	CHECK(thread);
	DWORD held = 1;
	const BOOL ended = (WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0) &&
	                   GetExitCodeThread(thread, &held);
	(void)CloseHandle(thread);
	CHECK(ended && (held == 0));

	/* still no desktop on the next one */
	CHECK(region16_union_rect(&client->invalidRegion, &client->invalidRegion, &part));
	CHECK(shadow_view_take(client, damage) == server->lobby);

	/* the same the other way: the right comes back between the two, the whole desktop follows */
	CHECK(shadow_view_set(client, FALSE));
	CHECK(is_whole(&client->invalidRegion));
	CHECK(shadow_view_take(client, damage) == server->surface);
	CHECK(is_whole(damage));

	/* away and back before a picture: one whole desktop */
	CHECK(shadow_view_set(client, TRUE) && shadow_view_set(client, FALSE));
	CHECK(shadow_view_take(client, damage) == server->surface);
	CHECK(is_whole(damage));
	CHECK(shadow_view_take(client, damage) == server->surface);
	CHECK(region16_is_empty(damage));
	return TRUE;
}

int TestShadowView(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	rdpShadowSurface desktop = WINPR_C_ARRAY_INIT;
	rdpShadowSurface lobby = WINPR_C_ARRAY_INIT;
	rdpShadowServer server = WINPR_C_ARRAY_INIT;
	server.surface = &desktop;
	server.lobby = &lobby;
	rdpShadowClient client = WINPR_C_ARRAY_INIT;
	client.server = &server;
	client.context.settings = freerdp_settings_new(0);
	if (!client.context.settings)
		return -1;

	REGION16 damage = WINPR_C_ARRAY_INIT;
	region16_init(&damage);
	region16_init(&client.invalidRegion);
	InitializeCriticalSection(&client.lock);
	const BOOL ok =
	    freerdp_settings_set_uint32(client.context.settings, FreeRDP_DesktopWidth, WIDTH) &&
	    freerdp_settings_set_uint32(client.context.settings, FreeRDP_DesktopHeight, HEIGHT) &&
	    test_view(&client, &damage);
	DeleteCriticalSection(&client.lock);
	region16_uninit(&client.invalidRegion);
	region16_uninit(&damage);
	freerdp_settings_free(client.context.settings);
	return ok ? 0 : -1;
}
