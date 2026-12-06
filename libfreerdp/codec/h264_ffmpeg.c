/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * H.264 Bitmap Compression
 *
 * Copyright 2015 Marc-André Moreau <marcandre.moreau@gmail.com>
 * Copyright 2014 Mike McDonald <Mike.McDonald@software.dell.com>
 * Copyright 2014 erbth <t.erbesdobler@team103.com>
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
#include <freerdp/config.h>

#include <winpr/wlog.h>
#include <winpr/json.h>
#include <winpr/sysinfo.h>

#include <freerdp/log.h>
#include <freerdp/codec/h264.h>
#include <freerdp/codec/yuv.h>
#include <freerdp/primitives.h>
#include <freerdp/utils/helpers.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>

#include "h264.h"
#include "render_node.h"
#if defined(H264_WITH_D3D11VA)
#include <libavutil/hwcontext_d3d11va.h>
#include "dxva_hevc.h"
#include "h264_d3d11va.h"
#endif
/* D3D12VA decoding: AV_PIX_FMT_D3D12 and AVD3D12VADeviceContext as FFmpeg 7.1 has them */
#if defined(H264_WITH_D3D12VA) && (LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 16, 100))
#define H264_FFMPEG_D3D12VA
#include <libavutil/hwcontext_d3d12va.h>
#include "h264_d3d12va_decode.h"
#endif
#if defined(H264_WITH_D3D11VA) || defined(H264_FFMPEG_D3D12VA)
#define H264_FFMPEG_DXGI_WALK
#include "dxgi_adapters.h"
#endif

#ifdef WITH_FFMPEG_HWACCEL
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(55, 9, 0)
#include <libavutil/hwcontext.h>
#if defined(WITH_FFMPEG_VAAPI_PROBE)
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <string.h>
#include <unistd.h>
#include <winpr/synch.h>
#include <libavutil/hwcontext_vaapi.h>
#include <unistd.h>
#include <va/va_drmcommon.h>
#include "av1_vaapi_lib.h"
#endif
#if defined(WITH_FFMPEG_NVDEC_PROBE)
/* nvEncodeAPI.h (in dynlink_loader.h) defines GUID unless GUID_DEFINED: WinPR has it already
 * (wtypes.h), with the same layout; nothing here uses NVENC */
#if !defined(GUID_DEFINED)
#define GUID_DEFINED
#define H264_FFMPEG_GUID_DEFINED
#endif
/* its loader says "Cannot load libcuda.so.1" on stderr by default: to the log, the decline says
 * it anyway */
#define FFNV_LOG_FUNC(logctx, msg, ...) \
	WLog_Print(WLog_Get(FREERDP_TAG("codec")), WLOG_DEBUG, "ffnvcodec: " msg, __VA_ARGS__)
#define FFNV_DEBUG_LOG_FUNC(logctx, msg, ...) \
	WLog_Print(WLog_Get(FREERDP_TAG("codec")), WLOG_TRACE, "ffnvcodec: " msg, __VA_ARGS__)
#include <ffnvcodec/dynlink_loader.h>
#if defined(H264_FFMPEG_GUID_DEFINED)
#undef GUID_DEFINED
#undef H264_FFMPEG_GUID_DEFINED
#endif
#include <libavutil/hwcontext_cuda.h>
#endif
#else
#pragma warning You have asked for VA - API decoding, \
    but your version of libavutil is too old !Disabling.
#undef WITH_FFMPEG_HWACCEL
#endif
#endif

/* Fallback support for older libavcodec versions */
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(54, 59, 100)
#define AV_CODEC_ID_H264 CODEC_ID_H264
#define AV_CODEC_ID_HEVC CODEC_ID_NONE /* no HEVC decoder */
#endif

#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(56, 34, 2)
#define AV_CODEC_FLAG_LOOP_FILTER CODEC_FLAG_LOOP_FILTER
#define AV_CODEC_CAP_TRUNCATED CODEC_CAP_TRUNCATED
#define AV_CODEC_FLAG_TRUNCATED CODEC_FLAG_TRUNCATED
#endif

#if LIBAVUTIL_VERSION_MAJOR < 52
#define AV_PIX_FMT_YUV420P PIX_FMT_YUV420P
#endif

#if defined(WITH_FFMPEG_HWACCEL)
static const char* av_format_str(int32_t format)
{
#define EVCASE(x) \
	case x:       \
		return #x

	switch (format)
	{
		EVCASE(AV_PIX_FMT_NONE);
		EVCASE(AV_PIX_FMT_YUV420P);
		EVCASE(AV_PIX_FMT_YUYV422);
		EVCASE(AV_PIX_FMT_RGB24);
		EVCASE(AV_PIX_FMT_BGR24);
		EVCASE(AV_PIX_FMT_YUV422P);
		EVCASE(AV_PIX_FMT_YUV444P);
		EVCASE(AV_PIX_FMT_YUV410P);
		EVCASE(AV_PIX_FMT_YUV411P);
		EVCASE(AV_PIX_FMT_GRAY8);
		EVCASE(AV_PIX_FMT_MONOWHITE);
		EVCASE(AV_PIX_FMT_MONOBLACK);
		EVCASE(AV_PIX_FMT_PAL8);
		EVCASE(AV_PIX_FMT_YUVJ420P);
		EVCASE(AV_PIX_FMT_YUVJ422P);
		EVCASE(AV_PIX_FMT_YUVJ444P);
		EVCASE(AV_PIX_FMT_UYVY422);
		EVCASE(AV_PIX_FMT_UYYVYY411);
		EVCASE(AV_PIX_FMT_BGR8);
		EVCASE(AV_PIX_FMT_BGR4);
		EVCASE(AV_PIX_FMT_BGR4_BYTE);
		EVCASE(AV_PIX_FMT_RGB8);
		EVCASE(AV_PIX_FMT_RGB4);
		EVCASE(AV_PIX_FMT_RGB4_BYTE);
		EVCASE(AV_PIX_FMT_NV12);
		EVCASE(AV_PIX_FMT_NV21);
		EVCASE(AV_PIX_FMT_ARGB);
		EVCASE(AV_PIX_FMT_RGBA);
		EVCASE(AV_PIX_FMT_ABGR);
		EVCASE(AV_PIX_FMT_BGRA);
		EVCASE(AV_PIX_FMT_GRAY16BE);
		EVCASE(AV_PIX_FMT_GRAY16LE);
		EVCASE(AV_PIX_FMT_YUV440P);
		EVCASE(AV_PIX_FMT_YUVJ440P);
		EVCASE(AV_PIX_FMT_YUVA420P);
		EVCASE(AV_PIX_FMT_RGB48BE);
		EVCASE(AV_PIX_FMT_RGB48LE);
		EVCASE(AV_PIX_FMT_RGB565BE);
		EVCASE(AV_PIX_FMT_RGB565LE);
		EVCASE(AV_PIX_FMT_RGB555BE);
		EVCASE(AV_PIX_FMT_RGB555LE);
		EVCASE(AV_PIX_FMT_BGR565BE);
		EVCASE(AV_PIX_FMT_BGR565LE);
		EVCASE(AV_PIX_FMT_BGR555BE);
		EVCASE(AV_PIX_FMT_BGR555LE);
		EVCASE(AV_PIX_FMT_VAAPI);
		EVCASE(AV_PIX_FMT_YUV420P16LE);
		EVCASE(AV_PIX_FMT_YUV420P16BE);
		EVCASE(AV_PIX_FMT_YUV422P16LE);
		EVCASE(AV_PIX_FMT_YUV422P16BE);
		EVCASE(AV_PIX_FMT_YUV444P16LE);
		EVCASE(AV_PIX_FMT_YUV444P16BE);
		EVCASE(AV_PIX_FMT_DXVA2_VLD);
		EVCASE(AV_PIX_FMT_RGB444LE);
		EVCASE(AV_PIX_FMT_RGB444BE);
		EVCASE(AV_PIX_FMT_BGR444LE);
		EVCASE(AV_PIX_FMT_BGR444BE);
		EVCASE(AV_PIX_FMT_GRAY8A);
		EVCASE(AV_PIX_FMT_BGR48BE);
		EVCASE(AV_PIX_FMT_BGR48LE);
		EVCASE(AV_PIX_FMT_YUV420P9BE);
		EVCASE(AV_PIX_FMT_YUV420P9LE);
		EVCASE(AV_PIX_FMT_YUV420P10BE);
		EVCASE(AV_PIX_FMT_YUV420P10LE);
		EVCASE(AV_PIX_FMT_YUV422P10BE);
		EVCASE(AV_PIX_FMT_YUV422P10LE);
		EVCASE(AV_PIX_FMT_YUV444P9BE);
		EVCASE(AV_PIX_FMT_YUV444P9LE);
		EVCASE(AV_PIX_FMT_YUV444P10BE);
		EVCASE(AV_PIX_FMT_YUV444P10LE);
		EVCASE(AV_PIX_FMT_YUV422P9BE);
		EVCASE(AV_PIX_FMT_YUV422P9LE);
		EVCASE(AV_PIX_FMT_GBR24P);
		EVCASE(AV_PIX_FMT_GBRP9BE);
		EVCASE(AV_PIX_FMT_GBRP9LE);
		EVCASE(AV_PIX_FMT_GBRP10BE);
		EVCASE(AV_PIX_FMT_GBRP10LE);
		EVCASE(AV_PIX_FMT_GBRP16BE);
		EVCASE(AV_PIX_FMT_GBRP16LE);
		EVCASE(AV_PIX_FMT_YUVA422P);
		EVCASE(AV_PIX_FMT_YUVA444P);
		EVCASE(AV_PIX_FMT_YUVA420P9BE);
		EVCASE(AV_PIX_FMT_YUVA420P9LE);
		EVCASE(AV_PIX_FMT_YUVA422P9BE);
		EVCASE(AV_PIX_FMT_YUVA422P9LE);
		EVCASE(AV_PIX_FMT_YUVA444P9BE);
		EVCASE(AV_PIX_FMT_YUVA444P9LE);
		EVCASE(AV_PIX_FMT_YUVA420P10BE);
		EVCASE(AV_PIX_FMT_YUVA420P10LE);
		EVCASE(AV_PIX_FMT_YUVA422P10BE);
		EVCASE(AV_PIX_FMT_YUVA422P10LE);
		EVCASE(AV_PIX_FMT_YUVA444P10BE);
		EVCASE(AV_PIX_FMT_YUVA444P10LE);
		EVCASE(AV_PIX_FMT_YUVA420P16BE);
		EVCASE(AV_PIX_FMT_YUVA420P16LE);
		EVCASE(AV_PIX_FMT_YUVA422P16BE);
		EVCASE(AV_PIX_FMT_YUVA422P16LE);
		EVCASE(AV_PIX_FMT_YUVA444P16BE);
		EVCASE(AV_PIX_FMT_YUVA444P16LE);
		EVCASE(AV_PIX_FMT_VDPAU);
		EVCASE(AV_PIX_FMT_XYZ12LE);
		EVCASE(AV_PIX_FMT_XYZ12BE);
		EVCASE(AV_PIX_FMT_NV16);
		EVCASE(AV_PIX_FMT_NV20LE);
		EVCASE(AV_PIX_FMT_NV20BE);
		EVCASE(AV_PIX_FMT_RGBA64BE);
		EVCASE(AV_PIX_FMT_RGBA64LE);
		EVCASE(AV_PIX_FMT_BGRA64BE);
		EVCASE(AV_PIX_FMT_BGRA64LE);
		EVCASE(AV_PIX_FMT_YVYU422);
		EVCASE(AV_PIX_FMT_YA16BE);
		EVCASE(AV_PIX_FMT_YA16LE);
		EVCASE(AV_PIX_FMT_GBRAP);
		EVCASE(AV_PIX_FMT_GBRAP16BE);
		EVCASE(AV_PIX_FMT_GBRAP16LE);
		EVCASE(AV_PIX_FMT_QSV);
		EVCASE(AV_PIX_FMT_MMAL);
		EVCASE(AV_PIX_FMT_D3D11VA_VLD);
		EVCASE(AV_PIX_FMT_CUDA);
		EVCASE(AV_PIX_FMT_0RGB);
		EVCASE(AV_PIX_FMT_RGB0);
		EVCASE(AV_PIX_FMT_0BGR);
		EVCASE(AV_PIX_FMT_BGR0);
		EVCASE(AV_PIX_FMT_YUV420P12BE);
		EVCASE(AV_PIX_FMT_YUV420P12LE);
		EVCASE(AV_PIX_FMT_YUV420P14BE);
		EVCASE(AV_PIX_FMT_YUV420P14LE);
		EVCASE(AV_PIX_FMT_YUV422P12BE);
		EVCASE(AV_PIX_FMT_YUV422P12LE);
		EVCASE(AV_PIX_FMT_YUV422P14BE);
		EVCASE(AV_PIX_FMT_YUV422P14LE);
		EVCASE(AV_PIX_FMT_YUV444P12BE);
		EVCASE(AV_PIX_FMT_YUV444P12LE);
		EVCASE(AV_PIX_FMT_YUV444P14BE);
		EVCASE(AV_PIX_FMT_YUV444P14LE);
		EVCASE(AV_PIX_FMT_GBRP12BE);
		EVCASE(AV_PIX_FMT_GBRP12LE);
		EVCASE(AV_PIX_FMT_GBRP14BE);
		EVCASE(AV_PIX_FMT_GBRP14LE);
		EVCASE(AV_PIX_FMT_YUVJ411P);
		EVCASE(AV_PIX_FMT_BAYER_BGGR8);
		EVCASE(AV_PIX_FMT_BAYER_RGGB8);
		EVCASE(AV_PIX_FMT_BAYER_GBRG8);
		EVCASE(AV_PIX_FMT_BAYER_GRBG8);
		EVCASE(AV_PIX_FMT_BAYER_BGGR16LE);
		EVCASE(AV_PIX_FMT_BAYER_BGGR16BE);
		EVCASE(AV_PIX_FMT_BAYER_RGGB16LE);
		EVCASE(AV_PIX_FMT_BAYER_RGGB16BE);
		EVCASE(AV_PIX_FMT_BAYER_GBRG16LE);
		EVCASE(AV_PIX_FMT_BAYER_GBRG16BE);
		EVCASE(AV_PIX_FMT_BAYER_GRBG16LE);
		EVCASE(AV_PIX_FMT_BAYER_GRBG16BE);
		EVCASE(AV_PIX_FMT_YUV440P10LE);
		EVCASE(AV_PIX_FMT_YUV440P10BE);
		EVCASE(AV_PIX_FMT_YUV440P12LE);
		EVCASE(AV_PIX_FMT_YUV440P12BE);
		EVCASE(AV_PIX_FMT_AYUV64LE);
		EVCASE(AV_PIX_FMT_AYUV64BE);
		EVCASE(AV_PIX_FMT_VIDEOTOOLBOX);
		EVCASE(AV_PIX_FMT_P010LE);
		EVCASE(AV_PIX_FMT_P010BE);
		EVCASE(AV_PIX_FMT_GBRAP12BE);
		EVCASE(AV_PIX_FMT_GBRAP12LE);
		EVCASE(AV_PIX_FMT_GBRAP10BE);
		EVCASE(AV_PIX_FMT_GBRAP10LE);
		EVCASE(AV_PIX_FMT_MEDIACODEC);
		EVCASE(AV_PIX_FMT_GRAY12BE);
		EVCASE(AV_PIX_FMT_GRAY12LE);
		EVCASE(AV_PIX_FMT_GRAY10BE);
		EVCASE(AV_PIX_FMT_GRAY10LE);
		EVCASE(AV_PIX_FMT_P016LE);
		EVCASE(AV_PIX_FMT_P016BE);
		EVCASE(AV_PIX_FMT_D3D11);
		EVCASE(AV_PIX_FMT_GRAY9BE);
		EVCASE(AV_PIX_FMT_GRAY9LE);
		EVCASE(AV_PIX_FMT_GBRPF32BE);
		EVCASE(AV_PIX_FMT_GBRPF32LE);
		EVCASE(AV_PIX_FMT_GBRAPF32BE);
		EVCASE(AV_PIX_FMT_GBRAPF32LE);
		EVCASE(AV_PIX_FMT_DRM_PRIME);
		EVCASE(AV_PIX_FMT_OPENCL);
		EVCASE(AV_PIX_FMT_GRAY14BE);
		EVCASE(AV_PIX_FMT_GRAY14LE);
		EVCASE(AV_PIX_FMT_GRAYF32BE);
		EVCASE(AV_PIX_FMT_GRAYF32LE);
		EVCASE(AV_PIX_FMT_YUVA422P12BE);
		EVCASE(AV_PIX_FMT_YUVA422P12LE);
		EVCASE(AV_PIX_FMT_YUVA444P12BE);
		EVCASE(AV_PIX_FMT_YUVA444P12LE);
		EVCASE(AV_PIX_FMT_NV24);
		EVCASE(AV_PIX_FMT_NV42);
		EVCASE(AV_PIX_FMT_VULKAN);
		EVCASE(AV_PIX_FMT_Y210BE);
		EVCASE(AV_PIX_FMT_Y210LE);
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 17, 100)
		EVCASE(AV_PIX_FMT_P210BE);
		EVCASE(AV_PIX_FMT_P210LE);
		EVCASE(AV_PIX_FMT_P216BE);
		EVCASE(AV_PIX_FMT_P216LE);
		EVCASE(AV_PIX_FMT_P410BE);
		EVCASE(AV_PIX_FMT_P410LE);
		EVCASE(AV_PIX_FMT_X2RGB10LE);
		EVCASE(AV_PIX_FMT_X2RGB10BE);
		EVCASE(AV_PIX_FMT_X2BGR10LE);
		EVCASE(AV_PIX_FMT_X2BGR10BE);
		EVCASE(AV_PIX_FMT_P416BE);
		EVCASE(AV_PIX_FMT_P416LE);
#endif
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 2, 100)
		EVCASE(AV_PIX_FMT_VUYA);
		EVCASE(AV_PIX_FMT_VUYX);
