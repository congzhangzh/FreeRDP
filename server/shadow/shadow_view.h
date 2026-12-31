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

#ifndef FREERDP_SERVER_SHADOW_VIEW_H
#define FREERDP_SERVER_SHADOW_VIEW_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/codec/region.h>
#include <freerdp/server/shadow.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** From now on the client sees the lobby (TRUE) or the desktop (FALSE), all of it. Any
	 *  thread. */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL shadow_view_set(rdpShadowClient* client, BOOL inLobby);

	/** For the client's next picture: the surface it sees now, and the damage waiting for it, which
	 *  is taken. Both at one moment, so a picture never shows a surface the client lost before, and
	 *  the damage of one is not used up by the other. The client's lock is free again on return.
	 *  @param region initialized by the caller
	 *  @return nullptr on a failure or without a surface */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL rdpShadowSurface* shadow_view_take(rdpShadowClient* client,
	                                                                      REGION16* region);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_VIEW_H */
