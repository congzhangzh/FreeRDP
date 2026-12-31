/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#ifndef FREERDP_SERVER_SHADOW_CLIENT_H
#define FREERDP_SERVER_SHADOW_CLIENT_H

#include <freerdp/server/shadow.h>

/** rdpShadowServer::endReason while the subsystem looks for the reason */
#define SHADOW_END_REASON_PENDING (-1)

#ifdef __cplusplus
extern "C"
{
#endif

	WINPR_ATTR_NODISCARD BOOL shadow_client_accepted(freerdp_listener* listener,
	                                                 freerdp_peer* peer);

	/** Nothing that any client sends reaches the desktop any more, and no sound goes out; before
	 *  shadow_client_boardcast_quit(), which each client's thread sees after the frame it encodes
	 */
	void shadow_client_end_sessions(rdpShadowServer* server);

	/** Tells the client's user something the session does not show (ASTATS_PDU_NOTICE, area
	 *  ASTATS_NOTICE_*): now when its FreeRDP::Advanced::Stats channel is open, else when it
	 *  opens (the last one waits). Any thread; the caller tells each cause once. A client
	 *  without the channel only sees it in the server's log. */
	void shadow_client_notice(rdpShadowClient* client, BYTE area, const char* text);

	/** The client sees the lobby instead of the desktop, or the desktop again: from its next
	 *  picture on, a whole one that comes without waiting for a change. Its thread starts the
	 *  codecs again before that picture. Any thread. */
	WINPR_ATTR_NODISCARD BOOL shadow_client_set_lobby(rdpShadowClient* client, BOOL inLobby);

	/** An automatic reconnect: the client sent an auto-reconnect cookie ([MS-RDPBCGR] 5.5). Any
	 *  cookie counts: it is no credential here (shadow_lock_opens). */
	WINPR_ATTR_NODISCARD BOOL shadow_client_came_back(const rdpShadowClient* client);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_CLIENT_H */