#endif
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 33, 101)
		EVCASE(AV_PIX_FMT_RGBAF16BE);
		EVCASE(AV_PIX_FMT_RGBAF16LE);
#endif
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 37, 100)
		EVCASE(AV_PIX_FMT_P012LE);
		EVCASE(AV_PIX_FMT_P012BE);
		EVCASE(AV_PIX_FMT_Y212BE);
		EVCASE(AV_PIX_FMT_Y212LE);
		EVCASE(AV_PIX_FMT_XV30BE);
		EVCASE(AV_PIX_FMT_XV30LE);
		EVCASE(AV_PIX_FMT_XV36BE);
		EVCASE(AV_PIX_FMT_XV36LE);
		EVCASE(AV_PIX_FMT_RGBF32BE);
		EVCASE(AV_PIX_FMT_RGBF32LE);
		EVCASE(AV_PIX_FMT_RGBAF32BE);
		EVCASE(AV_PIX_FMT_RGBAF32LE);
#endif
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 10, 100)
		EVCASE(AV_PIX_FMT_P212BE);
		EVCASE(AV_PIX_FMT_P212LE);
		EVCASE(AV_PIX_FMT_P412BE);
		EVCASE(AV_PIX_FMT_P412LE);
#endif
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 14, 100)
		EVCASE(AV_PIX_FMT_GBRAP14BE);
		EVCASE(AV_PIX_FMT_GBRAP14LE);
#endif
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 16, 100)
		EVCASE(AV_PIX_FMT_D3D12);
#endif
		EVCASE(AV_PIX_FMT_NB);
		default:
			return "AV_PIX_FMT_UNKNOWN";
	}
}
#endif

/* Ubuntu 14.04 ships without the functions provided by avutil,
 * so define error to string methods here. */
#if !defined(av_err2str)
static inline char* error_string(char* errbuf, size_t errbuf_size, int errnum)
{
	av_strerror(errnum, errbuf, errbuf_size);
	return errbuf;
}

#define av_err2str(errnum) error_string((char[64])WINPR_C_ARRAY_INIT, 64, errnum)
#endif

typedef struct
{
	const AVCodec* codecDecoder;
	AVCodecContext* codecDecoderContext;
	const AVCodec* codecEncoder;
	AVCodecContext* codecEncoderContext;
	AVCodecParserContext* codecParser;
	AVFrame* videoFrame;
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 133, 100)
	AVPacket bufferpacket;
#endif
	AVPacket* packet;
#if defined(WITH_FFMPEG_HWACCEL)
	AVBufferRef* hwctx;
	struct SwsContext* swsctx;
	int hwFrameSupportsNativeFormat;
	AVFrame* hwVideoFrame;
	AVFrame* cpuVideoFrame;
	AVFrame* nv12Frame; /* the GPU encoder's picture in system memory, before the upload */
	enum AVPixelFormat hw_pix_fmt;
	/* VA-API pictures read by region (libavcodec_map_regions): videoFrame's buffers as allocated */
	BOOL mapFailed;
	enum AVPixelFormat mapFormat;
	int mapWidth;
	int mapHeight;
	const uint8_t* mapPlane;
	BYTE* mapRow; /* one chroma row, read from the mapping before it is split into U and V */
	size_t mapRowSize;
#if defined(H264_WITH_GPU_PICTURE)
	/* the surface pool of the last picture kept on the GPU, held so that its address names it
	 * until the next one: gpuPool is its number (FREERDP_GPU_PICTURE_INFO.pool) */
	AVBufferRef* gpuPoolRef;
	UINT64 gpuPool;
	BOOL gpuDeclined; /* said once: why the pictures are not kept on the GPU */
#endif
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(57, 80, 100)
	AVBufferRef* hw_frames_ctx;
#endif

	enum AVHWDeviceType type;
	char* device;
	BOOL useHwDecoder;
	BOOL useHwEncoder;
	BOOL requireHw; /* the D3D11VA subsystem: the GPU's decoder or none (the next takes over) */
#endif
#if defined(H264_FFMPEG_DXGI_WALK)
	UINT dxgiAdapter; /* the GPU of the D3D11VA/D3D12VA device: its EnumAdapters1 place (0, FFmpeg's
	                   * default, unless the walk took another) */
#endif
} H264_CONTEXT_LIBAVCODEC;

static void libavcodec_destroy_encoder_context(H264_CONTEXT* WINPR_RESTRICT h264)
{
	if (!h264 || !h264->subsystem)
		return;

	H264_CONTEXT_LIBAVCODEC* sys = (H264_CONTEXT_LIBAVCODEC*)h264->pSystemData;

	if (sys->codecEncoderContext)
	{
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(55, 69, 100)
		avcodec_free_context(&sys->codecEncoderContext);
#else
		avcodec_close(sys->codecEncoderContext);
		av_free(sys->codecEncoderContext);
#endif
	}

	sys->codecEncoderContext = nullptr;
}

/* The encoder of @p id for the software path: FFmpeg's own pick, unless that one needs a GPU
 * (AV_CODEC_CAP_HARDWARE: h264_vaapi, the only H.264 encoder of a GPU-only FFmpeg such as the
 * release kit's Linux host) which this path has no device for; then a software one, or none, said
 * in the order's line by the caller, so the server offers no H.264 rather than one that fails at
 * its first frame. */
static const AVCodec* software_encoder(H264_CONTEXT* h264, enum AVCodecID id)
{
	const AVCodec* codec = avcodec_find_encoder(id);
#if defined(AV_CODEC_CAP_HARDWARE) && (LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(58, 10, 100))
	if (!codec || !(codec->capabilities & AV_CODEC_CAP_HARDWARE))
		return codec;
	const AVCodec* hardware = codec;
	void* it = nullptr;
	while ((codec = av_codec_iterate(&it)) != nullptr)
	{
		if ((codec->id == id) && av_codec_is_encoder(codec) &&
		    !(codec->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_EXPERIMENTAL)))
			return codec;
	}
	WLog_Print(h264->log, WLOG_DEBUG, "libavcodec has no software %s encoder, only %s",
	           avcodec_get_name(id), hardware->name);
	return nullptr;
#else
	WINPR_UNUSED(h264);
	return codec;
#endif
}

#if defined(WITH_FFMPEG_HWACCEL)
WINPR_ATTR_NODISCARD
static enum AVPixelFormat get_hwctx_image_format(H264_CONTEXT_LIBAVCODEC* sys, wLog* log)
{
	WINPR_ASSERT(sys);
	enum AVHWDeviceType type = sys->type;
	switch (type)
	{
		case AV_HWDEVICE_TYPE_VAAPI:
			return AV_PIX_FMT_VAAPI;
		case AV_HWDEVICE_TYPE_VIDEOTOOLBOX:
			return AV_PIX_FMT_VIDEOTOOLBOX;
		case AV_HWDEVICE_TYPE_VDPAU:
			return AV_PIX_FMT_VDPAU;
		case AV_HWDEVICE_TYPE_CUDA:
			return AV_PIX_FMT_CUDA;
		case AV_HWDEVICE_TYPE_DXVA2:
			return AV_PIX_FMT_DXVA2_VLD;
		case AV_HWDEVICE_TYPE_QSV:
			return AV_PIX_FMT_QSV;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 16, 100)
		case AV_HWDEVICE_TYPE_D3D12VA:
			return AV_PIX_FMT_D3D12;
#endif
		case AV_HWDEVICE_TYPE_D3D11VA:
			return AV_PIX_FMT_D3D11;
		case AV_HWDEVICE_TYPE_DRM:
			return AV_PIX_FMT_DRM_PRIME;
		case AV_HWDEVICE_TYPE_OPENCL:
			return AV_PIX_FMT_OPENCL;
		case AV_HWDEVICE_TYPE_MEDIACODEC:
			return AV_PIX_FMT_MEDIACODEC;
		case AV_HWDEVICE_TYPE_VULKAN:
			return AV_PIX_FMT_VULKAN;
		default:
			WLog_Print(log, WLOG_INFO, "Missing pixel format mapping for %s",
			           av_hwdevice_get_type_name(type));
			return AV_PIX_FMT_NONE;
	}
}

/* FFmpeg sets frames of pixFmt up from a device of this type for this decoder (its hw_configs):
 * a format it offers without one comes back with no hwaccel behind it, and every picture fails
 * (FFmpeg 8.1's HEVC decoder offers D3D11 frames under hevc_d3d11va but sets them up only with
 * hevc_d3d11va2) */
WINPR_ATTR_NODISCARD
static BOOL decoder_has_hw_config(const AVCodec* codec, enum AVHWDeviceType type,
                                  enum AVPixelFormat pixFmt)
{
	if (!codec)
		return FALSE;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(58, 18, 100)
	for (int i = 0;; i++)
	{
		const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
		if (!config)
			return FALSE;
		if ((config->device_type == type) && (config->pix_fmt == pixFmt) &&
		    ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0))
			return TRUE;
	}
#else
	/* no hw_configs to ask before FFmpeg 4.0 */
	WINPR_UNUSED(type);
	WINPR_UNUSED(pixFmt);
	return TRUE;
#endif
}

WINPR_ATTR_NODISCARD
static const AVCodec* get_hwctx_codec(H264_CONTEXT_LIBAVCODEC* sys, wLog* log,
                                      enum AVHWDeviceType type)
{
	WINPR_ASSERT(sys);
	switch (type)
	{
		case AV_HWDEVICE_TYPE_VAAPI:
			return avcodec_find_encoder_by_name("h264_vaapi");
		case AV_HWDEVICE_TYPE_VULKAN:
			return avcodec_find_encoder_by_name("h264_vulkan");
		case AV_HWDEVICE_TYPE_D3D11VA:
			return avcodec_find_encoder_by_name("h264_d3d11va");
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 16, 100)
		case AV_HWDEVICE_TYPE_D3D12VA:
			return avcodec_find_encoder_by_name("h264_d3d12va");
#endif
		case AV_HWDEVICE_TYPE_VIDEOTOOLBOX:
			return avcodec_find_encoder_by_name("h264_videotoolbox");
		case AV_HWDEVICE_TYPE_VDPAU:
			return avcodec_find_encoder_by_name("h264_vdpau");
		default:
			WLog_Print(log, WLOG_ERROR, "could not map %s to h264 encoder",
			           av_hwdevice_get_type_name(sys->type));
			return nullptr;
	}
}

WINPR_ATTR_NODISCARD
static const char* get_hwctx_device(H264_CONTEXT_LIBAVCODEC* sys)
{
	WINPR_ASSERT(sys);

	switch (sys->type)
	{
		case AV_HWDEVICE_TYPE_VAAPI:
			break;
		default:
			return nullptr;
	}

	return sys->device;
}
#endif

#ifdef WITH_FFMPEG_HWACCEL
static int set_hw_frames_ctx(H264_CONTEXT* WINPR_RESTRICT h264)
{
	H264_CONTEXT_LIBAVCODEC* sys = (H264_CONTEXT_LIBAVCODEC*)h264->pSystemData;
	AVBufferRef* hw_frames_ref = nullptr;
	AVHWFramesContext* frames_ctx = nullptr;
	int err = 0;

	if (!(hw_frames_ref = av_hwframe_ctx_alloc(sys->hwctx)))
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to create %s frame context",
		           av_hwdevice_get_type_name(sys->type));
		return -1;
	}
	frames_ctx = WINPR_PACKED_ALIGN_CAST(AVHWFramesContext*, hw_frames_ref->data);
	frames_ctx->format = get_hwctx_image_format(sys, h264->log);
	frames_ctx->sw_format = AV_PIX_FMT_NV12;
	frames_ctx->width = sys->codecEncoderContext->width;
	frames_ctx->height = sys->codecEncoderContext->height;
	frames_ctx->initial_pool_size = 20;
	if ((err = av_hwframe_ctx_init(hw_frames_ref)) < 0)
	{
		WLog_Print(h264->log, WLOG_ERROR,
		           "Failed to initialize %s frame context."
		           "Error code: %s",
		           av_hwdevice_get_type_name(sys->type), av_err2str(err));
		av_buffer_unref(&hw_frames_ref);
		return err;
	}
	sys->codecEncoderContext->hw_frames_ctx = av_buffer_ref(hw_frames_ref);
	if (!sys->codecEncoderContext->hw_frames_ctx)
		err = AVERROR(ENOMEM);

	av_buffer_unref(&hw_frames_ref);
	return err;
}
#endif

static BOOL libavcodec_create_encoder_context(H264_CONTEXT* WINPR_RESTRICT h264)
{
	BOOL recreate = FALSE;
	H264_CONTEXT_LIBAVCODEC* sys = nullptr;

	if (!h264 || !h264->subsystem)
		return FALSE;

	if ((h264->width > INT_MAX) || (h264->height > INT_MAX))
		return FALSE;

	sys = (H264_CONTEXT_LIBAVCODEC*)h264->pSystemData;
	if (!sys || !sys->codecEncoder)
		return FALSE;

	recreate = !sys->codecEncoderContext;

	if (sys->codecEncoderContext)
	{
		if ((sys->codecEncoderContext->width != (int)h264->width) ||
		    (sys->codecEncoderContext->height != (int)h264->height))
			recreate = TRUE;
	}

	if (!recreate)
		return TRUE;

	libavcodec_destroy_encoder_context(h264);

	sys->codecEncoderContext = avcodec_alloc_context3(sys->codecEncoder);

	if (!sys->codecEncoderContext)
		goto EXCEPTION;

	switch (h264->RateControlMode)
	{
		case H264_RATECONTROL_VBR:
			sys->codecEncoderContext->bit_rate = h264->BitRate;
			break;

		case H264_RATECONTROL_CQP:
			if (av_opt_set_int(sys->codecEncoderContext, "qp", h264->QP, AV_OPT_SEARCH_CHILDREN) <
			    0)
			{
				WLog_Print(h264->log, WLOG_ERROR, "av_opt_set_int failed");
			}
			break;

		default:
			break;
	}

	sys->codecEncoderContext->width = (int)MIN(INT32_MAX, h264->width);
	sys->codecEncoderContext->height = (int)MIN(INT32_MAX, h264->height);
	sys->codecEncoderContext->delay = 0;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(56, 13, 100)
	sys->codecEncoderContext->framerate =
	    (AVRational){ WINPR_ASSERTING_INT_CAST(int, h264->FrameRate), 1 };
#endif
	sys->codecEncoderContext->time_base =
	    (AVRational){ 1, WINPR_ASSERTING_INT_CAST(int, h264->FrameRate) };
	av_opt_set(sys->codecEncoderContext, "tune", "zerolatency", AV_OPT_SEARCH_CHILDREN);

	sys->codecEncoderContext->flags |= AV_CODEC_FLAG_LOOP_FILTER;

#ifdef WITH_FFMPEG_HWACCEL
	if (sys->hwctx)
	{
		av_opt_set(sys->codecEncoderContext, "preset", "veryslow", AV_OPT_SEARCH_CHILDREN);
		/* as the other GPU encoders (h264_d3d12va_hevc.c): one picture in flight and no B
		 * pictures, so every frame's access unit comes back before the next frame goes in (FFmpeg's
		 * defaults keep some: EAGAIN on the first frame); IDR pictures when asked for, not by
		 * count; VBR at the bit rate, at most twice it */
		sys->codecEncoderContext->max_b_frames = 0;
		sys->codecEncoderContext->gop_size = 16384;
		(void)av_opt_set_int(sys->codecEncoderContext->priv_data, "async_depth", 1, 0);
		if (h264->RateControlMode == H264_RATECONTROL_VBR)
		{
			(void)av_opt_set(sys->codecEncoderContext->priv_data, "rc_mode", "VBR", 0);
			sys->codecEncoderContext->rc_max_rate = 2ll * h264->BitRate;
			sys->codecEncoderContext->rc_buffer_size = (int)MIN(h264->BitRate, INT32_MAX);
		}

		sys->codecEncoderContext->pix_fmt = get_hwctx_image_format(sys, h264->log);
		/* set hw_frames_ctx for encoder's AVCodecContext */
		if (set_hw_frames_ctx(h264) < 0)
			goto EXCEPTION;
	}
	else
#endif
	{
		av_opt_set(sys->codecEncoderContext, "preset", "medium", AV_OPT_SEARCH_CHILDREN);
		sys->codecEncoderContext->pix_fmt = h264->hevc444 ? AV_PIX_FMT_YUV444P : AV_PIX_FMT_YUV420P;
	}

	if (avcodec_open2(sys->codecEncoderContext, sys->codecEncoder, nullptr) < 0)
		goto EXCEPTION;

	return TRUE;
EXCEPTION:
	libavcodec_destroy_encoder_context(h264);
	return FALSE;
}

