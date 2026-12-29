/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RemoteFX Codec Library - Decode
 *
 * Copyright 2018 Armin Novak <anovak@thincast.com>
 * Copyright 2018 Thincast Technologies GmbH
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

#ifndef FREERDP_LIB_CODEC_H264_H
#define FREERDP_LIB_CODEC_H264_H

#include <freerdp/api.h>
#include <freerdp/config.h>
#include <freerdp/codec/h264.h>
#include <freerdp/codec/decode_order.h>

/* H.264 and HEVC decoded on the GPU through FFmpeg's D3D11VA (h264_ffmpeg.c g_Subsystem_D3D11VA):
 * H.264, HEVC 4:2:0, and HEVC 4:4:4 with an FFmpeg that has D3D11VA HEVC RExt
 * (WITH_FFMPEG_D3D11VA_HEVC444). Through FFmpeg's D3D12VA (g_Subsystem_libavcodec with the
 * D3D12VA device, libavutil >= 59.16.100): H.264 and HEVC 4:2:0. Either needs the FFmpeg build's
 * hwaccel for the codec; without it the decoder declines at level 3 and says so. */
#if defined(_WIN32) && defined(WITH_FFMPEG_HWACCEL) && defined(WITH_VIDEO_FFMPEG)
#define H264_WITH_D3D11VA
#define H264_WITH_D3D12VA
#endif

/* a VA-API picture may stay on the GPU (H264_CONTEXT_OPTION_GPU_PICTURE): h264_ffmpeg.c */
#if defined(WITH_VIDEO_FFMPEG) && defined(WITH_FFMPEG_HWACCEL) && defined(WITH_FFMPEG_VAAPI_PROBE)
#define H264_WITH_GPU_PICTURE
#endif

