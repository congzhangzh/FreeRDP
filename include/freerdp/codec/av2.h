/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * AV2 Bitmap Compression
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

#include <winpr/wlog.h>

#include <freerdp/api.h>
#include <freerdp/types.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/codec/decode_result.h>
#include <freerdp/codec/decode_order.h>

#ifdef __cplusplus
extern "C"
{
#endif

	typedef struct S_FREERDP_AV2_CONTEXT FREERDP_AV2_CONTEXT;

	/** @since version 3.34,0 */
	typedef enum
	{
		FREERDP_AV2_VBR, /**< Variable Bit Rate (VBR) mode */
		FREERDP_AV2_CBR, /**< Constant Bit Rate (CBR) mode */
		FREERDP_AV2_CQ,  /**< Constrained Quality (CQ)  mode */
		FREERDP_AV2_Q    /**< Constant Quality (Q) mode */
	} FREERDP_AV2_RATECONTROL;

	/** @since version 3.34,0 */
	typedef enum
	{
		FREERDP_AV2_CONTEXT_OPTION_PROFILE,     /**< 0: 4:2:0, 1: 4:4:4 */
		FREERDP_AV2_CONTEXT_OPTION_RATECONTROL, /**< a FREERDP_AV2_RATECONTROL value */
		FREERDP_AV2_CONTEXT_OPTION_BITRATE,     /**< target bitrate in kbit/s */
		FREERDP_AV2_CONTEXT_OPTION_USAGETYPE,   /**< the encoder's usage (good quality, realtime) */
		FREERDP_AV2_CONTEXT_OPTION_QP,          /**< the quantizer of FREERDP_AV2_Q, 1 to 255
		                                             (lower is better); 0 leaves libavm's */
		FREERDP_AV2_CONTEXT_OPTION_THREADS,     /**< encoder threads, 0 for one */
		FREERDP_AV2_CONTEXT_OPTION_SPEED,       /**< libavm's cpu-used, 0 (slowest) to 10;
		                                             UINT32_MAX for 9 (realtime) or 6 */
		FREERDP_AV2_CONTEXT_OPTION_TILE_COLUMNS, /**< log2 of the tile columns, 0 to 6 */
		FREERDP_AV2_CONTEXT_OPTION_DPB_SIZE,     /**< reference frames kept, 1 to 16; 0 leaves
		                                              libavm's 8 */
		FREERDP_AV2_CONTEXT_OPTION_FIXED_QP,     /**< 1: in FREERDP_AV2_Q every frame at the qp,
		                                              the key and golden frames too (libavm's
		                                              fixed qp offsets, all 0; libavm still codes
		                                              those 2 steps coarser at 8 bits); 0, the
		                                              default: libavm codes them finer */
		FREERDP_AV2_CONTEXT_OPTION_LAST_QP,      /**< read only: the quantizer (base qindex) of
		                                              the last frame encoded */
		/** the target bit rate (kbit/s) of an encoder that runs, changed in place: no reset and
		 *  no key frame. FALSE for FREERDP_AV2_Q (a quality, no target; fixed qp too), and
		 *  nothing changes. Before the encoder runs, use FREERDP_AV2_CONTEXT_OPTION_BITRATE.
		 *  @since version 3.35.0 */
		FREERDP_AV2_CONTEXT_OPTION_BITRATE_LIVE,
		/** the encoder's bits per sample, 8 (the default) or 10: 10-bit pictures from RGB,
		 *  BT.709 full range, in the same two profiles (they are libavm's 10-bit ones).
		 *  @since version 3.36.0 */
		FREERDP_AV2_CONTEXT_OPTION_BIT_DEPTH
	} FREERDP_AV2_CONTEXT_OPTION;

	/** @brief Set a codec option
	 *
	 * @param av2 A pointer to a AV2 context to use, must not be NULL
	 * @param option The option to set
	 * @param value The value to set
	 *
	 * @return TRUE for success, FALSE otherwise
	 * @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_av2_context_set_option(FREERDP_AV2_CONTEXT* av2,
	                                                FREERDP_AV2_CONTEXT_OPTION option,
	                                                UINT32 value);

	/** @brief Get a codec option
	 *
	 * @param av2 A pointer to a AV2 context to use, must not be NULL
	 * @param option The option to query
	 * @return the option value
	 * @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 freerdp_av2_context_get_option(FREERDP_AV2_CONTEXT* av2,
	                                                  FREERDP_AV2_CONTEXT_OPTION option);

	/** @brief Compress a framebuffer image with AV2
	 *
	 * @param av2 A pointer to a AV2 context to use, must not be NULL
	 * @param pSrcData A pointer to the source data to compress
	 * @param SrcFormat The pixel format of \ref pSrcData
	 * @param nSrcStep The stride in bytes of \ref pSrcData
	 * @param nSrcWidth The width in pixels of \ref pSrcData
	 * @param nSrcHeight The height in pixels of \ref pSrcData
	 * @param regionRect An optional rectangle limiting the area to encode
	 * @param ppDstData A pointer that will be set to the encoded data, must not be NULL
	 * @param pDstSize A pointer that will be set to the encoded data length, must not be NULL
	 * @param meta A pointer to the H264 metablock that will be sent, must not be NULL
	 *
	 * @return 0 for success, a negative value on error
	 * @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API INT32 freerdp_av2_compress(FREERDP_AV2_CONTEXT* av2, const BYTE* pSrcData,
	                                       DWORD SrcFormat, UINT32 nSrcStep, UINT32 nSrcWidth,
	                                       UINT32 nSrcHeight, const RECTANGLE_16* regionRect,
	                                       BYTE** ppDstData, UINT32* pDstSize,
	                                       RDPGFX_H264_METABLOCK* meta);

	/** @brief Decompress AV2 data to a framebuffer image
	 *
	 * @param av2 A pointer to a AV2 context to use, must not be NULL
	 * @param pSrcData A pointer to the compressed input data to decode
	 * @param SrcSize The size in bytes of \ref pSrcData
	 * @param pDstData A pointer to the destination data after decompress
	 * @param DstFormat The pixel format of \ref pDstData
	 * @param nDstStep The stride in bytes of \ref pDstData
	 * @param nDstWidth The width in pixels of \ref pDstData
	 * @param nDstHeight The height in pixels of \ref pDstData
	 * @param regionRects An optional rectangle array limiting the area to decode
	 * @param numRegionRect The number of rectangles found in \ref regionRects
	 *
	 * @return 0 for success, a negative value on error
	 * @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API INT32 freerdp_av2_decompress(FREERDP_AV2_CONTEXT* av2, const BYTE* pSrcData,
	                                         UINT32 SrcSize, BYTE* pDstData, DWORD DstFormat,
	                                         UINT32 nDstStep, UINT32 nDstWidth, UINT32 nDstHeight,
	                                         const RECTANGLE_16* regionRects, UINT32 numRegionRect);

	/** @brief Reset a AV2 codec context
	 *
	 * @param av2 A pointer to a AV2 context to use, must not be NULL
	 * @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_av2_context_reset(FREERDP_AV2_CONTEXT* av2, UINT32 width,
	                                           UINT32 height);

	/** @brief What an AV2 encoder context encodes with: its backend, hardware or
	 *  software, its chroma and bit depth, and the pictures it encoded
	 *
	 *  @param av2 The encoder context
	 *  @param info Where to store it
	 *
	 *  @return \b TRUE if stored, \b FALSE for invalid arguments, a decoder context or a build
	 *  without the encoder
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_av2_context_get_encode_info(const FREERDP_AV2_CONTEXT* av2,
	                                                     FREERDP_ENCODE_INFO* info);

	/** @brief Get the result of the last freerdp_av2_decompress()
	 *
	 *  The decoder tells if a frame was a key frame, so a decode that failed reports none.
	 *
	 *  @param av2 The decoder context
	 *  @param result Where to store the result
	 *
	 *  @return \b TRUE if the result was stored, \b FALSE for invalid arguments
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_av2_context_get_last_decode(const FREERDP_AV2_CONTEXT* av2,
	                                                     FREERDP_DECODE_RESULT* result);

	/** @brief free a AV2 codec context
	 *
	 * @param av2 A pointer to a AV2 context to use, may be NULL
	 * @since version 3.34.0
	 */
	FREERDP_API void freerdp_av2_context_free(FREERDP_AV2_CONTEXT* av2);

	/** @brief create a new encoder/decoder instance for AV2 streams
	 *
	 *  @param Compressor \b TRUE if an encoder should be created, \b FALSE for a decoder
	 *
	 *  @return An allocated instance or \b nullptr if failed.
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_MALLOC(freerdp_av2_context_free, 1)
	FREERDP_API FREERDP_AV2_CONTEXT* freerdp_av2_context_new(BOOL Compressor);

	/** @brief /codec-list: ask the AV2 decoders of this build, in the order a session tries
	 *  them, whether they take an 8-bit 1920x1080 stream of @p chroma (420 or 444)
	 *  @return the number of decoders asked (more than max: results holds the first max)
	 *  @since version 3.35.0
	 */
	FREERDP_API size_t freerdp_av2_decoder_probe_all(UINT32 chroma,
	                                                 FREERDP_DECODE_PROBE_RESULT* results,
	                                                 size_t max);

	/** @brief /codec-list: as freerdp_av2_decoder_probe_all(), for a stream of @p bitDepth
	 *  (8 or 10)
	 *  @since version 3.36.0
	 */
	FREERDP_API size_t freerdp_av2_decoder_probe_depth(UINT32 chroma, UINT32 bitDepth,
	                                                   FREERDP_DECODE_PROBE_RESULT* results,
	                                                   size_t max);

#ifdef __cplusplus
}
#endif