#if defined(WITH_FFMPEG_HWACCEL)
static int hw_supports_target_format(AVBufferRef* hwframectx, enum AVPixelFormat target)
{
	WINPR_ASSERT(hwframectx);

	enum AVPixelFormat* formats = nullptr;
	int rc = av_hwframe_transfer_get_formats(hwframectx, AV_HWFRAME_TRANSFER_DIRECTION_FROM,
	                                         &formats, 0);
	if (rc == 0)
	{
		enum AVPixelFormat* it = formats;
		while ((rc == 0) && (*it != AV_PIX_FMT_NONE))
		{
			enum AVPixelFormat cur = *it++;
			if (cur == target)
				rc = 1;
		}
	}

	av_free(formats);
	return rc;
}
#endif

#if defined(WITH_FFMPEG_HWACCEL)
/* A VA-API picture is read through a mapping of the GPU surface (vaDeriveImage + vaMapBuffer):
 * uncached, write-combined memory. Plain loads read it at ~35 MB/s on an Intel HD 500 (a 1280x720
 * NV12 picture in ~37 ms, P010 in ~86 ms, more than software decoding takes), SSE4.1 streaming
 * loads (MOVNTDQA) at ~125 MB/s. So: streaming loads, and only the regions the picture updates. */
#if (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include <smmintrin.h>
#define H264_MAP_STREAM_LOADS

/* n bytes; shift: 16-bit samples, each shifted right by 6 (P010's 10 bits at the top -> at the
 * bottom, as yuv420p10) */
__attribute__((target("sse4.1"))) static void
map_copy_sse41(BYTE* WINPR_RESTRICT dst, const BYTE* WINPR_RESTRICT src, size_t n, BOOL shift)
{
	size_t i = 0;
	const size_t head = MIN(n, (16 - ((uintptr_t)src & 15)) & 15);
	for (; i < head; i += (shift ? 2 : 1))
	{
		if (shift)
		{
			UINT16 v = 0;
			memcpy(&v, &src[i], sizeof(v));
			v = (UINT16)(v >> 6);
			memcpy(&dst[i], &v, sizeof(v));
		}
		else
			dst[i] = src[i];
	}
	_mm_mfence();
	for (; i + 64 <= n; i += 64)
	{
		__m128i a = _mm_stream_load_si128((__m128i*)WINPR_CAST_CONST_PTR_AWAY(&src[i], void*));
		__m128i b = _mm_stream_load_si128((__m128i*)WINPR_CAST_CONST_PTR_AWAY(&src[i + 16], void*));
		__m128i c = _mm_stream_load_si128((__m128i*)WINPR_CAST_CONST_PTR_AWAY(&src[i + 32], void*));
		__m128i d = _mm_stream_load_si128((__m128i*)WINPR_CAST_CONST_PTR_AWAY(&src[i + 48], void*));
		if (shift)
		{
			a = _mm_srli_epi16(a, 6);
			b = _mm_srli_epi16(b, 6);
			c = _mm_srli_epi16(c, 6);
			d = _mm_srli_epi16(d, 6);
		}
		_mm_storeu_si128((__m128i*)&dst[i], a);
		_mm_storeu_si128((__m128i*)&dst[i + 16], b);
		_mm_storeu_si128((__m128i*)&dst[i + 32], c);
		_mm_storeu_si128((__m128i*)&dst[i + 48], d);
	}
	for (; i < n; i += (shift ? 2 : 1))
	{
		if (shift)
		{
			UINT16 v = 0;
			memcpy(&v, &src[i], sizeof(v));
			v = (UINT16)(v >> 6);
			memcpy(&dst[i], &v, sizeof(v));
		}
		else
			dst[i] = src[i];
	}
}
#endif

static void map_copy(BYTE* WINPR_RESTRICT dst, const BYTE* WINPR_RESTRICT src, size_t n, BOOL shift)
{
#if defined(H264_MAP_STREAM_LOADS)
	static int sse41 = -1;
	if (sse41 < 0)
		sse41 = IsProcessorFeaturePresentEx(PF_EX_SSE41) ? 1 : 0;
	if (sse41)
	{
		map_copy_sse41(dst, src, n, shift);
		return;
	}
#endif
	if (!shift)
	{
		memcpy(dst, src, n);
		return;
	}
	for (size_t i = 0; i + 1 < n; i += 2)
	{
		UINT16 v = 0;
		memcpy(&v, &src[i], sizeof(v));
		v = (UINT16)(v >> 6);
		memcpy(&dst[i], &v, sizeof(v));
	}
}

/* one region of an NV12 (bytes = 1) or P010 (bytes = 2) mapping into the planar picture, its
 * columns widened to 64 pixels and its rows to even ones (whole chroma samples, aligned loads) */
static BOOL map_copy_region(H264_CONTEXT_LIBAVCODEC* WINPR_RESTRICT sys, const AVFrame* map,
                            AVFrame* WINPR_RESTRICT out, size_t bytes, size_t left, size_t top,
                            size_t right, size_t bottom)
{
	const size_t width = (size_t)out->width;
	const size_t height = (size_t)out->height;
	const size_t x0 = left & ~(size_t)63;
	const size_t x1 = MIN(width, (right + 63) & ~(size_t)63);
	const size_t y0 = top & ~(size_t)1;
	const size_t y1 = MIN(height, (bottom + 1) & ~(size_t)1);
	if ((x0 >= x1) || (y0 >= y1))
		return TRUE;
	const BOOL shift = (bytes == 2);

	for (size_t y = y0; y < y1; y++)
		map_copy(&out->data[0][y * (size_t)out->linesize[0] + x0 * bytes],
		         &map->data[0][y * (size_t)map->linesize[0] + x0 * bytes], (x1 - x0) * bytes,
		         shift);

	/* chroma: x0..x1 luma columns are (x1 - x0) / 2 Cb,Cr pairs, the same bytes in the row */
	const size_t rowBytes = (x1 - x0) * bytes;
	if (sys->mapRowSize < rowBytes)
	{
		BYTE* row = realloc(sys->mapRow, rowBytes);
		if (!row)
			return FALSE;
		sys->mapRow = row;
		sys->mapRowSize = rowBytes;
	}
	const size_t pairs = (x1 - x0) / 2;
	const size_t cx = x0 / 2;
	for (size_t y = y0 / 2; y < (y1 + 1) / 2; y++)
	{
		map_copy(sys->mapRow, &map->data[1][y * (size_t)map->linesize[1] + x0 * bytes], rowBytes,
		         shift);
		BYTE* u = &out->data[1][y * (size_t)out->linesize[1] + cx * bytes];
		BYTE* v = &out->data[2][y * (size_t)out->linesize[2] + cx * bytes];
		if (bytes == 1)
		{
			for (size_t i = 0; i < pairs; i++)
			{
				u[i] = sys->mapRow[2 * i];
				v[i] = sys->mapRow[2 * i + 1];
			}
		}
		else
		{
			for (size_t i = 0; i < pairs; i++)
			{
				memcpy(&u[2 * i], &sys->mapRow[4 * i], 2);
				memcpy(&v[2 * i], &sys->mapRow[4 * i + 2], 2);
			}
		}
	}
	return TRUE;
}

/* The VA-API picture into sys->videoFrame (yuv420p or yuv420p10), read from the surface's mapping
 * only where h264->decodeRects say the picture changed (all of it without them): the rest of
 * videoFrame keeps the previous pictures, and nothing reads it (the conversion to RGB is of the
 * same regions). 1: done, 0: not for this picture (the transfer of the whole frame takes it),
 * < 0: an error. */
static int libavcodec_map_regions(H264_CONTEXT* WINPR_RESTRICT h264,
                                  H264_CONTEXT_LIBAVCODEC* WINPR_RESTRICT sys)
{
	AVFrame* hw = sys->hwVideoFrame;
	if (sys->mapFailed || h264->hevc444 || (hw->format != AV_PIX_FMT_VAAPI) || !hw->hw_frames_ctx)
		return 0;
	const AVHWFramesContext* fc = (const AVHWFramesContext*)hw->hw_frames_ctx->data;
	enum AVPixelFormat outFormat = AV_PIX_FMT_NONE;
	size_t bytes = 0;
	switch (fc->sw_format)
	{
		case AV_PIX_FMT_NV12:
			outFormat = AV_PIX_FMT_YUV420P;
			bytes = 1;
			break;
		case AV_PIX_FMT_P010:
			outFormat = AV_PIX_FMT_YUV420P10;
			bytes = 2;
			break;
		default:
			return 0;
	}

	AVFrame* out = sys->videoFrame;
	if (!out->buf[0] || (out->data[0] != sys->mapPlane) || (sys->mapFormat != outFormat) ||
	    (sys->mapWidth != hw->width) || (sys->mapHeight != hw->height))
	{
		/* new buffers: only the regions of the pictures from now on are written (and read) */
		av_frame_unref(out);
		out->format = outFormat;
		out->width = hw->width;
		out->height = hw->height;
		int rc = av_frame_get_buffer(out, 64);
		if (rc < 0)
			return rc;
		sys->mapFormat = outFormat;
		sys->mapWidth = hw->width;
		sys->mapHeight = hw->height;
		sys->mapPlane = out->data[0];
	}
	out->format = outFormat;

	AVFrame* map = av_frame_alloc();
	if (!map)
		return AVERROR(ENOMEM);
	map->format = fc->sw_format;
	/* DIRECT: the surface's own memory (vaDeriveImage). A read without it is a vaGetImage copy of
	 * the whole surface, as slow as the transfer whatever is read of it afterwards */
	int rc = av_hwframe_map(map, hw, AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT);
	if (rc < 0)
	{
		/* this driver cannot map its surfaces directly: the whole-frame transfer from now on, into
		 * its own buffers */
		WLog_Print(h264->log, WLOG_WARN,
		           "VA-API pictures cannot be mapped directly (%s): the whole picture is copied",
		           av_err2str(rc));
		av_frame_free(&map);
		av_frame_unref(out);
		sys->mapFailed = TRUE;
		sys->mapPlane = nullptr;
		return 0;
	}

	BOOL ok = TRUE;
	if (h264->decodeRects)
	{
		for (UINT32 x = 0; ok && (x < h264->numDecodeRects); x++)
		{
			const RECTANGLE_16* r = &h264->decodeRects[x];
			ok = map_copy_region(sys, map, out, bytes, r->left, r->top, r->right, r->bottom);
		}
	}
	else
		ok = map_copy_region(sys, map, out, bytes, 0, 0, (size_t)out->width, (size_t)out->height);
	av_frame_free(&map);
	return ok ? 1 : AVERROR(ENOMEM);
}
#endif

#if defined(H264_WITH_GPU_PICTURE)
struct S_FREERDP_GPU_PICTURE
{
	AVFrame* frame; /* a reference to the decoder's VA-API frame: its surface stays out of the pool */
	FREERDP_GPU_PICTURE_INFO info;
};

void freerdp_gpu_picture_free(FREERDP_GPU_PICTURE* picture)
{
	if (!picture)
		return;
	av_frame_free(&picture->frame);
	free(picture);
}

BOOL freerdp_gpu_picture_get_info(const FREERDP_GPU_PICTURE* picture,
                                  FREERDP_GPU_PICTURE_INFO* info)
{
	if (!picture || !info)
		return FALSE;
	*info = picture->info;
	return TRUE;
}

BOOL freerdp_gpu_picture_export(const FREERDP_GPU_PICTURE* picture, FREERDP_GPU_PLANE planes[2])
{
	if (!picture || !planes || !picture->frame || !picture->frame->hw_frames_ctx)
		return FALSE;
	if (!av1_va_load() || !av1_va.vaExportSurfaceHandle)
		return FALSE;
	const AVHWFramesContext* fc = (const AVHWFramesContext*)picture->frame->hw_frames_ctx->data;
	const AVVAAPIDeviceContext* dev = (const AVVAAPIDeviceContext*)fc->device_ctx->hwctx;

	/* one layer per plane, each with its own fourcc (R8 + GR88, R16 + GR1616) */
	VADRMPRIMESurfaceDescriptor d = WINPR_C_ARRAY_INIT;
	const VAStatus st = av1_va.vaExportSurfaceHandle(
	    dev->display, picture->info.surface, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
	    VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, &d);
	if (st != VA_STATUS_SUCCESS)
		return FALSE;

	BOOL ok = (d.num_layers == 2) && (d.num_objects >= 1) && (d.num_objects <= 4);
	UINT32 dups = 0; /* planes given an fd of their own */
	for (UINT32 l = 0; ok && (l < 2); l++)
	{
		const uint32_t obj = d.layers[l].object_index[0];
		ok = (d.layers[l].num_planes == 1) && (obj < d.num_objects);
		if (!ok)
			break;
		FREERDP_GPU_PLANE* p = &planes[l];
		/* each plane its own fd, whether or not the driver gave one object for both */
		p->fd = dup(d.objects[obj].fd);
		ok = (p->fd >= 0);
		if (!ok)
			break;
		dups++;
		p->drmFormat = d.layers[l].drm_format;
		p->width = l ? (picture->info.width + 1) / 2 : picture->info.width;
		p->height = l ? (picture->info.height + 1) / 2 : picture->info.height;
		p->offset = d.layers[l].offset[0];
		p->pitch = d.layers[l].pitch[0];
		p->modifier = d.objects[obj].drm_format_modifier;
	}
	if (!ok)
	{
		for (UINT32 l = 0; l < dups; l++)
		{
			close(planes[l].fd);
			planes[l].fd = -1;
		}
	}
	for (UINT32 o = 0; o < d.num_objects; o++)
		close(d.objects[o].fd);
	return ok;
}

BOOL freerdp_gpu_picture_to_rgb(const FREERDP_GPU_PICTURE* picture, const RECTANGLE_16* rects,
                                UINT32 numRects, BYTE* dst, UINT32 dstFormat, UINT32 dstStride)
{
	if (!picture || !picture->frame || !dst || (!rects && numRects))
		return FALSE;
	const RECTANGLE_16 all = { 0, 0, (UINT16)MIN(UINT16_MAX, picture->info.width),
		                       (UINT16)MIN(UINT16_MAX, picture->info.height) };
	if (numRects == 0)
	{
		rects = &all;
		numRects = 1;
	}
	for (UINT32 i = 0; i < numRects; i++)
	{
		if ((rects[i].right > all.right) || (rects[i].bottom > all.bottom))
			return FALSE;
	}

	const BOOL ten = (picture->info.bitDepth > 8);
	const AVHWFramesContext* fc = (const AVHWFramesContext*)picture->frame->hw_frames_ctx->data;
	AVFrame* map = av_frame_alloc();
	AVFrame* out = av_frame_alloc();
	/* the read of the regions as the decoder's step 1 does (map_copy_region), its row buffer */
	H264_CONTEXT_LIBAVCODEC scratch = WINPR_C_ARRAY_INIT;
	YUV_CONTEXT* yuv = nullptr;
	BOOL ok = FALSE;
	if (!map || !out)
		goto out;
	map->format = fc->sw_format;
	if (av_hwframe_map(map, picture->frame, AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT) < 0)
	{
		av_frame_unref(map);
		map->format = fc->sw_format;
		if (av_hwframe_map(map, picture->frame, AV_HWFRAME_MAP_READ) < 0)
			goto out;
	}
	out->format = ten ? AV_PIX_FMT_YUV420P10 : AV_PIX_FMT_YUV420P;
	out->width = picture->frame->width;
	out->height = picture->frame->height;
	if (av_frame_get_buffer(out, 64) < 0)
		goto out;
	for (UINT32 i = 0; i < numRects; i++)
	{
		if (!map_copy_region(&scratch, map, out, ten ? 2 : 1, rects[i].left, rects[i].top,
		                     rects[i].right, rects[i].bottom))
			goto out;
	}

	{
		const BYTE* planes[3] = { out->data[0], out->data[1], out->data[2] };
		const UINT32 strides[3] = { (UINT32)out->linesize[0], (UINT32)out->linesize[1],
			                        (UINT32)out->linesize[2] };
		if (ten)
		{
			/* yuv16_planes_decode (h264.c) */
			primitives_t* prims = primitives_get();
			if (!prims || !prims->I420P16ToRGB_8u)
				goto out;
			for (UINT32 i = 0; i < numRects; i++)
			{
				if (prims->I420P16ToRGB_8u(planes, strides, picture->info.bitDepth, dst, dstStride,
				                           dstFormat, &rects[i]) != PRIMITIVES_SUCCESS)
					goto out;
			}
		}
		else
		{
			yuv = yuv_context_new(FALSE, 0);
			if (!yuv || !yuv_context_reset(yuv, (UINT32)out->width, (UINT32)out->height))
				goto out;
			if (!yuv420_context_decode(yuv, planes, strides, (UINT32)out->height, dstFormat, dst,
			                           dstStride, rects, numRects))
				goto out;
		}
	}
	ok = TRUE;
out:
	yuv_context_free(yuv);
	free(scratch.mapRow);
	av_frame_free(&out);
	av_frame_free(&map);
	return ok;
}

