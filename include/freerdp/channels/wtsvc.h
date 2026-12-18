/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Server Virtual Channel Interface
 *
 * Copyright 2011-2012 Vic Lee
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

/**
 * The server-side virtual channel API follows the Microsoft Remote Desktop
 * Services API functions WTSVirtualChannel* defined in:
 * http://msdn.microsoft.com/en-us/library/windows/desktop/aa383464.aspx
 *
 * Difference between the MS API are documented in this header. All functions
 * are implemented in and integrated with libfreerdp-channels.
 *
 * Unlike MS API, all functions except WTSVirtualChannelOpenEx in this
 * implementation are thread-safe.
 */

#ifndef FREERDP_WTSVC_H
#define FREERDP_WTSVC_H

#include <freerdp/types.h>
#include <freerdp/peer.h>

#include <winpr/winpr.h>
#include <winpr/wtypes.h>
#include <winpr/wtsapi.h>

#ifdef __cplusplus
extern "C"
{
#endif

	enum
	{
		DRDYNVC_STATE_NONE = 0,
		DRDYNVC_STATE_INITIALIZED = 1,
		DRDYNVC_STATE_READY = 2,
		DRDYNVC_STATE_FAILED = 3
	};

	typedef BOOL (*psDVCCreationStatusCallback)(void* userdata, UINT32 channelId,
	                                            INT32 creationStatus);

	/**
	 * WTSVirtualChannelManager functions are FreeRDP extensions to the API.
	 */
#if defined(WITH_FREERDP_DEPRECATED)
	WINPR_DEPRECATED_VAR("Use WTSVirtualChannelManagerGetEventHandle",
	                     FREERDP_API void WTSVirtualChannelManagerGetFileDescriptor(
	                         HANDLE hServer, void** fds, int* fds_count));
#endif
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSVirtualChannelManagerOpen(HANDLE hServer);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSVirtualChannelManagerCheckFileDescriptor(HANDLE hServer);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSVirtualChannelManagerCheckFileDescriptorEx(HANDLE hServer, BOOL autoOpen);

	/** @brief Keeps large static channel writes (a clipboard picture) out of
	 * WTSVirtualChannelManagerCheckFileDescriptorEx(), which sends an item whole: on a slow link
	 * the calling thread did nothing else for minutes. They then wait, with every later write of
	 * the same channel, for WTSVirtualChannelManagerSendLarge(). Call it before the channels open.
	 *
	 * @param hServer the channel manager
	 * @param threshold a write of more bytes than this is large, 0: none is (the default)
	 * @return FALSE: no memory, or no manager
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSVirtualChannelManagerSetLargeItems(HANDLE hServer, size_t threshold);

	/** @return TRUE while a large write waits or is partly sent; the sending thread only
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSVirtualChannelManagerLargeWaiting(HANDLE hServer);

	/** @brief Sends the next pieces of the large writes, always from the same thread.
	 *
	 * @param hServer the channel manager
	 * @param maxBytes it stops at the first chunk that reaches this
	 * @param pSent the bytes sent
	 * @return FALSE: the connection failed
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSVirtualChannelManagerSendLarge(HANDLE hServer, size_t maxBytes,
	                                                   size_t* pSent);

	/** @brief Says whether a large write may be replaced, from its bytes (a clipboard answer may,
	 * a part of a file may not)
	 * @since version 3.35.0
	 */
	typedef BOOL (*psWTSLargeReplaceable)(const BYTE* data, size_t length);

	/** @brief Puts a message in place of the large writes of a static channel made before this
	 * call that are not all sent yet and that replaceable() accepts (a newer copy made a
	 * clipboard answer old). One not begun goes as the message. One begun only when cutBegun:
	 * the client takes a message that starts before the last one ended and drops what came of
	 * that one (a cliprdr client with FREERDP_CB_CAP_CUT_RESPONSE); otherwise it is sent whole.
	 * What the channel writes after the call is not touched. Any thread; a later call takes the
	 * place of an earlier one; WTSVirtualChannelManagerSendLarge() does the work.
	 *
	 * @param hServer the channel manager, with WTSVirtualChannelManagerSetLargeItems() called
	 * @param name the static channel's name
	 * @param cutBegun whether the client takes a begun one cut short
	 * @param message what goes in place of each, copied, 1 to 1600 bytes
	 * @param length the message's length
	 * @param replaceable nullptr: every one may be replaced
	 * @return FALSE: no such channel joined, no large items, a wrong message, or no memory
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSVirtualChannelManagerReplaceLarge(HANDLE hServer, const char* name,
	                                                      BOOL cutBegun, const BYTE* message,
	                                                      size_t length,
	                                                      psWTSLargeReplaceable replaceable);

	WINPR_ATTR_NODISCARD
	FREERDP_API HANDLE WTSVirtualChannelManagerGetEventHandle(HANDLE hServer);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSVirtualChannelManagerIsChannelJoined(HANDLE hServer, const char* name);

	WINPR_ATTR_NODISCARD
	FREERDP_API BYTE WTSVirtualChannelManagerGetDrdynvcState(HANDLE hServer);

	/** @brief The connection's traffic as one JSON object, for a stats socket:
	 * {"channels":{"<name>":{"rx":<bytes>,"tx":<bytes>},...},"quic":{"tx_total":<bytes>,
	 * "tx_unacked":<bytes>}}. rx: channel data received from the client, tx: written to it
	 * (WTSVirtualChannelWrite), both since the channel opened; static and dynamic channels,
	 * a dynamic channel's bytes also count in "drdynvc" rx. "quic" only over RDP over QUIC
	 * (stream 0's send side: tx_unacked is what the client has not acknowledged yet).
	 * Names are kept to [A-Za-z0-9_:.-]. FALSE: it did not fit.
	 *
	 * \since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSVirtualChannelManagerTrafficJson(HANDLE hServer, char* buffer, size_t size);

	FREERDP_API void WTSVirtualChannelManagerSetDVCCreationCallback(HANDLE hServer,
	                                                                psDVCCreationStatusCallback cb,
	                                                                void* userdata);

	/**
	 * Extended FreeRDP WTS functions for channel handling
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT16 WTSChannelGetId(freerdp_peer* client, const char* channel_name);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSIsChannelJoinedByName(freerdp_peer* client, const char* channel_name);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSIsChannelJoinedById(freerdp_peer* client, UINT16 channel_id);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSChannelSetHandleByName(freerdp_peer* client, const char* channel_name,
	                                           void* handle);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL WTSChannelSetHandleById(freerdp_peer* client, UINT16 channel_id, void* handle);

	WINPR_ATTR_NODISCARD
	FREERDP_API void* WTSChannelGetHandleByName(freerdp_peer* client, const char* channel_name);

	WINPR_ATTR_NODISCARD
	FREERDP_API void* WTSChannelGetHandleById(freerdp_peer* client, UINT16 channel_id);

	WINPR_ATTR_NODISCARD
	FREERDP_API const char* WTSChannelGetName(freerdp_peer* client, UINT16 channel_id);

	WINPR_ATTR_NODISCARD
	FREERDP_API char** WTSGetAcceptedChannelNames(freerdp_peer* client, size_t* count);

	WINPR_ATTR_NODISCARD
	FREERDP_API INT64 WTSChannelGetOptions(freerdp_peer* client, UINT16 channel_id);

	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 WTSChannelGetIdByHandle(HANDLE hChannelHandle);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_WTSVC_H */
