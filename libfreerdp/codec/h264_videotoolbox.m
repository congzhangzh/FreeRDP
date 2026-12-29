/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Apple VideoToolbox H.264 and HEVC decoder and encoder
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

#include <stdlib.h>
#include <string.h>

#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <TargetConditionals.h>

/* the device the words name: an iPhone or iPad is not "this Mac" */
#if TARGET_OS_SIMULATOR
#define VT_THIS_DEVICE "this simulator (it has no hardware video decoders)"
#elif TARGET_OS_IPHONE
#define VT_THIS_DEVICE "this iPhone or iPad"
#else
#define VT_THIS_DEVICE "this Mac"
#endif

#include <winpr/assert.h>
#include <freerdp/log.h>

#include "h264.h"

typedef struct
{
	BYTE *data;
	size_t size;
	UINT32 spsId; /**< a PPS: its SPS; an HEVC SPS: its VPS */
} H264_VT_PARAMETER_SET;

/* The decoder takes H.264 or HEVC 4:2:0 (Main, Main 10), an Annex B stream either way. */
typedef struct
{
	VTDecompressionSessionRef session;
	CMVideoFormatDescriptionRef format;
	CVPixelBufferRef image;
	BOOL imageLocked;
	BOOL parametersChanged;
	BOOL needsIdr; /**< waits for a key picture: H.264 IDR, HEVC IRAP */
	BOOL hevc;     /**< HEVC (H.265) instead of H.264 */
	UINT32 ppsId;
	OSType pixelFormat;
	UINT32 bitDepth;   /**< of the session's stream: 8, or 10 (HEVC Main 10) */
	BOOL i444;         /**< of the session's stream: HEVC 4:4:4 (RExt), else 4:2:0 */
	/* the order's entry (decode_order.c) this context is: VideoToolbox with its hardware decoder
	 * required (a stream it cannot take fails its first key picture, the next decoder takes it),
	 * or VideoToolbox's software decoder, the last one */
	BOOL requireHw;
	BOOL softwareOnly;
	UINT16 *planes[3]; /**< 10 bits: the picture as planar 16-bit samples, value in the low bits */
	size_t planeSize[3];            /**< samples allocated in planes[] */
	BYTE *planes8[2];               /**< 8-bit 4:4:4: Cb and Cr out of the interleaved plane */
	size_t planeSize8[2];           /**< samples allocated in planes8[] */
	H264_VT_PARAMETER_SET vps[16];  /**< HEVC only */
	H264_VT_PARAMETER_SET sps[32];  /**< HEVC uses the first 16 */
	H264_VT_PARAMETER_SET pps[256]; /**< HEVC uses the first 64 */
} H264_CONTEXT_VIDEOTOOLBOX;

/* What the decoder does with a NAL unit */
typedef enum
{
	VT_NAL_FAIL,      /**< not taken: the decode fails */
	VT_NAL_SKIP,      /**< not passed on: delimiters, end of sequence or stream, filler */
	VT_NAL_PARAMETER, /**< a parameter set, kept for the format description */
	VT_NAL_SEI,       /**< passed on */
	VT_NAL_SLICE,     /**< a slice of any other picture */
	VT_NAL_KEY        /**< a slice of a key picture: H.264 IDR, HEVC IRAP (BLA, IDR, CRA) */
} H264_VT_NAL_KIND;

typedef struct
{
	const BYTE *data;
	size_t size;
	size_t offset;
	UINT32 bits;
	UINT32 byte;
	UINT32 zeros;
} H264_VT_BITS;

typedef struct
{
	CVPixelBufferRef image;
	OSStatus status;
	UINT32 count;
} H264_VT_OUTPUT;

WINPR_ATTR_MALLOC(free, 1)
static char *osstatus2str(OSStatus status)
{
	char *str = nullptr;
	size_t len = 0;
	(void)winpr_asprintf(&str, &len, "OSStatus %ld", status);
	return str;
}