static BOOL probe_usable(VADisplay dpy)
{
	return dpy != nullptr;
}

BOOL freerdp_gpu_picture_probe(char* why, size_t size)
{
	char none[8] = WINPR_C_ARRAY_INIT;
	if (!why || (size == 0))
	{
		why = none;
		size = sizeof(none);
	}
	if (!av1_va_load())
	{
		(void)_snprintf(why, size, "no libva");
		return FALSE;
	}
	if (!av1_va.vaExportSurfaceHandle)
	{
		(void)_snprintf(why, size, "libva has no vaExportSurfaceHandle (libva < 2.1)");
		return FALSE;
	}
	wLog* log = WLog_Get(FREERDP_TAG("codec"));
	for (int n = 0; n < AV1_VA_RENDER_COUNT; n++)
	{
		int fd = -1;
		VADisplay dpy = nullptr;
		char name[256] = WINPR_C_ARRAY_INIT;
		if (!av1_va_open(log, AV1_VA_RENDER_FIRST + n, probe_usable, &fd, &dpy, name,
		                 sizeof(name)))
			continue;
		VASurfaceID surface = VA_INVALID_SURFACE;
		VASurfaceAttrib attr = { .type = VASurfaceAttribPixelFormat,
			                     .flags = VA_SURFACE_ATTRIB_SETTABLE,
			                     .value = { .type = VAGenericValueTypeInteger,
			                                .value = { .i = VA_FOURCC_NV12 } } };
		VAStatus st =
		    av1_va.vaCreateSurfaces(dpy, VA_RT_FORMAT_YUV420, 64, 64, &surface, 1, &attr, 1);
		BOOL ok = FALSE;
		if (st == VA_STATUS_SUCCESS)
		{
			VADRMPRIMESurfaceDescriptor d = WINPR_C_ARRAY_INIT;
			st = av1_va.vaExportSurfaceHandle(
			    dpy, surface, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
			    VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, &d);
			ok = (st == VA_STATUS_SUCCESS) && (d.num_layers == 2);
			if (st == VA_STATUS_SUCCESS)
			{
				for (UINT32 o = 0; o < d.num_objects; o++)
					close(d.objects[o].fd);
			}
			if (ok)
				(void)_snprintf(why, size,
				                "%s exports NV12 surfaces as 2 layers, modifier 0x%016" PRIx64, name,
				                (UINT64)d.objects[0].drm_format_modifier);
			else
				(void)_snprintf(why, size, "%s does not export an NV12 surface (%s)", name,
				                av1_va.vaErrorStr(st));
			(void)av1_va.vaDestroySurfaces(dpy, &surface, 1);
		}
		else
			(void)_snprintf(why, size, "%s cannot make an NV12 surface (%s)", name,
			                av1_va.vaErrorStr(st));
		av1_va_close(fd, dpy);
		if (ok)
			return TRUE;
	}
	if (!why[0] || (why == none))
		(void)_snprintf(why, size, "no VA-API render node");
	return FALSE;
}

/* The picture in hwVideoFrame stays on the GPU (h264->gpuPicture) when it can: VA-API, 4:2:0, 8
 * or 10 bits. @return TRUE when it does */
static BOOL libavcodec_keep_gpu_picture(H264_CONTEXT* WINPR_RESTRICT h264,
                                        H264_CONTEXT_LIBAVCODEC* WINPR_RESTRICT sys)
{
	static UINT64 pools = 0; /* the pool numbers of the process */
	const AVFrame* hw = sys->hwVideoFrame;
	const char* why = nullptr;
	if ((h264->gpuPictureMode == H264_GPU_PICTURE_OFF) || sys->gpuDeclined)
		return FALSE;
	if (h264->hevc444)
		why = "HEVC 4:4:4";
	else if ((hw->format != AV_PIX_FMT_VAAPI) || !hw->hw_frames_ctx)
		why = "the picture is not a VA-API surface";
	else
	{
		const AVHWFramesContext* fc = (const AVHWFramesContext*)hw->hw_frames_ctx->data;
		if ((fc->sw_format != AV_PIX_FMT_NV12) && (fc->sw_format != AV_PIX_FMT_P010))
			why = "the surfaces are neither NV12 nor P010";
		else if (!av1_va_load() || !av1_va.vaExportSurfaceHandle)
			why = "libva cannot export surfaces (vaExportSurfaceHandle)";
	}
	if (why)
	{
		sys->gpuDeclined = TRUE;
		WLog_Print(h264->log, WLOG_WARN, "the pictures are read back from the GPU: %s", why);
		return FALSE;
	}

	const AVHWFramesContext* fc = (const AVHWFramesContext*)hw->hw_frames_ctx->data;
	if (!sys->gpuPoolRef || (sys->gpuPoolRef->data != hw->hw_frames_ctx->data))
	{
		av_buffer_unref(&sys->gpuPoolRef);
		sys->gpuPoolRef = av_buffer_ref(hw->hw_frames_ctx);
		if (!sys->gpuPoolRef)
			return FALSE;
		sys->gpuPool = __atomic_add_fetch(&pools, 1, __ATOMIC_RELAXED);
		WLog_Print(h264->log, WLOG_DEBUG,
		           "GPU pictures: surface pool %" PRIu64 ", %dx%d %s, %d surfaces", sys->gpuPool,
		           fc->width, fc->height, av_get_pix_fmt_name(fc->sw_format), fc->initial_pool_size);
	}

	FREERDP_GPU_PICTURE* picture = calloc(1, sizeof(*picture));
	if (!picture)
		return FALSE;
	picture->frame = av_frame_clone(hw);
	if (!picture->frame)
	{
		free(picture);
		return FALSE;
	}
	picture->info.pool = sys->gpuPool;
	picture->info.surface = (UINT32)(uintptr_t)hw->data[3];
	picture->info.width = (UINT32)hw->width;
	picture->info.height = (UINT32)hw->height;
	picture->info.bitDepth = (fc->sw_format == AV_PIX_FMT_P010) ? 10 : 8;
	freerdp_gpu_picture_free(h264->gpuPicture);
	h264->gpuPicture = picture;
	return TRUE;
}
#endif

static int libavcodec_decompress(H264_CONTEXT* WINPR_RESTRICT h264,
                                 const BYTE* WINPR_RESTRICT pSrcData, UINT32 SrcSize)
{
	union
	{
		const BYTE* cpv;
		BYTE* pv;
	} cnv;
	int rc = -1;
	int status = 0;
	int gotFrame = 0;
	AVPacket* packet = nullptr;

	WINPR_ASSERT(h264);
	WINPR_ASSERT(pSrcData || (SrcSize == 0));

	H264_CONTEXT_LIBAVCODEC* sys = (H264_CONTEXT_LIBAVCODEC*)h264->pSystemData;
	BYTE** pYUVData = h264->pYUVData;
	UINT32* iStride = h264->iStride;

	WINPR_ASSERT(sys);

#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 133, 100)
	packet = &sys->bufferpacket;
	WINPR_ASSERT(packet);
	av_init_packet(packet);
#else
	packet = av_packet_alloc();
#endif
	if (!packet)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to allocate AVPacket");
		goto fail;
	}

	cnv.cpv = pSrcData;
	packet->data = cnv.pv;
	packet->size = (int)MIN(SrcSize, INT32_MAX);

	WINPR_ASSERT(sys->codecDecoderContext);
	/* avcodec_decode_video2 is deprecated with libavcodec 57.48.101 */
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(57, 48, 101)
	status = avcodec_send_packet(sys->codecDecoderContext, packet);

	if (status < 0)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to decode video frame (status=%d)", status);
		goto fail;
	}

	sys->videoFrame->format = h264->hevc444 ? AV_PIX_FMT_YUV444P : AV_PIX_FMT_YUV420P;

#if defined(WITH_FFMPEG_HWACCEL)
	status = avcodec_receive_frame(sys->codecDecoderContext, (sys->useHwDecoder && sys->hwctx)
	                                                             ? sys->hwVideoFrame
	                                                             : sys->videoFrame);
#else
	status = avcodec_receive_frame(sys->codecDecoderContext, sys->videoFrame);
#endif
	if (status == AVERROR(EAGAIN))
	{
		rc = 0;
		goto fail;
	}

	if (status == 0)
		gotFrame = 1;
#else
#if defined(WITH_FFMPEG_HWACCEL)
	status =
	    avcodec_decode_video2(sys->codecDecoderContext,
	                          sys->hwctx ? sys->hwVideoFrame : sys->videoFrame, &gotFrame, packet);
#else
	status = avcodec_decode_video2(sys->codecDecoderContext, sys->videoFrame, &gotFrame, packet);
#endif
#endif
	if (status < 0)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to decode video frame (status=%d)", status);
		goto fail;
	}

#if defined(WITH_FFMPEG_HWACCEL)

	/* the picture is in hwVideoFrame only while this context decodes on the GPU (receive_frame
	 * above): libavcodec_software_from_now() may have ended that */
	if (sys->useHwDecoder && sys->hwctx)
	{
		AVFrame* target = sys->videoFrame;
		const AVPixFmtDescriptor* sw = av_pix_fmt_desc_get(sys->codecDecoderContext->sw_pix_fmt);
		if (sw && (sw->comp[0].depth > 8))
			sys->videoFrame->format = h264->hevc444 ? AV_PIX_FMT_YUV444P10 : AV_PIX_FMT_YUV420P10;
#if defined(H264_WITH_GPU_PICTURE)
		/* kept on the GPU only: nothing is read back, pYUVData keeps the last picture read */
		if (libavcodec_keep_gpu_picture(h264, sys) &&
		    (h264->gpuPictureMode == H264_GPU_PICTURE_ONLY))
		{
			h264->decoderHardware = FREERDP_DECODE_HARDWARE_YES;
			h264->yuv444 = FALSE;
			h264->bitDepth = h264->gpuPicture->info.bitDepth;
			/* the picture's size, as a read-back picture gives it: the regions are checked
			 * against it (h264.c, a picture smaller than the surface), 0x0 refused every one */
			h264->YUVWidth = WINPR_ASSERTING_INT_CAST(UINT32, sys->hwVideoFrame->width);
			h264->YUVHeight = WINPR_ASSERTING_INT_CAST(UINT32, sys->hwVideoFrame->height);
			rc = 1;
			goto fail;
		}
#endif
		const int mapped = libavcodec_map_regions(h264, sys);
		if (mapped < 0)
		{
			WLog_Print(h264->log, WLOG_ERROR, "Failed to read the video frame (status=%d) (%s)",
			           mapped, av_err2str(mapped));
			goto fail;
		}
		if (mapped > 0)
		{
			h264->decoderHardware = FREERDP_DECODE_HARDWARE_YES;
			gotFrame = 1;
		}
		else
		{
			if (sys->hwFrameSupportsNativeFormat < 0)
			{
				const int res = hw_supports_target_format(sys->codecDecoderContext->hw_frames_ctx,
				                                          sys->videoFrame->format);
				if (res < 0)
					status = res;
				else
				{
					sys->hwFrameSupportsNativeFormat = res;
					const char* msg = "hardware supported copy";
					if (res == 0)
						msg = "swscale format conversion";
					WLog_Print(h264->log, WLOG_DEBUG, "formats: { src:%s, dst:%s } using %s",
					           av_format_str(sys->hwVideoFrame->format),
					           av_format_str(sys->videoFrame->format), msg);
				}
			}

			if (sys->hwFrameSupportsNativeFormat == 0)
				target = sys->cpuVideoFrame;

			/* the proof: this picture is a surface of the device (AV_PIX_FMT_VAAPI, CUDA, D3D11),
			 * not a frame FFmpeg decoded on the CPU */
			h264->decoderHardware = (sys->hwVideoFrame->format == sys->hw_pix_fmt)
			                            ? FREERDP_DECODE_HARDWARE_YES
			                            : FREERDP_DECODE_HARDWARE_NO;

			if (sys->hwFrameSupportsNativeFormat >= 0)
			{
				if (sys->hwVideoFrame->format == sys->hw_pix_fmt)
				{
					target->width = sys->hwVideoFrame->width;
					target->height = sys->hwVideoFrame->height;
					status = av_hwframe_transfer_data(target, sys->hwVideoFrame, 0);
				}
				else
					status = av_frame_copy(target, sys->hwVideoFrame);
			}

			gotFrame = (status == 0);

			if (status < 0)
			{
				WLog_Print(h264->log, WLOG_ERROR, "Failed to transfer video frame (status=%d) (%s)",
				           status, av_err2str(status));
				goto fail;
			}

			if (gotFrame && (target != sys->videoFrame))
			{
				if (!sys->swsctx)
				{
					sys->swsctx =
					    sws_getContext(target->width, target->height, target->format, target->width,
					                   target->height, sys->videoFrame->format, SWS_BILINEAR,
					                   nullptr, nullptr, nullptr);
					if (!sys->swsctx)
						goto fail;
				}

#if LIBSWSCALE_VERSION_INT >= AV_VERSION_INT(6, 4, 100)
				status = sws_scale_frame(sys->swsctx, sys->videoFrame, target);
#else
#error "Need SWScale >= 6.4.100"
#endif

				if (status < 0)
				{
					WLog_Print(h264->log, WLOG_ERROR,
					           "Failed to convert video frame (status=%d) (%s)", status,
					           av_err2str(status));
					goto fail;
				}
			}
		}
	}

#endif

	if (gotFrame)
	{
		WINPR_ASSERT(sys->videoFrame);

		/* HEVC 4:4:4 from RDP servers is YCbCr, but its VUI may say RGB (matrix 0): libavcodec
		 * then reports GBRP. The planes are in coding order (Y, Cb, Cr) either way.
		 * 10-bit (HEVC Main 10, RExt 4:4:4 10) comes as 16-bit words. */
		h264->bitDepth = 8;
		switch (sys->videoFrame->format)
		{
			case AV_PIX_FMT_YUV444P:
			case AV_PIX_FMT_YUVJ444P:
			case AV_PIX_FMT_GBRP:
				h264->yuv444 = TRUE;
				break;
			case AV_PIX_FMT_YUV420P:
			case AV_PIX_FMT_YUVJ420P:
				h264->yuv444 = FALSE;
				break;
			case AV_PIX_FMT_YUV420P10:
				h264->yuv444 = FALSE;
				h264->bitDepth = 10;
				break;
			case AV_PIX_FMT_YUV444P10:
			case AV_PIX_FMT_GBRP10:
				h264->yuv444 = TRUE;
				h264->bitDepth = 10;
				break;
			default:
				/* The bitstream selects the format. Only planar 4:2:0 and 4:4:4 of 8 and 10 bits
				 * can be converted, anything else (e.g. monochrome, which has no chroma planes)
				 * must not be passed on. */
				WLog_Print(h264->log, WLOG_ERROR, "Unsupported decoder pixel format %d",
				           sys->videoFrame->format);
				goto fail;
		}

		pYUVData[0] = sys->videoFrame->data[0];
		pYUVData[1] = sys->videoFrame->data[1];
		pYUVData[2] = sys->videoFrame->data[2];
		iStride[0] = (UINT32)MAX(0, sys->videoFrame->linesize[0]);
		iStride[1] = (UINT32)MAX(0, sys->videoFrame->linesize[1]);
		iStride[2] = (UINT32)MAX(0, sys->videoFrame->linesize[2]);

		h264->YUVWidth = WINPR_ASSERTING_INT_CAST(UINT32, sys->videoFrame->width);
		h264->YUVHeight = WINPR_ASSERTING_INT_CAST(UINT32, sys->videoFrame->height);
		rc = 1;
	}
	else
		rc = -2;

fail:
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 133, 100)
	av_packet_unref(packet);
#else
	av_packet_free(&packet);
#endif

	return rc;
}

