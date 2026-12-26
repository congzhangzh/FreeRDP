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

#ifndef FREERDP_SERVER_SHADOW_INPUT_H
#define FREERDP_SERVER_SHADOW_INPUT_H

#include <freerdp/server/shadow.h>

#ifdef __cplusplus
extern "C"
{
#endif

	void shadow_input_register_callbacks(rdpInput* input);

	/** @brief Releases the keys the client holds down and no other client does, so that none
	 *  stays down on the shared desktop when the client is gone */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_input_release_keys(rdpShadowClient* client);

	/** @brief Releases the mouse buttons the client holds down and no other client does, as
	 *  shadow_input_release_keys does keys */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_input_release_buttons(rdpShadowClient* client);

	/** @brief Starts to watch the client's line: while a key that repeats is down and the line
	 *  hangs, the desktop would repeat it until the release arrives, so the server lets go of it
	 *  (shadow_held.h). Without it (no memory, no thread) everything is as before. */
	FREERDP_LOCAL void shadow_input_watch_start(rdpShadowClient* client);

	/** @brief Ends it, before the connection is closed; the keys stay as they are */
	FREERDP_LOCAL void shadow_input_watch_stop(rdpShadowClient* client);

	/** @return the milliseconds until shadow_input_watch_poll() is due, INFINITE while no such key
	 *  is down; client thread only */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL DWORD shadow_input_watch_timeout(rdpShadowClient* client);

	/** @brief Sends the client a question when one is due, so that something is on its way: only
	 *  then a silence says that the line hangs; client thread only
	 *  @return FALSE when the connection failed */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_input_watch_poll(rdpShadowClient* client);

	/** @brief The client answered the question with this number */
	FREERDP_LOCAL void shadow_input_answer(rdpShadowClient* client, UINT32 number);

	/** @brief The question with this number could not go, or its answer is given up */
	FREERDP_LOCAL void shadow_input_no_answer(rdpShadowClient* client, UINT32 number);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_INPUT_H */
