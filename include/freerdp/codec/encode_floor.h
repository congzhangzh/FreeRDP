/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The quality floor of the hardware video encoders: the ones a measurement passed by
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

#pragma once

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/codec/decode_order.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** @brief Pass a hardware encoder by for a form, for the rest of the process
	 *
	 *  A hardware encoder is used first only if its picture quality at the bit rate reaches the
	 *  software encoder's less a margin (the decided encode order, 2026-12-04). The caller that
	 *  measured it (the shadow server's start-up probe) marks one that does not; every encoder
	 *  context made after that passes it for the form, and its order line gives the reason.
	 *
	 *  @param codec FREERDP_VIDEO_CODEC_H264, _HEVC or _AV1
	 *  @param chroma 420 or 444
	 *  @param bitDepth 8 or 10
	 *  @param backend the encoder's name as FREERDP_ENCODE_INFO gives it ("D3D12VA", "VA-API")
	 *  @param why a few words for the logs ("29.1 dB < floor 30.4 dB")
	 *
	 *  @return \b TRUE when marked, \b FALSE for invalid arguments or a full table
	 *  @since version 3.34.0
	 */
	FREERDP_API BOOL freerdp_encoder_floor_decline(FREERDP_VIDEO_CODEC codec, UINT32 chroma,
	                                               UINT32 bitDepth, const char* backend,
	                                               const char* why);

	/** @brief Whether a hardware encoder was passed by for a form, and why
	 *
	 *  @param why where to copy the reason, may be \b nullptr
	 *  @param size the size of \b why
	 *
	 *  @return \b TRUE when the encoder is passed by for the form
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_encoder_floor_declined(FREERDP_VIDEO_CODEC codec, UINT32 chroma,
	                                                UINT32 bitDepth, const char* backend, char* why,
	                                                size_t size);

	/** @brief Lift the passing by of the hardware encoders of a form (a saved verdict about to be
	 *  measured again: the next encoder contexts try them, and a new decline passes them by again)
	 *
	 *  @param backend one encoder, or \b nullptr for every one of the form
	 *  @return how many were lifted
	 *  @since version 3.34.0
	 */
	FREERDP_API size_t freerdp_encoder_floor_lift(FREERDP_VIDEO_CODEC codec, UINT32 chroma,
	                                              UINT32 bitDepth, const char* backend);

	/** @brief Measure on this thread: its encoder contexts see no decline made before
	 *
	 *  The quality floor's measurement of an encoder already passed by (a saved verdict) opens it
	 *  through the usual order; every other thread keeps passing it by until the new verdict. A
	 *  decline made after the call this thread sees too (the next GPU encoder is measured next).
	 *
	 *  @param probing \b TRUE while the calling thread measures
	 *  @since version 3.34.0
	 */
	FREERDP_API void freerdp_encoder_floor_probe(BOOL probing);

	/** @brief A number that changes whenever a hardware encoder is passed by
	 *
	 *  Cheap (no lock): an encoder context compares it at each picture with the last one it saw,
	 *  and only when it changed asks freerdp_encoder_floor_declined() whether its own encoder
	 *  is now passed by (a running stream then moves to the next encoder at a key picture).
	 *
	 *  @return the generation, 0 before any decline
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 freerdp_encoder_floor_generation(void);

#ifdef __cplusplus
}
#endif