static int libavcodec_compress(H264_CONTEXT* WINPR_RESTRICT h264,
                               const BYTE** WINPR_RESTRICT pSrcYuv,
                               const UINT32* WINPR_RESTRICT pStride,
                               BYTE** WINPR_RESTRICT ppDstData, UINT32* WINPR_RESTRICT pDstSize)
{
	union
	{
		const BYTE* cpv;
		uint8_t* pv;
	} cnv;
	int rc = -1;
	int status = 0;
	int gotFrame = 0;

	WINPR_ASSERT(h264);

	H264_CONTEXT_LIBAVCODEC* sys = (H264_CONTEXT_LIBAVCODEC*)h264->pSystemData;
	WINPR_ASSERT(sys);

	if (!libavcodec_create_encoder_context(h264))
		return -1;

#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 133, 100)
	sys->packet = &sys->bufferpacket;
	av_packet_unref(sys->packet);
	av_init_packet(sys->packet);
#else
	av_packet_free(&sys->packet);
	sys->packet = av_packet_alloc();
#endif
	if (!sys->packet)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to allocate AVPacket");
		goto fail;
	}

	WINPR_ASSERT(sys->packet);
	sys->packet->data = nullptr;
	sys->packet->size = 0;

	WINPR_ASSERT(sys->videoFrame);
	WINPR_ASSERT(sys->codecEncoderContext);
	if (h264->hevc444)
		sys->videoFrame->format = AV_PIX_FMT_YUV444P;
	else
		sys->videoFrame->format = AV_PIX_FMT_YUV420P;

	sys->videoFrame->width = sys->codecEncoderContext->width;
	sys->videoFrame->height = sys->codecEncoderContext->height;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(52, 48, 100)
	sys->videoFrame->colorspace = AVCOL_SPC_BT709;
#endif
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(52, 92, 100)
	sys->videoFrame->chroma_location = AVCHROMA_LOC_LEFT;
#endif
	cnv.cpv = pSrcYuv[0];
	sys->videoFrame->data[0] = cnv.pv;

	cnv.cpv = pSrcYuv[1];
	sys->videoFrame->data[1] = cnv.pv;

	cnv.cpv = pSrcYuv[2];
	sys->videoFrame->data[2] = cnv.pv;

	sys->videoFrame->linesize[0] = (int)pStride[0];
	sys->videoFrame->linesize[1] = (int)pStride[1];
	sys->videoFrame->linesize[2] = (int)pStride[2];
	sys->videoFrame->pts++;

#ifdef WITH_FFMPEG_HWACCEL
	if (sys->useHwEncoder && sys->hwctx)
	{
		av_frame_unref(sys->hwVideoFrame);
		if ((status = av_hwframe_get_buffer(sys->codecEncoderContext->hw_frames_ctx,
		                                    sys->hwVideoFrame, 0)) < 0 ||
		    !sys->hwVideoFrame->hw_frames_ctx)
		{
			WLog_Print(h264->log, WLOG_ERROR, "av_hwframe_get_buffer failed (%s [%d])",
			           av_err2str(status), status);
			goto fail;
		}
		/* the frames are NV12 (set_hw_frames_ctx): U and V interleaved here, the planes are I420
		 * (relabelling the I420 frame NV12, as before, gave the GPU garbage chroma) */
		const int w = sys->codecEncoderContext->width;
		const int h = sys->codecEncoderContext->height;
		if (!sys->nv12Frame || (sys->nv12Frame->width != w) || (sys->nv12Frame->height != h))
		{
			av_frame_free(&sys->nv12Frame);
			sys->nv12Frame = av_frame_alloc();
			if (!sys->nv12Frame)
				goto fail;
			sys->nv12Frame->format = AV_PIX_FMT_NV12;
			sys->nv12Frame->width = w;
			sys->nv12Frame->height = h;
			if ((status = av_frame_get_buffer(sys->nv12Frame, 0)) < 0)
				goto fail;
		}
		if ((status = av_frame_make_writable(sys->nv12Frame)) < 0)
			goto fail;
		for (int y = 0; y < h; y++)
			memcpy(sys->nv12Frame->data[0] + 1ll * y * sys->nv12Frame->linesize[0],
			       pSrcYuv[0] + 1ll * y * pStride[0], (size_t)w);
		for (int y = 0; y < h / 2; y++)
		{
			const BYTE* u = pSrcYuv[1] + 1ll * y * pStride[1];
			const BYTE* v = pSrcYuv[2] + 1ll * y * pStride[2];
			BYTE* uv = sys->nv12Frame->data[1] + 1ll * y * sys->nv12Frame->linesize[1];
			for (int x = 0; x < w / 2; x++)
			{
				uv[2 * x] = u[x];
				uv[2 * x + 1] = v[x];
			}
		}
		sys->nv12Frame->pts = sys->videoFrame->pts;
		if ((status = av_hwframe_transfer_data(sys->hwVideoFrame, sys->nv12Frame, 0)) < 0)
		{
			WLog_Print(h264->log, WLOG_ERROR, "av_hwframe_transfer_data failed (%s [%d])",
			           av_err2str(status), status);
			goto fail;
		}
		/* its pts and picture type (a key picture asked for) go with it */
		if ((status = av_frame_copy_props(sys->hwVideoFrame, sys->videoFrame)) < 0)
			goto fail;
	}
#endif

	/* avcodec_encode_video2 is deprecated with libavcodec 57.48.101 */
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(57, 48, 101)
#ifdef WITH_FFMPEG_HWACCEL
	status = avcodec_send_frame(sys->codecEncoderContext,
	                            sys->hwctx ? sys->hwVideoFrame : sys->videoFrame);
#else
	status = avcodec_send_frame(sys->codecEncoderContext, sys->videoFrame);
#endif

	if (status < 0)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to encode video frame (%s [%d])",
		           av_err2str(status), status);
		goto fail;
	}

	status = avcodec_receive_packet(sys->codecEncoderContext, sys->packet);

	if (status < 0)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to encode video frame (%s [%d])",
		           av_err2str(status), status);
		goto fail;
	}

	gotFrame = (status == 0);
#elif LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(54, 59, 100)

	do
	{
		status = avcodec_encode_video2(sys->codecEncoderContext, sys->packet, sys->videoFrame,
		                               &gotFrame);
	} while ((status >= 0) && (gotFrame == 0));

#else
	sys->packet->size =
	    avpicture_get_size(sys->codecDecoderContext->pix_fmt, sys->codecDecoderContext->width,
	                       sys->codecDecoderContext->height);
	sys->packet->data = av_malloc(sys->packet->size);

	if (!sys->packet->data)
		status = -1;
	else
	{
		status = avcodec_encode_video(sys->codecDecoderContext, sys->packet->data,
		                              sys->packet->size, sys->videoFrame);
	}

#endif

	if (status < 0)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to encode video frame (%s [%d])",
		           av_err2str(status), status);
		goto fail;
	}

	WINPR_ASSERT(sys->packet);
	*ppDstData = sys->packet->data;
	*pDstSize = (UINT32)MAX(0, sys->packet->size);

	if (!gotFrame)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Did not get frame! (%s [%d])", av_err2str(status),
		           status);
		rc = -2;
	}
	else
		rc = 1;
fail:
	return rc;
}

static void libavcodec_uninit(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);

	H264_CONTEXT_LIBAVCODEC* sys = (H264_CONTEXT_LIBAVCODEC*)h264->pSystemData;

	if (!sys)
		return;

	if (sys->packet)
	{
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 133, 100)
		av_packet_unref(sys->packet);
#else
		av_packet_free(&sys->packet);
#endif
	}

	if (sys->videoFrame)
	{
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(55, 18, 102)
		av_frame_free(&sys->videoFrame);
#else
		av_free(sys->videoFrame);
#endif
	}

#if defined(WITH_FFMPEG_HWACCEL)
	if (sys->hwVideoFrame)
	{
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(55, 18, 102)
		av_frame_free(&sys->hwVideoFrame);
		av_frame_free(&sys->nv12Frame);
#else
		av_free(sys->hwVideoFrame);
		sys->hwVideoFrame = nullptr;
#endif
	}

	free(sys->mapRow);
#if defined(H264_WITH_GPU_PICTURE)
	av_buffer_unref(&sys->gpuPoolRef);
#endif
	if (sys->cpuVideoFrame)
	{
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(55, 18, 102)
		av_frame_free(&sys->cpuVideoFrame);
#else
		av_free(sys->cpuVideoFrame);
#endif
	}

	if (sys->hwctx)
		av_buffer_unref(&sys->hwctx);
	sws_freeContext(sys->swsctx);

#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(57, 80, 100)

	if (sys->hw_frames_ctx)
		av_buffer_unref(&sys->hw_frames_ctx);

#endif

#endif

	if (sys->codecParser)
		av_parser_close(sys->codecParser);

	if (sys->codecDecoderContext)
	{
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(55, 69, 100)
		avcodec_free_context(&sys->codecDecoderContext);
#else
		avcodec_close(sys->codecDecoderContext);
		av_free(sys->codecDecoderContext);
#endif
	}

	libavcodec_destroy_encoder_context(h264);
#if defined(WITH_FFMPEG_HWACCEL)
	free(sys->device);
#endif
	free(sys);
	h264->pSystemData = nullptr;
}

#if defined(WITH_FFMPEG_HWACCEL)
static BOOL hwctx_supports_dimensions(H264_CONTEXT_LIBAVCODEC* sys, int width, int height)
{
	WINPR_ASSERT(sys);

	AVHWFramesConstraints* constraints = av_hwdevice_get_hwframe_constraints(sys->hwctx, nullptr);
	if (!constraints)
		return TRUE;

	const BOOL supported = (width >= constraints->min_width) &&
	                       (height >= constraints->min_height) &&
	                       ((constraints->max_width == 0) || (width <= constraints->max_width)) &&
	                       ((constraints->max_height == 0) || (height <= constraints->max_height));
	av_hwframe_constraints_free(&constraints);
	return supported;
}

WINPR_ATTR_NODISCARD
static const char* vaapi_vendor(H264_CONTEXT_LIBAVCODEC* sys)
{
	WINPR_ASSERT(sys);

	const char* vendor = "UNKNOWN";
#if defined(WITH_FFMPEG_VAAPI_PROBE)
	if (!sys->hwctx || (sys->type != AV_HWDEVICE_TYPE_VAAPI) || !av1_va_load())
		return vendor;

	const AVHWDeviceContext* devctx = (const AVHWDeviceContext*)sys->hwctx->data;
	if (!devctx)
		return vendor;

	const AVVAAPIDeviceContext* ctx = devctx->hwctx;
	if (!ctx)
		return vendor;

	const char* vavendor = av1_va.vaQueryVendorString(ctx->display);
	if (vavendor)
		return vavendor;
#endif
	return vendor;
}
#endif
#if defined(WITH_FFMPEG_HWACCEL)
/* FFmpeg's software format among the ones it offers: the one that is no hardware surface (the
 * list may hold several of those, e.g. d3d11va_vld and d3d11) */
static enum AVPixelFormat software_format(const enum AVPixelFormat* fmts)
{
	for (const enum AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; p++)
	{
		const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(*p);
		if (d && ((d->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0))
			return *p;
	}
	return AV_PIX_FMT_NONE;
}

/* This context decodes in software from now on, the chroma and depth unchanged (never another
 * form than the stream's): the GPU's decoder does not take this stream, which FFmpeg tells only
 * once it has parsed it. Said in the log; the first picture proves it ran in software
 * (decode_order.c). */
static enum AVPixelFormat libavcodec_software_from_now(H264_CONTEXT* h264,
                                                       H264_CONTEXT_LIBAVCODEC* sys,
                                                       struct AVCodecContext* ctx,
                                                       const enum AVPixelFormat* fmts,
                                                       const char* why)
{
	WLog_Print(h264->log, WLOG_WARN, "%s, decoding in software", why);
	sys->useHwDecoder = FALSE;
	h264->decoderHardware = FREERDP_DECODE_HARDWARE_NO;
	h264->decoderName = freerdp_decoder_name(FREERDP_DECODER_FFMPEG);
	h264->lastDecode.hardware = FREERDP_DECODE_HARDWARE_NO;
	h264->lastDecode.backend = h264->decoderName;
	h264->lastDecode.fellBack = TRUE;
	(void)_snprintf(h264->decoderLevel, sizeof(h264->decoderLevel), "level 4: %s", why);
	av_buffer_unref(&ctx->hw_device_ctx);
	return software_format(fmts);
}

WINPR_ATTR_NODISCARD
static enum AVPixelFormat libavcodec_get_format(struct AVCodecContext* ctx,
                                                const enum AVPixelFormat* fmts)
{
	WINPR_ASSERT(ctx);

	H264_CONTEXT* h264 = (H264_CONTEXT*)ctx->opaque;
	WINPR_ASSERT(h264);

	H264_CONTEXT_LIBAVCODEC* sys = (H264_CONTEXT_LIBAVCODEC*)h264->pSystemData;
	WINPR_ASSERT(sys);
	/* a context that went to software stays there (its device is gone) */
	if (!sys->useHwDecoder)
		return software_format(fmts);
	if ((ctx->coded_width > 0) && (ctx->coded_height > 0) &&
	    !hwctx_supports_dimensions(sys, ctx->coded_width, ctx->coded_height))
	{
		char why[96] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(why, sizeof(why), "the hardware decoder does not support %dx%d",
		                ctx->coded_width, ctx->coded_height);
		return libavcodec_software_from_now(h264, sys, ctx, fmts, why);
	}

	for (const enum AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; p++)
	{
		if (*p == sys->hw_pix_fmt)
		{
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(57, 80, 100)
			if (sys->hw_frames_ctx)
				av_buffer_unref(&sys->hw_frames_ctx);

			sys->hw_frames_ctx = av_hwframe_ctx_alloc(sys->hwctx);

			if (!sys->hw_frames_ctx)
			{
				return AV_PIX_FMT_NONE;
			}

			sys->codecDecoderContext->pix_fmt = *p;
			AVHWFramesContext* frames = (AVHWFramesContext*)sys->hw_frames_ctx->data;
			frames->format = *p;
			frames->height = sys->codecDecoderContext->coded_height;
			frames->width = sys->codecDecoderContext->coded_width;
#ifdef WITH_VIDEOTOOLBOX
			frames->sw_format = AV_PIX_FMT_YUV420P;
#else
			frames->sw_format =
			    (sys->codecDecoderContext->sw_pix_fmt == AV_PIX_FMT_YUV420P10 ? AV_PIX_FMT_P010
			                                                                  : AV_PIX_FMT_NV12);
#endif
			frames->initial_pool_size = 20;

			if (sys->codecDecoderContext->active_thread_type & FF_THREAD_FRAME)
				frames->initial_pool_size += sys->codecDecoderContext->thread_count;

			int err = av_hwframe_ctx_init(sys->hw_frames_ctx);

			if (err < 0)
			{
				WLog_Print(h264->log, WLOG_ERROR, "Could not init hwframes context: %s",
				           av_err2str(err));
				return AV_PIX_FMT_NONE;
			}

			sys->codecDecoderContext->hw_frames_ctx = av_buffer_ref(sys->hw_frames_ctx);
#endif
			return *p;
		}
	}

	/* FFmpeg's hwaccel does not take this stream (e.g. HEVC RExt with extended precision: no
	 * DXVA profile has it) */
	const char* hw = av_get_pix_fmt_name(sys->hw_pix_fmt);
	const char* sw = av_get_pix_fmt_name(software_format(fmts));
	char why[160] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(why, sizeof(why), "FFmpeg offers no %s frames for this %s stream",
	                hw ? hw : "hardware", sw ? sw : "?");
	return libavcodec_software_from_now(h264, sys, ctx, fmts, why);
}

WINPR_ATTR_MALLOC(WINPR_JSON_Delete, 1)
static WINPR_JSON* load(BOOL system)
{
	return freerdp_GetJSONConfigFile(system, "ffmpeg.json");
}

static BOOL read_json_bool(WINPR_JSON* json, const char* what, BOOL* pValue)
{
	WINPR_ASSERT(json);
	WINPR_ASSERT(what);
	WINPR_ASSERT(pValue);

	WINPR_JSON* val = WINPR_JSON_GetObjectItemCaseSensitive(json, what);
	if (!val)
		return FALSE;
	if (!WINPR_JSON_IsBool(val))
		return FALSE;
	*pValue = WINPR_JSON_IsTrue(val);
	return TRUE;
}

static BOOL read_json_const_string(WINPR_JSON* json, const char* what, const char** pValue)
{
	WINPR_ASSERT(json);
	WINPR_ASSERT(what);
	WINPR_ASSERT(pValue);

	WINPR_JSON* val = WINPR_JSON_GetObjectItemCaseSensitive(json, what);
	if (!val)
		return FALSE;
	if (!WINPR_JSON_IsString(val))
		return FALSE;
	*pValue = WINPR_JSON_GetStringValue(val);
	return *pValue != nullptr;
}

static BOOL read_json_string(WINPR_JSON* json, const char* what, char** pValue)
{
	WINPR_ASSERT(json);
	WINPR_ASSERT(what);
	WINPR_ASSERT(pValue);

	WINPR_JSON* val = WINPR_JSON_GetObjectItemCaseSensitive(json, what);
	if (!val)
		return FALSE;
	if (!WINPR_JSON_IsString(val))
		return FALSE;
	const char* str = nullptr;
	const BOOL rc = read_json_const_string(json, what, &str);
	if (!rc)
		return FALSE;
	if (!str)
		return FALSE;
	free(*pValue);
	*pValue = _strdup(str);
	return *pValue != nullptr;
}

static BOOL load_config_json(BOOL system, H264_CONTEXT_LIBAVCODEC* sys, BOOL* pAllowUserConfig,
                             BOOL* pAllowEnvOverride)
{
	WINPR_ASSERT(sys);
	WINPR_ASSERT(pAllowUserConfig);
	WINPR_ASSERT(pAllowEnvOverride);

	WINPR_JSON* syscfg = load(system);
	if (syscfg)
	{
		read_json_bool(syscfg, "allowUserConfig", pAllowUserConfig);
		read_json_bool(syscfg, "allowEnvOverrides", pAllowEnvOverride);

		read_json_string(syscfg, "hwDeviceName", &sys->device);

		const char* str = nullptr;
		if (read_json_const_string(syscfg, "hwDeviceType", &str))
			sys->type = av_hwdevice_find_type_by_name(str);
		read_json_bool(syscfg, "useHwDecoder", &sys->useHwDecoder);
		read_json_bool(syscfg, "useHwEncoder", &sys->useHwEncoder);
		WINPR_JSON_Delete(syscfg);
	}
	return TRUE;
}
#endif

WINPR_ATTR_NODISCARD
static BOOL load_config(H264_CONTEXT_LIBAVCODEC* sys, BOOL enabled, wLog* log)
{
	WINPR_ASSERT(sys);

#if defined(WITH_FFMPEG_HWACCEL)
	sys->useHwDecoder = TRUE;
	sys->useHwEncoder = TRUE;
#if defined(__APPLE__)
	sys->type = AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
#elif defined(__ANDROID__)
	sys->type = AV_HWDEVICE_TYPE_MEDIACODEC;
#elif defined(_WIN32)
	/* Boss Cong: D3D11VA only on Windows (one API for every GPU vendor; NVDEC parked) */
	sys->type = AV_HWDEVICE_TYPE_D3D11VA;
#elif defined(__linux__)
	/* the device: every render node in turn (vaapi_open), unless one is named below */
	sys->type = AV_HWDEVICE_TYPE_VAAPI;
#else
	sys->type = AV_HWDEVICE_TYPE_NONE;
#endif

	BOOL allowUserConfig = TRUE;
	BOOL allowEnvOverrides = TRUE;

	load_config_json(TRUE, sys, &allowUserConfig, &allowEnvOverrides);
	if (allowUserConfig)
		load_config_json(FALSE, sys, &allowUserConfig, &allowEnvOverrides);

	if (allowEnvOverrides)
	{
		// NOLINTNEXTLINE(concurrency-mt-unsafe)
		const char* env = getenv("FREERDP_HWCTX_DEVICE");
		if (!env)
			env = getenv("FREERDP_VAAPI_DEVICE");

		if (env)
		{
			free(sys->device);
			sys->device = _strdup(env);
			if (!sys->device)
			{
				WLog_Print(log, WLOG_ERROR,
				           "Failed to copy value of FREERDP_HWCTX_TYPE=%s, aborting", env);
				return FALSE;
			}
		}

		env = getenv("FREERDP_HWCTX_TYPE");
		if (env)
		{
			sys->type = av_hwdevice_find_type_by_name(env);
			if (sys->type == AV_HWDEVICE_TYPE_NONE)
			{
				WLog_Print(log, WLOG_ERROR, "Unsupported value for FREERDP_HWCTX_TYPE=%s, aborting",
				           env);
				return FALSE;
			}
		}
	}

	// Fallback in case of an invalid type
	if (!enabled || (sys->type == AV_HWDEVICE_TYPE_NONE))
	{
		sys->useHwDecoder = FALSE;
		sys->useHwEncoder = FALSE;
	}
#else
	WINPR_UNUSED(enabled);
	WINPR_UNUSED(log);
	WINPR_UNUSED(sys);
#endif
	return TRUE;
}

#if defined(WITH_FFMPEG_HWACCEL)
WINPR_ATTR_NODISCARD
static const char* bool_to_string(BOOL val)
{
	if (val)
		return "true";
	return "false";
}
#endif

#if defined(WITH_FFMPEG_HWACCEL)
/* Why a hardware decoder declines the stream ("level 3: what this build has", "level 4: what
 * this GPU has"): the decoder choice tells it in its line, and at DEBUG (decode_order.c) */
static void hw_declined(H264_CONTEXT* h264, const char* why)
{
	h264_decoder_text(h264, "%s", why);
}

/* the hardware device type of a decoder of the order, NONE for software */
static enum AVHWDeviceType hw_type_of(FREERDP_DECODER_ID id)
{
	switch (id)
	{
		case FREERDP_DECODER_D3D11VA:
			return AV_HWDEVICE_TYPE_D3D11VA;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 16, 100)
		case FREERDP_DECODER_D3D12VA:
			return AV_HWDEVICE_TYPE_D3D12VA;
#endif
		case FREERDP_DECODER_NVDEC:
			return AV_HWDEVICE_TYPE_CUDA;
		case FREERDP_DECODER_VAAPI:
			return AV_HWDEVICE_TYPE_VAAPI;
		default:
			return AV_HWDEVICE_TYPE_NONE;
	}
}

