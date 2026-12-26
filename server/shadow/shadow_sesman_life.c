/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The client's line behind the session manager: the shadow server's side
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

#include <stdlib.h>
#include <unistd.h>

#include <winpr/assert.h>
#include <winpr/interlocked.h>

#include <freerdp/log.h>

#include "../../libfreerdp/core/tcp.h"
#include "sesman/sesman_life.h"
#include "shadow_sesman_life.h"

#define TAG SERVER_TAG("shadow.life")

/* The session manager sends the Connection Request, which it already holds, a moment after it
 * connects; the client thread has nothing to do before that. */
#define FIRST_BYTE_WAIT_MS 2000

struct rdp_shadow_sesman_life
{
	int pair;            /* to the relay, -1 once it has answered */
	volatile LONG asked; /* the client thread is done with pair */
	int sockfd;          /* the client's socket, only to look at; -1 without it */
	rdpTcpLife life;
};
typedef struct rdp_shadow_sesman_life shadowSesmanLife;

void shadow_sesman_life_take(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);

	if (!client->server->ipcSocket || (client->sockfd < 0) || client->sesmanLife)
		return;
	const int pair = sesman_life_take(client->sockfd, FIRST_BYTE_WAIT_MS);
	if (pair < 0)
		return;
	shadowSesmanLife* life = calloc(1, sizeof(shadowSesmanLife));
	if (!life)
	{
		(void)close(pair);
		return;
	}
	life->pair = pair;
	life->sockfd = -1;
	client->sesmanLife = life;
}

void shadow_sesman_life_ask(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	shadowSesmanLife* life = client->sesmanLife;

	if (!life || (InterlockedCompareExchange(&life->asked, 0, 0) != 0))
		return;
	/* one that is gone shows at the answer */
	if (!sesman_life_ask(life->pair))
		WLog_DBG(TAG, "the session manager could not be asked for the client's line");
	(void)InterlockedExchange(&life->asked, 1);
}

BOOL shadow_sesman_life_get(rdpShadowClient* client, UINT64* received, UINT64* acked, BOOL* waiting)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(received);
	WINPR_ASSERT(acked);
	WINPR_ASSERT(waiting);
	shadowSesmanLife* life = client->sesmanLife;

	if (!life || (InterlockedCompareExchange(&life->asked, 0, 0) == 0))
		return FALSE;
	if (life->pair >= 0)
	{
		bool over = false;
		life->sockfd = sesman_life_receive(life->pair, &over);
		if (over)
		{
			(void)close(life->pair);
			life->pair = -1;
			WLog_DBG(TAG, "the client's line behind the session manager: %s",
			         (life->sockfd >= 0) ? "seen" : "not seen");
		}
	}
	if (!freerdp_tcp_get_life(client->context.settings, life->sockfd, &life->life, waiting))
		return FALSE;
	*received = life->life.received;
	*acked = life->life.acked;
	return TRUE;
}

void shadow_sesman_life_free(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	shadowSesmanLife* life = client->sesmanLife;

	if (!life)
		return;
	if (life->pair >= 0)
		(void)close(life->pair);
	if (life->sockfd >= 0)
		(void)close(life->sockfd);
	client->sesmanLife = nullptr;
	free(life);
}
