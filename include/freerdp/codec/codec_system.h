/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The codec system: the forms, the backend orders and the server's codec order, as data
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

#pragma once

#include <winpr/wtypes.h>
#include <freerdp/api.h>
#include <freerdp/codec/decode_order.h>

/* docs/codec-system.md: four ideas (form, backend, round, order), three lists (FORMS,
 * BACKEND_ORDER, SERVER_CODEC_ORDER), one loop. The lists live here, as data, and are the only
 * places an order is changed: in this file, or at run time with freerdp_codec_order_override(). */

#ifdef __cplusplus
extern "C"
{
#endif

	/** @brief Decode or encode
	 *  @since version 3.36.0
	 */
	typedef enum
	{
		FREERDP_CODEC_DECODE = 0,
		FREERDP_CODEC_ENCODE = 1
	} FREERDP_CODEC_DIRECTION;

	/** @brief Hardware first, then software
	 *  @since version 3.36.0
	 */
	typedef enum
	{
		FREERDP_CODEC_ROUND_HARDWARE = 0,
		FREERDP_CODEC_ROUND_SOFTWARE = 1
	} FREERDP_CODEC_ROUND;

	/** @brief One form of the support set: a codec, a chroma, a bit depth
	 *  @since version 3.36.0
	 */
	typedef struct
	{
		UINT32 number;                 /**< its row in docs/codec-system.md, 1 to 14 */
		FREERDP_VIDEO_PROFILE profile; /**< codec, chroma (420 or 444), bit depth; no size */
		BOOL avc444;      /**< H.264 AVC444: two 4:2:0 streams, decoded as profile says */
		const char* name; /**< "HEVC 4:4:4 10-bit", "H.264 AVC444" */
	} FREERDP_CODEC_FORM;

	/** @brief List 1, FORMS: the support set, the same for encode and decode
	 *  @param forms receives the table (process lifetime)
	 *  @return the number of forms (14)
	 *  @since version 3.36.0
	 */
	FREERDP_API size_t freerdp_codec_forms(const FREERDP_CODEC_FORM** forms);

	/** @brief List 2, BACKEND_ORDER: the backends of a platform, direction and round, in order,
	 *  as one comma-separated string of their names ("D3D11VA,D3D12VA,MediaFoundation-vendor").
	 *  For the native platform an override (freerdp_codec_order_override()) replaces the built-in
	 *  list.
	 *  @return the list, "" for none; valid until the next override
	 *  @since version 3.36.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_codec_backend_order(FREERDP_DECODE_PLATFORM platform,
	                                                    FREERDP_CODEC_DIRECTION direction,
	                                                    FREERDP_CODEC_ROUND round);

	/** @brief List 3, SERVER_CODEC_ORDER: the codecs a server prefers when the client names none,
	 *  "HEVC,AV1,AV2" (the AV2 family last)
	 *  @since version 3.36.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_codec_server_order(void);

	/** @brief Change lists 2 and 3 at run time, without a rebuild, for this platform:
	 *  "decode-hardware=D3D12VA,D3D11VA;decode-software=dav1d,libavcodec;server=AV1,HEVC,AV2";
	 *  the encoders' lists are "encode-hardware=..." and "encode-software=...".
	 *  Each key replaces its whole list. Every name must be a backend of that round (a decoder the
	 *  table knows, hardware or software as the key says) or a codec: otherwise nothing changes and
	 *  why says what was wrong. The FREERDP_CODEC_ORDER environment variable is read the same way
	 *  at first use.
	 *  Call it before a session starts: the lists are read when a stream chooses its backend.
	 *  @param spec the lists; nullptr or "" restores the built-in ones
	 *  @param why receives the reason on failure, may be nullptr
	 *  @param size the size of why
	 *  @return TRUE when applied
	 *  @since version 3.36.0
	 */
	FREERDP_API BOOL freerdp_codec_order_override(const char* spec, char* why, size_t size);

	/** @brief The one label every list, overlay and statistic uses for a backend:
	 *  "D3D11VA (hardware, NVIDIA GeForce RTX 5070 Laptop GPU)", "D3D11VA (hardware)" while the
	 *  device is not known, "dav1d (software)"
	 *  @return buffer
	 *  @since version 3.36.0
	 */
	FREERDP_API const char* freerdp_codec_label(const char* backend, BOOL hardware,
	                                            const char* device, char* buffer, size_t size);

	/** @brief Whether this platform's order (either round) names a backend: a backend an override
	 *  left out is not tried
	 *  @since version 3.36.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_codec_backend_listed(FREERDP_CODEC_DIRECTION direction,
	                                              const char* name);

	/** @brief An encoder backend by its name in the order ("VA-API", "Kvazaar", any case)
	 *  @param hardware receives whether it is a hardware encoder, may be \b nullptr
	 *  @return TRUE when FreeRDP knows the name (built or not)
	 *  @since version 3.36.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_codec_encoder_known(const char* name, BOOL* hardware);

	/** @brief One backend's answer for a form, for /codec-list
	 *  @since version 3.36.0
	 */
	typedef struct
	{
		char backend[32]; /**< its name in the order */
		BOOL hardware;
		BOOL takes;     /**< the probe took the form */
		char text[192]; /**< what it runs on, or why it declined */
	} FREERDP_CODEC_PROBE_RESULT;

	/** @brief One form's encoders for the server's /codec-list: every encoder of this platform's
	 *  order that encodes the form's codec, hardware round then software round, with its answer
	 *  from the same probe a session uses; an encoder this build lacks answers "not in this build"
	 *  @return the number of encoders (more than max: results holds the first max)
	 *  @since version 3.36.0
	 */
	FREERDP_API size_t freerdp_codec_encode_probe_form(const FREERDP_CODEC_FORM* form,
	                                                   FREERDP_CODEC_PROBE_RESULT* results,
	                                                   size_t max);

	/** @brief One form's decoders for /codec-list: every decoder of this platform's order,
	 *  hardware round then software round, with its answer from the same probe a session uses;
	 *  a decoder this build lacks answers "not in this build"
	 *  @return the number of decoders (more than max: results holds the first max)
	 *  @since version 3.36.0
	 */
	FREERDP_API size_t freerdp_codec_decode_probe_form(const FREERDP_CODEC_FORM* form,
	                                                   FREERDP_DECODE_PROBE_RESULT* results,
	                                                   size_t max);

	/** @brief One round's answer for a form: the backend a session would use in that round, or
	 *  why none would. The statistics' lists (the client's overlay, the server's abilities) show
	 *  these two answers per form, from the same probe as /codec-list.
	 *  @since version 3.36.0
	 */
	typedef struct
	{
		BOOL takes;       /**< a backend of the round takes the form */
		char backend[32]; /**< the first that takes it, "" when none does */
		char text[192];   /**< takes: what it runs on (a GPU), may be ""; else why none takes it */
	} FREERDP_CODEC_ROUND_ANSWER;

	/** @brief A round's answer from a form's probe results (any order of rounds; within a
	 *  round the order a session tries): the first of that round that takes the form, with what
	 *  it runs on. None: "no hardware decoder for AV2 on this system" when the round has no
	 *  backend for the form, else each backend's reason, "VA-API: no device, NVENC: not in this
	 *  build". Pure: tested alone.
	 *  @return FALSE on bad arguments
	 *  @since version 3.36.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_codec_round_answer(const FREERDP_CODEC_FORM* form,
	                                            FREERDP_CODEC_DIRECTION direction,
	                                            FREERDP_CODEC_ROUND round,
	                                            const FREERDP_CODEC_PROBE_RESULT* results,
	                                            size_t count, FREERDP_CODEC_ROUND_ANSWER* answer);

	/** @brief Both rounds of a form at this end, probed now (encoders as
	 *  freerdp_codec_encode_probe_form, decoders as freerdp_codec_decode_probe_form, the
	 *  probes of /codec-list): slow, it opens the real encoders and decoders, so a caller keeps
	 *  the answer.
	 *  @param answers receives the hardware round's answer, then the software round's
	 *  @return FALSE on bad arguments
	 *  @since version 3.36.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_codec_form_rounds(const FREERDP_CODEC_FORM* form,
	                                           FREERDP_CODEC_DIRECTION direction,
	                                           FREERDP_CODEC_ROUND_ANSWER answers[2]);

#ifdef __cplusplus
}
#endif
