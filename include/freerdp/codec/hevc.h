/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC Bitmap Compression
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
#include <freerdp/codec/h264.h>

#ifdef __cplusplus
extern "C"
{
#endif

	typedef struct S_FREERDP_HEVC_CONTEXT FREERDP_HEVC_CONTEXT;

	/** @since version 3.34,0 */
	typedef enum
	{
		FREERDP_HEVC_VBR, /**< Variable Bit Rate (VBR) mode */
		FREERDP_HEVC_CBR, /**< Constant Bit Rate (CBR) mode */
		FREERDP_HEVC_CQ,  /**< Constrained Quality (CQ)  mode */
		FREERDP_HEVC_Q /**< Constant Quality (Q) mode: a fixed QP, FREERDP_HEVC_CONTEXT_OPTION_QP */
	} FREERDP_HEVC_RATECONTROL;

	/** @since version 3.34,0 */
	typedef enum
	{
		FREERDP_HEVC_CONTEXT_OPTION_PROFILE,     /**< 0: 4:2:0, 1: 4:4:4 */
		FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL, /**< a FREERDP_HEVC_RATECONTROL value */
		FREERDP_HEVC_CONTEXT_OPTION_BITRATE,     /**< target bitrate in bit/s */
		FREERDP_HEVC_CONTEXT_OPTION_USAGETYPE, /**< the encoder's usage (good quality, realtime) */
		FREERDP_HEVC_CONTEXT_OPTION_HW_ACCEL,  /**< hardware acceleration support */
		FREERDP_HEVC_CONTEXT_OPTION_BIT_DEPTH, /**< bits per sample, 8 (default) or 10: the most
		                                        *   a decoder takes, what an encoder makes;
		                                        *   @since version 3.35.0 */
		FREERDP_HEVC_CONTEXT_OPTION_QP,        /**< the QP of FREERDP_HEVC_Q (constant quality),
		                                        *   0 to 51; @since version 3.35.0 */
		FREERDP_HEVC_CONTEXT_OPTION_DECODED_BIT_DEPTH, /**< get only: bits per sample of the last
		                                                *   decoded picture, 0 before the first;
		                                                *   @since version 3.35.0 */
		FREERDP_HEVC_CONTEXT_OPTION_SOFTWARE_ENCODER,  /**< an encoder: software only (the
		                                                *   reference of the quality floor);
		                                                *   @since version 3.35.0 */
		FREERDP_HEVC_CONTEXT_OPTION_GPU_PICTURE,       /**< H264_GPU_PICTURE_MODE, as
		                                                *   H264_CONTEXT_OPTION_GPU_PICTURE;
		                                                *   @since version 3.35.0 */
		/** an encoder: 1 = every picture carries QP offsets
		 *  (freerdp_hevc_context_set_qp_offsets), so the quality may change between pictures
		 *  without a key frame; get: whether the encoder in use honours them (Kvazaar);
		 *  @since version 3.35.0 */
		FREERDP_HEVC_CONTEXT_OPTION_QP_OFFSETS
	} FREERDP_HEVC_CONTEXT_OPTION;

	/** @brief Set a codec option
	 *
	 * @param hevc A pointer to a HEVC context to use, must not be NULL
	 * @param option The option to set
	 * @param value The value to set
	 *
	 * @return TRUE for success, FALSE otherwise
	 * @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_hevc_context_set_option(FREERDP_HEVC_CONTEXT* hevc,
	                                                 FREERDP_HEVC_CONTEXT_OPTION option,
	                                                 UINT32 value);

	/** @brief Get a codec option
	 *
	 * @param hevc A pointer to a HEVC context to use, must not be NULL
	 * @param option The option to query
	 * @return the option value
	 * @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 freerdp_hevc_context_get_option(FREERDP_HEVC_CONTEXT* hevc,
	                                                   FREERDP_HEVC_CONTEXT_OPTION option);

	/** @brief Compress a framebuffer image with HEVC
	 *
	 * @param hevc A pointer to a HEVC context to use, must not be NULL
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
	FREERDP_API INT32 freerdp_hevc_compress(FREERDP_HEVC_CONTEXT* hevc, const BYTE* pSrcData,
	                                        DWORD SrcFormat, UINT32 nSrcStep, UINT32 nSrcWidth,
	                                        UINT32 nSrcHeight, const RECTANGLE_16* regionRect,
	                                        BYTE** ppDstData, UINT32* pDstSize,
	                                        RDPGFX_H264_METABLOCK* meta);

	/** @brief Decompress HEVC data to a framebuffer image
	 *
	 * @param hevc A pointer to a HEVC context to use, must not be NULL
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
	FREERDP_API INT32 freerdp_hevc_decompress(FREERDP_HEVC_CONTEXT* hevc, const BYTE* pSrcData,
	                                          UINT32 SrcSize, BYTE* pDstData, DWORD DstFormat,
	                                          UINT32 nDstStep, UINT32 nDstWidth, UINT32 nDstHeight,
	                                          const RECTANGLE_16* regionRects,
	                                          UINT32 numRegionRect);

	/** @brief Get the result of the last freerdp_hevc_decompress()
	 *
	 *  @param hevc The decoder context
	 *  @param result Where to store the result
	 *
	 *  @return \b TRUE if the result was stored, \b FALSE for invalid arguments
	 *  @since version 3.34.0
	 */
	/** @brief The last picture, kept on the GPU (FREERDP_HEVC_CONTEXT_OPTION_GPU_PICTURE), as
	 *  h264_context_take_gpu_picture
	 *  @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API FREERDP_GPU_PICTURE*
	freerdp_hevc_context_take_gpu_picture(FREERDP_HEVC_CONTEXT* hevc);

	/** @brief The QP offsets of the next picture (FREERDP_HEVC_CONTEXT_OPTION_QP_OFFSETS on), as
	 *  h264_context_set_qp_offsets(): columns x rows equal parts over the picture, row by row;
	 *  used for one picture, nullptr: none
	 *  @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_hevc_context_set_qp_offsets(FREERDP_HEVC_CONTEXT* hevc,
	                                                     const INT8* offsets, UINT32 columns,
	                                                     UINT32 rows);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_hevc_context_get_last_decode(const FREERDP_HEVC_CONTEXT* hevc,
	                                                      FREERDP_DECODE_RESULT* result);

	/** @brief What a HEVC encoder context encodes with (h264_context_get_encode_info())
	 *
	 *  @param hevc The encoder context
	 *  @param info Where to store it
	 *
	 *  @return \b TRUE if stored, \b FALSE for invalid arguments or a decoder context
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_hevc_context_get_encode_info(const FREERDP_HEVC_CONTEXT* hevc,
	                                                      FREERDP_ENCODE_INFO* info);

	/** @brief Reset a HEVC codec context
	 *
	 * @param hevc A pointer to a HEVC context to use, must not be NULL
	 * @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_hevc_context_reset(FREERDP_HEVC_CONTEXT* hevc, UINT32 width,
	                                            UINT32 height);

	/** @brief This machine's hardware HEVC encoders, a line each for /codec-list:
	 *  "<id> VA-API <device> (HEVC 4:2:0 encode)" (Linux),
	 *  "<id> D3D12VA <adapter> (HEVC 4:2:0 encode)" then
	 *  "<id> Media Foundation <encoder MFT> (HEVC 4:2:0 encode)" (Windows)
	 *
	 *  @param count Where to store how many there are (0: none)
	 *
	 *  @return the list, to be freed with freerdp_hevc_hardware_list_free(); nullptr on error
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API char** freerdp_hevc_hardware_list(size_t* count);

	/** @brief Free a list of freerdp_hevc_hardware_list()
	 *  @since version 3.34.0
	 */
	FREERDP_API void freerdp_hevc_hardware_list_free(char** list, size_t count);

	/** @brief free a HEVC codec context
	 *
	 * @param hevc A pointer to a HEVC context to use, may be NULL
	 * @since version 3.34.0
	 */
	FREERDP_API void freerdp_hevc_context_free(FREERDP_HEVC_CONTEXT* hevc);

	/** @brief create a new encoder/decoder instance for HEVC streams
	 *
	 *  @param Compressor \b TRUE if an encoder should be created, \b FALSE for a decoder
	 *
	 *  @return An allocated instance or \b nullptr if failed.
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_MALLOC(freerdp_hevc_context_free, 1)
	FREERDP_API FREERDP_HEVC_CONTEXT* freerdp_hevc_context_new(BOOL Compressor);

#ifdef __cplusplus
}
#endif
