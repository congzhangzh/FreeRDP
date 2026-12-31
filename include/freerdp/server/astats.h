/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Advanced Statistics Virtual Channel Extension: the server side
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

#ifndef FREERDP_CHANNEL_ASTATS_SERVER_ASTATS_H
#define FREERDP_CHANNEL_ASTATS_SERVER_ASTATS_H

#include <freerdp/api.h>
#include <freerdp/types.h>
#include <freerdp/channels/astats.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** One client's FreeRDP::Advanced::Stats. No thread of its own: the server calls
	 *  astats_server_context_check() from the thread that serves the client's channels, and
	 *  astats_server_context_report() at the end of each period. The channel is asked for once,
	 *  when the dynamic channels are up; a client without it (no /astats) refuses it and is
	 *  never asked again. @since version 3.34.0 */
	typedef struct s_astats_server_context astats_server_context;

	FREERDP_API void astats_server_context_free(astats_server_context* context);

	WINPR_ATTR_MALLOC(astats_server_context_free, 1)
	WINPR_ATTR_NODISCARD
	FREERDP_API astats_server_context* astats_server_context_new(HANDLE vcm, UINT64 connectionId);

	/** Opens the channel when it can, and sends the HELLO once the client has it open. Cheap
	 *  once the channel is open or refused. */
	FREERDP_API void astats_server_context_check(astats_server_context* context);

	/** Sends a REPORT when the channel is open; otherwise nothing.
	 *  @return TRUE when it was sent */
	FREERDP_API BOOL astats_server_context_report(astats_server_context* context,
	                                              const ASTATS_VALUE* values, size_t count);

	/** sends ASTATS_PDU_ENCODER: the encoder of the connection's frames, when it is first known
	 *  and when it changes. FALSE while the channel is not open. @since version 3.34.0 */
	FREERDP_API BOOL astats_server_context_encoder(astats_server_context* context,
	                                               const ASTATS_ENCODER* encoder);

	/** sends ASTATS_PDU_ABILITIES: what the server can encode (count entries, at most
	 *  ASTATS_MAX_ABILITIES), when it is first known and when it changes. FALSE while the
	 *  channel is not open. @since version 3.34.0 */
	FREERDP_API BOOL astats_server_context_abilities(astats_server_context* context,
	                                                 const ASTATS_ABILITY* abilities, size_t count);

	/** sends ASTATS_PDU_WEBTRANSPORT: where a browser reaches this server over WebTransport
	 *  (its UDP port, the certificate hashes a page pins, the host name or ""). FALSE while the
	 *  channel is not open. @since version 3.35.0 */
	FREERDP_API BOOL astats_server_context_webtransport(astats_server_context* context,
	                                                    const ASTATS_WEBTRANSPORT* wt);

	/** sends ASTATS_PDU_SCREENS: the server's screens (count entries, at most
	 *  ASTATS_MAX_SCREENS) as this connection's list number list (from 1, one more at each new
	 *  list), when the channel opens and when they change. FALSE while the channel is not
	 *  open. @since version 3.34.0 */
	FREERDP_API BOOL astats_server_context_screens(astats_server_context* context, UINT32 list,
	                                               const ASTATS_SCREEN* screens, size_t count);

	/** reads what the client sent: TRUE with the first ASTATS_PDU_PICK found in pick, FALSE when
	 *  there is none. A PDU another reader of this header takes is kept for it, the newest of
	 *  its kind; the rest is dropped. Cheap when nothing came; call it
	 *  where the channel is served (astats_server_context_check()'s thread).
	 *  @since version 3.34.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL astats_server_context_read_pick(astats_server_context* context,
	                                                 ASTATS_PICK* pick);

	/** sends ASTATS_PDU_PICKED, the answer to the PICK of list number list (ASTATS_PICK_*).
	 *  @since version 3.34.0 */
	FREERDP_API BOOL astats_server_context_picked(astats_server_context* context, UINT32 list,
	                                              BYTE result);

	/** reads what the client sent, as astats_server_context_read_pick(): TRUE with an
	 *  ASTATS_PDU_CODEC_WISH in wish. @since version 3.36.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL astats_server_context_read_codec_wish(astats_server_context* context,
	                                                       ASTATS_CODEC_WISH* wish);

	/** sends ASTATS_PDU_CODEC_ANSWER to the wish of that number (ASTATS_CODEC_*), with the
	 *  capability confirms it had and why not (text, may be nullptr); number 0 and
	 *  ASTATS_CODEC_READY: this server takes wishes. FALSE while the channel is not open.
	 *  @since version 3.36.0 */
	FREERDP_API BOOL astats_server_context_codec_answer(astats_server_context* context,
	                                                    UINT32 number, BYTE result, BYTE confirms,
	                                                    const char* text);

	/** sends ASTATS_PDU_SCREENS_DID: what the server did with the screens the client wished for.
	 *  FALSE while the channel is not open. @since version 3.35.0 */
	FREERDP_API BOOL astats_server_context_screens_did(astats_server_context* context,
	                                                   const ASTATS_SCREENS_DID* did);

	/** sends ASTATS_PDU_NOTICE: a sentence for the user (area ASTATS_NOTICE_*, UTF-8, cut at
	 *  ASTATS_NOTICE_MAX bytes). FALSE while the channel is not open. @since version 3.34.0 */
	FREERDP_API BOOL astats_server_context_notice(astats_server_context* context, BYTE area,
	                                              const char* text);

	/** @return TRUE while the channel is open */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL astats_server_context_is_open(const astats_server_context* context);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CHANNEL_ASTATS_SERVER_ASTATS_H */