#ifdef __cplusplus
extern "C"
{
#endif

	typedef BOOL (*pfnH264SubsystemInit)(H264_CONTEXT* h264);
	typedef void (*pfnH264SubsystemUninit)(H264_CONTEXT* h264);

	typedef int (*pfnH264SubsystemDecompress)(H264_CONTEXT* WINPR_RESTRICT h264,
	                                          const BYTE* WINPR_RESTRICT pSrcData, UINT32 SrcSize);
	typedef int (*pfnH264SubsystemCompress)(H264_CONTEXT* WINPR_RESTRICT h264,
	                                        const BYTE** WINPR_RESTRICT pSrcYuv,
	                                        const UINT32* WINPR_RESTRICT pStride,
	                                        BYTE** WINPR_RESTRICT ppDstData,
	                                        UINT32* WINPR_RESTRICT pDstSize);

	struct S_H264_CONTEXT_SUBSYSTEM
	{
		const char* name;
		WINPR_ATTR_NODISCARD pfnH264SubsystemInit Init;
		pfnH264SubsystemUninit Uninit;
		WINPR_ATTR_NODISCARD pfnH264SubsystemDecompress Decompress;
		WINPR_ATTR_NODISCARD pfnH264SubsystemCompress Compress;
	};

	struct S_H264_CONTEXT
	{
		BOOL Compressor;

		UINT32 width;
		UINT32 height;

		H264_RATECONTROL_MODE RateControlMode;
		UINT32 BitRate;
		UINT32 FrameRate;
		UINT32 QP;
		UINT32 UsageType;
		UINT32 hwAccel;
		UINT32 NumberOfThreads;

		UINT32 iStride[3];
		BYTE* pOldYUVData[3];
		BYTE* pYUVData[3];

		UINT32 iYUV444Size[3];
		UINT32 iYUV444Stride[3];
		BYTE* pOldYUV444Data[3];
		BYTE* pYUV444Data[3];

		UINT32 numSystemData;
		void* pSystemData;
		const H264_CONTEXT_SUBSYSTEM* subsystem;
		YUV_CONTEXT* yuv;

		BOOL encodingBuffer;
		BOOL firstLumaFrameDone;
		BOOL firstChromaFrameDone;

		void* lumaData;
		wLog* log;

		UINT32 YUVWidth;
		UINT32 YUVHeight;

		BOOL hevc;    /**< decode H.265/HEVC instead of H.264 */
		BOOL hevc444; /**< the HEVC stream is 4:4:4, needs a subsystem with SupportsHEVC444 */
		BOOL yuv444;  /**< set by the subsystem: pYUVData holds a full resolution 4:4:4 picture
		               *   (Y, Cb, Cr) instead of 4:2:0 */
		UINT32 hevcBitDepth; /**< the stream may have up to this many bits per sample (8, 10): a
		                      *   subsystem that cannot decode them declines in Init */
		UINT32 bitDepth;     /**< set by the subsystem: bits per sample in pYUVData; above 8 every
		                      *   sample is a native-endian 16-bit word (FFmpeg's yuv4xxp10) */
		FREERDP_DECODE_HARDWARE decoderHardware; /* set by the subsystem that says */
		FREERDP_DECODE_RESULT lastDecode;
		BOOL decoderNamed;       /**< the log has named the decoder since it was selected */
		const char* decoderName; /**< the decoder's name when the subsystem's is not enough
		                          *   ("D3D11VA (<adapter>)"), process lifetime; nullptr: its */
		char decoderLevel[256];  /**< which level of the codec choice chose the decoder, and why,
		                          *   for the decoder line ("level 4: the GPU has DXVA HEVC Main
		                          *   4:4:4 (it has: ...)"); "" when none said */
		FREERDP_DECODE_HARDWARE encoderHardware; /* set by the subsystem that says */
		UINT64 framesEncoded;     /**< pictures the subsystem encoded (h264_subsystem_compress) */
		UINT64 framesSkipped;     /**< frames it encoded to nothing (OpenH264's frame skipping) */
		UINT32 floorGeneration;   /**< freerdp_encoder_floor_generation() at the last picture */
		BOOL encoderSoftwareOnly; /**< H264_CONTEXT_OPTION_SOFTWARE_ENCODER */
		UINT32 failedEncoders;    /**< bit i: subsystem i (in the registration order), a GPU's
		                           *   encoder, failed during the stream: the next one has it for the
		                           *   context's life (Direct3D 12, then Media Foundation, then
		                           *   software) */
		BOOL encoded444;          /**< the last H.264 picture was AVC444's (avc444_compress) */
		/* H264_CONTEXT_OPTION_QP_OFFSETS: the map of the next picture, a grid of qpOffsetCols x
		 * qpOffsetRows equal parts over the picture, row by row; used once (qpOffsetsSet) */
		BOOL qpOffsetsOn;
		BOOL qpOffsetsHonoured; /**< set by the subsystem that does (its Init) */
		INT8* qpOffsets;
		UINT32 qpOffsetCols;
		UINT32 qpOffsetRows;
		BOOL qpOffsetsSet;
		/* the decoder choice (decode_order.h): one per context, made again for a new profile */
		FREERDP_DECODE_CHOICE* choice;
		BOOL decoderSoftwareFirst;        /**< /codec-first:software */
		BOOL choiceSoftwareFirst;         /**< what the choice was made with */
		FREERDP_DECODER_ID decoderWanted; /**< the decoder a subsystem's Init is asked for */
		char* probeText; /**< during Init: why it declined, or what it runs on (a GPU) */
		size_t probeTextSize;
		BOOL waitKey;      /**< a decoder failed mid-stream: the next one from a key picture */
		UINT32 hwFailures; /**< pictures in a row the hardware decoder failed */
		BOOL decoderTaken; /**< set by the subsystem when a decode failed because the system took
		                    * its decoder away (iOS, from an app in the background): the stream is
		                    *   fine, and its next decode opens a new decoder */
		BOOL askKey;       /**< it failed on a key picture: the next picture asks for another */
		BOOL yuvStale;     /**< the last picture was converted on the GPU
		                    * (h264_vaapi_hevc_compress_bgrx):	    pYUVData misses it, the next CPU
		                    * conversion is of the whole frame */
		/** the regions the picture being decoded updates (h26X_decompress), the only part of it
		 * converted to RGB: a subsystem that reads the picture back from the GPU may read only
		 * those (h264_ffmpeg.c, VA-API); nullptr: all of it */
		const RECTANGLE_16* decodeRects;
		UINT32 numDecodeRects;
		UINT32 gpuPictureMode; /**< H264_GPU_PICTURE_MODE */
		/** the last decode's picture while it stays on the GPU (h264_context_take_gpu_picture):
		 * with H264_GPU_PICTURE_ONLY, pYUVData does not have it */
		FREERDP_GPU_PICTURE* gpuPicture;
	};

	/** A decoder subsystem's Init says why it declines, or on success what it runs on ("NVIDIA
	 *  GeForce RTX 5070 Laptop GPU"), for the decoder choice's line; nothing outside a choice */
	FREERDP_LOCAL void h264_decoder_text(H264_CONTEXT* h264, WINPR_FORMAT_ARG const char* fmt, ...);

	/** /codec-list: whether a backend of list 2 ("VA-API", "Kvazaar") encodes a form, by the same
	 *  try as a session's, then closed again
	 *  @return FALSE when this build has no subsystem for the backend */
	FREERDP_LOCAL BOOL h264_encoder_probe_backend(const char* backend, BOOL hevc, BOOL hevc444,
	                                              UINT32 bitDepth, BOOL* takes, char* text,
	                                              size_t size);

	/** the subsystem's Compress, counting the pictures for h264_context_get_encode_info() */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL INT32 h264_subsystem_compress(H264_CONTEXT* h264, const BYTE** pSrcYuv,
	                                            const UINT32* pStride, BYTE** ppDstData,
	                                            UINT32* pDstSize);

	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL avc420_ensure_buffer(H264_CONTEXT* h264, UINT32 stride, UINT32 width,
	                                        UINT32 height);

#ifdef WITH_MEDIACODEC
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_mediacodec;
#endif
#if defined(_WIN32) && defined(WITH_MEDIA_FOUNDATION)
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_MF;
#endif
#ifdef WITH_OPENH264
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_OpenH264;
#endif
#ifdef WITH_KVAZAAR
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_Kvazaar;
#endif
#ifdef WITH_X265
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_x265;
#endif
#ifdef WITH_HEVC_VAAPI_ENCODE
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_VAAPI_HEVC;

	/** The VA-API subsystem's own entry for a BGRX or BGRA frame, converted on the GPU
	 * (avc420_compress), @p changed the part that changed since the last frame.
	 * @return 1 and the access unit; 0 when the GPU cannot convert it (no video processing,
	 *         another pixel format; said once a process): the CPU converts this frame and
	 *         Compress encodes it; < 0 when the encoder failed. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL INT32 h264_vaapi_hevc_compress_bgrx(H264_CONTEXT* h264, const BYTE* pSrcData,
	                                                  DWORD SrcFormat, UINT32 nSrcStep,
	                                                  const RECTANGLE_16* changed, BYTE** ppDstData,
	                                                  UINT32* pDstSize);
#endif
#ifdef WITH_HEVC_MF_ENCODE
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_MF_HEVC;
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_MF_H264;
#endif
#ifdef WITH_HEVC_D3D12VA_ENCODE
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_D3D12VA_HEVC;

	/** The adapter D3D12 Video Encode would use for HEVC (FFmpeg's hevc_d3d12va: the first),
	 * when there is one: its name in @p names. @return 0 or 1 */
	FREERDP_LOCAL size_t hevc_d3d12va_list(char names[][256], size_t max);
#endif
#ifdef WITH_APPLE_VIDEOTOOLBOX
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_VideoToolbox;
#endif
#ifdef WITH_VIDEO_FFMPEG
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_libavcodec;
#if defined(H264_WITH_VAAPI_ENCODE)
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_VAAPI_H264;
#endif
#endif
#if defined(H264_WITH_D3D11VA)
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_D3D11VA;
#endif
#ifdef WITH_H264_WEBCODECS
	extern const H264_CONTEXT_SUBSYSTEM g_Subsystem_WebCodecs;
#endif

	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL INT32 h26X_decompress(H264_CONTEXT* h264, const BYTE* pSrcData, UINT32 SrcSize,
	                                    BYTE* pDstData, DWORD DstFormat, UINT32 nDstStep,
	                                    WINPR_ATTR_UNUSED UINT32 nDstWidth,
	                                    WINPR_ATTR_UNUSED UINT32 nDstHeight,
	                                    const RECTANGLE_16* regionRects, UINT32 numRegionRects);

	WINPR_ATTR_MALLOC(h264_context_free, 1)
	H264_CONTEXT* h264_context_new_ex(BOOL Compressor, BOOL hevc, BOOL hevc444);

	WINPR_ATTR_NODISCARD
	BOOL avc444_ensure_buffer(H264_CONTEXT* h264, DWORD nDstHeight);

	WINPR_ATTR_NODISCARD
	BOOL allocate_h264_metablock(UINT32 QP, RECTANGLE_16* rectangles, RDPGFX_H264_METABLOCK* meta,
	                             size_t count);

	WINPR_ATTR_NODISCARD
	BOOL detect_changes(BOOL firstFrameDone, UINT32 QP, const RECTANGLE_16* regionRect,
	                    BYTE* pYUVData[3], BYTE* pOldYUVData[3], UINT32 const iStride[3],
	                    UINT32 v2AuxWidth, RDPGFX_H264_METABLOCK* meta);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_LIB_CODEC_H264_H */
