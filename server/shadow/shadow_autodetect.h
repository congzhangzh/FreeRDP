/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

#ifndef FREERDP_SERVER_SHADOW_AUTODETECT_H
#define FREERDP_SERVER_SHADOW_AUTODETECT_H

#include <freerdp/server/shadow.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/* [MS-RDPBCGR] 1.3.1.1 / 2.2.14: network characteristics for the client to show.
	 * At connect time one RTT measurement and one short bandwidth burst, then a Network
	 * Characteristics Result; while active an RTT measurement every few seconds, each followed
	 * by a Result. The connect-time bandwidth is the GFX byte control's first guess of the link
	 * (shadow_gfx_bytes_start_rate), until the client's acknowledgements measure it. */
	WINPR_ATTR_NODISCARD BOOL shadow_client_autodetect_init(rdpShadowClient* client);
	void shadow_client_autodetect_uninit(rdpShadowClient* client);

	/** @return the milliseconds until the next measurement is due, INFINITE if none */
	WINPR_ATTR_NODISCARD DWORD shadow_client_autodetect_timeout(rdpShadowClient* client);

	/** sends a continuous RTT Measure Request when one is due; client thread only */
	WINPR_ATTR_NODISCARD BOOL shadow_client_autodetect_poll(rdpShadowClient* client);

	typedef enum
	{
		SHADOW_MARK_NONE, /* the client answers no RTT Measure Request (now) */
		SHADOW_MARK_WAIT, /* enough RTT Measure Requests are on their way, or one is due */
		SHADOW_MARK_READY /* the next may go */
	} SHADOW_MARK_STATE;

	typedef struct
	{
		UINT32 bytes;  /* what was on the way when the mark went, 0: no new answer */
		UINT64 tookMs; /* until the client had it all and said so */
		UINT64 baseMs; /* the link's lowest round trip */
		/* the lower one of the last two regular ones: never behind a burst, so this is what the
		 * link, the pictures on it and the client take without the marked data */
		UINT64 latestMs;
	} SHADOW_MARK_ANSWER;

	/** a mark is an RTT Measure Request right behind data on the main connection: its answer says
	 *  the data arrived. answer: the last one, given once, with SHADOW_MARK_READY; client thread
	 *  only */
	WINPR_ATTR_NODISCARD SHADOW_MARK_STATE
	shadow_client_autodetect_mark_state(rdpShadowClient* client, SHADOW_MARK_ANSWER* answer);

	/** the link's rate in kbit/s, measured when the client connected, 0: not measured */
	WINPR_ATTR_NODISCARD UINT32 shadow_client_autodetect_bandwidth(rdpShadowClient* client);

	/** sends a mark behind bytes of data; only when the state is SHADOW_MARK_READY */
	WINPR_ATTR_NODISCARD BOOL shadow_client_autodetect_mark(rdpShadowClient* client, UINT32 bytes);

	/** a question: an RTT Measure Request of its own beside the ones above, never a sample. Its
	 *  answer says that the client read everything before it and that the server read everything
	 *  the client sent before the answer.
	 *  SHADOW_AUTODETECT_QUESTIONS at most are on the way; the last place is only for one with a
	 *  number. */
#define SHADOW_AUTODETECT_QUESTIONS 4

	/** TRUE when the client answers questions, FALSE when nothing is known about that; client
	 *  thread only */
	WINPR_ATTR_NODISCARD BOOL shadow_client_autodetect_can_ask(rdpShadowClient* client);

	/** sends a question unless enough of them are on the way; client thread only
	 *  @param number for shadow_input_answer(), 0: nobody waits for this one's answer
	 *  @param sent whether it was sent
	 *  @return FALSE when the connection failed */
	WINPR_ATTR_NODISCARD BOOL shadow_client_autodetect_ask(rdpShadowClient* client, UINT32 number,
	                                                       BOOL* sent);

	/** the link's lowest round trip in ms, 0 before the first measurement; client thread only */
	WINPR_ATTR_NODISCARD UINT32 shadow_client_autodetect_base_rtt_ms(rdpShadowClient* client);

#if defined(WITH_SHADOW_CAMERA)
	/** the smoothed RTT in ms, 0 before the first measurement; any thread
	 *  (server/shadow/camera paces its sample requests with it) */
	WINPR_ATTR_NODISCARD UINT32 shadow_client_autodetect_rtt_ms(rdpShadowClient* client);
#endif

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_AUTODETECT_H */
