/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Client: what the user sees when the connection is lost, and what the client does then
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

#ifndef FREERDP_CLIENT_LOST_H
#define FREERDP_CLIENT_LOST_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/client.h>
#include <freerdp/settings.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** Decides, from the time and the signs of life of the connection, what a client shows and
	 *  does while the server does not answer. It sends nothing, draws nothing and reads no clock:
	 *  every time is given to it, in ms of one clock that never goes back. Not thread safe. */
	typedef struct client_lost CLIENT_LOST;

	typedef enum
	{
		CLIENT_LOST_FINE,  /**< nothing to show */
		CLIENT_LOST_QUIET, /**< no answer for a moment: a small line */
		CLIENT_LOST_GONE,  /**< the connection is lost: a darker picture, a line, Stop */
		CLIENT_LOST_BACK,  /**< connected again: a line for a moment, the picture is bright */
		CLIENT_LOST_ENDED  /**< given up: a line, Connect again and Close */
	} CLIENT_LOST_STATE;

	/** What client_lost_step() asks for, any of them together */
	typedef enum
	{
		/** send something the server has to answer, over the connection there is */
		CLIENT_LOST_DO_ASK = 0x01,
		/** Begin a new connection, only up to the server's first answer: no login, no question to
		 *  the user. The result goes to client_lost_knocked(). */
		CLIENT_LOST_DO_KNOCK = 0x02,
		/** end the knock that runs, it got no answer. Comes before a new CLIENT_LOST_DO_KNOCK. */
		CLIENT_LOST_DO_END_KNOCK = 0x04,
		/** Close the old connection for good and connect again. The result goes to
		 *  client_lost_login(). Comes 3 s after the server's first answer to a knock, for the old
		 *  connection may answer too; at once when that has ended (client_lost_closed()). */
		CLIENT_LOST_DO_LOGIN = 0x08,
		/** tell the server that no key and no button is pressed: their release was not sent */
		CLIENT_LOST_DO_RELEASE = 0x10
	} CLIENT_LOST_DO;

	typedef enum
	{
		CLIENT_LOST_TEXT_QUIET,
		CLIENT_LOST_TEXT_GONE,
		CLIENT_LOST_TEXT_BACK,
		CLIENT_LOST_TEXT_ENDED,
		CLIENT_LOST_TEXT_STOP,
		CLIENT_LOST_TEXT_AGAIN,
		CLIENT_LOST_TEXT_CLOSE
	} CLIENT_LOST_TEXT;

	FREERDP_API void client_lost_free(CLIENT_LOST* lost);

	/** @param knocks FALSE where a knock tells nothing about the server, behind a gateway, a proxy
	 *                or a web relay: CLIENT_LOST_DO_LOGIN comes in its place, less often
	 *  @param limit how long to try, see client_lost_limit(), 0: until the user stops it
	 *  @param now when the session began */
	WINPR_ATTR_MALLOC(client_lost_free, 1)
	WINPR_ATTR_NODISCARD
	FREERDP_API CLIENT_LOST* client_lost_new(BOOL knocks, UINT64 limit, UINT64 now);

	/** How long to try to connect again, in ms, 0 for no limit: 10 minutes when
	 *  FreeRDP_AutoReconnectMaxRetries has its default, as long as that many tries have been
	 *  taking when it is another number */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT64 client_lost_limit(const rdpSettings* settings);

	/** What the connection says of itself; whenever it is looked at.
	 *  @param received counts what came from the server
	 *  @param acked counts what the server has confirmed
	 *  @param waiting something was sent that the server has not confirmed */
	FREERDP_API void client_lost_sample(CLIENT_LOST* lost, UINT64 now, UINT64 received,
	                                    UINT64 acked, BOOL waiting);

	/** The connection ended, or the server says that it does not know it (any more). Within 10 s
	 *  after a login that counts as a login that failed: a pause, and the limit goes on. */
	FREERDP_API void client_lost_closed(CLIENT_LOST* lost, UINT64 now);

	/** As client_lost_closed(), and it was the server that closed it
	 * (freerdp_is_closed_by_server()). Within 10 s after a login that counts as
	 * CLIENT_LOGIN_CLOSED, picture or not: only a session that lived longer starts that count over.
	 * @since version 3.36.0 */
	FREERDP_API void client_lost_closed_by_server(CLIENT_LOST* lost, UINT64 now);

	/** The app came to the front (a window of it has the focus) or left it */
	FREERDP_API void client_lost_front(CLIENT_LOST* lost, UINT64 now, BOOL front);

	/** The system says that this device's network is another one now */
	FREERDP_API void client_lost_network_changed(CLIENT_LOST* lost, UINT64 now);

	/** Whether this device still has the network address that the connection uses
	 *  (freerdp_is_address_gone()); whenever it is looked at. Without it for 1 s the connection is
	 *  lost, and a login does not wait for the old connection, which can't answer. The same address
	 *  back before that login: the old connection may go on.
	 * @since version 3.36.0 */
	FREERDP_API void client_lost_address(CLIENT_LOST* lost, UINT64 now, BOOL there);

	/** A knock ended by itself: the server answered, or it was refused */
	FREERDP_API void client_lost_knocked(CLIENT_LOST* lost, UINT64 now, BOOL answered);

	/** The login ended. It may have blocked the caller: nothing else needs to be called while it
	 *  runs. */
	FREERDP_API void client_lost_login(CLIENT_LOST* lost, UINT64 now, CLIENT_LOGIN_RESULT result);

	/** This connection has shown its first picture. Before that a login may work and still be
	 * refused: the CLIENT_LOGIN_AUTH_FAILED that were counted are forgotten only now. */
	FREERDP_API void client_lost_picture(CLIENT_LOST* lost);

	/** The user pressed Stop. The caller ends a login that runs. */
	FREERDP_API void client_lost_stop(CLIENT_LOST* lost, UINT64 now);

	/** The user pressed Connect again */
	FREERDP_API void client_lost_again(CLIENT_LOST* lost, UINT64 now);

	/** @return what to do now, CLIENT_LOST_DO bits. Each is returned once. */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 client_lost_step(CLIENT_LOST* lost, UINT64 now);

	/** @return in how many ms client_lost_step() is to be called again at the latest, INFINITE: not
	 *          before something happens */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 client_lost_wait(const CLIENT_LOST* lost, UINT64 now);

	WINPR_ATTR_NODISCARD
	FREERDP_API CLIENT_LOST_STATE client_lost_state(const CLIENT_LOST* lost);

	/** @return FALSE while keys and clicks are not to be sent: they would land later, by surprise
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_lost_takes_input(const CLIENT_LOST* lost);

	/** @param language as the system names it, "zh-CN" or "fr_FR"; English for all but Chinese,
	 *                  Japanese and French
	 *  @return UTF-8 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* client_lost_text(CLIENT_LOST_TEXT text, const char* language);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CLIENT_LOST_H */
