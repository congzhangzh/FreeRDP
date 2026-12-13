/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * H.264 Bitmap Compression
 *
 * Copyright 2014 Mike McDonald <Mike.McDonald@software.dell.com>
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

#ifndef FREERDP_CODEC_H264_H
#define FREERDP_CODEC_H264_H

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

	typedef struct S_H264_CONTEXT_SUBSYSTEM H264_CONTEXT_SUBSYSTEM;
	typedef struct S_H264_CONTEXT H264_CONTEXT;
	typedef struct S_YUV_CONTEXT YUV_CONTEXT;

	typedef enum
	{
		H264_RATECONTROL_VBR = 0,
		H264_RATECONTROL_CQP
	} H264_RATECONTROL_MODE;

	/**
	 * @brief The usage types for H264 encoding
	 * @since version 3.6.0
	 */
	typedef enum
	{
		H264_SCREEN_CONTENT_REAL_TIME = 0,
		H264_SCREEN_CONTENT_NON_REAL_TIME,
		H264_CAMERA_VIDEO_REAL_TIME,
		H264_CAMERA_VIDEO_NON_REAL_TIME,

	} H264_USAGETYPE;

	typedef enum
	{
		H264_CONTEXT_OPTION_RATECONTROL,
		H264_CONTEXT_OPTION_BITRATE,
		H264_CONTEXT_OPTION_FRAMERATE,
		H264_CONTEXT_OPTION_QP,
		H264_CONTEXT_OPTION_USAGETYPE, /** @since version 3.6.0 */
		H264_CONTEXT_OPTION_HW_ACCEL,  /** set to request hw accel, get to check if hw accel is on,
		                                  Apple VideoToolbox ignores set and reports get when the
		                                  system supports querying it (otherwise FALSE),
		                                  @since version 3.11.0 */
		H264_CONTEXT_OPTION_HEVC,      /** set to decode H.265/HEVC (Annex B) instead of H.264 with
		                                  avc420_decompress, fails if no subsystem supports it,
		                                  decoder only */
		H264_CONTEXT_OPTION_HEVC444,   /** with H264_CONTEXT_OPTION_HEVC: the stream is HEVC 4:4:4
		                                  (Range Extensions), select a subsystem that can decode it,
		                                  fails if none can, decoder only */
		H264_CONTEXT_OPTION_HEVC_BIT_DEPTH,    /** with H264_CONTEXT_OPTION_HEVC: a decoder takes
		                                          streams of up to this many bits per sample, an
		                                          encoder makes them, 8 (default) or 10 (Main 10,
		                                          RExt 4:4:4 10); selects a subsystem that can, fails
		                                          if none can @since version 3.35.0 */
		H264_CONTEXT_OPTION_DECODED_BIT_DEPTH, /** get only: bits per sample of the last decoded
		                                          picture, 0 before the first @since version 3.35.0
		                                        */
		H264_CONTEXT_OPTION_SOFTWARE_ENCODER,  /** an encoder: pass every hardware encoder by (the
		                                          software reference of the quality floor,
		                                          encode_floor.h) @since version 3.35.0 */
		H264_CONTEXT_OPTION_GPU_PICTURE,       /** decoder: a H264_GPU_PICTURE_MODE, whether a
		                                          picture decoded on the GPU stays there for
		                                          h264_context_take_gpu_picture(), default
		                                          H264_GPU_PICTURE_OFF @since version 3.35.0 */
		H264_CONTEXT_OPTION_QP_OFFSETS,        /** an encoder: 1 = every picture carries a map of
		                                          QP offsets, from the stream's first, so that the
		                                          quality may change from one picture to the next
		                                          without a key frame (h264_context_set_qp_offsets);
		                                          get: whether the encoder in use honours it
		                                          @since version 3.35.0 */
	} H264_CONTEXT_OPTION;

	/** What a decoder does with a picture it decoded on the GPU (VA-API, 4:2:0, 8 or 10 bits) */
	typedef enum
	{
		H264_GPU_PICTURE_OFF = 0,   /**< read back into memory and converted to RGB (pDstData) */
		H264_GPU_PICTURE_ONLY = 1,  /**< kept on the GPU only: pDstData is not written */
		H264_GPU_PICTURE_CHECK = 2, /**< both: kept on the GPU and read back as with OFF, to
		                               compare the two */
	} H264_GPU_PICTURE_MODE;

	/** A picture the decoder kept on the GPU: a reference that keeps its surface from being
	 *  decoded into again, until freerdp_gpu_picture_free(). Any thread may free it. */
	typedef struct S_FREERDP_GPU_PICTURE FREERDP_GPU_PICTURE;

	typedef struct
	{
		UINT64 pool;    /**< the decoder's surface pool, never the same twice in a process: with
		                     surface, the key of a cache of imported surfaces; a new pool means
		                     the surfaces of the old one are gone once their pictures are freed */
		UINT32 surface; /**< the surface in the pool (VASurfaceID) */
		UINT32 width;   /**< the picture's size */
		UINT32 height;
		UINT32 bitDepth; /**< 8: NV12 (planes R8, GR88), 10: P010 (R16, GR1616, the 10 bits at the
		                      top of each 16) */
	} FREERDP_GPU_PICTURE_INFO;

	/** One plane of a picture's surface as a dma-buf, for EGL_EXT_image_dma_buf_import */
	typedef struct
	{
		int fd;           /**< the caller's to close */
		UINT32 drmFormat; /**< DRM fourcc of the plane */
		UINT32 width;
		UINT32 height;
		UINT32 offset;
		UINT32 pitch;
		UINT64 modifier;
	} FREERDP_GPU_PLANE;

	FREERDP_API void free_h264_metablock(RDPGFX_H264_METABLOCK* meta);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL h264_context_set_option(H264_CONTEXT* h264, H264_CONTEXT_OPTION option,
	                                         UINT32 value);

	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 h264_context_get_option(H264_CONTEXT* h264, H264_CONTEXT_OPTION option);

	WINPR_ATTR_NODISCARD
	FREERDP_API INT32 avc420_compress(H264_CONTEXT* h264, const BYTE* pSrcData, DWORD SrcFormat,
	                                  UINT32 nSrcStep, UINT32 nSrcWidth, UINT32 nSrcHeight,
	                                  const RECTANGLE_16* regionRect, BYTE** ppDstData,
	                                  UINT32* pDstSize, RDPGFX_H264_METABLOCK* meta);

	/** @brief API for user to fill YUV I420 buffer before encoding
	 *
	 *  @param h264 The h264 context to query
	 *  @param nSrcStride The size of a line in bytes of the source image
	 *  @param nSrcWidth The width of the source image in pixels
	 *  @param nSrcHeight The height of the source image
	 *  @param YUVData A pointer to hold the current YUV buffers
	 *  @param stride A pointer to hold the byte length of a line in the YUV buffers
	 *  @return \b >= 0 for success, \b <0 for an error
	 *  @since version 3.6.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API INT32 h264_get_yuv_buffer(H264_CONTEXT* h264, UINT32 nSrcStride, UINT32 nSrcWidth,
	                                      UINT32 nSrcHeight, BYTE* YUVData[3], UINT32 stride[3]);

	/**
	 * @brief Compress currently filled image data to H264 stream
	 *
	 * @param h264 The H264 context to use for compression
	 * @param ppDstData A pointer that will hold the allocated result buffer
	 * @param pDstSize A pointer for the destination buffer size in bytes
	 * @return \b >= 0 for success, \b <0 for an error
	 * @since version 3.6.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API INT32 h264_compress(H264_CONTEXT* h264, BYTE** ppDstData, UINT32* pDstSize);

	WINPR_ATTR_NODISCARD
	FREERDP_API INT32 avc420_decompress(H264_CONTEXT* h264, const BYTE* pSrcData, UINT32 SrcSize,
	                                    BYTE* pDstData, DWORD DstFormat, UINT32 nDstStep,
	                                    UINT32 nDstWidth, UINT32 nDstHeight,
	                                    const RECTANGLE_16* regionRects, UINT32 numRegionRect);

	WINPR_ATTR_NODISCARD
	FREERDP_API INT32 avc444_compress(H264_CONTEXT* h264, const BYTE* pSrcData, DWORD SrcFormat,
	                                  UINT32 nSrcStep, UINT32 nSrcWidth, UINT32 nSrcHeight,
	                                  BYTE version, const RECTANGLE_16* regionRect, BYTE* op,
	                                  BYTE** pDstData, UINT32* pDstSize, BYTE** pAuxDstData,
	                                  UINT32* pAuxDstSize, RDPGFX_H264_METABLOCK* meta,
	                                  RDPGFX_H264_METABLOCK* auxMeta);

	WINPR_ATTR_NODISCARD
	FREERDP_API INT32 avc444_decompress(H264_CONTEXT* h264, BYTE op,
	                                    const RECTANGLE_16* regionRects, UINT32 numRegionRect,
	                                    const BYTE* pSrcData, UINT32 SrcSize,
	                                    const RECTANGLE_16* auxRegionRects, UINT32 numAuxRegionRect,
	                                    const BYTE* pAuxSrcData, UINT32 AuxSrcSize, BYTE* pDstData,
	                                    DWORD DstFormat, UINT32 nDstStep, UINT32 nDstWidth,
	                                    UINT32 nDstHeight, UINT32 codecId);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL h264_context_reset(H264_CONTEXT* h264, UINT32 width, UINT32 height);

	/** @brief Get the result of the last avc420_decompress() or avc444_decompress()
	 *
	 *  @param h264 The decoder context
	 *  @param result Where to store the result
	 *
	 *  @return \b TRUE if the result was stored, \b FALSE for invalid arguments
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL h264_context_get_last_decode(const H264_CONTEXT* h264,
	                                              FREERDP_DECODE_RESULT* result);

	/** @brief What an encoder context encodes with: its backend, hardware or software, its
	 *  chroma and bit depth, and the pictures it encoded (AVC444 counts two per frame)
	 *
	 *  @param h264 The encoder context
	 *  @param info Where to store it
	 *
	 *  @return \b TRUE if stored, \b FALSE for invalid arguments or a decoder context
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL h264_context_get_encode_info(const H264_CONTEXT* h264,
	                                              FREERDP_ENCODE_INFO* info);

	FREERDP_API void h264_context_free(H264_CONTEXT* h264);

	/** @brief The picture of the last avc420_decompress() when it stayed on the GPU
	 *  (H264_CONTEXT_OPTION_GPU_PICTURE)
	 *
	 *  @return the picture, the caller's to free; nullptr when the last decode left none (no
	 *          picture, a decoder that is not VA-API, a format that cannot stay on the GPU:
	 *          pDstData has it then) or it was taken already
	 *  @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API FREERDP_GPU_PICTURE* h264_context_take_gpu_picture(H264_CONTEXT* h264);

	/** @brief The QP offsets of the next picture an encoder makes (H264_CONTEXT_OPTION_QP_OFFSETS
	 *  on): columns x rows equal parts over the picture, row by row, each added to the QP of the
	 *  blocks in it (the encoder keeps the QP in its range). Used for one picture; nullptr: none.
	 *  @return \b FALSE for a decoder, a grid over 65535 parts a side or no memory
	 *  @since version 3.35.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL h264_context_set_qp_offsets(H264_CONTEXT* h264, const INT8* offsets,
	                                             UINT32 columns, UINT32 rows);

	FREERDP_API void freerdp_gpu_picture_free(FREERDP_GPU_PICTURE* picture);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_gpu_picture_get_info(const FREERDP_GPU_PICTURE* picture,
	                                              FREERDP_GPU_PICTURE_INFO* info);

	/** @brief The picture's surface as two dma-buf planes (luma, interleaved chroma), to import
	 *  into EGL once per (pool, surface)
	 *  @return \b TRUE and both planes' fds (the caller closes them), \b FALSE when the driver
	 *          cannot export the surface
	 *  @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_gpu_picture_export(const FREERDP_GPU_PICTURE* picture,
	                                            FREERDP_GPU_PLANE planes[2]);

	/** @brief The picture's rectangles read back and converted to RGB as the CPU path does
	 *  (avc420_decompress): for a picture the client could not draw on the GPU, so that no
	 *  update is lost
	 *  @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_gpu_picture_to_rgb(const FREERDP_GPU_PICTURE* picture,
	                                            const RECTANGLE_16* rects, UINT32 numRects,
	                                            BYTE* dst, UINT32 dstFormat, UINT32 dstStride);

	/** @brief Whether this machine's VA-API device can hand a surface over (vaExportSurfaceHandle
	 *  of an NV12 surface), asked once before a session decides to keep its pictures on the GPU
	 *  @param why what was found, either way, for the log
	 *  @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_gpu_picture_probe(char* why, size_t size);

	/** @brief /codec-list: ask every H.264 or HEVC decoder of this build, in the order a session
	 *  tries them, whether it takes a 1920x1080 stream of the profile (each opened, then closed)
	 *  @param hevc HEVC, else H.264 (AVC420; AVC444 is two of them)
	 *  @param hevc444 HEVC 4:4:4
	 *  @param bitDepth HEVC 8 or 10
	 *  @return the number of decoders asked (more than max: results holds the first max)
	 *  @since version 3.34.0
	 */
	FREERDP_API size_t h264_decoder_probe_all(BOOL hevc, BOOL hevc444, UINT32 bitDepth,
	                                          FREERDP_DECODE_PROBE_RESULT* results, size_t max);

	WINPR_ATTR_MALLOC(h264_context_free, 1)
	WINPR_ATTR_NODISCARD
	FREERDP_API H264_CONTEXT* h264_context_new(BOOL Compressor);

	/** @brief As h264_context_new(), with H264_CONTEXT_OPTION_HW_ACCEL set from the start, so the
	 *  subsystem chosen when the context is made already may be the GPU's. An encoder that wants
	 *  the GPU is made with it: where the GPU's is the only H.264 encoder, one made with
	 *  h264_context_new() fails before the option could be set.
	 *
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_MALLOC(h264_context_free, 1)
	WINPR_ATTR_NODISCARD
	FREERDP_API H264_CONTEXT* h264_context_new_hw(BOOL Compressor, BOOL hwAccel);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CODEC_H264_H */