#if defined(WITH_FFMPEG_VAAPI_PROBE)
/* VA-API's name of a profile, for "it has: ..." */
static const char* vaapi_profile_name(VAProfile profile)
{
	switch (profile)
	{
		case VAProfileH264ConstrainedBaseline:
			return "H264ConstrainedBaseline";
		case VAProfileH264Main:
			return "H264Main";
		case VAProfileH264High:
			return "H264High";
		case VAProfileHEVCMain:
			return "HEVCMain";
		case VAProfileHEVCMain10:
			return "HEVCMain10";
		case VAProfileHEVCMain444:
			return "HEVCMain444";
		case VAProfileHEVCMain444_10:
			return "HEVCMain444_10";
		case VAProfileAV1Profile0:
			return "AV1Profile0";
		case VAProfileAV1Profile1:
			return "AV1Profile1";
		case VAProfileVP9Profile0:
			return "VP9Profile0";
		case VAProfileVP9Profile2:
			return "VP9Profile2";
		default:
			return nullptr;
	}
}

/* The device's decoder (VLD) takes the stream's profile: H.264 High (Main and Constrained
 * Baseline are within it), HEVC Main or Main 10, at the stream's size. Else the reason, naming
 * the decoders it has. */
static BOOL vaapi_takes(H264_CONTEXT* h264, VADisplay dpy, char* why, size_t size)
{
	const BOOL ten = h264->hevc && (h264->hevcBitDepth > 8);
	const VAProfile wanted =
	    !h264->hevc ? VAProfileH264High : (ten ? VAProfileHEVCMain10 : VAProfileHEVCMain);
	const unsigned int rt = ten ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420;

	char has[160] = WINPR_C_ARRAY_INIT;
	BOOL listed = FALSE;
	const int maxProfiles = av1_va.vaMaxNumProfiles(dpy);
	VAProfile* profiles =
	    (maxProfiles > 0) ? (VAProfile*)calloc((size_t)maxProfiles, sizeof(VAProfile)) : nullptr;
	int n = 0;
	if (profiles && (av1_va.vaQueryConfigProfiles(dpy, profiles, &n) == VA_STATUS_SUCCESS))
	{
		size_t off = 0;
		for (int i = 0; i < n; i++)
		{
			if (profiles[i] == wanted)
				listed = TRUE;
			const char* name = vaapi_profile_name(profiles[i]);
			if (!name)
				continue;
			const int rc = _snprintf(&has[off], sizeof(has) - off, "%s%s", off ? ", " : "", name);
			if ((rc < 0) || ((size_t)rc >= sizeof(has) - off))
				break;
			off += (size_t)rc;
		}
	}
	free(profiles);
	if (!listed)
	{
		(void)_snprintf(why, size, "no %s decoder (it has: %s)", vaapi_profile_name(wanted),
		                has[0] ? has : "none of H.264, HEVC, AV1, VP9");
		return FALSE;
	}

	BOOL vld = FALSE;
	const int maxEntrypoints = av1_va.vaMaxNumEntrypoints(dpy);
	VAEntrypoint* entrypoints =
	    (maxEntrypoints > 0) ? (VAEntrypoint*)calloc((size_t)maxEntrypoints, sizeof(VAEntrypoint))
	                         : nullptr;
	if (entrypoints &&
	    (av1_va.vaQueryConfigEntrypoints(dpy, wanted, entrypoints, &n) == VA_STATUS_SUCCESS))
	{
		for (int i = 0; (i < n) && !vld; i++)
			vld = (entrypoints[i] == VAEntrypointVLD);
	}
	free(entrypoints);
	if (!vld)
	{
		(void)_snprintf(why, size, "%s is listed for encoding only (no VLD)",
		                vaapi_profile_name(wanted));
		return FALSE;
	}

	VAConfigAttrib attribs[] = { { .type = VAConfigAttribRTFormat },
		                         { .type = VAConfigAttribMaxPictureWidth },
		                         { .type = VAConfigAttribMaxPictureHeight } };
	if (av1_va.vaGetConfigAttributes(dpy, wanted, VAEntrypointVLD, attribs, ARRAYSIZE(attribs)) !=
	    VA_STATUS_SUCCESS)
	{
		(void)_snprintf(why, size, "%s: its attributes cannot be read", vaapi_profile_name(wanted));
		return FALSE;
	}
	if ((attribs[0].value == VA_ATTRIB_NOT_SUPPORTED) || ((attribs[0].value & rt) == 0))
	{
		(void)_snprintf(why, size, "%s without %s surfaces", vaapi_profile_name(wanted),
		                ten ? "10-bit 4:2:0" : "8-bit 4:2:0");
		return FALSE;
	}
	const uint32_t maxW = attribs[1].value;
	const uint32_t maxH = attribs[2].value;
	if ((maxW != VA_ATTRIB_NOT_SUPPORTED) && (maxH != VA_ATTRIB_NOT_SUPPORTED) &&
	    ((h264->width > maxW) || (h264->height > maxH)))
	{
		(void)_snprintf(why, size, "%s up to %" PRIu32 "x%" PRIu32 ", not %" PRIu32 "x%" PRIu32,
		                vaapi_profile_name(wanted), maxW, maxH, h264->width, h264->height);
		return FALSE;
	}
	return TRUE;
}

/* One render node: FFmpeg's device on it, then its decoder asked for the stream's profile */
static BOOL vaapi_open_node(H264_CONTEXT* h264, H264_CONTEXT_LIBAVCODEC* sys, const char* node,
                            char* why, size_t size)
{
	AVBufferRef* hwctx = nullptr;
	const int ret = av_hwdevice_ctx_create(&hwctx, AV_HWDEVICE_TYPE_VAAPI, node, nullptr, 0);
	if (ret < 0)
	{
		(void)_snprintf(why, size, "no device (%s)", av_err2str(ret));
		return FALSE;
	}
	const AVHWDeviceContext* dc = (const AVHWDeviceContext*)hwctx->data;
	const AVVAAPIDeviceContext* va = dc ? (const AVVAAPIDeviceContext*)dc->hwctx : nullptr;
	if (!va || !va->display)
	{
		(void)_snprintf(why, size, "no display");
		av_buffer_unref(&hwctx);
		return FALSE;
	}
	const char* vendor = av1_va.vaQueryVendorString(va->display);
	char reason[256] = WINPR_C_ARRAY_INIT;
	if (!vaapi_takes(h264, va->display, reason, sizeof(reason)))
	{
		(void)_snprintf(why, size, "%s: %s", vendor ? vendor : "?", reason);
		av_buffer_unref(&hwctx);
		return FALSE;
	}
	char* copy = _strdup(node);
	if (!copy)
	{
		av_buffer_unref(&hwctx);
		return FALSE;
	}
	free(sys->device);
	sys->device = copy;
	sys->hwctx = hwctx;
	/* what it runs on, for the decoder line: "Intel iHD driver ... (renderD128)" */
	const char* base = strrchr(node, '/');
	h264_decoder_text(h264, "%s (%s)", vendor ? vendor : "?", base ? base + 1 : node);
	return TRUE;
}

/* The VA-API decoder: the named device, or the first render node whose GPU decodes the stream's
 * profile (a machine may have several GPUs: Intel and AMD, or a second card). Each node that
 * declines is said in the decline, level 4: what this machine has. */
static BOOL vaapi_open(H264_CONTEXT* h264, H264_CONTEXT_LIBAVCODEC* sys)
{
	if (!av1_va_load())
	{
		hw_declined(h264, "level 4: no libva.so.2 and libva-drm.so.2");
		return FALSE;
	}
	char declines[512] = WINPR_C_ARRAY_INIT;
	size_t off = 0;
	char* named[1] = { nullptr };
	char** nodes = nullptr;
	size_t count = 0;
	glob_t g = WINPR_C_ARRAY_INIT;
	BOOL globbed = FALSE;
	if (sys->device)
	{
		/* FREERDP_HWCTX_DEVICE or ffmpeg.json's hwDeviceName: that one only */
		named[0] = _strdup(sys->device);
		if (!named[0])
			return FALSE;
		nodes = named;
		count = 1;
	}
	else if (glob("/dev/dri/renderD*", 0, nullptr, &g) == 0)
	{
		globbed = TRUE;
		nodes = g.gl_pathv;
		count = g.gl_pathc;
	}

	BOOL ok = FALSE;
	for (size_t x = 0; (x < count) && !ok; x++)
	{
		char why[288] = WINPR_C_ARRAY_INIT;
		ok = vaapi_open_node(h264, sys, nodes[x], why, sizeof(why));
		if (ok)
			break;
		const char* base = strrchr(nodes[x], '/');
		const int rc = _snprintf(&declines[off], sizeof(declines) - off, "%s%s: %s",
		                         off ? "; " : "", base ? base + 1 : nodes[x], why);
		if ((rc > 0) && ((size_t)rc < sizeof(declines) - off))
			off += (size_t)rc;
	}
	free(named[0]);
	if (globbed)
		globfree(&g);
	if (!ok)
	{
		if (count == 0)
			hw_declined(h264, "level 4: no GPU render node (/dev/dri/renderD*)");
		else
			h264_decoder_text(h264, "level 4: %s", declines);
	}
	return ok;
}
#endif

#if defined(WITH_FFMPEG_NVDEC_PROBE)
/* NVIDIA's driver libraries are there (loaded and let go again): else the decline, before
 * FFmpeg tries them (it says "Cannot load libcuda.so.1" on stderr on every other machine) */
static BOOL nvdec_driver(H264_CONTEXT* h264)
{
	CudaFunctions* cu = nullptr;
	CuvidFunctions* cv = nullptr;
	const char* why = nullptr;
	if (cuda_load_functions(&cu, nullptr) < 0)
		why = "level 4: no NVIDIA driver (libcuda.so.1)";
	else if (cuvid_load_functions(&cv, nullptr) < 0)
		why = "level 4: no NVIDIA video decoder library (libnvcuvid.so.1)";
	cuvid_free_functions(&cv);
	cuda_free_functions(&cu);
	if (why)
		hw_declined(h264, why);
	return !why;
}

/* The NVIDIA GPU behind FFmpeg's CUDA device decodes the stream's profile at its size
 * (cuvidGetDecoderCaps, what FFmpeg's nvdec asks at its first picture): else the reason. */
static BOOL nvdec_usable(H264_CONTEXT* h264, H264_CONTEXT_LIBAVCODEC* sys)
{
	CudaFunctions* cu = nullptr;
	CuvidFunctions* cv = nullptr;
	char why[256] = WINPR_C_ARRAY_INIT;
	char gpu[128] = WINPR_C_ARRAY_INIT;
	BOOL ok = FALSE;
	const AVHWDeviceContext* dc = (const AVHWDeviceContext*)sys->hwctx->data;
	const AVCUDADeviceContext* c = dc ? (const AVCUDADeviceContext*)dc->hwctx : nullptr;
	if (!c || (cuda_load_functions(&cu, nullptr) < 0))
		(void)_snprintf(why, sizeof(why), "no libcuda.so.1");
	else if (cuvid_load_functions(&cv, nullptr) < 0)
		(void)_snprintf(why, sizeof(why), "no libnvcuvid.so.1");
	else if (cu->cuCtxPushCurrent(c->cuda_ctx) != CUDA_SUCCESS)
		(void)_snprintf(why, sizeof(why), "its CUDA context cannot be made current");
	else
	{
		CUdevice dev = 0;
		if ((cu->cuCtxGetDevice(&dev) != CUDA_SUCCESS) ||
		    (cu->cuDeviceGetName(gpu, (int)sizeof(gpu) - 1, dev) != CUDA_SUCCESS))
			(void)_snprintf(gpu, sizeof(gpu), "the NVIDIA GPU");
		const BOOL ten = h264->hevc && (h264->hevcBitDepth > 8);
		CUVIDDECODECAPS caps = { .eCodecType =
			                         h264->hevc ? cudaVideoCodec_HEVC : cudaVideoCodec_H264,
			                     .eChromaFormat = cudaVideoChromaFormat_420,
			                     .nBitDepthMinus8 = ten ? 2 : 0 };
		const char* wanted = !h264->hevc ? "H.264" : (ten ? "HEVC Main 10" : "HEVC Main");
		const CUresult rc = cv->cuvidGetDecoderCaps(&caps);
		CUcontext dummy = nullptr;
		(void)cu->cuCtxPopCurrent(&dummy);
		if ((rc != CUDA_SUCCESS) || !caps.bIsSupported)
			(void)_snprintf(why, sizeof(why), "%s has no NVDEC %s decoder", gpu, wanted);
		else if ((h264->width > caps.nMaxWidth) || (h264->height > caps.nMaxHeight))
			(void)_snprintf(why, sizeof(why),
			                "%s decodes %s up to %" PRIu32 "x%" PRIu32 ", not %" PRIu32 "x%" PRIu32,
			                gpu, wanted, (UINT32)caps.nMaxWidth, (UINT32)caps.nMaxHeight,
			                h264->width, h264->height);
		else
			ok = TRUE;
	}
	cuvid_free_functions(&cv);
	cuda_free_functions(&cu);
	if (!ok)
	{
		char text[320] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(text, sizeof(text), "level 4: %s", why);
		hw_declined(h264, text);
		return FALSE;
	}
	h264_decoder_text(h264, "%s", gpu);
	return TRUE;
}
#endif
#endif

