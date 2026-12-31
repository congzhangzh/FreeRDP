/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The codec, colour and depth changed in the running session, the client side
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

#ifndef FREERDP_CLIENT_CODEC_H
#define FREERDP_CLIENT_CODEC_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/client.h>
#include <freerdp/channels/astats.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** What the user picked; all 0 is Automatic, the connection's own settings
	 *  @since version 3.36.0 */
	typedef struct
	{
		BYTE codec;    /**< ASTATS_CODEC_*, ASTATS_CODEC_AUTO open */
		UINT16 chroma; /**< 420, 444, 0 open */
		BYTE bitDepth; /**< 8, 10, 0 open */
	} FREERDP_CLIENT_FORM;

	/** @since version 3.36.0 */
	typedef struct
	{
		BOOL live;                  /**< this server changes the codec in the running session */
		BOOL waiting;               /**< a choice is on its way */
		FREERDP_CLIENT_FORM form;   /**< the choice in use */
		FREERDP_CLIENT_FORM wished; /**< the last one made */
		UINT32 answers;             /**< the choices that were answered */
		UINT32 result;              /**< how the last of them ended: ASTATS_CODEC_*_RESULT */
		char why[256];              /**< the server's words when it was not done, may be empty */
	} FREERDP_CLIENT_CODEC_STATE;

	/** @brief Whether this computer decodes a form
	 *  @param form 0 in a field: any
	 *  @since version 3.36.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_client_codec_decodes(rdpContext* context,
	                                              const FREERDP_CLIENT_FORM* form);

	/** @brief Ask the server for another codec, colour or depth, now and in this session
	 *
	 *  The picture stays until the first one in the new form. When the server can't, or its
	 *  encoder fails, the session goes on in the old form (freerdp_client_codec_state says why).
	 *  A reconnect of the same session keeps the choice, a new connection does not. Any thread.
	 *
	 *  @return CHANNEL_RC_OK when it was sent, ERROR_NOT_SUPPORTED when this computer does not
	 *  decode it, ERROR_NOT_CONNECTED for a server that does not change it in a session,
	 *  ERROR_BUSY while another choice is on its way
	 *  @since version 3.36.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT freerdp_client_codec_choose(rdpContext* context,
	                                             const FREERDP_CLIENT_FORM* form);

	/** @brief Where the last choice stands. Any thread.
	 *  @since version 3.36.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_client_codec_state(rdpContext* context,
	                                            FREERDP_CLIENT_CODEC_STATE* state);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CLIENT_CODEC_H */
