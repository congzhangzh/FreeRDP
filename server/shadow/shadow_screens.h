/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The server's screens, told to each client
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

#ifndef FREERDP_SERVER_SHADOW_SCREENS_H
#define FREERDP_SERVER_SHADOW_SCREENS_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/settings_types.h>
#include <freerdp/channels/astats.h>
#include <freerdp/server/shadow.h>

/* what was told, per connection (rdpShadowEncoder::screensTold) */
typedef struct
{
	BOOL told;   /* a list was told */
	UINT32 list; /* its number, from 1 */
	ASTATS_SCREEN screens[ASTATS_MAX_SCREENS];
	size_t count;
} SHADOW_SCREENS_TOLD;

#ifdef __cplusplus
extern "C"
{
#endif

	/** The server's screens as the subsystem lists them (monitors[], count of them; right and
	 *  bottom inclusive), selected the one shared when all is FALSE. Pure: tested alone.
	 *  @return the entries written to screens (at most max) */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL size_t shadow_screens_list(const MONITOR_DEF* monitors, UINT32 count,
	                                         UINT32 selected, BOOL all, ASTATS_SCREEN* screens,
	                                         size_t max);

	/** TRUE when the lists are the same. Pure. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_screens_same(const ASTATS_SCREEN* a, size_t countA,
	                                       const ASTATS_SCREEN* b, size_t countB);

	/** At each pass of the client's loop, cheap: tells the client the server's screens over
	 *  FreeRDP::Advanced::Stats once its channel is open, and again when they changed. */
	FREERDP_LOCAL void shadow_screens_check(rdpShadowClient* client);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_SCREENS_H */
