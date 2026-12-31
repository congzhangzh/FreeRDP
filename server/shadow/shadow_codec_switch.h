/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: another codec, colour or depth in a running session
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

#ifndef FREERDP_SERVER_SHADOW_CODEC_SWITCH_H
#define FREERDP_SERVER_SHADOW_CODEC_SWITCH_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/channels/astats.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** The steps of a change, on the client's thread. Forward and back take the same ones. */
	typedef struct
	{
		/** opens the encoders of the wished form beside the ones in use; FALSE with why (a text
		 *  that stays): nothing changed, nothing was sent */
		BOOL (*open)(void* arg, const char** why);
		/** tells the client the form of the next pictures, the new one or (back) the old one
		 *  again, whose encoders are in use from here; FALSE: the connection is gone */
		BOOL (*confirm)(void* arg, BOOL back);
		/** sends the whole picture in the form confirmed last; TRUE when it went out */
		BOOL (*picture)(void* arg);
		/** frees the old form's encoders */
		void (*done)(void* arg);
		/** ASTATS_PDU_CODEC_ANSWER */
		void (*answer)(void* arg, BYTE result, BYTE confirms, const char* text);
	} SHADOW_CODEC_SWITCH_STEPS;

	/** Changes the form of the client's pictures, or leaves it as it is, and answers the wish.
	 *  The old encoders stay until the first picture in the new form went out.
	 *  @param sent whether a whole picture went out, in whichever form
	 *  @return FALSE when the client gets no picture any more, as after any failed picture */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL
	shadow_codec_switch(const SHADOW_CODEC_SWITCH_STEPS* steps, void* arg, BOOL* sent);

	/** The steps after the encoder in use broke, on the client's thread */
	typedef struct
	{
		/** frees the encoders of the form in use, never to take that codec again by itself, and
		 *  opens those of the next one both ends can do; FALSE when none is left */
		BOOL (*next)(void* arg);
		/** tells the client the form of the next pictures; FALSE: the connection is gone */
		BOOL (*confirm)(void* arg);
		/** sends the whole picture in that form; TRUE when it went out */
		BOOL (*picture)(void* arg);
	} SHADOW_CODEC_FALL_STEPS;

	/** Goes on in the next form that works.
	 *  @param left FALSE when there is none
	 *  @return TRUE when a whole picture went out in one of them */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL
	shadow_codec_fall_back(const SHADOW_CODEC_FALL_STEPS* steps, void* arg, BOOL* left);

	/** whether what the encoder makes is what the client asked for; chroma and bitDepth 0 in the
	 *  wish are open. A wish is never answered with another form. */
	WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL shadow_codec_wish_met(const ASTATS_CODEC_WISH* wish,
	                                                              BYTE codec, UINT32 chroma,
	                                                              UINT32 bitDepth);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_CODEC_SWITCH_H */