/* Read only the RBSP identifiers needed to select the matching SPS/PPS. VideoToolbox
 * parses the complete parameter sets and slices. Keep emulation-prevention handling
 * here as the identifiers are Exp-Golomb coded, not necessarily byte aligned. */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_read_bit(H264_VT_BITS *bits, UINT32 *value)
{
	WINPR_ASSERT(bits);
	WINPR_ASSERT(value);
	WINPR_ASSERT(bits->data);

	if (bits->bits == 0)
	{
		if (bits->offset >= bits->size)
			return FALSE;
		UINT32 byte = bits->data[bits->offset++];
		if ((bits->zeros == 2) && (byte == 3))
		{
			if ((bits->offset >= bits->size) || (bits->data[bits->offset] > 3))
				return FALSE;
			byte = bits->data[bits->offset++];
			bits->zeros = 0;
		}
		bits->zeros = (byte == 0) ? MIN(bits->zeros + 1, 2) : 0;
		bits->byte = byte;
		bits->bits = 8;
	}
	*value = (bits->byte >> --bits->bits) & 1;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_read_ue(H264_VT_BITS *bits, UINT32 *value)
{
	WINPR_ASSERT(bits);
	WINPR_ASSERT(value);

	UINT32 bit = 0;
	UINT32 zeros = 0;
	while (TRUE)
	{
		if (!videotoolbox_read_bit(bits, &bit))
			return FALSE;
		if (bit != 0)
			break;
		if (++zeros > 31)
			return FALSE;
	}
	UINT32 result = 1;
	for (UINT32 x = 0; x < zeros; x++)
	{
		if (!videotoolbox_read_bit(bits, &bit))
			return FALSE;
		result = (result << 1) | bit;
	}
	*value = result - 1;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static size_t videotoolbox_start_code(const BYTE *data, size_t size, size_t *offset)
{
	WINPR_ASSERT(data);
	WINPR_ASSERT(offset);

	for (; (*offset < size) && ((size - *offset) >= 3); (*offset)++)
	{
		const BYTE *p = &data[*offset];
		if ((p[0] != 0) || (p[1] != 0))
			continue;
		if (p[2] == 1)
			return 3;
		if (((size - *offset) >= 4) && (p[2] == 0) && (p[3] == 1))
			return 4;
	}
	*offset = size;
	return 0;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_next_nal(const BYTE *data, size_t size, size_t *offset, const BYTE **nal,
                                  size_t *length)
{
	WINPR_ASSERT(data);
	WINPR_ASSERT(offset);
	WINPR_ASSERT(nal);
	WINPR_ASSERT(length);

	const size_t previous = *offset;
	const size_t prefix = videotoolbox_start_code(data, size, offset);
	if (prefix == 0)
		return FALSE;
	/* Annex B permits leading_zero_8bits, but not arbitrary leading bytes. */
	for (size_t x = previous; x < *offset; x++)
	{
		if (data[x] != 0)
			return FALSE;
	}
	*offset += prefix;
	const size_t start = *offset;
	(void)videotoolbox_start_code(data, size, offset);
	size_t end = *offset;
	while ((end > start) && (data[end - 1] == 0))
		end--;
	if ((end == start) || ((data[start] & 0x80) != 0))
		return FALSE;
	*nal = &data[start];
	*length = end - start;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_skip_bits(H264_VT_BITS *bits, UINT32 count)
{
	UINT32 bit = 0;
	for (UINT32 x = 0; x < count; x++)
	{
		if (!videotoolbox_read_bit(bits, &bit))
			return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_read_bits(H264_VT_BITS *bits, UINT32 count, UINT32 *value)
{
	WINPR_ASSERT(value);
	WINPR_ASSERT(count <= 32);

	UINT32 result = 0;
	for (UINT32 x = 0; x < count; x++)
	{
		UINT32 bit = 0;
		if (!videotoolbox_read_bit(bits, &bit))
			return FALSE;
		result = (result << 1) | bit;
	}
	*value = result;
	return TRUE;
}

static const char *videotoolbox_codec_name(const H264_CONTEXT_VIDEOTOOLBOX *sys)
{
	WINPR_ASSERT(sys);
	return sys->hevc ? "HEVC" : "H.264";
}

/* The NAL header is 1 byte in H.264 (type: 5 bits), 2 in HEVC (type: bits 1-6 of the first) */
static size_t videotoolbox_nal_header(const H264_CONTEXT_VIDEOTOOLBOX *sys)
{
	WINPR_ASSERT(sys);
	return sys->hevc ? 2 : 1;
}

WINPR_ATTR_NODISCARD
static BYTE videotoolbox_nal_type(const H264_CONTEXT_VIDEOTOOLBOX *sys, const BYTE *nal)
{
	WINPR_ASSERT(sys);
	WINPR_ASSERT(nal);
	return sys->hevc ? ((nal[0] >> 1) & 0x3F) : (nal[0] & 0x1F);
}

/* ITU-T H.264 table 7-1, ITU-T H.265 table 7-1 */
WINPR_ATTR_NODISCARD
static H264_VT_NAL_KIND videotoolbox_nal_kind(const H264_CONTEXT_VIDEOTOOLBOX *sys, const BYTE *nal,
                                              size_t length)
{
	WINPR_ASSERT(sys);
	WINPR_ASSERT(nal);

	/* an end of sequence or stream is the header alone */
	if (length < videotoolbox_nal_header(sys))
		return VT_NAL_FAIL;
	const BYTE type = videotoolbox_nal_type(sys, nal);
	if (!sys->hevc)
	{
		switch (type)
		{
			case 1:
				return VT_NAL_SLICE;
			case 5:
				return VT_NAL_KEY;
			case 6:
				return VT_NAL_SEI;
			case 7:
			case 8:
				return VT_NAL_PARAMETER;
			case 9:
			case 10:
			case 11:
			case 12:
				return VT_NAL_SKIP;
			default: /* Only ordinary AVC slices and SEI are submitted. */
				return VT_NAL_FAIL;
		}
	}
	/* TRAIL, TSA, STSA, RADL, RASL (0-9); BLA, IDR, CRA (16-21); 10-15 and 22-23 are reserved */
	if (type <= 9)
		return VT_NAL_SLICE;
	if ((type >= 16) && (type <= 21))
		return VT_NAL_KEY;
	switch (type)
	{
		case 32: /* VPS */
		case 33: /* SPS */
		case 34: /* PPS */
			return VT_NAL_PARAMETER;
		case 35: /* access unit delimiter */
		case 36: /* end of sequence */
		case 37: /* end of bitstream */
		case 38: /* filler data */
			return VT_NAL_SKIP;
		case 39: /* prefix SEI */
		case 40: /* suffix SEI */
			return VT_NAL_SEI;
		default:
			return VT_NAL_FAIL;
	}
}

/* The PPS a slice refers to */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_slice_pps(const H264_CONTEXT_VIDEOTOOLBOX *sys, const BYTE *nal,
                                   size_t length, BOOL key, UINT32 *ppsId)
{
	WINPR_ASSERT(sys);
	WINPR_ASSERT(nal);
	WINPR_ASSERT(ppsId);

	const size_t header = videotoolbox_nal_header(sys);
	H264_VT_BITS bits = { .data = nal + header, .size = length - header };
	UINT32 value = 0;
	if (sys->hevc)
	{
		/* first_slice_segment_in_pic_flag, no_output_of_prior_pics_flag (IRAP only), then
		 * slice_pic_parameter_set_id: ITU-T H.265 7.3.6.1 */
		if (!videotoolbox_skip_bits(&bits, key ? 2 : 1) || !videotoolbox_read_ue(&bits, ppsId))
			return FALSE;
		return *ppsId < 64;
	}
	/* first_mb_in_slice, slice_type, pic_parameter_set_id: ITU-T H.264 7.3.3 */
	if (!videotoolbox_read_ue(&bits, &value) || !videotoolbox_read_ue(&bits, &value) ||
	    !videotoolbox_read_ue(&bits, ppsId))
		return FALSE;
	return *ppsId < ARRAYSIZE(sys->pps);
}

/* HEVC profile_tier_level(1, maxSubLayersMinus1): ITU-T H.265 7.3.3. Only skipped: VideoToolbox
 * reads the parameter sets itself. */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_skip_profile_tier_level(H264_VT_BITS *bits, UINT32 maxSubLayersMinus1)
{
	BOOL profilePresent[8] = { FALSE };
	BOOL levelPresent[8] = { FALSE };

	/* general profile space, tier, idc, compatibility flags, constraint flags, level_idc */
	if (!videotoolbox_skip_bits(bits, 2 + 1 + 5 + 32 + 48 + 8))
		return FALSE;
	for (UINT32 x = 0; x < maxSubLayersMinus1; x++)
	{
		UINT32 profile = 0;
		UINT32 level = 0;
		if (!videotoolbox_read_bits(bits, 1, &profile) || !videotoolbox_read_bits(bits, 1, &level))
			return FALSE;
		profilePresent[x] = profile != 0;
		levelPresent[x] = level != 0;
	}
	if ((maxSubLayersMinus1 > 0) && !videotoolbox_skip_bits(bits, 2 * (8 - maxSubLayersMinus1)))
		return FALSE;
	for (UINT32 x = 0; x < maxSubLayersMinus1; x++)
	{
		if (profilePresent[x] && !videotoolbox_skip_bits(bits, 2 + 1 + 5 + 32 + 48))
			return FALSE;
		if (levelPresent[x] && !videotoolbox_skip_bits(bits, 8))
			return FALSE;
	}
	return TRUE;
}

/* The table entry an HEVC VPS, SPS or PPS goes in, and what it refers to */
WINPR_ATTR_NODISCARD
static H264_VT_PARAMETER_SET *videotoolbox_hevc_parameter(H264_CONTEXT_VIDEOTOOLBOX *sys,
                                                          const BYTE *nal, size_t length,
                                                          UINT32 *refId)
{
	WINPR_ASSERT(sys);
	WINPR_ASSERT(nal);
	WINPR_ASSERT(refId);

	H264_VT_BITS bits = { .data = nal + 2, .size = length - 2 };
	UINT32 id = 0;
	switch (videotoolbox_nal_type(sys, nal))
	{
		case 32: /* vps_video_parameter_set_id u(4) */
			if (!videotoolbox_read_bits(&bits, 4, &id))
				return nullptr;
			*refId = 0;
			return &sys->vps[id];
		case 33:
		{
			/* sps_video_parameter_set_id u(4), sps_max_sub_layers_minus1 u(3),
			 * sps_temporal_id_nesting_flag u(1), profile_tier_level, sps_seq_parameter_set_id */
			UINT32 maxSubLayersMinus1 = 0;
			if (!videotoolbox_read_bits(&bits, 4, refId) ||
			    !videotoolbox_read_bits(&bits, 3, &maxSubLayersMinus1) ||
			    (maxSubLayersMinus1 > 6) || !videotoolbox_skip_bits(&bits, 1) ||
			    !videotoolbox_skip_profile_tier_level(&bits, maxSubLayersMinus1) ||
			    !videotoolbox_read_ue(&bits, &id) || (id >= 16))
				return nullptr;
			return &sys->sps[id];
		}
		case 34: /* pps_pic_parameter_set_id ue(v), pps_seq_parameter_set_id ue(v) */
			if (!videotoolbox_read_ue(&bits, &id) || (id >= 64) ||
			    !videotoolbox_read_ue(&bits, refId) || (*refId >= 16))
				return nullptr;
			return &sys->pps[id];
		default:
			return nullptr;
	}
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_save_parameter(H264_CONTEXT_VIDEOTOOLBOX *sys, const BYTE *nal,
                                        size_t length)
{
	WINPR_ASSERT(sys);
	WINPR_ASSERT(nal);

	H264_VT_BITS bits = { .data = nal + 1, .size = length - 1 };
	UINT32 id = 0;
	UINT32 spsId = 0;
	H264_VT_PARAMETER_SET *parameter = nullptr;
	if (sys->hevc)
	{
		parameter = videotoolbox_hevc_parameter(sys, nal, length, &spsId);
		if (!parameter)
			return FALSE;
	}
	else if ((nal[0] & 0x1F) == 7)
	{
		/* profile_idc, constraint flags and level_idc precede seq_parameter_set_id. */
		for (UINT32 x = 0; x < 24; x++)
		{
			if (!videotoolbox_read_bit(&bits, &id))
				return FALSE;
		}
		if (!videotoolbox_read_ue(&bits, &id) || (id >= ARRAYSIZE(sys->sps)))
			return FALSE;
		parameter = &sys->sps[id];
	}
	else
	{
		if (!videotoolbox_read_ue(&bits, &id) || (id >= ARRAYSIZE(sys->pps)) ||
		    !videotoolbox_read_ue(&bits, &spsId) || (spsId >= ARRAYSIZE(sys->sps)))
			return FALSE;
		parameter = &sys->pps[id];
	}
	if ((parameter->size == length) && (memcmp(parameter->data, nal, length) == 0))
		return TRUE;
	BYTE *copy = malloc(length);
	if (!copy)
		return FALSE;
	memcpy(copy, nal, length);
	free(parameter->data);
	parameter->data = copy;
	parameter->size = length;
	parameter->spsId = spsId;
	sys->parametersChanged = TRUE;
	return TRUE;
}

static void videotoolbox_release_image(H264_CONTEXT *h264)
{
	WINPR_ASSERT(h264);

	H264_CONTEXT_VIDEOTOOLBOX *sys = h264->pSystemData;
	WINPR_ASSERT(sys);

	if (sys->image)
	{
		if (sys->imageLocked)
			CVPixelBufferUnlockBaseAddress(sys->image, kCVPixelBufferLock_ReadOnly);
		CVPixelBufferRelease(sys->image);
		sys->image = nullptr;
	}
	sys->imageLocked = FALSE;
	for (size_t x = 0; x < 3; x++)
	{
		h264->pYUVData[x] = nullptr;
		h264->iStride[x] = 0;
	}
	h264->YUVWidth = 0;
	h264->YUVHeight = 0;
}

static void videotoolbox_destroy_session(H264_CONTEXT *h264)
{
	WINPR_ASSERT(h264);

	H264_CONTEXT_VIDEOTOOLBOX *sys = h264->pSystemData;
	WINPR_ASSERT(sys);

	if (sys->session)
	{
		VTDecompressionSessionInvalidate(sys->session);
		CFRelease(sys->session);
		sys->session = nullptr;
	}
	if (sys->format)
	{
		CFRelease(sys->format);
		sys->format = nullptr;
	}
	sys->needsIdr = TRUE;
	h264->hwAccel = FALSE;
}

static void videotoolbox_output(WINPR_ATTR_UNUSED void *context, void *sourceFrame, OSStatus status,
                                WINPR_ATTR_UNUSED VTDecodeInfoFlags flags, CVImageBufferRef image,
                                WINPR_ATTR_UNUSED CMTime pts, WINPR_ATTR_UNUSED CMTime duration)
{
	WINPR_ASSERT(sourceFrame);
	/* context is unused; image may be NULL on failure or when a frame is dropped. */
	H264_VT_OUTPUT *output = sourceFrame;
	output->count++;
	output->status = status;
	if (image)
	{
		if (output->image)
			CVPixelBufferRelease(output->image);
		output->image = CVPixelBufferRetain(image);
	}
}

/* bit_depth_luma_minus8 and bit_depth_chroma_minus8 of an HEVC SPS ([H.265] 7.3.2.2.1); the
 * decoder takes 4:2:0 or 4:4:4 (RExt, one colour plane) with the same depth for luma and chroma
 * only; i444 says which */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_hevc_bit_depth(const H264_VT_PARAMETER_SET *sps, UINT32 *bitDepth,
                                        BOOL *i444)
{
	WINPR_ASSERT(sps);
	WINPR_ASSERT(bitDepth);
	WINPR_ASSERT(i444);

	if (!sps->data || (sps->size < 3))
		return FALSE;
	H264_VT_BITS bits = { .data = sps->data + 2, .size = sps->size - 2 };
	UINT32 maxSubLayersMinus1 = 0;
	UINT32 value = 0;
	UINT32 chroma = 0;
	UINT32 conformance = 0;
	UINT32 luma = 0;
	UINT32 chromaDepth = 0;
	if (!videotoolbox_skip_bits(&bits, 4) ||
	    !videotoolbox_read_bits(&bits, 3, &maxSubLayersMinus1) || (maxSubLayersMinus1 > 6) ||
	    !videotoolbox_skip_bits(&bits, 1) ||
	    !videotoolbox_skip_profile_tier_level(&bits, maxSubLayersMinus1) ||
	    !videotoolbox_read_ue(&bits, &value) || !videotoolbox_read_ue(&bits, &chroma) ||
	    ((chroma != 1) && (chroma != 3)))
		return FALSE;
	/* separate_colour_plane_flag: three monochrome pictures, not taken */
	if ((chroma == 3) && (!videotoolbox_read_bits(&bits, 1, &value) || (value != 0)))
		return FALSE;
	if (!videotoolbox_read_ue(&bits, &value) || !videotoolbox_read_ue(&bits, &value) ||
	    !videotoolbox_read_bits(&bits, 1, &conformance))
		return FALSE;
	for (size_t x = 0; (conformance != 0) && (x < 4); x++)
	{
		if (!videotoolbox_read_ue(&bits, &value))
			return FALSE;
	}
	if (!videotoolbox_read_ue(&bits, &luma) || !videotoolbox_read_ue(&bits, &chromaDepth) ||
	    (luma != chromaDepth) || (luma > 2))
		return FALSE;
	*bitDepth = 8 + luma;
	*i444 = (chroma == 3);
	return (*bitDepth == 8) || (*bitDepth == 10);
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_ensure_session(H264_CONTEXT *h264, UINT32 ppsId)
{
	WINPR_ASSERT(h264);

	H264_CONTEXT_VIDEOTOOLBOX *sys = h264->pSystemData;
	WINPR_ASSERT(sys);

	if (sys->session && !sys->parametersChanged && (sys->ppsId == ppsId))
		return TRUE;
	const H264_VT_PARAMETER_SET *pps = &sys->pps[ppsId];
	const H264_VT_PARAMETER_SET *sps = &sys->sps[pps->spsId];
	if (!pps->data || !sps->data)
		return FALSE;
	CMVideoFormatDescriptionRef format = nullptr;
	OSStatus status = kCMFormatDescriptionError_InvalidParameter;
	if (sys->hevc)
	{
		const H264_VT_PARAMETER_SET *vps = &sys->vps[sps->spsId];
		if (!vps->data)
			return FALSE;
		const BYTE *parameters[] = { vps->data, sps->data, pps->data };
		const size_t lengths[] = { vps->size, sps->size, pps->size };
		if (__builtin_available(macOS 10.13, iOS 11.0, tvOS 11.0, *))
			status = CMVideoFormatDescriptionCreateFromHEVCParameterSets(
			    kCFAllocatorDefault, ARRAYSIZE(parameters), parameters, lengths, 4, nullptr,
			    &format);
	}
	else
	{
		const BYTE *parameters[] = { sps->data, pps->data };
		const size_t lengths[] = { sps->size, pps->size };
		status = CMVideoFormatDescriptionCreateFromH264ParameterSets(
		    kCFAllocatorDefault, ARRAYSIZE(parameters), parameters, lengths, 4, &format);
	}
	if (status != noErr)
	{
		char *str = osstatus2str(status);
		WLog_Print(h264->log, WLOG_WARN, "VideoToolbox %s format creation failed: %s",
		           videotoolbox_codec_name(sys), str);
		free(str);
		return FALSE;
	}
	/* Preserve sample values, including auxiliary AVC444 chroma encoded in luma.
	 * Do not ask VideoToolbox to scale, convert to RGB, or change the video range or the bit
	 * depth: Main 10 comes as 10 bits (biplanar, the only 10-bit 4:2:0 output), Main as 8.
	 * HEVC 4:4:4 (RExt) comes biplanar too, Y and full resolution CbCr, at its own depth. */
	UINT32 bitDepth = 8;
	BOOL i444 = FALSE;
	if (sys->hevc && !videotoolbox_hevc_bit_depth(sps, &bitDepth, &i444))
	{
		WLog_Print(h264->log, WLOG_WARN,
		           "VideoToolbox: HEVC SPS not 4:2:0 or 4:4:4 at 8 or 10 bits");
		CFRelease(format);
		return FALSE;
	}
	if (bitDepth > h264->hevcBitDepth)
	{
		WLog_Print(h264->log, WLOG_WARN,
		           "VideoToolbox: %" PRIu32 "-bit HEVC, but the decoder was opened for %" PRIu32,
		           bitDepth, h264->hevcBitDepth);
		CFRelease(format);
		return FALSE;
	}
	const BOOL fullRange =
	    CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_FullRangeVideo) ==
	    kCFBooleanTrue;
	OSType pixelFormat = fullRange ? kCVPixelFormatType_420YpCbCr8PlanarFullRange
	                               : kCVPixelFormatType_420YpCbCr8Planar;
	if (bitDepth > 8)
		pixelFormat = fullRange ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
		                        : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange;
	if (i444)
	{
		if (bitDepth > 8)
			pixelFormat = fullRange ? kCVPixelFormatType_444YpCbCr10BiPlanarFullRange
			                        : kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange;
		else
			pixelFormat = fullRange ? kCVPixelFormatType_444YpCbCr8BiPlanarFullRange
			                        : kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange;
	}
	if (sys->session && (sys->pixelFormat == pixelFormat) &&
	    VTDecompressionSessionCanAcceptFormatDescription(sys->session, format))
	{
		CFRelease(sys->format);
		sys->format = format;
		sys->parametersChanged = FALSE;
		sys->ppsId = ppsId;
		return TRUE;
	}

	videotoolbox_destroy_session(h264);
	CFNumberRef pixel = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pixelFormat);
	if (!pixel)
	{
		CFRelease(format);
		return FALSE;
	}
	const void *keys[] = { kCVPixelBufferPixelFormatTypeKey };
	const void *values[] = { pixel };
	CFDictionaryRef attributes =
	    CFDictionaryCreate(kCFAllocatorDefault, keys, values, ARRAYSIZE(keys),
	                       &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFRelease(pixel);
	if (!attributes)
	{
		CFRelease(format);
		return FALSE;
	}
	const VTDecompressionOutputCallbackRecord callback = { videotoolbox_output, nullptr };
	/* The decoder specification is the order's entry: the media engine required (Apple's
	 * software decoder is never used silently in its place), or Apple's software decoder alone.
	 * SoftwareGdi and H264_CONTEXT_OPTION_HW_ACCEL deliberately do not control it. */
	CFDictionaryRef spec = nullptr;
	if (sys->requireHw || sys->softwareOnly)
	{
		const void *specKeys[] = {
			sys->requireHw ? kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder
			               : kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder
		};
		const void *specValues[] = { sys->requireHw ? kCFBooleanTrue : kCFBooleanFalse };
		spec = CFDictionaryCreate(kCFAllocatorDefault, specKeys, specValues, ARRAYSIZE(specKeys),
		                          &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		if (!spec)
		{
			CFRelease(attributes);
			CFRelease(format);
			return FALSE;
		}
	}
	status = VTDecompressionSessionCreate(kCFAllocatorDefault, format, spec, attributes, &callback,
	                                      &sys->session);
	if (spec)
		CFRelease(spec);
	CFRelease(attributes);
	if (status != noErr)
	{
		char *str = osstatus2str(status);
		/* with the media engine required: this Mac's has no decoder for the stream's profile
		 * (e.g. HEVC 4:4:4 before M2), the next decoder of the order takes the key picture */
		WLog_Print(h264->log, WLOG_WARN, "VideoToolbox %s %ssession creation failed: %s",
		           videotoolbox_codec_name(sys), sys->requireHw ? "hardware " : "", str);
		free(str);
		CFRelease(format);
		return FALSE;
	}
	sys->format = format;
	sys->pixelFormat = pixelFormat;
	sys->bitDepth = bitDepth;
	sys->i444 = i444;
	sys->ppsId = ppsId;
	sys->parametersChanged = FALSE;
	/* RealTime is a scheduling hint, not permission to drop RDP subframes. */
	(void)VTSessionSetProperty(sys->session, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
	if (__builtin_available(macOS 10.9, iOS 17.0, tvOS 17.0, *))
	{
		CFTypeRef hardware = nullptr;
		status = VTSessionCopyProperty(
		    sys->session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
		    kCFAllocatorDefault, &hardware);
		if (status == noErr)
		{
			h264->hwAccel = (hardware == kCFBooleanTrue);
			/* the session starts inside a decode, so this one counts as well */
			h264->decoderHardware =
			    h264->hwAccel ? FREERDP_DECODE_HARDWARE_YES : FREERDP_DECODE_HARDWARE_NO;
			h264->lastDecode.hardware = h264->decoderHardware;
			WLog_Print(h264->log, WLOG_DEBUG, "VideoToolbox %s decoder: %s",
			           videotoolbox_codec_name(sys), h264->hwAccel ? "hardware" : "software");
		}
		if (hardware)
			CFRelease(hardware);
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_plane16(H264_CONTEXT_VIDEOTOOLBOX *sys, size_t x, size_t samples)
{
	WINPR_ASSERT(sys);
	if (sys->planeSize[x] >= samples)
		return TRUE;
	UINT16 *plane = realloc(sys->planes[x], samples * sizeof(UINT16));
	if (!plane)
		return FALSE;
	sys->planes[x] = plane;
	sys->planeSize[x] = samples;
	return TRUE;
}

/* A 10-bit picture (Y plane, interleaved CbCr plane at half resolution, or full for 4:4:4, each
 * sample 10 bits in the high bits of 16) to planar 16-bit samples with the value in the low bits,
 * as h26X_decompress takes them */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_map_image10(H264_CONTEXT *h264, CVPixelBufferRef image, size_t width,
                                     size_t height)
{
	H264_CONTEXT_VIDEOTOOLBOX *sys = h264->pSystemData;
	WINPR_ASSERT(sys);

	const size_t cw = sys->i444 ? width : (width + 1) / 2;
	const size_t ch = sys->i444 ? height : (height + 1) / 2;
	if ((CVPixelBufferGetPlaneCount(image) != 2) || !videotoolbox_plane16(sys, 0, width * height) ||
	    !videotoolbox_plane16(sys, 1, cw * ch) || !videotoolbox_plane16(sys, 2, cw * ch))
		return FALSE;
	const size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(image, 0);
	const size_t cStride = CVPixelBufferGetBytesPerRowOfPlane(image, 1);
	const BYTE *y = CVPixelBufferGetBaseAddressOfPlane(image, 0);
	const BYTE *c = CVPixelBufferGetBaseAddressOfPlane(image, 1);
	if (!y || !c || (yStride < width * 2) || (cStride < cw * 4) ||
	    (CVPixelBufferGetWidthOfPlane(image, 0) < width) ||
	    (CVPixelBufferGetHeightOfPlane(image, 0) < height) ||
	    (CVPixelBufferGetWidthOfPlane(image, 1) < cw) ||
	    (CVPixelBufferGetHeightOfPlane(image, 1) < ch))
		return FALSE;

	for (size_t row = 0; row < height; row++)
	{
		const UINT16 *src = (const UINT16 *)(y + row * yStride);
		UINT16 *dst = &sys->planes[0][row * width];
		for (size_t col = 0; col < width; col++)
			dst[col] = src[col] >> 6;
	}
	for (size_t row = 0; row < ch; row++)
	{
		const UINT16 *src = (const UINT16 *)(c + row * cStride);
		UINT16 *u = &sys->planes[1][row * cw];
		UINT16 *v = &sys->planes[2][row * cw];
		for (size_t col = 0; col < cw; col++)
		{
			u[col] = src[2 * col] >> 6;
			v[col] = src[2 * col + 1] >> 6;
		}
	}
	for (size_t x = 0; x < 3; x++)
		h264->pYUVData[x] = (BYTE *)sys->planes[x];
	h264->iStride[0] = (UINT32)(width * 2);
	h264->iStride[1] = (UINT32)(cw * 2);
	h264->iStride[2] = (UINT32)(cw * 2);
	h264->bitDepth = 10;
	return TRUE;
}

/* An 8-bit 4:4:4 picture (Y plane, interleaved CbCr plane at full resolution): Y as it is, Cb
 * and Cr split into planes of their own */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_map_image444(H264_CONTEXT *h264, CVPixelBufferRef image, size_t width,
                                      size_t height)
{
	H264_CONTEXT_VIDEOTOOLBOX *sys = h264->pSystemData;
	WINPR_ASSERT(sys);

	if (CVPixelBufferGetPlaneCount(image) != 2)
		return FALSE;
	for (size_t x = 0; x < 2; x++)
	{
		if (sys->planeSize8[x] >= width * height)
			continue;
		BYTE *plane = realloc(sys->planes8[x], width * height);
		if (!plane)
			return FALSE;
		sys->planes8[x] = plane;
		sys->planeSize8[x] = width * height;
	}
	const size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(image, 0);
	const size_t cStride = CVPixelBufferGetBytesPerRowOfPlane(image, 1);
	BYTE *y = CVPixelBufferGetBaseAddressOfPlane(image, 0);
	const BYTE *c = CVPixelBufferGetBaseAddressOfPlane(image, 1);
	if (!y || !c || (yStride < width) || (yStride > UINT32_MAX) || (cStride < width * 2) ||
	    (CVPixelBufferGetWidthOfPlane(image, 0) < width) ||
	    (CVPixelBufferGetHeightOfPlane(image, 0) < height) ||
	    (CVPixelBufferGetWidthOfPlane(image, 1) < width) ||
	    (CVPixelBufferGetHeightOfPlane(image, 1) < height))
		return FALSE;

	for (size_t row = 0; row < height; row++)
	{
		const BYTE *src = c + row * cStride;
		BYTE *u = &sys->planes8[0][row * width];
		BYTE *v = &sys->planes8[1][row * width];
		for (size_t col = 0; col < width; col++)
		{
			u[col] = src[2 * col];
			v[col] = src[2 * col + 1];
		}
	}
	h264->pYUVData[0] = y;
	h264->pYUVData[1] = sys->planes8[0];
	h264->pYUVData[2] = sys->planes8[1];
	h264->iStride[0] = (UINT32)yStride;
	h264->iStride[1] = (UINT32)width;
	h264->iStride[2] = (UINT32)width;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_map_image(H264_CONTEXT *h264)
{
	WINPR_ASSERT(h264);

	H264_CONTEXT_VIDEOTOOLBOX *sys = h264->pSystemData;
	WINPR_ASSERT(sys);

	CVPixelBufferRef image = sys->image;
	WINPR_ASSERT(image);

	const size_t width = CVPixelBufferGetWidth(image);
	const size_t height = CVPixelBufferGetHeight(image);
	if ((width == 0) || (height == 0) || (width > UINT32_MAX) || (height > UINT32_MAX) ||
	    (CVPixelBufferGetPixelFormatType(image) != sys->pixelFormat))
		return FALSE;
	if (CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
		return FALSE;
	sys->imageLocked = TRUE;
	h264->bitDepth = 8;
	h264->yuv444 = sys->i444;
	if ((sys->bitDepth == 8) && sys->i444)
	{
		if (!videotoolbox_map_image444(h264, image, width, height))
			return FALSE;
		h264->YUVWidth = (UINT32)width;
		h264->YUVHeight = (UINT32)height;
		return TRUE;
	}
	if (sys->bitDepth > 8)
	{
		if (!videotoolbox_map_image10(h264, image, width, height))
			return FALSE;
		h264->YUVWidth = (UINT32)width;
		h264->YUVHeight = (UINT32)height;
		return TRUE;
	}
	if (CVPixelBufferGetPlaneCount(image) != 3)
		return FALSE;
	for (size_t x = 0; x < 3; x++)
	{
		const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(image, x);
		const size_t planeWidth = (x == 0) ? width : (width + 1) / 2;
		const size_t planeHeight = (x == 0) ? height : (height + 1) / 2;
		BYTE *data = CVPixelBufferGetBaseAddressOfPlane(image, x);
		if (!data || (stride < planeWidth) || (stride > UINT32_MAX) ||
		    (CVPixelBufferGetWidthOfPlane(image, x) < planeWidth) ||
		    (CVPixelBufferGetHeightOfPlane(image, x) < planeHeight))
			return FALSE;
		h264->pYUVData[x] = data;
		h264->iStride[x] = (UINT32)stride;
	}
	h264->YUVWidth = (UINT32)width;
	h264->YUVHeight = (UINT32)height;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static int videotoolbox_decompress(H264_CONTEXT *WINPR_RESTRICT h264,
                                   const BYTE *WINPR_RESTRICT data, UINT32 size)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(data || (size == 0));

	H264_CONTEXT_VIDEOTOOLBOX *sys = h264->pSystemData;
	WINPR_ASSERT(sys);

	CMBlockBufferRef block = nullptr;
	CMSampleBufferRef sample = nullptr;
	H264_VT_OUTPUT output = { 0 };
	int result = -1;
	size_t sampleSize = 0;
	size_t offset = 0;
	UINT32 ppsId = UINT32_MAX;
	BOOL idr = FALSE;
	videotoolbox_release_image(h264);
	if (size == 0)
		return 0;
	while (offset < size)
	{
		const BYTE *nal = nullptr;
		size_t length = 0;
		if (!videotoolbox_next_nal(data, size, &offset, &nal, &length))
			goto fail;
		const H264_VT_NAL_KIND kind = videotoolbox_nal_kind(sys, nal, length);
		if (kind == VT_NAL_FAIL)
			goto fail;
		if (kind == VT_NAL_SKIP)
			continue;
		if (kind == VT_NAL_PARAMETER)
		{
			if (!videotoolbox_save_parameter(sys, nal, length))
				goto fail;
			continue;
		}
		if ((kind == VT_NAL_SLICE) || (kind == VT_NAL_KEY))
		{
			const BOOL key = (kind == VT_NAL_KEY);
			UINT32 slicePps = 0;
			if (!videotoolbox_slice_pps(sys, nal, length, key, &slicePps))
				goto fail;
			/* all slices of the picture: one PPS, all key or none */
			if ((ppsId != UINT32_MAX) && ((ppsId != slicePps) || (idr != key)))
				goto fail;
			ppsId = slicePps;
			idr = key;
		}
		if ((length > UINT32_MAX - 4) || (sampleSize > UINT32_MAX - length - 4))
			goto fail;
		sampleSize += length + 4;
	}
	/* Parameter sets may arrive separately from the first picture (MS-RDPEVOR). */
	if (ppsId == UINT32_MAX)
		return 0;
	if (!videotoolbox_ensure_session(h264, ppsId))
		goto fail;
	if (sys->needsIdr && !idr)
	{
		WLog_Print(h264->log, WLOG_WARN, "VideoToolbox %s decoder requires a key picture",
		           videotoolbox_codec_name(sys));
		goto fail;
	}
	OSStatus status = CMBlockBufferCreateWithMemoryBlock(
	    kCFAllocatorDefault, nullptr, sampleSize, kCFAllocatorDefault, nullptr, 0, sampleSize,
	    kCMBlockBufferAssureMemoryNowFlag, &block);
	if (status != noErr)
		goto fail;
	char *bytes = nullptr;
	status = CMBlockBufferGetDataPointer(block, 0, nullptr, nullptr, &bytes);
	if ((status != noErr) || !bytes)
		goto fail;
	offset = 0;
	size_t written = 0;
	while (offset < size)
	{
		const BYTE *nal = nullptr;
		size_t length = 0;
		if (!videotoolbox_next_nal(data, size, &offset, &nal, &length))
			goto fail;
		const H264_VT_NAL_KIND kind = videotoolbox_nal_kind(sys, nal, length);
		if ((kind != VT_NAL_SLICE) && (kind != VT_NAL_KEY) && (kind != VT_NAL_SEI))
			continue;
		bytes[written++] = (char)((length >> 24) & 0xFF);
		bytes[written++] = (char)((length >> 16) & 0xFF);
		bytes[written++] = (char)((length >> 8) & 0xFF);
		bytes[written++] = (char)(length & 0xFF);
		memcpy(&bytes[written], nal, length);
		written += length;
	}
	WINPR_ASSERT(written == sampleSize);
	status = CMSampleBufferCreateReady(kCFAllocatorDefault, block, sys->format, 1, 0, nullptr, 1,
	                                   &sampleSize, &sample);
	if (status != noErr)
		goto fail;
	/* Neither asynchronous nor temporal processing is enabled: the callback completes
	 * before this returns. AVC444 feeds main/auxiliary pictures through the SAME session,
	 * and FreeRDP must consume each output before submitting the following subframe. */
	status = VTDecompressionSessionDecodeFrame(sys->session, sample, 0, &output, nullptr);
	if ((status != noErr) || (output.status != noErr) || (output.count != 1) || !output.image)
	{
		char *str1 = osstatus2str(status);
		char *str2 = osstatus2str(output.status);
		WLog_Print(h264->log, WLOG_WARN, "VideoToolbox %s decode failed: %s / %s, outputs=%" PRIu32,
		           videotoolbox_codec_name(sys), str1, str2, output.count);
		free(str1);
		free(str2);
#if TARGET_OS_IPHONE
		/* iOS takes the decoder from an app in the background */
		h264->decoderTaken =
		    (status == kVTInvalidSessionErr) || (output.status == kVTInvalidSessionErr);
#endif
		goto fail;
	}
	sys->image = output.image;
	output.image = nullptr;
	if (!videotoolbox_map_image(h264))
		goto fail;
	sys->needsIdr = FALSE;
	result = 1;
fail:
	if (output.image)
		CVPixelBufferRelease(output.image);
	if (sample)
		CFRelease(sample);
	if (block)
		CFRelease(block);
	if (result < 0)
	{
		/* A skipped/dropped reference picture makes subsequent P pictures unsafe. Keep
		 * cached parameter sets, but require an IDR rather than displaying stale pixels. */
		videotoolbox_release_image(h264);
		videotoolbox_destroy_session(h264);
	}
	return result;
}

/* The encoder: VideoToolbox compresses NV12 into AVCC/HVCC (length-prefixed NAL units, the
 * parameter sets kept in the format description); RDP's AVC420 and HEVC420 carry an Annex B
 * stream, so the lengths become start codes and the parameter sets (H.264 SPS/PPS, HEVC
 * VPS/SPS/PPS) go in front of every keyframe. HEVC 4:2:0 (Main) and 4:4:4 (RExt) at 8 bits; the
 * SPS of every keyframe is checked against what was asked, as VideoToolbox answers a request it
 * can't meet with another stream (a 4:4:4 10-bit picture comes out 4:4:4 8-bit; with the Main
 * profile, a 4:4:4 picture comes out 4:2:0). */
typedef struct
{
	VTCompressionSessionRef session;
	UINT32 width;
	UINT32 height;
	UINT32 frameRate;
	UINT32 bitRate;
	UINT32 qp;
	H264_RATECONTROL_MODE rateControl;
	BOOL fullRange;
	BOOL hevc; /**< HEVC (H.265) instead of H.264 */
	BOOL i444; /**< HEVC 4:4:4 (RExt) instead of 4:2:0 */
	INT64 frameIndex;
	BYTE *data;
	size_t size;
	size_t length;
	OSStatus status;
	BOOL failed;
	wLog *log;
} H264_CONTEXT_VT_ENCODER;

/* the picture the encoder takes: NV12, or its 4:4:4 form (chroma at full size) */
WINPR_ATTR_NODISCARD
static OSType videotoolbox_encoder_pixel_format(BOOL i444, BOOL fullRange)
{
	if (i444)
		return fullRange ? kCVPixelFormatType_444YpCbCr8BiPlanarFullRange
		                 : kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange;
	return fullRange ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
	                 : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
}

/* full range: FreeRDP's RGB to YUV conversion uses the whole 0..255 range
 * video range: FreeRDP's camera path supplies video-range YUV */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_full_range(const H264_CONTEXT *h264)
{
	WINPR_ASSERT(h264);
	switch (h264->UsageType)
	{
		case H264_CAMERA_VIDEO_REAL_TIME:
		case H264_CAMERA_VIDEO_NON_REAL_TIME:
			return FALSE;
		default:
			return TRUE;
	}
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_append(H264_CONTEXT_VT_ENCODER *enc, const void *data, size_t size)
{
	WINPR_ASSERT(enc);

	if (size > SIZE_MAX - enc->length)
		return FALSE;
	const size_t need = enc->length + size;
	if (need > enc->size)
	{
		size_t newSize = MAX(need, 4096);
		if (enc->size <= SIZE_MAX / 2)
			newSize = MAX(newSize, enc->size * 2);
		BYTE *tmp = realloc(enc->data, newSize);
		if (!tmp)
			return FALSE;
		enc->data = tmp;
		enc->size = newSize;
	}
	if (size > 0)
		memcpy(&enc->data[enc->length], data, size);
	enc->length = need;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_append_nal(H264_CONTEXT_VT_ENCODER *enc, const void *nal,
                                            size_t size)
{
	static const BYTE startCode[] = { 0x00, 0x00, 0x00, 0x01 };
	return videotoolbox_encoder_append(enc, startCode, sizeof(startCode)) &&
	       videotoolbox_encoder_append(enc, nal, size);
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_is_keyframe(CMSampleBufferRef sample)
{
	/* a sample without attachments is a sync sample */
	CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sample, false);
	if (!attachments || (CFArrayGetCount(attachments) < 1))
		return TRUE;
	CFDictionaryRef dict = CFArrayGetValueAtIndex(attachments, 0);
	const void *notSync = nullptr;
	if (dict && CFDictionaryGetValueIfPresent(dict, kCMSampleAttachmentKey_NotSync, &notSync) &&
	    notSync && CFBooleanGetValue((CFBooleanRef)notSync))
		return FALSE;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static const char *videotoolbox_encoder_name(const H264_CONTEXT_VT_ENCODER *enc)
{
	WINPR_ASSERT(enc);
	return enc->hevc ? "HEVC" : "H.264";
}

/* one parameter set of the stream (index), or only their count and the NAL length size */
WINPR_ATTR_NODISCARD
static OSStatus videotoolbox_encoder_parameter_set(const H264_CONTEXT_VT_ENCODER *enc,
                                                   CMFormatDescriptionRef format, size_t index,
                                                   const uint8_t **set, size_t *setSize,
                                                   size_t *count, int *nalHeaderLength)
{
	WINPR_ASSERT(enc);
	if (enc->hevc)
	{
		if (__builtin_available(macOS 10.13, iOS 11.0, tvOS 11.0, *))
			return CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(format, index, set, setSize,
			                                                          count, nalHeaderLength);
		return kVTCouldNotFindVideoEncoderErr;
	}
	return CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, index, set, setSize, count,
	                                                          nalHeaderLength);
}

/* an HEVC SPS of the stream says what was asked: 8 bits, 4:4:4 or 4:2:0 (other NAL units pass) */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_sps_matches(const H264_CONTEXT_VT_ENCODER *enc, const uint8_t *nal,
                                             size_t size)
{
	WINPR_ASSERT(enc);
	if (!nal || (size < 2) || (((nal[0] >> 1) & 0x3f) != 33))
		return TRUE;
	const H264_VT_PARAMETER_SET sps = { .data = (BYTE *)nal, .size = size, .spsId = 0 };
	UINT32 bitDepth = 0;
	BOOL i444 = FALSE;
	if (!videotoolbox_hevc_bit_depth(&sps, &bitDepth, &i444))
		return FALSE;
	if ((bitDepth == 8) && (i444 == enc->i444))
		return TRUE;
	WLog_Print(enc->log, WLOG_ERROR,
	           "VideoToolbox HEVC encoder: asked for %s 8-bit, it made %s %" PRIu32 "-bit",
	           enc->i444 ? "4:4:4" : "4:2:0", i444 ? "4:4:4" : "4:2:0", bitDepth);
	return FALSE;
}

static void videotoolbox_encoder_fail(H264_CONTEXT_VT_ENCODER *enc, OSStatus status,
                                      const char *what)
{
	WINPR_ASSERT(enc);
	enc->failed = TRUE;
	enc->status = status;
	char *str = osstatus2str(status);
	WLog_Print(enc->log, WLOG_ERROR, "VideoToolbox %s encoder: %s failed: %s",
	           videotoolbox_encoder_name(enc), what, str);
	free(str);
}

static void videotoolbox_encoder_output(void *refcon, WINPR_ATTR_UNUSED void *frameRefcon,
                                        OSStatus status, VTEncodeInfoFlags flags,
                                        CMSampleBufferRef sample)
{
	H264_CONTEXT_VT_ENCODER *enc = refcon;
	WINPR_ASSERT(enc);

	if (status != noErr)
	{
		videotoolbox_encoder_fail(enc, status, "encoding a frame");
		return;
	}
	/* a dropped frame has no sample: nothing to send */
	if (!sample || ((flags & kVTEncodeInfo_FrameDropped) != 0))
		return;

	int nalHeaderLength = 4;
	CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
	if (format)
	{
		size_t count = 0;
		OSStatus rc = videotoolbox_encoder_parameter_set(enc, format, 0, nullptr, nullptr, &count,
		                                                 &nalHeaderLength);
		if (rc != noErr)
		{
			videotoolbox_encoder_fail(enc, rc, "reading the parameter sets");
			return;
		}
		if (videotoolbox_encoder_is_keyframe(sample))
		{
			for (size_t x = 0; x < count; x++)
			{
				const uint8_t *set = nullptr;
				size_t setSize = 0;
				rc = videotoolbox_encoder_parameter_set(enc, format, x, &set, &setSize, nullptr,
				                                        nullptr);
				if (rc != noErr)
				{
					videotoolbox_encoder_fail(enc, rc, "reading a parameter set");
					return;
				}
				if (!videotoolbox_encoder_append_nal(enc, set, setSize))
				{
					videotoolbox_encoder_fail(enc, kVTAllocationFailedErr,
					                          "copying a parameter set");
					return;
				}
				if (enc->hevc && !videotoolbox_encoder_sps_matches(enc, set, setSize))
				{
					videotoolbox_encoder_fail(enc, kVTParameterErr,
					                          enc->i444 ? "making HEVC 4:4:4 8-bit"
					                                    : "making HEVC 4:2:0 8-bit");
					return;
				}
			}
		}
	}
	if ((nalHeaderLength < 1) || (nalHeaderLength > 4))
	{
		videotoolbox_encoder_fail(enc, kVTParameterErr, "the NAL length size");
		return;
	}

	CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
	if (!block)
	{
		videotoolbox_encoder_fail(enc, kVTParameterErr, "getting the frame data");
		return;
	}

	size_t total = 0;
	size_t contiguous = 0;
	char *ptr = nullptr;
	BYTE *copy = nullptr;
	OSStatus rc = CMBlockBufferGetDataPointer(block, 0, &contiguous, &total, &ptr);
	if ((rc == noErr) && (contiguous < total))
	{
		/* not one piece: copy it */
		copy = malloc(total);
		if (!copy)
			rc = kVTAllocationFailedErr;
		else
			rc = CMBlockBufferCopyDataBytes(block, 0, total, copy);
		ptr = (char *)copy;
	}
	if (rc != noErr)
	{
		videotoolbox_encoder_fail(enc, rc, "reading the frame data");
		free(copy);
		return;
	}

	const BYTE *data = (const BYTE *)ptr;
	const size_t header = (size_t)nalHeaderLength;
	size_t offset = 0;
	while (total - offset > header)
	{
		size_t nalSize = 0;
		for (size_t x = 0; x < header; x++)
			nalSize = (nalSize << 8) | data[offset + x];
		offset += header;
		if (nalSize > total - offset)
		{
			videotoolbox_encoder_fail(enc, kVTParameterErr, "a NAL unit longer than the frame");
			break;
		}
		if (!videotoolbox_encoder_append_nal(enc, &data[offset], nalSize))
		{
			videotoolbox_encoder_fail(enc, kVTAllocationFailedErr, "copying a NAL unit");
			break;
		}
		offset += nalSize;
	}
	free(copy);
}

static void videotoolbox_encoder_destroy(H264_CONTEXT_VT_ENCODER *enc)
{
	WINPR_ASSERT(enc);

	if (enc->session)
	{
		(void)VTCompressionSessionCompleteFrames(enc->session, kCMTimeInvalid);
		VTCompressionSessionInvalidate(enc->session);
		CFRelease(enc->session);
		enc->session = nullptr;
	}
}

static BOOL videotoolbox_encoder_set(H264_CONTEXT_VT_ENCODER *enc, CFStringRef key, CFTypeRef value,
                                     const char *name)
{
	WINPR_ASSERT(enc);
	WINPR_ASSERT(name);

	if (!value)
		return FALSE;
	const OSStatus rc = VTSessionSetProperty(enc->session, key, value);
	if (rc != noErr)
	{
		char *str = osstatus2str(rc);
		WLog_Print(enc->log, WLOG_DEBUG, "VideoToolbox %s encoder: %s not set: %s",
		           videotoolbox_encoder_name(enc), name, str);
		free(str);
		return FALSE;
	}
	return TRUE;
}

static BOOL videotoolbox_encoder_set_int(H264_CONTEXT_VT_ENCODER *enc, CFStringRef key,
                                         int32_t value, const char *name)
{
	CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &value);
	const BOOL rc = videotoolbox_encoder_set(enc, key, number, name);
	if (number)
		CFRelease(number);
	return rc;
}

static BOOL videotoolbox_encoder_set_float(H264_CONTEXT_VT_ENCODER *enc, CFStringRef key,
                                           float value, const char *name)
{
	CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberFloat32Type, &value);
	const BOOL rc = videotoolbox_encoder_set(enc, key, number, name);
	if (number)
		CFRelease(number);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_set_qp(H264_CONTEXT_VT_ENCODER *enc, UINT32 qp)
{
	const int32_t value = (int32_t)MIN(qp, 51);
	if (__builtin_available(macOS 13.0, iOS 16.0, *))
	{
		/* a constant QP: the same lower and upper bound */
		if (videotoolbox_encoder_set_int(enc, kVTCompressionPropertyKey_MinAllowedFrameQP, value,
		                                 "MinAllowedFrameQP") &&
		    videotoolbox_encoder_set_int(enc, kVTCompressionPropertyKey_MaxAllowedFrameQP, value,
		                                 "MaxAllowedFrameQP"))
			return TRUE;
	}
	/* otherwise the 0..1 quality scale (1 best), from the QP scale (0..51, 0 best) */
	return videotoolbox_encoder_set_float(enc, kVTCompressionPropertyKey_Quality,
	                                      1.0f - (1.0f * (float)value / 51.0f), "Quality");
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_create(H264_CONTEXT *h264, H264_CONTEXT_VT_ENCODER *enc,
                                        UINT32 width, UINT32 height, UINT32 frameRate,
                                        UINT32 bitRate)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(enc);

	BOOL rc = FALSE;
	CFMutableDictionaryRef source = nullptr;
	CFMutableDictionaryRef surface = nullptr;
	CFMutableDictionaryRef spec = nullptr;
	CFNumberRef number = nullptr;

	videotoolbox_encoder_destroy(enc);
	if ((width > INT32_MAX) || (height > INT32_MAX) || (frameRate > INT32_MAX))
		return FALSE;
	/* the output callback reads it: set before the session exists */
	enc->hevc = h264->hevc;
	enc->i444 = h264->hevc && h264->hevc444;

	source = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
	                                   &kCFTypeDictionaryValueCallBacks);
	surface = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
	                                    &kCFTypeDictionaryValueCallBacks);
	const BOOL fullRange = videotoolbox_encoder_full_range(h264);
	const int32_t pixelFormat = videotoolbox_encoder_pixel_format(enc->i444, fullRange);
	number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pixelFormat);
	if (!source || !surface || !number)
		goto fail;
	CFDictionarySetValue(source, kCVPixelBufferPixelFormatTypeKey, number);
	/* IOSurface backed buffers go to the hardware encoder without a copy */
	CFDictionarySetValue(source, kCVPixelBufferIOSurfacePropertiesKey, surface);

	/* hardware only (the decided encode order, 2026-12-04): VideoToolbox on the CPU is never the
	 * first encoder; without the GPU's encoder the session is not made and the next encoder
	 * (Kvazaar) takes the form */
	if (__builtin_available(macOS 10.9, iOS 17.4, tvOS 17.4, *))
	{
		spec = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
		                                 &kCFTypeDictionaryValueCallBacks);
		if (!spec)
			goto fail;
		CFDictionarySetValue(spec,
		                     kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder,
		                     kCFBooleanTrue);
	}

	const CMVideoCodecType codecType = enc->hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264;
	OSStatus status = VTCompressionSessionCreate(
	    kCFAllocatorDefault, (int32_t)width, (int32_t)height, codecType, spec, source,
	    kCFAllocatorDefault, videotoolbox_encoder_output, enc, &enc->session);
	if (status != noErr)
	{
		char *str = osstatus2str(status);
		WLog_Print(h264->log, WLOG_WARN,
		           "VideoToolbox %s encoder: VTCompressionSessionCreate %" PRIu32 "x%" PRIu32
		           " (hardware required) failed: %s",
		           videotoolbox_encoder_name(enc), width, height, str);
		h264_decoder_text(h264, "no hardware encoder: %s", str);
		free(str);
		enc->session = nullptr;
		goto fail;
	}

	/* every frame goes out at once: no frame reordering (B frames would hold frames back),
	 * real time scheduling */
	(void)videotoolbox_encoder_set(enc, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue,
	                               "RealTime");
	if (!videotoolbox_encoder_set(enc, kVTCompressionPropertyKey_AllowFrameReordering,
	                              kCFBooleanFalse, "AllowFrameReordering"))
		goto fail;
	if (enc->i444)
	{
		/* no profile: VideoToolbox has no 4:4:4 one to name, and the encoder makes RExt 4:4:4
		 * 8-bit from a 4:4:4 picture (Main would make it 4:2:0); the SPS check says so */
	}
	else if (enc->hevc)
	{
		/* Main (8 bit 4:2:0): what HEVC420 clients and WebCodecs "hvc1.1.6" decode */
		if (__builtin_available(macOS 10.13, iOS 11.0, tvOS 11.0, *))
			(void)videotoolbox_encoder_set(enc, kVTCompressionPropertyKey_ProfileLevel,
			                               kVTProfileLevel_HEVC_Main_AutoLevel, "ProfileLevel");
	}
	else
	{
		/* Baseline, as OpenH264 sends: every RDP client decodes it */
		(void)videotoolbox_encoder_set(enc, kVTCompressionPropertyKey_ProfileLevel,
		                               kVTProfileLevel_H264_Baseline_AutoLevel, "ProfileLevel");
	}
	(void)videotoolbox_encoder_set_int(enc, kVTCompressionPropertyKey_MaxKeyFrameInterval, 30,
	                                   "MaxKeyFrameInterval");
	(void)videotoolbox_encoder_set_int(enc, kVTCompressionPropertyKey_ExpectedFrameRate,
	                                   (int32_t)frameRate, "ExpectedFrameRate");

	switch (h264->RateControlMode)
	{
		case H264_RATECONTROL_CQP:
			if (!videotoolbox_encoder_set_qp(enc, h264->QP))
				goto fail;
			break;
		case H264_RATECONTROL_VBR:
		default:
			if (!videotoolbox_encoder_set_int(enc, kVTCompressionPropertyKey_AverageBitRate,
			                                  (int32_t)MIN(bitRate, INT32_MAX), "AverageBitRate"))
				goto fail;
			break;
	}

	status = VTCompressionSessionPrepareToEncodeFrames(enc->session);
	if (status != noErr)
	{
		char *str = osstatus2str(status);
		WLog_Print(h264->log, WLOG_WARN,
		           "VideoToolbox %s encoder: VTCompressionSessionPrepareToEncodeFrames failed: %s",
		           videotoolbox_encoder_name(enc), str);
		free(str);
		goto fail;
	}

	/* only logged: to yuv_ensure_buffer h264->hwAccel means NV12 YUV buffers, and this encoder
	 * takes the I420 buffers FreeRDP fills */
	BOOL hardware = FALSE;
	if (__builtin_available(macOS 10.9, iOS 17.4, tvOS 17.4, *))
	{
		CFTypeRef usingHardware = nullptr;
		if ((VTSessionCopyProperty(enc->session,
		                           kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
		                           kCFAllocatorDefault, (void *)&usingHardware) == noErr) &&
		    usingHardware)
		{
			hardware = (usingHardware == kCFBooleanTrue) ? TRUE : FALSE;
			h264->encoderHardware =
			    hardware ? FREERDP_DECODE_HARDWARE_YES : FREERDP_DECODE_HARDWARE_NO;
			CFRelease(usingHardware);
		}
	}
	/* hardware was required: a session that says it runs on the CPU anyway is declined */
	if (h264->encoderHardware == FREERDP_DECODE_HARDWARE_NO)
	{
		WLog_Print(h264->log, WLOG_WARN,
		           "VideoToolbox %s encoder: the session runs on the CPU, declined",
		           videotoolbox_encoder_name(enc));
		h264_decoder_text(h264, "runs on the CPU");
		goto fail;
	}

	enc->width = width;
	enc->height = height;
	enc->frameRate = frameRate;
	enc->bitRate = bitRate;
	enc->qp = h264->QP;
	enc->rateControl = h264->RateControlMode;
	enc->fullRange = fullRange;
	enc->frameIndex = 0;
	WLog_Print(
	    h264->log, WLOG_DEBUG,
	    "VideoToolbox %s encoder: %" PRIu32 "x%" PRIu32 " at %" PRIu32 " fps, %s, hardware %s",
	    videotoolbox_encoder_name(enc), width, height, frameRate,
	    (h264->RateControlMode == H264_RATECONTROL_CQP) ? "constant QP" : "variable bit rate",
	    hardware ? "yes" : "no");
	rc = TRUE;

fail:
	if (number)
		CFRelease(number);
	if (spec)
		CFRelease(spec);
	if (surface)
		CFRelease(surface);
	if (source)
		CFRelease(source);
	if (!rc)
		videotoolbox_encoder_destroy(enc);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_update(H264_CONTEXT *h264, H264_CONTEXT_VT_ENCODER *enc,
                                        UINT32 width, UINT32 height, UINT32 frameRate,
                                        UINT32 bitRate)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(enc);

	if (!enc->session || (enc->hevc != h264->hevc) ||
	    (enc->i444 != (h264->hevc && h264->hevc444)) || (enc->width != width) ||
	    (enc->height != height) || (enc->frameRate != frameRate) ||
	    (enc->rateControl != h264->RateControlMode) ||
	    (enc->fullRange != videotoolbox_encoder_full_range(h264)))
		return videotoolbox_encoder_create(h264, enc, width, height, frameRate, bitRate);

	/* bit rate and QP can change while the session runs; start over where they can't */
	if ((h264->RateControlMode != H264_RATECONTROL_CQP) && (enc->bitRate != bitRate))
	{
		if (!videotoolbox_encoder_set_int(enc, kVTCompressionPropertyKey_AverageBitRate,
		                                  (int32_t)MIN(bitRate, INT32_MAX), "AverageBitRate"))
			return videotoolbox_encoder_create(h264, enc, width, height, frameRate, bitRate);
		enc->bitRate = bitRate;
	}
	if ((h264->RateControlMode == H264_RATECONTROL_CQP) && (enc->qp != h264->QP))
	{
		if (!videotoolbox_encoder_set_qp(enc, h264->QP))
			return videotoolbox_encoder_create(h264, enc, width, height, frameRate, bitRate);
		enc->qp = h264->QP;
	}
	return TRUE;
}

/* I420 or I444 planes (FreeRDP's YUV buffers) into the NV12 picture, or its 4:4:4 form, the
 * encoder takes */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_copy(CVPixelBufferRef image, const BYTE **WINPR_RESTRICT pSrcYuv,
                                      const UINT32 *WINPR_RESTRICT pStride, UINT32 width,
                                      UINT32 height, BOOL i444)
{
	const UINT32 cw = i444 ? width : width / 2;
	const UINT32 ch = i444 ? height : height / 2;
	if (CVPixelBufferLockBaseAddress(image, 0) != kCVReturnSuccess)
		return FALSE;

	BOOL rc = FALSE;
	BYTE *luma = CVPixelBufferGetBaseAddressOfPlane(image, 0);
	BYTE *chroma = CVPixelBufferGetBaseAddressOfPlane(image, 1);
	const size_t lumaStride = CVPixelBufferGetBytesPerRowOfPlane(image, 0);
	const size_t chromaStride = CVPixelBufferGetBytesPerRowOfPlane(image, 1);
	if (!luma || !chroma || (lumaStride < width) || (chromaStride < 2ull * cw) ||
	    (CVPixelBufferGetHeightOfPlane(image, 0) < height) ||
	    (CVPixelBufferGetHeightOfPlane(image, 1) < ch))
		goto out;

	for (UINT32 y = 0; y < height; y++)
		memcpy(&luma[y * lumaStride], &pSrcYuv[0][1ull * y * pStride[0]], width);
	for (UINT32 y = 0; y < ch; y++)
	{
		const BYTE *u = &pSrcYuv[1][1ull * y * pStride[1]];
		const BYTE *v = &pSrcYuv[2][1ull * y * pStride[2]];
		BYTE *uv = &chroma[y * chromaStride];
		for (UINT32 x = 0; x < cw; x++)
		{
			uv[2 * x] = u[x];
			uv[2 * x + 1] = v[x];
		}
	}
	rc = TRUE;
out:
	(void)CVPixelBufferUnlockBaseAddress(image, 0);
	return rc;
}

WINPR_ATTR_NODISCARD
static int videotoolbox_compress(H264_CONTEXT *WINPR_RESTRICT h264,
                                 const BYTE **WINPR_RESTRICT pSrcYuv,
                                 const UINT32 *WINPR_RESTRICT pStride,
                                 BYTE **WINPR_RESTRICT ppDstData, UINT32 *WINPR_RESTRICT pDstSize)
{
	WINPR_ASSERT(h264);
	WINPR_ASSERT(pSrcYuv);
	WINPR_ASSERT(pStride);
	WINPR_ASSERT(ppDstData);
	WINPR_ASSERT(pDstSize);

	H264_CONTEXT_VT_ENCODER *enc = h264->pSystemData;
	if (!enc || !pSrcYuv[0] || !pSrcYuv[1] || !pSrcYuv[2])
		return -1;
	if ((h264->width == 0) || (h264->height == 0) || (h264->width > UINT16_MAX) ||
	    (h264->height > UINT16_MAX))
		return -1;

	/* 4:2:0 needs even sizes; the YUV buffers are padded (yuv_ensure_buffer), so one more
	 * column or row is readable */
	const UINT32 width = (h264->width + 1) & ~1u;
	const UINT32 height = (h264->height + 1) & ~1u;
	const UINT32 frameRate = (h264->FrameRate > 0) ? MIN(h264->FrameRate, 1000) : 30;
	const UINT32 bitRate = (h264->BitRate > 0) ? h264->BitRate : 1000000;

	if (!videotoolbox_encoder_update(h264, enc, width, height, frameRate, bitRate))
		return -1;

	CVPixelBufferRef image = nullptr;
	CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(enc->session);
	const OSType pixelFormat = videotoolbox_encoder_pixel_format(enc->i444, enc->fullRange);
	const CVReturn cv = pool ? CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &image)
	                         : CVPixelBufferCreate(kCFAllocatorDefault, width, height, pixelFormat,
	                                               nullptr, &image);
	if ((cv != kCVReturnSuccess) || !image)
	{
		WLog_Print(h264->log, WLOG_ERROR, "VideoToolbox %s encoder: no picture buffer: %d",
		           videotoolbox_encoder_name(enc), (int)cv);
		return -1;
	}
	if (!videotoolbox_encoder_copy(image, pSrcYuv, pStride, width, height, enc->i444))
	{
		CVPixelBufferRelease(image);
		return -1;
	}

	enc->length = 0;
	enc->failed = FALSE;
	enc->status = noErr;
	const CMTime pts = CMTimeMake(enc->frameIndex++, (int32_t)frameRate);
	const CMTime duration = CMTimeMake(1, (int32_t)frameRate);
	OSStatus status = VTCompressionSessionEncodeFrame(enc->session, image, pts, duration, nullptr,
	                                                  nullptr, nullptr);
	CVPixelBufferRelease(image);
	if (status == noErr)
		/* the output callback has run for this frame when this returns */
		status = VTCompressionSessionCompleteFrames(enc->session, pts);
	if ((status != noErr) || enc->failed)
	{
		char *str1 = osstatus2str(status);
		char *str2 = osstatus2str(enc->status);
		WLog_Print(h264->log, WLOG_ERROR, "VideoToolbox %s encoder: frame failed: %s / %s",
		           videotoolbox_encoder_name(enc), str1, str2);
		free(str1);
		free(str2);
		/* the next frame starts a new session, with a keyframe */
		videotoolbox_encoder_destroy(enc);
		return -1;
	}

	if ((enc->length == 0) || (enc->length > UINT32_MAX))
		return 0;

	*ppDstData = enc->data;
	*pDstSize = (UINT32)enc->length;
	return 1;
}

static void videotoolbox_encoder_uninit(H264_CONTEXT *h264)
{
	WINPR_ASSERT(h264);

	H264_CONTEXT_VT_ENCODER *enc = h264->pSystemData;
	if (!enc)
		return;
	videotoolbox_encoder_destroy(enc);
	free(enc->data);
	free(enc);
	h264->pSystemData = nullptr;
}

/* one grey frame through the probe session: HEVC 4:4:4 is taken only when the stream it makes is
 * 4:4:4 8-bit (the output callback checks the SPS), so a system that makes another stream leaves
 * 4:4:4 to another encoder instead of sending it */
WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_probe_frame(H264_CONTEXT_VT_ENCODER *enc, UINT32 width,
                                             UINT32 height)
{
	WINPR_ASSERT(enc);
	WINPR_ASSERT(enc->session);

	CVPixelBufferRef image = nullptr;
	CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(enc->session);
	if (!pool ||
	    (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &image) !=
	     kCVReturnSuccess) ||
	    !image)
		return FALSE;
	BOOL rc = FALSE;
	if (CVPixelBufferLockBaseAddress(image, 0) == kCVReturnSuccess)
	{
		for (size_t p = 0; p < 2; p++)
		{
			BYTE *plane = CVPixelBufferGetBaseAddressOfPlane(image, p);
			if (plane)
				memset(plane, 128,
				       CVPixelBufferGetBytesPerRowOfPlane(image, p) *
				           CVPixelBufferGetHeightOfPlane(image, p));
		}
		(void)CVPixelBufferUnlockBaseAddress(image, 0);
		enc->length = 0;
		enc->failed = FALSE;
		const CMTime pts = CMTimeMake(0, 30);
		OSStatus status = VTCompressionSessionEncodeFrame(
		    enc->session, image, pts, CMTimeMake(1, 30), nullptr, nullptr, nullptr);
		if (status == noErr)
			status = VTCompressionSessionCompleteFrames(enc->session, pts);
		rc = (status == noErr) && !enc->failed && (enc->length > 0);
		if (!rc)
			WLog_Print(enc->log, WLOG_WARN,
			           "VideoToolbox HEVC encoder: no HEVC 4:4:4 8-bit from it (%" PRIu32
			           "x%" PRIu32 "), another encoder takes it",
			           width, height);
	}
	CVPixelBufferRelease(image);
	enc->length = 0;
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_encoder_init(H264_CONTEXT *h264)
{
	WINPR_ASSERT(h264);

	H264_CONTEXT_VT_ENCODER *enc = calloc(1, sizeof(*enc));
	if (!enc)
		return FALSE;
	enc->log = h264->log;
	h264->pSystemData = enc;

	/* a session for the real size is made with the first frame; one small session now tells
	 * whether this system has an H.264 (or HEVC) encoder at all, so that registration can go on
	 * to another backend if not. HEVC hardware encoders may not take a tiny picture. */
	const UINT32 probeSize = h264->hevc ? 256 : 64;
	if (!videotoolbox_encoder_create(h264, enc, probeSize, probeSize, 30, 1000000) ||
	    (enc->i444 && !videotoolbox_encoder_probe_frame(enc, probeSize, probeSize)))
	{
		videotoolbox_encoder_uninit(h264);
		return FALSE;
	}
	videotoolbox_encoder_destroy(enc);
	return TRUE;
}

static void videotoolbox_uninit(H264_CONTEXT *h264)
{
	WINPR_ASSERT(h264);

	if (h264->Compressor)
	{
		videotoolbox_encoder_uninit(h264);
		return;
	}

	H264_CONTEXT_VIDEOTOOLBOX *sys = h264->pSystemData;
	if (!sys)
		return;
	videotoolbox_release_image(h264);
	videotoolbox_destroy_session(h264);
	for (size_t x = 0; x < ARRAYSIZE(sys->vps); x++)
		free(sys->vps[x].data);
	for (size_t x = 0; x < ARRAYSIZE(sys->sps); x++)
		free(sys->sps[x].data);
	for (size_t x = 0; x < ARRAYSIZE(sys->pps); x++)
		free(sys->pps[x].data);
	for (size_t x = 0; x < ARRAYSIZE(sys->planes); x++)
		free(sys->planes[x]);
	for (size_t x = 0; x < ARRAYSIZE(sys->planes8); x++)
		free(sys->planes8[x]);
	free(sys);
	h264->pSystemData = nullptr;
}

WINPR_ATTR_NODISCARD
static BOOL videotoolbox_init(H264_CONTEXT *h264)
{
	WINPR_ASSERT(h264);

	/* the encoder: HEVC 4:2:0 and 4:4:4 at 8 bits, in hardware. Not 10 bits: asked for 4:4:4
	 * 10-bit VideoToolbox sends 8-bit, so another encoder (Kvazaar, x265) takes 10-bit. The
	 * decoder takes HEVC Main, Main 10 and 4:4:4 (RExt) at 8 and 10 bits, as macOS decodes them
	 * (a client without another HEVC 4:4:4 decoder, the static macOS build, would else never
	 * offer 4:4:4 and get 4:2:0). */
	if (h264->Compressor && (h264->hevcBitDepth > 8))
	{
		h264_decoder_text(h264, "8-bit only");
		return FALSE;
	}

	if (h264->Compressor)
		return videotoolbox_encoder_init(h264);

	/* CMVideoFormatDescriptionCreateFromHEVCParameterSets exists since macOS 10.13 */
	BOOL hevcFormat = FALSE;
	if (__builtin_available(macOS 10.13, iOS 11.0, tvOS 11.0, *))
		hevcFormat = TRUE;
	if (h264->hevc && !hevcFormat)
		return FALSE;

	const BOOL requireHw = (h264->decoderWanted == FREERDP_DECODER_VIDEOTOOLBOX);
	if (requireHw)
	{
		/* a Mac without a media engine for the codec at all (Intel Macs without HEVC) */
		BOOL engine = FALSE;
		if (__builtin_available(macOS 10.13, iOS 11.0, tvOS 11.0, *))
			engine = VTIsHardwareDecodeSupported(h264->hevc ? kCMVideoCodecType_HEVC
			                                                : kCMVideoCodecType_H264);
		if (!engine)
		{
			h264_decoder_text(h264, "level 4: " VT_THIS_DEVICE " has no hardware %s decoder",
			                  h264->hevc ? "HEVC" : "H.264");
			return FALSE;
		}
	}

	H264_CONTEXT_VIDEOTOOLBOX *sys = calloc(1, sizeof(*sys));
	if (!sys)
		return FALSE;
	sys->needsIdr = TRUE;
	sys->hevc = h264->hevc;
	sys->requireHw = requireHw;
	sys->softwareOnly = (h264->decoderWanted == FREERDP_DECODER_VIDEOTOOLBOX_SOFTWARE);
	h264->pSystemData = sys;
	h264->hwAccel = FALSE;
	/* The actual session is created lazily when the stream supplies SPS/PPS. */
	return TRUE;
}

const H264_CONTEXT_SUBSYSTEM g_Subsystem_VideoToolbox = { "VideoToolbox", videotoolbox_init,
	                                                      videotoolbox_uninit,
	                                                      videotoolbox_decompress,
	                                                      videotoolbox_compress };