#if defined(H264_WITH_D3D11VA)
static void d3d11va_declined(H264_CONTEXT* h264, const char* why)
{
	hw_declined(h264, why);
}

/* The decoder's names for the log and the client's overlay, "D3D11VA (<adapter>)", one per GPU
 * (its EnumAdapters1 place), each set once and valid for the process's lifetime: the stats keep
 * the pointer past the context */
typedef struct
{
	INIT_ONCE once;
	const char* api;
	const char* adapter;
	char name[192];
} H264_DXGI_NAME;

static BOOL CALLBACK dxgi_name(WINPR_ATTR_UNUSED PINIT_ONCE once, PVOID param,
                               WINPR_ATTR_UNUSED PVOID* context)
{
	H264_DXGI_NAME* n = (H264_DXGI_NAME*)param;
	if (n->adapter && n->adapter[0])
		(void)_snprintf(n->name, sizeof(n->name), "%s (%s)", n->api, n->adapter);
	else
		(void)_snprintf(n->name, sizeof(n->name), "%s", n->api);
	n->adapter = nullptr;
	return TRUE;
}

/* the name of the API on the adapter at index (the last slot for an index past the table) */
static const char* dxgi_named(H264_DXGI_NAME* names, size_t count, const char* api, UINT index,
                              const char* adapter)
{
	H264_DXGI_NAME* n = &names[(index < count) ? index : (count - 1)];
	if (index >= count)
		adapter = nullptr; /* a shared slot: the API alone */
	n->api = api;
	n->adapter = adapter;
	if (!InitOnceExecuteOnce(&n->once, dxgi_name, n, nullptr))
		return api;
	return n->name;
}

static H264_DXGI_NAME d3d11vaNames[FREERDP_DXGI_ADAPTERS_MAX + 1] = WINPR_C_ARRAY_INIT;

/* the GPU behind FFmpeg's device decodes this stream's profile (H.264; HEVC Main, Main 10, Main
 * 4:4:4, Main 10 4:4:4): else the D3D11VA subsystem declines, naming what the GPU has. Level 4
 * either way: the runtime choice, hardware first. */
static BOOL d3d11va_usable(H264_CONTEXT* h264, H264_CONTEXT_LIBAVCODEC* sys)
{
	const AVHWDeviceContext* dc = (const AVHWDeviceContext*)sys->hwctx->data;
	const AVD3D11VADeviceContext* d = dc ? (const AVD3D11VADeviceContext*)dc->hwctx : nullptr;
	char adapter[128] = WINPR_C_ARRAY_INIT;
	char profiles[160] = WINPR_C_ARRAY_INIT;
	const BOOL hevc = h264->hevc;
	const UINT32 bitDepth = (hevc && (h264->hevcBitDepth > 8)) ? 10 : 8;
	const BOOL i444 = hevc && h264->hevc444;
	const char* wanted = dxva_wanted(hevc, bitDepth, i444);
	if (!d || !h264_d3d11va_probe(d->device, d->video_device, hevc, bitDepth, i444, adapter,
	                              sizeof(adapter), profiles, sizeof(profiles)))
	{
		char why[384] = WINPR_C_ARRAY_INIT;
		if (hevc)
			(void)_snprintf(why, sizeof(why),
			                "level 4: %s has no DXVA HEVC %s decoder (it has: %s)",
			                adapter[0] ? adapter : "the GPU", wanted, profiles);
		else
			(void)_snprintf(why, sizeof(why), "level 4: %s has no DXVA H.264 decoder",
			                adapter[0] ? adapter : "the GPU");
		d3d11va_declined(h264, why);
		return FALSE;
	}
	h264_decoder_text(h264, "%s", adapter[0] ? adapter : "");
	h264->decoderName =
	    dxgi_named(d3d11vaNames, ARRAYSIZE(d3d11vaNames), "D3D11VA", sys->dxgiAdapter, adapter);
	WLog_Print(h264->log, WLOG_DEBUG, "%s decoder: %s, DXVA %s profiles: %s",
	           hevc ? "HEVC" : "H.264", h264->decoderName, hevc ? "HEVC" : "H.264", profiles);
	return TRUE;
}
#endif

#if defined(H264_FFMPEG_D3D12VA)
static H264_DXGI_NAME d3d12vaNames[FREERDP_DXGI_ADAPTERS_MAX + 1] = WINPR_C_ARRAY_INIT;

/* the GPU behind FFmpeg's D3D12VA device decodes this 4:2:0 stream (codec, depth, size): else
 * the decoder declines at level 4, naming the GPU. FFmpeg checks the same when it sets its
 * decoder up at the first picture, and would quietly decode in software then: asked here first,
 * the next decoder of the order takes the stream instead. */
static BOOL d3d12va_usable(H264_CONTEXT* h264, H264_CONTEXT_LIBAVCODEC* sys)
{
	const AVHWDeviceContext* dc = (const AVHWDeviceContext*)sys->hwctx->data;
	const AVD3D12VADeviceContext* d = dc ? (const AVD3D12VADeviceContext*)dc->hwctx : nullptr;
	char adapter[128] = WINPR_C_ARRAY_INIT;
	const BOOL hevc = h264->hevc;
	const UINT32 bitDepth = (hevc && (h264->hevcBitDepth > 8)) ? 10 : 8;
	if (!d || !h264_d3d12va_decode_probe(d->video_device, hevc, bitDepth, h264->width, h264->height,
	                                     sys->dxgiAdapter, adapter, sizeof(adapter)))
	{
		char why[256] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(why, sizeof(why), "level 4: %s has no D3D12 %s%s decoder",
		                adapter[0] ? adapter : "the GPU", hevc ? "HEVC " : "H.264",
		                hevc ? dxva_wanted(TRUE, bitDepth, FALSE) : "");
		hw_declined(h264, why);
		return FALSE;
	}
	h264_decoder_text(h264, "%s", adapter[0] ? adapter : "");
	h264->decoderName =
	    dxgi_named(d3d12vaNames, ARRAYSIZE(d3d12vaNames), "D3D12VA", sys->dxgiAdapter, adapter);
	WLog_Print(h264->log, WLOG_DEBUG, "%s decoder: %s, D3D12 Video Decode", hevc ? "HEVC" : "H.264",
	           h264->decoderName);
	return TRUE;
}
#endif

#if defined(H264_FFMPEG_DXGI_WALK)
/* docs/codec-system.md rule 2: D3D11VA and D3D12VA try every GPU, the high-performance one first,
 * and take the first whose decoder has the stream's profile; FFmpeg's device string is the
 * adapter's EnumAdapters1 place. Declined: each GPU's reason, in one line. */
static BOOL dxgi_walk(H264_CONTEXT* h264, H264_CONTEXT_LIBAVCODEC* sys, enum AVHWDeviceType type)
{
	FREERDP_DXGI_ADAPTER adapters[FREERDP_DXGI_ADAPTERS_MAX] = WINPR_C_ARRAY_INIT;
	const size_t count = freerdp_dxgi_adapters(adapters, ARRAYSIZE(adapters));
	char* const callerText = h264->probeText;
	const size_t callerSize = h264->probeTextSize;
	char why[512] = WINPR_C_ARRAY_INIT;
	BOOL found = FALSE;

	for (size_t x = 0; (x < count) && !found; x++)
	{
		char device[16] = WINPR_C_ARRAY_INIT;
		char one[384] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(device, sizeof(device), "%u", adapters[x].index);
		const int ret = av_hwdevice_ctx_create(&sys->hwctx, type, device, nullptr, 0);
		if (ret < 0)
		{
			sys->hwctx = nullptr;
			(void)_snprintf(one, sizeof(one), "%s: no %s device (%s)", adapters[x].name,
			                av_hwdevice_get_type_name(type), av_err2str(ret));
		}
		else
		{
			sys->dxgiAdapter = adapters[x].index;
			h264->probeText = one;
			h264->probeTextSize = sizeof(one);
#if defined(H264_WITH_D3D11VA)
			if (type == AV_HWDEVICE_TYPE_D3D11VA)
				found = d3d11va_usable(h264, sys);
#endif
#if defined(H264_FFMPEG_D3D12VA)
			if (type == AV_HWDEVICE_TYPE_D3D12VA)
				found = d3d12va_usable(h264, sys);
#endif
			h264->probeText = callerText;
			h264->probeTextSize = callerSize;
			if (found)
			{
				/* the GPU it took, for /codec-list: "NVIDIA GeForce RTX 5070 Laptop GPU" */
				h264_decoder_text(h264, "%s", one);
				WLog_Print(h264->log, WLOG_DEBUG, "%s: GPU %" PRIuz " of %" PRIuz " takes it, %s",
				           av_hwdevice_get_type_name(type), x + 1, count, adapters[x].name);
				break;
			}
			av_buffer_unref(&sys->hwctx);
		}
		/* "level 4: <GPU> has no …" already names the GPU */
		(void)winpr_str_append(one[0] ? one : adapters[x].name, why, sizeof(why), "; ");
	}
	if (found)
		return TRUE;
	if (count == 0)
		(void)_snprintf(why, sizeof(why), "level 4: no graphics adapter");
	hw_declined(h264, why);
	return FALSE;
}
#endif

/* @param id the decoder of the order this context is for (FREERDP_DECODER_FFMPEG: no hardware
 *        device), FREERDP_DECODER_NONE for an encoder */
static BOOL libavcodec_init_ex(H264_CONTEXT* h264, FREERDP_DECODER_ID id)
{
	WINPR_ASSERT(h264);
	const BOOL d3d11va = (id == FREERDP_DECODER_D3D11VA);
	const BOOL d3d12va = (id == FREERDP_DECODER_D3D12VA);
#if defined(WITH_FFMPEG_HWACCEL)
	const enum AVHWDeviceType hwType = h264->Compressor ? AV_HWDEVICE_TYPE_NONE : hw_type_of(id);
#endif

	/* the encoder takes 8 bit planes only */
	if (h264->Compressor && (h264->hevcBitDepth > 8))
	{
		h264_decoder_text(h264, "8-bit only");
		return FALSE;
	}
	H264_CONTEXT_LIBAVCODEC* sys =
	    (H264_CONTEXT_LIBAVCODEC*)calloc(1, sizeof(H264_CONTEXT_LIBAVCODEC));

	if (!sys)
		goto EXCEPTION;

	if (!load_config(sys, h264->Compressor && (h264->hwAccel > 0), h264->log))
		goto EXCEPTION;
#if defined(WITH_FFMPEG_HWACCEL)
	/* a decoder: the device of the order's decoder, the GPU's decoder or none (the next decoder
	 * of the order takes over) */
	if (!h264->Compressor)
	{
		sys->type = hwType;
		sys->useHwDecoder = (hwType != AV_HWDEVICE_TYPE_NONE);
		sys->requireHw = sys->useHwDecoder;
	}
#endif
	if (!h264->Compressor && (id != FREERDP_DECODER_FFMPEG))
	{
#if defined(WITH_FFMPEG_HWACCEL)
		if (!sys->useHwDecoder)
#endif
		{
			h264_decoder_text(h264, "this build's FFmpeg has no %s device",
			                  freerdp_decoder_name(id));
			goto EXCEPTION;
		}
	}

	h264->pSystemData = (void*)sys;

	const enum AVCodecID codecId =
	    (h264->hevc || h264->hevc444) ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 10, 100)
	avcodec_register_all();
