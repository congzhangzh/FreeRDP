/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * FreeRDP::Advanced::Stats: the client side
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

#ifndef FREERDP_CHANNEL_ASTATS_CLIENT_ASTATS_H
#define FREERDP_CHANNEL_ASTATS_CLIENT_ASTATS_H

#include <freerdp/channels/astats.h>
#include <freerdp/freerdp.h>

#ifdef __cplusplus
extern "C"
{
#endif

	typedef struct s_astats_client_context AstatsClientContext;

	/** sends ASTATS_PDU_PICK: the screens (count ids, 1 to ASTATS_MAX_SCREENS) of the
	 *  server's SCREENS list number list (rdpMetrics ServerScreensList) the client wants in
	 *  its picture. The answer comes as ASTATS_PDU_PICKED (rdpMetrics ServerPick*); an older
	 *  server never answers. CHANNEL_RC_OK when sent, ERROR_INVALID_PARAMETER for a bad list
	 *  of ids, ERROR_NOT_CONNECTED while the channel is not open. Any thread. */
	typedef UINT (*pcAstatsPick)(AstatsClientContext* context, UINT32 list, const BYTE* ids,
	                             size_t count);

	/** sends ASTATS_PDU_CODEC_WISH: the codec, colour and depth wanted from now on. Only to a
	 *  server that takes wishes (rdpMetrics ServerCodecReady), and one at a time: the answer
	 *  comes as ASTATS_PDU_CODEC_ANSWER (rdpMetrics ServerCodec*). CHANNEL_RC_OK when sent,
	 *  ERROR_INVALID_PARAMETER for a bad wish, ERROR_NOT_CONNECTED while the channel is not
	 *  open. Any thread. @since version 3.36.0 */
	typedef UINT (*pcAstatsCodecWish)(AstatsClientContext* context, const ASTATS_CODEC_WISH* wish);

	/** called on the channel's thread after a PDU from the server was read and rdpMetrics
	 *  updated with it (pduType: ASTATS_PDU_*), for a reader that copies what it needs then
	 *  rather than when its own data comes (the web client's, when no frame follows).
	 *  nullptr for none; set it when the ChannelConnected event hands the context out.
	 *  @since version 3.34.0 */
	typedef void (*pcAstatsReceived)(AstatsClientContext* context, UINT16 pduType);

	/** handed out as the ChannelConnected event's pInterface for ASTATS_DVC_CHANNEL_NAME
	 *  @since version 3.34.0 */
	struct s_astats_client_context
	{
		void* handle;
		void* custom;
		rdpContext* rdpcontext;

		WINPR_ATTR_NODISCARD pcAstatsPick Pick;
		pcAstatsReceived Received; /**< @since version 3.34.0 */

		WINPR_ATTR_NODISCARD pcAstatsCodecWish CodecWish; /**< @since version 3.36.0 */
	};

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CHANNEL_ASTATS_CLIENT_ASTATS_H */
