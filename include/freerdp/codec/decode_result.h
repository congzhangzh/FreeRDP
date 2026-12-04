/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Result of the last call into a video decoder, and what a video encoder is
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

#ifdef __cplusplus
extern "C"
{
#endif

	/** @brief What a call into a video decoder produced
	 *  @since version 3.34.0
	 */
	typedef enum
	{
		FREERDP_DECODE_NONE = 0,   /**< no decode happened yet */
		FREERDP_DECODE_FAILED,     /**< the decoder refused the input */
		FREERDP_DECODE_PICTURE,    /**< at least one picture reached the destination */
		FREERDP_DECODE_NO_PICTURE, /**< input accepted, nothing to show: the decoder waits for
		                                a key frame or buffers. Decoders can not tell which */
	} FREERDP_DECODE_STATUS;

	/** @brief Whether a decoder runs in hardware
	 *  @since version 3.34.0
	 */
	typedef enum
	{
		FREERDP_DECODE_HARDWARE_UNKNOWN = 0, /**< the backend does not say */
		FREERDP_DECODE_HARDWARE_NO,
		FREERDP_DECODE_HARDWARE_YES
	} FREERDP_DECODE_HARDWARE;

	/** @brief The result of the last decode of a decoder context
	 *
	 *  The return values of the decompress functions do not tell a picture from none, and
	 *  they differ between the codecs, so this is the way to ask.
	 *
	 *  @since version 3.34.0
	 */
	typedef struct
	{
		FREERDP_DECODE_STATUS status;
		BOOL keyFrame; /**< the input carried a key frame, whatever became of it */
		BOOL fellBack; /**< this decode gave up on the backend used so far */
		FREERDP_DECODE_HARDWARE hardware;
		const char* backend; /**< valid for the lifetime of the process, \b nullptr if unknown */
		/** The stream's chroma subsampling, 420, 422 or 444, as the decoder last learnt it (AV1
		 * from the sequence header, AV2 from the decoded picture); 0 when unknown and for the
		 * codecs whose ID tells it. @since version 3.34.0 */
		UINT32 chroma;
		/** bits per sample of the last picture, 8 or 10; 0 when unknown (H.264 and HEVC say)
		 *  @since version 3.34.0 */
		UINT32 bitDepth;
		/** why the stream is not on the GPU, a few words valid for the lifetime of the process
		 *  ("no GPU decoder takes this profile", freerdp_decode_choice_note()); \b nullptr when
		 *  it is, or when the decoder does not say. @since version 3.34.0 */
		const char* note;
	} FREERDP_DECODE_RESULT;

	/** @brief What a video encoder context encodes with, for the logs and a client's overlay
	 *
	 *  The name and where it runs are known once the context chose its backend; frames counts
	 *  its pictures, so a caller holding several contexts sees which one is in use.
	 *
	 *  @since version 3.34.0
	 */
	typedef struct
	{
		const char* backend; /**< "Kvazaar", "libaom", "VideoToolbox", ...: valid for the
		                          lifetime of the process, \b nullptr before one was chosen */
		FREERDP_DECODE_HARDWARE hardware; /**< whether the backend runs in hardware */
		UINT32 chroma;   /**< 420 or 444: what the stream carries */
		UINT32 bitDepth; /**< 8 or 10 */
		UINT64 frames;   /**< pictures encoded by this context so far */
		UINT64 skipped;  /**< frames it encoded to nothing (its rate control skipped them) */
	} FREERDP_ENCODE_INFO;

#ifdef __cplusplus
}
#endif