#endif

	if (!h264->Compressor)
	{
		sys->codecDecoder = avcodec_find_decoder(codecId);

		if (!sys->codecDecoder)
		{
			/* not an error: h264.c's codec check asks for every decoder to learn what this
			 * build supports, and the next subsystem may decode it */
			WLog_Print(h264->log, WLOG_DEBUG, "libavcodec has no %s decoder",
			           avcodec_get_name(codecId));
			goto EXCEPTION;
		}

		sys->codecDecoderContext = avcodec_alloc_context3(sys->codecDecoder);

		if (!sys->codecDecoderContext)
		{
			WLog_Print(h264->log, WLOG_ERROR, "Failed to allocate libav codec context");
			goto EXCEPTION;
		}

#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(59, 18, 100)
		if (sys->codecDecoder->capabilities & AV_CODEC_CAP_TRUNCATED)
		{
			sys->codecDecoderContext->flags |= AV_CODEC_FLAG_TRUNCATED;
		}
#endif

#ifdef WITH_FFMPEG_HWACCEL
		/* the frame transfer and the hardware frame pools here assume 4:2:0; the D3D11VA
		 * subsystem takes 4:4:4 too when FFmpeg has D3D11VA HEVC RExt: FFmpeg sets its frames up
		 * (AYUV/Y410 surfaces) and they come back as VUYX/XV30, which swscale makes planar */
		BOOL hw444 = FALSE;
#if defined(H264_WITH_D3D11VA) && defined(WITH_FFMPEG_D3D11VA_HEVC444)
		hw444 = d3d11va;
#endif
		if (h264->hevc && h264->hevc444 && sys->useHwDecoder && !hw444)
		{
			char why[128] = WINPR_C_ARRAY_INIT;
			if (d3d12va) /* step 0 on an RTX 5070: FFmpeg 8.1.3 decoded it in software */
				(void)_snprintf(why, sizeof(why),
				                "level 3: FFmpeg's D3D12VA decodes no HEVC 4:4:4 (RExt)");
			else
				(void)_snprintf(why, sizeof(why),
				                "level 3: HEVC 4:4:4 frames from %s are not handled",
				                av_hwdevice_get_type_name(sys->type));
			hw_declined(h264, why);
			goto EXCEPTION;
		}

		if (sys->useHwDecoder && (sys->type != AV_HWDEVICE_TYPE_NONE))
			WLog_Print(h264->log, WLOG_DEBUG,
			           "Trying to initialize hardware backed decoder of type %s",
			           av_hwdevice_get_type_name(sys->type));
		else
			WLog_Print(h264->log, WLOG_DEBUG,
			           "Skipping hardware backed decoder (useHwDecoder=%s, type=%s)",
			           bool_to_string(sys->useHwDecoder), av_hwdevice_get_type_name(sys->type));

		if (sys->useHwDecoder && (sys->type != AV_HWDEVICE_TYPE_NONE))
		{
			const enum AVPixelFormat hwFmt = get_hwctx_image_format(sys, h264->log);
			if (!decoder_has_hw_config(sys->codecDecoder, sys->type, hwFmt))
			{
				/* "level 3: FFmpeg has no d3d11va hwaccel for hevc d3d11 frames" */
				char why[160] = WINPR_C_ARRAY_INIT;
				(void)_snprintf(why, sizeof(why),
				                "level 3: FFmpeg has no %s hwaccel for %s %s frames",
				                av_hwdevice_get_type_name(sys->type), avcodec_get_name(codecId),
				                av_get_pix_fmt_name(hwFmt) ? av_get_pix_fmt_name(hwFmt) : "?");
				if (sys->requireHw)
				{
					hw_declined(h264, why);
					goto EXCEPTION;
				}
				WLog_Print(h264->log, WLOG_WARN, "%s, decoding in software", why);
				sys->useHwDecoder = FALSE;
			}
		}

		if (sys->useHwDecoder && (sys->type != AV_HWDEVICE_TYPE_NONE))
		{
			sys->hwFrameSupportsNativeFormat = -1;
			enum AVHWDeviceType type = sys->type;
#if defined(WITH_FFMPEG_VAAPI_PROBE)
			/* VA-API: the first render node whose GPU decodes the stream's profile */
			if (sys->requireHw && (type == AV_HWDEVICE_TYPE_VAAPI) && !vaapi_open(h264, sys))
				goto EXCEPTION;
#endif
#if defined(WITH_FFMPEG_NVDEC_PROBE)
			if (sys->requireHw && (type == AV_HWDEVICE_TYPE_CUDA) && !nvdec_driver(h264))
				goto EXCEPTION;
#endif
			BOOL walked = FALSE;
#if defined(H264_FFMPEG_DXGI_WALK)
			if (!sys->hwctx && sys->requireHw &&
			    ((type == AV_HWDEVICE_TYPE_D3D11VA)
#if defined(H264_FFMPEG_D3D12VA)
			     || (type == AV_HWDEVICE_TYPE_D3D12VA)
#endif
			         ))
			{
				if (!dxgi_walk(h264, sys, type))
					goto EXCEPTION;
				walked = TRUE;
			}
#endif
			if (!sys->hwctx)
			{
				int ret =
				    av_hwdevice_ctx_create(&sys->hwctx, type, get_hwctx_device(sys), nullptr, 0);

				if (ret < 0)
				{
					sys->hwctx = nullptr;
					if (sys->requireHw)
					{
						char why[160] = WINPR_C_ARRAY_INIT;
						(void)_snprintf(why, sizeof(why), "level 4: no %s device (%s)",
						                av_hwdevice_get_type_name(type), av_err2str(ret));
						hw_declined(h264, why);
						goto EXCEPTION;
					}
					WLog_Print(h264->log, WLOG_ERROR,
					           "Could not initialize hardware decoder for %s, falling back to "
					           "software: %s",
					           get_hwctx_device(sys), av_err2str(ret));
					goto fail_hwdevice_create;
				}
			}
#if defined(H264_WITH_D3D11VA)
			if (!walked && sys->requireHw && (type == AV_HWDEVICE_TYPE_D3D11VA) &&
			    !d3d11va_usable(h264, sys))
				goto EXCEPTION;
#endif
#if defined(H264_FFMPEG_D3D12VA)
			if (!walked && sys->requireHw && (type == AV_HWDEVICE_TYPE_D3D12VA) &&
			    !d3d12va_usable(h264, sys))
				goto EXCEPTION;
#endif
			WINPR_UNUSED(walked);
#if defined(WITH_FFMPEG_NVDEC_PROBE)
			if (sys->requireHw && (type == AV_HWDEVICE_TYPE_CUDA) && !nvdec_usable(h264, sys))
				goto EXCEPTION;
#endif
			/* the D3D11VA subsystem names itself in the decoder line (h264.c) */
			WLog_Print(h264->log, sys->requireHw ? WLOG_DEBUG : WLOG_INFO,
			           "Using %s [%s|%s] for accelerated %s decoding",
			           av_hwdevice_get_type_name(type), get_hwctx_device(sys), vaapi_vendor(sys),
			           h264->hevc ? "HEVC" : "H264");

			sys->codecDecoderContext->get_format = libavcodec_get_format;
			sys->hw_pix_fmt = get_hwctx_image_format(sys, h264->log);

#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(57, 80, 100)
			sys->codecDecoderContext->hw_device_ctx = av_buffer_ref(sys->hwctx);
#endif
#if defined(H264_WITH_GPU_PICTURE) && (LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(58, 18, 100))
			/* pictures held outside the decoder until drawn: the mailbox's newest one and those
			 * a draw still reads (fences) */
			if (h264->gpuPictureMode != H264_GPU_PICTURE_OFF)
				sys->codecDecoderContext->extra_hw_frames = 4;
#endif
			sys->codecDecoderContext->opaque = (void*)h264;

		fail_hwdevice_create:;
		}
#endif

		if (avcodec_open2(sys->codecDecoderContext, sys->codecDecoder, nullptr) < 0)
		{
			WLog_Print(h264->log, WLOG_ERROR, "Failed to open libav codec");
			goto EXCEPTION;
		}

		sys->codecParser = av_parser_init((int)codecId);

		if (!sys->codecParser)
		{
			WLog_Print(h264->log, WLOG_ERROR, "Failed to initialize libav parser");
			goto EXCEPTION;
		}
	}
	else
	{
#ifdef WITH_FFMPEG_HWACCEL
		if (sys->useHwEncoder && (sys->type != AV_HWDEVICE_TYPE_NONE))
			WLog_Print(h264->log, WLOG_DEBUG,
			           "Trying to initialize hardware backed encoder of type %s",
			           av_hwdevice_get_type_name(sys->type));
		else
			WLog_Print(h264->log, WLOG_DEBUG,
			           "Skipping hardware backed encoder (useHwEncoder=%s, type=%s)",
			           bool_to_string(sys->useHwEncoder), av_hwdevice_get_type_name(sys->type));

		if (sys->useHwEncoder) /* user requested hw accel */
		{
			enum AVHWDeviceType type = sys->type;

			sys->codecEncoder = get_hwctx_codec(sys, h264->log, type);
			if (!sys->codecEncoder)
			{
				WLog_Print(h264->log, WLOG_ERROR, "H264 hardware encoder not found");
			}
			else if (av_hwdevice_ctx_create(&sys->hwctx, type, get_hwctx_device(sys), nullptr, 0) <
			         0)
			{
				WLog_Print(h264->log, WLOG_ERROR, "av_hwdevice_ctx_create(%s) failed",
				           get_hwctx_device(sys));
				sys->codecEncoder = nullptr;
				sys->hwctx = nullptr;
			}
			else
			{
				WLog_Print(h264->log, WLOG_INFO, "Using %s[%s|%s] for accelerated H264 encoding",
				           av_hwdevice_get_type_name(sys->type), get_hwctx_device(sys),
				           vaapi_vendor(sys));
			}
		}
#endif
		if (!sys->codecEncoder)
		{
			sys->codecEncoder = software_encoder(h264, codecId);
			h264->hwAccel = FALSE; /* not supported */
		}

		if (!sys->codecEncoder)
		{
			/* a decoders-only libavcodec (the LGPL build of release kits) has no encoder: not an
			 * error, h264.c's codec check asks for one only to learn what this build supports */
			const AVCodec* hardware = avcodec_find_encoder(codecId);
			if (hardware)
				h264_decoder_text(h264, "no software %s encoder in this FFmpeg (%s needs its GPU)",
				                  avcodec_get_name(codecId), hardware->name);
			else
			{
				WLog_Print(h264->log, WLOG_DEBUG, "libavcodec has no %s encoder",
				           avcodec_get_name(codecId));
				h264_decoder_text(h264, "no %s encoder in this FFmpeg", avcodec_get_name(codecId));
			}
			goto EXCEPTION;
		}
	}

#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(55, 18, 102)
	sys->videoFrame = av_frame_alloc();
#if defined(WITH_FFMPEG_HWACCEL)
	sys->hwVideoFrame = av_frame_alloc();
	sys->cpuVideoFrame = av_frame_alloc();
#endif
#else
	sys->videoFrame = avcodec_alloc_frame();
#endif

	if (!sys->videoFrame)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to allocate libav frame");
		goto EXCEPTION;
	}

#if defined(WITH_FFMPEG_HWACCEL)
	if (!sys->hwVideoFrame || !sys->cpuVideoFrame)
	{
		WLog_Print(h264->log, WLOG_ERROR, "Failed to allocate libav hw frame");
		goto EXCEPTION;
	}

#endif
	sys->videoFrame->pts = 0;
	h264->decoderHardware = FREERDP_DECODE_HARDWARE_NO;
	h264->encoderHardware = FREERDP_DECODE_HARDWARE_NO;
#if defined(WITH_FFMPEG_HWACCEL)
	/* a hardware decoder is not called one before its first picture comes from the GPU
	 * (libavcodec_decompress): FFmpeg may still drop to software in get_format */
	if (sys->useHwDecoder && sys->hwctx)
		h264->decoderHardware = FREERDP_DECODE_HARDWARE_UNKNOWN;
	if (h264->Compressor && sys->hwctx)
		h264->encoderHardware = FREERDP_DECODE_HARDWARE_YES;
#endif
	return TRUE;
EXCEPTION:
#if defined(H264_WITH_D3D11VA)
	/* the GPU had the profile (d3d11va_usable named it), then FFmpeg could not open it */
	if (d3d11va && h264->decoderName)
		d3d11va_declined(h264, h264->hevc
		                           ? "level 4: FFmpeg could not open the GPU's DXVA HEVC decoder"
		                           : "level 4: FFmpeg could not open the GPU's DXVA H.264 decoder");
#else
	WINPR_UNUSED(d3d11va);
#endif
#if defined(H264_FFMPEG_D3D12VA)
	/* the GPU had it (d3d12va_usable named it), then FFmpeg could not open it */
	if (d3d12va && h264->decoderName)
		hw_declined(h264, h264->hevc
		                      ? "level 4: FFmpeg could not open the GPU's D3D12 HEVC decoder"
		                      : "level 4: FFmpeg could not open the GPU's D3D12 H.264 decoder");
#else
	WINPR_UNUSED(d3d12va);
#endif
	libavcodec_uninit(h264);
	return FALSE;
}

static BOOL libavcodec_init(H264_CONTEXT* h264)
{
	return libavcodec_init_ex(h264, h264->Compressor ? FREERDP_DECODER_NONE : h264->decoderWanted);
}

#if defined(H264_WITH_D3D11VA)
/* H.264 and HEVC decoded on the GPU through FFmpeg's D3D11VA, before Media Foundation (the RM,
 * 2026-12-01: hardware first, no Store extension needed, and it says which GPU; H.264 too, Boss
 * Cong's order of #630: D3D11VA → D3D12VA → MF). Decoding only. H.264: AVC420 and both halves of
 * AVC444 (4:2:0 8-bit streams, DXVA_ModeH264_VLD_NoFGT). HEVC 4:2:0 (Main, Main 10) always; HEVC
 * 4:4:4 (Main 4:4:4, Main 10 4:4:4) when this build's FFmpeg has D3D11VA HEVC RExt (FFmpeg 8.1 has
 * none: rdp-release-kit carries a patch, WITH_FFMPEG_D3D11VA_HEVC444). Codec choice levels (Boss
 * Cong, 2026-12-02): the build decides what can be tried (level 3), the GPU's profiles decide at
 * run time (level 4, hardware first); a declined stream keeps its chroma and depth in the next
 * subsystem (level 1: a 4:4:4 stream is never decoded as anything else). */
static BOOL d3d11va_init(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	if (h264->Compressor)
		return FALSE;
#if !defined(WITH_FFMPEG_D3D11VA_HEVC444)
	if (h264->hevc && h264->hevc444)
	{
		d3d11va_declined(h264, "level 3: this build's FFmpeg has no D3D11VA HEVC 4:4:4 (RExt)");
		return FALSE;
	}
#endif
	return libavcodec_init_ex(h264, FREERDP_DECODER_D3D11VA);
}

const H264_CONTEXT_SUBSYSTEM g_Subsystem_D3D11VA = { "D3D11VA", d3d11va_init, libavcodec_uninit,
	                                                 libavcodec_decompress, nullptr };
#endif

const H264_CONTEXT_SUBSYSTEM g_Subsystem_libavcodec = { "libavcodec", libavcodec_init,
	                                                    libavcodec_uninit, libavcodec_decompress,
	                                                    libavcodec_compress };

#if defined(H264_WITH_VAAPI_ENCODE)
#if defined(WITH_FFMPEG_VAAPI_PROBE)
/* Whether a GPU here encodes H.264 through VA-API, asked through FreeRDP's own libva (loaded at run
 * time) before FFmpeg is: once a process, with the reason when none does, in the HEVC VA-API
 * encoder's words (hevc_vaapi_enc.c), so the doctor can say what to install. Without this, FFmpeg
 * would be handed h264_vaapi without a device and refuse its pixel format. */
static INIT_ONCE h264VaOnce = INIT_ONCE_STATIC_INIT;
static BOOL h264VaFound = FALSE;
static char h264VaWhy[256];

static BOOL h264_va_usable(VADisplay dpy)
{
	static const VAProfile profiles[] = { VAProfileH264ConstrainedBaseline, VAProfileH264Main,
		                                  VAProfileH264High };
	for (size_t x = 0; x < ARRAYSIZE(profiles); x++)
	{
		if (av1_va_supports_profile(dpy, profiles[x], VAEntrypointEncSlice) ||
		    av1_va_supports_profile(dpy, profiles[x], VAEntrypointEncSliceLP))
			return TRUE;
	}
	return FALSE;
}

static BOOL CALLBACK h264_va_find(PINIT_ONCE once, PVOID param, PVOID* context)
{
	WINPR_UNUSED(once);
	WINPR_UNUSED(param);
	WINPR_UNUSED(context);
	if (!av1_va_load())
	{
		(void)_snprintf(h264VaWhy, sizeof(h264VaWhy) - 1, "no libva.so.2 / libva-drm.so.2");
		return TRUE;
	}
	int nodes = 0;
	int firstErrno = 0;
	int firstNode = -1;
	for (int i = 0; (i < AV1_VA_RENDER_COUNT) && !h264VaFound; i++)
	{
		const int node = AV1_VA_RENDER_FIRST + i;
		char path[64] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(path, sizeof(path) - 1, "/dev/dri/renderD%d", node);
		/* av1_va_open() says nothing about a node it cannot open: ask first, for the reason */
		const int fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0)
		{
			if ((errno != ENOENT) && (firstNode < 0))
			{
				firstNode = node;
				firstErrno = errno;
			}
			continue;
		}
		close(fd);
		nodes++;
		int vafd = -1;
		VADisplay dpy = nullptr;
		char name[256] = WINPR_C_ARRAY_INIT;
		if (av1_va_open(nullptr, node, h264_va_usable, &vafd, &dpy, name, sizeof(name)))
		{
			h264VaFound = TRUE;
			av1_va_close(vafd, dpy);
		}
	}
	if (h264VaFound)
		return TRUE;
	if (firstNode >= 0)
		(void)_snprintf(h264VaWhy, sizeof(h264VaWhy) - 1, "/dev/dri/renderD%d: %s%s", firstNode,
		                strerror(firstErrno),
		                (firstErrno == EACCES) ? " (is the user in the group render?)" : "");
	else if (nodes == 0)
		(void)_snprintf(h264VaWhy, sizeof(h264VaWhy) - 1, "no GPU render node (/dev/dri/renderD*)");
	else
		(void)_snprintf(h264VaWhy, sizeof(h264VaWhy) - 1,
		                "no GPU with a VA-API H.264 encoder (%d render node%s, vainfo shows what "
		                "each driver can)",
		                nodes, (nodes == 1) ? "" : "s");
	return TRUE;
}
#endif

/* H.264 encoded on the GPU through FFmpeg's h264_vaapi, before OpenH264 (the decided encode
 * order, 2026-12-04: hardware first, with a quality floor). An encoder only, H.264 only, and
 * only while the GPU encodes: when FFmpeg has no h264_vaapi or no render node takes it,
 * libavcodec_init() would encode in software, which is declined here with the reason, so the
 * next subsystem (OpenH264) takes it. H264_CONTEXT_OPTION_HW_ACCEL off passes it by, named. */
static BOOL libavcodec_vaapi_encoder_init(H264_CONTEXT* h264)
{
	WINPR_ASSERT(h264);
	/* an H.264 encoder only: silent for HEVC, as Media Foundation's pair, so the words of the
	 * HEVC VA-API encoder before it stay on the form's row */
	if (!h264->Compressor || h264->hevc)
		return FALSE;
	/* the device first: without a GPU, nothing below applies */
	char node[64] = WINPR_C_ARRAY_INIT;
	if (!freerdp_render_node_present(node, sizeof(node)))
	{
		h264_decoder_text(h264, "%s", node);
		return FALSE;
	}
	/* not asked for (video.c's encoders turn H264_CONTEXT_OPTION_HW_ACCEL off): named, so a
	 * second H.264 line of the order says why the GPU was passed by */
	if (!h264->hwAccel)
	{
		h264_decoder_text(h264, "hardware not asked for this stream");
		return FALSE;
	}
	if (!avcodec_find_encoder_by_name("h264_vaapi"))
	{
		h264_decoder_text(h264, "no h264_vaapi encoder in this FFmpeg");
		return FALSE;
	}
#if defined(WITH_FFMPEG_VAAPI_PROBE)
	if (!InitOnceExecuteOnce(&h264VaOnce, h264_va_find, nullptr, nullptr))
	{
		h264_decoder_text(h264, "the VA-API H.264 probe did not run");
		return FALSE;
	}
	if (!h264VaFound)
	{
		h264_decoder_text(h264, "%s", h264VaWhy);
		return FALSE;
	}
#endif
	if (!libavcodec_init(h264))
	{
		h264_decoder_text(h264, "libavcodec did not open");
		return FALSE;
	}
	const H264_CONTEXT_LIBAVCODEC* sys = h264->pSystemData;
	if (!sys || !sys->hwctx || (sys->type != AV_HWDEVICE_TYPE_VAAPI))
	{
		libavcodec_uninit(h264);
		h264_decoder_text(h264, "no render node with FFmpeg's h264_vaapi encoder");
		return FALSE;
	}
	h264->encoderHardware = FREERDP_DECODE_HARDWARE_YES;
	return TRUE;
}

const H264_CONTEXT_SUBSYSTEM g_Subsystem_VAAPI_H264 = { "VA-API (FFmpeg)",
	                                                    libavcodec_vaapi_encoder_init,
	                                                    libavcodec_uninit, libavcodec_decompress,
	                                                    libavcodec_compress };
#endif
