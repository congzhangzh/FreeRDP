/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC encoding with VA-API (Linux)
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

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/environment.h>
#include <winpr/synch.h>
#include <winpr/wlog.h>

#include <freerdp/types.h>

#include "hevc_vaapi_enc.h"
#include "av1_vaapi_lib.h"

#include <va/va_enc_hevc.h>
#include <va/va_vpp.h>

/* The stream (H.265 7.3): one VPS, SPS and PPS in front of every IDR picture; one slice per
 * picture; P pictures, each referring to the one before it (or B pictures with both lists that
 * one, where the driver says it needs them: VA_PREDICTION_DIRECTION_BI_NOT_EMPTY). The SPS's
 * coding tools are the ones FFmpeg's hevc_vaapi has used on intel-media and Mesa since the
 * first Skylake encoder: 8x8 to 32x32 coding blocks, 4x4 to 32x32 transforms, AMP, no SAO, no
 * temporal MV prediction, no PCM; the picture is padded to 16 and the conformance window crops
 * it back. */

#define HEVC_NAL_TRAIL_R 1
#define HEVC_NAL_IDR_W_RADL 19
#define HEVC_NAL_VPS 32
#define HEVC_NAL_SPS 33
#define HEVC_NAL_PPS 34

#define HEVC_SLICE_B 0
#define HEVC_SLICE_P 1
#define HEVC_SLICE_I 2

#define HEVC_ALIGN 16               /* the picture's padding (FFmpeg's minimum coding block) */
#define HEVC_POC_LSB_BITS 12        /* log2_max_pic_order_cnt_lsb_minus4 = 8 */
#define HEVC_POC_RESTART 0x40000000 /* an IDR picture again well before INT32_MAX */
#define HEVC_HDR_MAX 512            /* the most a packed header may take, bytes */
#define HEVC_FRAME_RATE 30          /* until the frames say otherwise */
#define HEVC_RECON 2                /* the picture being encoded and the one it refers to */
#define HEVC_DEVICES 16
#define HEVC_GOP 100000 /* the driver's rate control plans with it: no IDR picture of its own */

typedef struct
{
	BYTE buf[HEVC_HDR_MAX];
	size_t bits;
	BOOL overflow;
} HEVC_BITS;

struct S_HEVC_VAAPI_ENC
{
	wLog* log;
	char name[256];

	int fd;
	VADisplay dpy;
	VAConfigID config;
	VAContextID context;
	VASurfaceID surfaces[1 + HEVC_RECON]; /* the input, then the reconstructed pictures */
	BOOL haveSurfaces;
	VABufferID coded;
	VAImage image;
	BOOL haveImage;

	/* BGRX to NV12 on the GPU (VPP): the frame goes into an RGB surface, and the video processor
	 * converts it into the input surface (surfaces[0]); without it upload() takes I420 that the
	 * CPU converted */
	BOOL vpp;         /* ready */
	char vppWhy[192]; /* why not, for the log */
	VAConfigID vppConfig;
	VAContextID vppContext;
	VASurfaceID rgbSurface;
	BOOL haveRgbSurface;
	BYTE* rgbBuffer; /* the RGB surface's own memory (a user pointer surface), else nullptr */
	size_t rgbPitch;
	VAImage rgbImage; /* without rgbBuffer: the frame as the CPU last wrote it, put into the
	                   * surface (a second copy) */
	BOOL haveRgbImage;
	BOOL rgbValid; /* rgbImage and rgbSurface hold the last frame (else the next is copied whole) */
	BOOL putWhole; /* the driver puts only whole images: vaPutImage of a part failed once */

	UINT32 width;
	UINT32 height;
	UINT32 alignedWidth; /* pic_width_in_luma_samples, the surfaces' width */
	UINT32 alignedHeight;

	/* what the driver can */
	UINT32 rcMode; /* VA_RC_* */
	UINT32 packed; /* the packed headers it takes, VA_ENC_PACKED_HEADER_SEQUENCE | _SLICE */
	BOOL gpb;      /* P pictures as B pictures with list 1 = list 0 */
	BYTE level;    /* general_level_idc */

	/* the stream */
	HEVC_VAAPI_ENC_RATE rate;
	UINT32 kbps;
	UINT32 qp;        /* CQP; the PPS's init_qp otherwise */
	INT32 poc;        /* of the last picture, -1: the next one is an IDR picture */
	int last;         /* the reconstructed picture the next one refers to */
	double frameMs;   /* the mean frame duration, moving */
	UINT32 sentFps10; /* the frame rate the driver was told, x 10 (0: none yet) */

	HEVC_BITS paramSets; /* VPS, SPS, PPS, as written in front of an IDR picture */

	BYTE* out;
	size_t outSize;
	size_t outCapacity;
};

/* ---- bits ---- */

static void put_bits(HEVC_BITS* b, UINT32 value, unsigned n)
{
	for (unsigned i = n; i-- > 0;)
	{
		if ((b->bits >> 3) >= sizeof(b->buf))
		{
			b->overflow = TRUE;
			return;
		}
		if ((value >> i) & 1u)
			b->buf[b->bits >> 3] |= (BYTE)(0x80u >> (b->bits & 7u));
		b->bits++;
	}
}

static void put_ue(HEVC_BITS* b, UINT32 value)
{
	const UINT64 v = (UINT64)value + 1;
	unsigned len = 0;
	while ((v >> len) > 1)
		len++;
	put_bits(b, 0, len);
	/* the value + 1 in len + 1 bits, its leading 1 included */
	put_bits(b, 1, 1);
	put_bits(b, (UINT32)(v & ((1ull << len) - 1)), len);
}

static void put_se(HEVC_BITS* b, INT32 value)
{
	put_ue(b, (value > 0) ? (UINT32)(2 * value - 1) : (UINT32)(-2 * (INT64)value));
}

static void put_trailing_bits(HEVC_BITS* b)
{
	put_bits(b, 1, 1);
	while (b->bits & 7u)
		put_bits(b, 0, 1);
}

/* A NAL unit: a start code, its header, then the payload @p rbsp with emulation prevention
 * bytes put in (7.4.2). */
static void put_nal(HEVC_BITS* out, UINT32 type, const HEVC_BITS* rbsp)
{
	if (rbsp->overflow || (rbsp->bits & 7u) || (out->bits & 7u))
	{
		out->overflow = TRUE;
		return;
	}
	put_bits(out, 1, 32);   /* 00 00 00 01 */
	put_bits(out, 0, 1);    /* forbidden_zero_bit */
	put_bits(out, type, 6); /* nal_unit_type */
	put_bits(out, 0, 6);    /* nuh_layer_id */
	put_bits(out, 1, 3);    /* nuh_temporal_id_plus1 */
	unsigned zeros = 0;
	for (size_t i = 0; i < rbsp->bits / 8; i++)
	{
		const BYTE c = rbsp->buf[i];
		if ((zeros >= 2) && (c <= 3))
		{
			put_bits(out, 3, 8);
			zeros = 0;
		}
		put_bits(out, c, 8);
		zeros = (c == 0) ? zeros + 1 : 0;
	}
}

/* ---- the headers ---- */

/* The lowest level of the size (the x.1 one, for frame rate; A.4.1), 186 (6.2) when none fits. */
static BYTE pick_level(UINT32 w, UINT32 h)
{
	const UINT64 area = 1ull * w * h;
	static const struct
	{
		UINT64 maxLumaPs;
		BYTE idc;
	} levels[] = { { 2228224, 123 }, { 8912896, 153 }, { 35651584, 183 } };
	for (size_t i = 0; i < ARRAYSIZE(levels); i++)
	{
		/* and no side longer than sqrt(MaxLumaPs * 8) */
		const UINT64 maxSide2 = levels[i].maxLumaPs * 8;
		if ((area <= levels[i].maxLumaPs) && (1ull * w * w <= maxSide2) &&
		    (1ull * h * h <= maxSide2))
			return levels[i].idc;
	}
	return 186;
}

static void write_profile_tier_level(const HEVC_VAAPI_ENC* enc, HEVC_BITS* b)
{
	put_bits(b, 0, 2);           /* general_profile_space */
	put_bits(b, 0, 1);           /* general_tier_flag: Main */
	put_bits(b, 1, 5);           /* general_profile_idc: Main */
	put_bits(b, 0x60000000, 32); /* general_profile_compatibility_flag[1], [2] (Main, Main 10) */
	put_bits(b, 1, 1);           /* general_progressive_source_flag */
	put_bits(b, 0, 1);           /* general_interlaced_source_flag */
	put_bits(b, 0, 1);           /* general_non_packed_constraint_flag */
	put_bits(b, 1, 1);           /* general_frame_only_constraint_flag */
	/* general_reserved_zero_7bits, general_one_picture_only_constraint_flag,
	 * general_reserved_zero_35bits (compatible with Main 10), general_inbld_flag */
	put_bits(b, 0, 22);
	put_bits(b, 0, 22);
	put_bits(b, enc->level, 8); /* general_level_idc */
}

static void write_vps(const HEVC_VAAPI_ENC* enc, HEVC_BITS* b)
{
	memset(b, 0, sizeof(*b));
	put_bits(b, 0, 4);       /* vps_video_parameter_set_id */
	put_bits(b, 1, 1);       /* vps_base_layer_internal_flag */
	put_bits(b, 1, 1);       /* vps_base_layer_available_flag */
	put_bits(b, 0, 6);       /* vps_max_layers_minus1 */
	put_bits(b, 0, 3);       /* vps_max_sub_layers_minus1 */
	put_bits(b, 1, 1);       /* vps_temporal_id_nesting_flag */
	put_bits(b, 0xffff, 16); /* vps_reserved_0xffff_16bits */
	write_profile_tier_level(enc, b);
	put_bits(b, 0, 1); /* vps_sub_layer_ordering_info_present_flag */
	put_ue(b, 1);      /* vps_max_dec_pic_buffering_minus1: the picture and its reference */
	put_ue(b, 0);      /* vps_max_num_reorder_pics */
	put_ue(b, 0);      /* vps_max_latency_increase_plus1 */
	put_bits(b, 0, 6); /* vps_max_layer_id */
	put_ue(b, 0);      /* vps_num_layer_sets_minus1 */
	put_bits(b, 0, 1); /* vps_timing_info_present_flag */
	put_bits(b, 0, 1); /* vps_extension_flag */
	put_trailing_bits(b);
}

static void write_sps(const HEVC_VAAPI_ENC* enc, HEVC_BITS* b)
{
	memset(b, 0, sizeof(*b));
	put_bits(b, 0, 4); /* sps_video_parameter_set_id */
	put_bits(b, 0, 3); /* sps_max_sub_layers_minus1 */
	put_bits(b, 1, 1); /* sps_temporal_id_nesting_flag */
	write_profile_tier_level(enc, b);
	put_ue(b, 0); /* sps_seq_parameter_set_id */
	put_ue(b, 1); /* chroma_format_idc: 4:2:0 */
	put_ue(b, enc->alignedWidth);
	put_ue(b, enc->alignedHeight);
	const BOOL crop = (enc->alignedWidth != enc->width) || (enc->alignedHeight != enc->height);
	put_bits(b, crop ? 1 : 0, 1); /* conformance_window_flag */
	if (crop)
	{
		/* in chroma samples */
		put_ue(b, 0);
		put_ue(b, (enc->alignedWidth - enc->width) / 2);
		put_ue(b, 0);
		put_ue(b, (enc->alignedHeight - enc->height) / 2);
	}
	put_ue(b, 0);                     /* bit_depth_luma_minus8 */
	put_ue(b, 0);                     /* bit_depth_chroma_minus8 */
	put_ue(b, HEVC_POC_LSB_BITS - 4); /* log2_max_pic_order_cnt_lsb_minus4 */
	put_bits(b, 0, 1);                /* sps_sub_layer_ordering_info_present_flag */
	put_ue(b, 1);                     /* sps_max_dec_pic_buffering_minus1 */
	put_ue(b, 0);                     /* sps_max_num_reorder_pics */
	put_ue(b, 0);                     /* sps_max_latency_increase_plus1 */
	put_ue(b, 0);                     /* log2_min_luma_coding_block_size_minus3: 8x8 */
	put_ue(b, 2);                     /* log2_diff_max_min_luma_coding_block_size: 32x32 */
	put_ue(b, 0);                     /* log2_min_luma_transform_block_size_minus2: 4x4 */
	put_ue(b, 3);                     /* log2_diff_max_min_luma_transform_block_size: 32x32 */
	put_ue(b, 3);                     /* max_transform_hierarchy_depth_inter */
	put_ue(b, 3);                     /* max_transform_hierarchy_depth_intra */
	put_bits(b, 0, 1);                /* scaling_list_enabled_flag */
	put_bits(b, 1, 1);                /* amp_enabled_flag */
	put_bits(b, 0, 1);                /* sample_adaptive_offset_enabled_flag */
	put_bits(b, 0, 1);                /* pcm_enabled_flag */
	put_ue(b, 0);                     /* num_short_term_ref_pic_sets: in the slice headers */
	put_bits(b, 0, 1);                /* long_term_ref_pics_present_flag */
	put_bits(b, 0, 1);                /* sps_temporal_mvp_enabled_flag */
	put_bits(b, 0, 1);                /* strong_intra_smoothing_enabled_flag */
	put_bits(b, 1, 1);                /* vui_parameters_present_flag */
	/* vui_parameters(): BT.709 full range, as Kvazaar's --range pc --colorprim bt709 */
	put_bits(b, 0, 1); /* aspect_ratio_info_present_flag */
	put_bits(b, 0, 1); /* overscan_info_present_flag */
	put_bits(b, 1, 1); /* video_signal_type_present_flag */
	put_bits(b, 5, 3); /* video_format: unspecified */
	put_bits(b, 1, 1); /* video_full_range_flag */
	put_bits(b, 1, 1); /* colour_description_present_flag */
	put_bits(b, 1, 8); /* colour_primaries: BT.709 */
	put_bits(b, 1, 8); /* transfer_characteristics: BT.709 */
	put_bits(b, 1, 8); /* matrix_coeffs: BT.709 */
	put_bits(b, 0, 1); /* chroma_loc_info_present_flag */
	put_bits(b, 0, 1); /* neutral_chroma_indication_flag */
	put_bits(b, 0, 1); /* field_seq_flag */
	put_bits(b, 0, 1); /* frame_field_info_present_flag */
	put_bits(b, 0, 1); /* default_display_window_flag */
	put_bits(b, 0, 1); /* vui_timing_info_present_flag */
	put_bits(b, 0, 1); /* bitstream_restriction_flag */
	put_bits(b, 0, 1); /* sps_extension_present_flag */
	put_trailing_bits(b);
}

static BOOL cu_qp_delta(const HEVC_VAAPI_ENC* enc)
{
	/* a rate control changes the quantizer inside the picture */
	return enc->rate != HEVC_VAAPI_ENC_CQP;
}

static void write_pps(const HEVC_VAAPI_ENC* enc, HEVC_BITS* b)
{
	memset(b, 0, sizeof(*b));
	put_ue(b, 0);                             /* pps_pic_parameter_set_id */
	put_ue(b, 0);                             /* pps_seq_parameter_set_id */
	put_bits(b, 0, 1);                        /* dependent_slice_segments_enabled_flag */
	put_bits(b, 0, 1);                        /* output_flag_present_flag */
	put_bits(b, 0, 3);                        /* num_extra_slice_header_bits */
	put_bits(b, 0, 1);                        /* sign_data_hiding_enabled_flag */
	put_bits(b, 0, 1);                        /* cabac_init_present_flag */
	put_ue(b, 0);                             /* num_ref_idx_l0_default_active_minus1 */
	put_ue(b, 0);                             /* num_ref_idx_l1_default_active_minus1 */
	put_se(b, (INT32)enc->qp - 26);           /* init_qp_minus26 */
	put_bits(b, 0, 1);                        /* constrained_intra_pred_flag */
	put_bits(b, 0, 1);                        /* transform_skip_enabled_flag */
	put_bits(b, cu_qp_delta(enc) ? 1 : 0, 1); /* cu_qp_delta_enabled_flag */
	if (cu_qp_delta(enc))
		put_ue(b, 0);  /* diff_cu_qp_delta_depth */
	put_se(b, 0);      /* pps_cb_qp_offset */
	put_se(b, 0);      /* pps_cr_qp_offset */
	put_bits(b, 0, 1); /* pps_slice_chroma_qp_offsets_present_flag */
	put_bits(b, 0, 1); /* weighted_pred_flag */
	put_bits(b, 0, 1); /* weighted_bipred_flag */
	put_bits(b, 0, 1); /* transquant_bypass_enabled_flag */
	put_bits(b, 0, 1); /* tiles_enabled_flag */
	put_bits(b, 0, 1); /* entropy_coding_sync_enabled_flag */
	put_bits(b, 1, 1); /* pps_loop_filter_across_slices_enabled_flag */
	put_bits(b, 0, 1); /* deblocking_filter_control_present_flag */
	put_bits(b, 0, 1); /* pps_scaling_list_data_present_flag */
	put_bits(b, 0, 1); /* lists_modification_present_flag */
	put_ue(b, 0);      /* log2_parallel_merge_level_minus2 */
	put_bits(b, 0, 1); /* slice_segment_header_extension_present_flag */
	put_bits(b, 0, 1); /* pps_extension_present_flag */
	put_trailing_bits(b);
}

static BOOL write_param_sets(HEVC_VAAPI_ENC* enc)
{
	HEVC_BITS rbsp = WINPR_C_ARRAY_INIT;
	HEVC_BITS* out = &enc->paramSets;
	memset(out, 0, sizeof(*out));
	write_vps(enc, &rbsp);
	put_nal(out, HEVC_NAL_VPS, &rbsp);
	write_sps(enc, &rbsp);
	put_nal(out, HEVC_NAL_SPS, &rbsp);
	write_pps(enc, &rbsp);
	put_nal(out, HEVC_NAL_PPS, &rbsp);
	return !out->overflow;
}

/* The slice segment header (7.3.6.1) of the picture's one slice, as a NAL unit without its data. */
static BOOL write_slice_header(const HEVC_VAAPI_ENC* enc, BOOL idr, UINT32 sliceType, INT32 poc,
                               INT32 sliceQpDelta, HEVC_BITS* out)
{
	HEVC_BITS b = WINPR_C_ARRAY_INIT;
	memset(out, 0, sizeof(*out));
	put_bits(&b, 1, 1); /* first_slice_segment_in_pic_flag */
	if (idr)
		put_bits(&b, 0, 1); /* no_output_of_prior_pics_flag */
	put_ue(&b, 0);          /* slice_pic_parameter_set_id */
	put_ue(&b, sliceType);
	if (!idr)
	{
		put_bits(&b, (UINT32)poc & ((1u << HEVC_POC_LSB_BITS) - 1), HEVC_POC_LSB_BITS);
		put_bits(&b, 0, 1); /* short_term_ref_pic_set_sps_flag */
		/* st_ref_pic_set(0): the picture before this one */
		put_ue(&b, 1);      /* num_negative_pics */
		put_ue(&b, 0);      /* num_positive_pics */
		put_ue(&b, 0);      /* delta_poc_s0_minus1[0] */
		put_bits(&b, 1, 1); /* used_by_curr_pic_s0_flag[0] */
	}
	if (sliceType != HEVC_SLICE_I)
	{
		put_bits(&b, 0, 1); /* num_ref_idx_active_override_flag */
		if (sliceType == HEVC_SLICE_B)
			put_bits(&b, 0, 1); /* mvd_l1_zero_flag */
		put_ue(&b, 0);          /* five_minus_max_num_merge_cand */
	}
	put_se(&b, sliceQpDelta);
	/* pps_loop_filter_across_slices_enabled_flag and the deblocking filter on */
	put_bits(&b, 0, 1); /* slice_loop_filter_across_slices_enabled_flag */
	/* byte_alignment() */
	put_trailing_bits(&b);
	put_nal(out, idr ? HEVC_NAL_IDR_W_RADL : HEVC_NAL_TRAIL_R, &b);
	return !out->overflow;
}

/* ---- the devices ---- */

static BOOL device_encodes_hevc(VADisplay dpy)
{
	return av1_va_supports_profile(dpy, VAProfileHEVCMain, VAEntrypointEncSlice);
}

static BOOL open_device(HEVC_VAAPI_ENC* enc, wLog* log, int node)
{
	return av1_va_open(log, node, device_encodes_hevc, &enc->fd, &enc->dpy, enc->name,
	                   sizeof(enc->name));
}

/* the video processor's part, the input surface it writes stays */
static void vpp_close(HEVC_VAAPI_ENC* enc)
{
	enc->vpp = FALSE;
	enc->rgbValid = FALSE;
	if (enc->haveRgbImage)
		(void)av1_va.vaDestroyImage(enc->dpy, enc->rgbImage.image_id);
	enc->haveRgbImage = FALSE;
	if (enc->vppContext != VA_INVALID_ID)
		(void)av1_va.vaDestroyContext(enc->dpy, enc->vppContext);
	enc->vppContext = VA_INVALID_ID;
	if (enc->haveRgbSurface)
		(void)av1_va.vaDestroySurfaces(enc->dpy, &enc->rgbSurface, 1);
	enc->haveRgbSurface = FALSE;
	if (enc->vppConfig != VA_INVALID_ID)
		(void)av1_va.vaDestroyConfig(enc->dpy, enc->vppConfig);
	enc->vppConfig = VA_INVALID_ID;
	/* after the surface that uses it */
	winpr_aligned_free(enc->rgbBuffer);
	enc->rgbBuffer = nullptr;
}

static void close_device(HEVC_VAAPI_ENC* enc)
{
	if (!enc->dpy)
	{
		av1_va_close(enc->fd, nullptr);
		enc->fd = -1;
		return;
	}
	vpp_close(enc);
	if (enc->haveImage)
		(void)av1_va.vaDestroyImage(enc->dpy, enc->image.image_id);
	enc->haveImage = FALSE;
	if (enc->coded != VA_INVALID_ID)
		(void)av1_va.vaDestroyBuffer(enc->dpy, enc->coded);
	enc->coded = VA_INVALID_ID;
	if (enc->context != VA_INVALID_ID)
		(void)av1_va.vaDestroyContext(enc->dpy, enc->context);
	enc->context = VA_INVALID_ID;
	if (enc->haveSurfaces)
		(void)av1_va.vaDestroySurfaces(enc->dpy, enc->surfaces, ARRAYSIZE(enc->surfaces));
	enc->haveSurfaces = FALSE;
	if (enc->config != VA_INVALID_ID)
		(void)av1_va.vaDestroyConfig(enc->dpy, enc->config);
	enc->config = VA_INVALID_ID;
	av1_va_close(enc->fd, enc->dpy);
	enc->fd = -1;
	enc->dpy = nullptr;
}

static void init_closed(HEVC_VAAPI_ENC* enc)
{
	enc->fd = -1;
	enc->config = VA_INVALID_ID;
	enc->context = VA_INVALID_ID;
	enc->coded = VA_INVALID_ID;
	enc->vppConfig = VA_INVALID_ID;
	enc->vppContext = VA_INVALID_ID;
}

/* the devices, once a process: an encoder opens its own display */
static INIT_ONCE devicesOnce = INIT_ONCE_STATIC_INIT;
static char deviceNames[HEVC_DEVICES][256];
static size_t deviceCount = 0;
static char unavailable[256];

static BOOL CALLBACK find_devices(PINIT_ONCE once, PVOID param, PVOID* context)
{
	WINPR_UNUSED(once);
	WINPR_UNUSED(param);
	WINPR_UNUSED(context);
	if (!av1_va_load())
	{
		(void)snprintf(unavailable, sizeof(unavailable), "no libva.so.2 / libva-drm.so.2");
		return TRUE;
	}
	int nodes = 0;
	int firstErrno = 0;
	int firstNode = -1;
	for (int i = 0; (i < AV1_VA_RENDER_COUNT) && (deviceCount < HEVC_DEVICES); i++)
	{
		const int node = AV1_VA_RENDER_FIRST + i;
		char path[64] = WINPR_C_ARRAY_INIT;
		(void)snprintf(path, sizeof(path), "/dev/dri/renderD%d", node);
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
		HEVC_VAAPI_ENC probe = WINPR_C_ARRAY_INIT;
		init_closed(&probe);
		if (open_device(&probe, nullptr, node))
		{
			(void)snprintf(deviceNames[deviceCount], sizeof(deviceNames[deviceCount]), "%s",
			               probe.name);
			deviceCount++;
			close_device(&probe);
		}
	}
	if (deviceCount > 0)
		return TRUE;
	if (firstNode >= 0)
		(void)snprintf(unavailable, sizeof(unavailable), "/dev/dri/renderD%d: %s%s", firstNode,
		               strerror(firstErrno),
		               (firstErrno == EACCES) ? " (is the user in the group render?)" : "");
	else if (nodes == 0)
		(void)snprintf(unavailable, sizeof(unavailable), "no GPU render node (/dev/dri/renderD*)");
	else
		(void)snprintf(unavailable, sizeof(unavailable),
		               "no GPU with a VA-API HEVC Main encoder (%d render node%s, vainfo shows "
		               "what each driver can)",
		               nodes, (nodes == 1) ? "" : "s");
	return TRUE;
}

static void devices(void)
{
	(void)InitOnceExecuteOnce(&devicesOnce, find_devices, nullptr, nullptr);
}

size_t hevc_vaapi_enc_list(char names[][256], size_t max)
{
	devices();
	const size_t n = MIN(max, deviceCount);
	for (size_t i = 0; i < n; i++)
		(void)snprintf(names[i], 256, "%s", deviceNames[i]);
	return n;
}

const char* hevc_vaapi_enc_unavailable(void)
{
	devices();
	return unavailable;
}

const char* hevc_vaapi_enc_name(const HEVC_VAAPI_ENC* enc)
{
	return enc ? enc->name : "";
}

void hevc_vaapi_enc_free(HEVC_VAAPI_ENC* enc)
{
	if (!enc)
		return;
	close_device(enc);
	free(enc->out);
	free(enc);
}

static UINT32 get_attribute(HEVC_VAAPI_ENC* enc, VAConfigAttribType type)
{
	VAConfigAttrib attrib = { .type = type };
	if (av1_va.vaGetConfigAttributes(enc->dpy, VAProfileHEVCMain, VAEntrypointEncSlice, &attrib,
	                                 1) != VA_STATUS_SUCCESS)
		return VA_ATTRIB_NOT_SUPPORTED;
	return attrib.value;
}

#define VA_CHECK(enc, call, what)                                                        \
	do                                                                                   \
	{                                                                                    \
		const VAStatus st_ = (call);                                                     \
		if (st_ != VA_STATUS_SUCCESS)                                                    \
		{                                                                                \
			WLog_Print((enc)->log, WLOG_WARN, "VA-API: %s on %s: %s", what, (enc)->name, \
			           av1_va.vaErrorStr(st_));                                          \
			goto fail;                                                                   \
		}                                                                                \
	} while (0)

/* What the driver can, the rate control it takes, the config. */
static BOOL configure(HEVC_VAAPI_ENC* enc)
{
	const UINT32 maxW = get_attribute(enc, VAConfigAttribMaxPictureWidth);
	const UINT32 maxH = get_attribute(enc, VAConfigAttribMaxPictureHeight);
	if (((maxW != VA_ATTRIB_NOT_SUPPORTED) && (enc->alignedWidth > maxW)) ||
	    ((maxH != VA_ATTRIB_NOT_SUPPORTED) && (enc->alignedHeight > maxH)))
	{
		WLog_Print(enc->log, WLOG_INFO,
		           "VA-API: %s encodes HEVC at most %" PRIu32 "x%" PRIu32 ", not %" PRIu32
		           "x%" PRIu32,
		           enc->name, maxW, maxH, enc->width, enc->height);
		return FALSE;
	}

	static const UINT32 modes[] = { VA_RC_CBR, VA_RC_VBR, VA_RC_CQP };
	static const char* const names[] = { "CBR", "VBR", "CQP" };
	enc->rcMode = modes[enc->rate];
	const UINT32 rc = get_attribute(enc, VAConfigAttribRateControl);
	if ((rc == VA_ATTRIB_NOT_SUPPORTED) || !(rc & enc->rcMode))
	{
		WLog_Print(enc->log, WLOG_INFO,
		           "VA-API: %s has no %s rate control for HEVC (0x%08" PRIx32 ")", enc->name,
		           names[enc->rate], rc);
		return FALSE;
	}

	/* the headers are ours: a driver that writes its own would leave out the VUI's full range */
	const UINT32 packed = get_attribute(enc, VAConfigAttribEncPackedHeaders);
	const UINT32 need = VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_SLICE;
	if ((packed == VA_ATTRIB_NOT_SUPPORTED) || ((packed & need) != need))
	{
		WLog_Print(enc->log, WLOG_INFO,
		           "VA-API: %s takes no packed HEVC parameter sets and slice headers (0x%08" PRIx32
		           ")",
		           enc->name, packed);
		return FALSE;
	}
	enc->packed = need;

	const UINT32 refs = get_attribute(enc, VAConfigAttribEncMaxRefFrames);
	if ((refs != VA_ATTRIB_NOT_SUPPORTED) && ((refs & 0xffff) == 0))
	{
		WLog_Print(enc->log, WLOG_INFO, "VA-API: %s has no HEVC P pictures (0x%08" PRIx32 ")",
		           enc->name, refs);
		return FALSE;
	}
	const UINT32 direction = get_attribute(enc, VAConfigAttribPredictionDirection);
	enc->gpb = (direction != VA_ATTRIB_NOT_SUPPORTED) &&
	           ((direction & VA_PREDICTION_DIRECTION_BI_NOT_EMPTY) != 0);
	enc->level = pick_level(enc->alignedWidth, enc->alignedHeight);

	VAConfigAttrib attribs[3] = { { .type = VAConfigAttribRTFormat, .value = VA_RT_FORMAT_YUV420 },
		                          { .type = VAConfigAttribRateControl, .value = enc->rcMode },
		                          { .type = VAConfigAttribEncPackedHeaders,
		                            .value = enc->packed } };
	VA_CHECK(enc,
	         av1_va.vaCreateConfig(enc->dpy, VAProfileHEVCMain, VAEntrypointEncSlice, attribs,
	                               ARRAYSIZE(attribs), &enc->config),
	         "vaCreateConfig");
	return TRUE;

fail:
	enc->config = VA_INVALID_ID;
	return FALSE;
}

/* The surfaces, the context, the coded buffer and the upload image. */
static BOOL setup_stream(HEVC_VAAPI_ENC* enc)
{
	VASurfaceAttrib fmt = { .type = VASurfaceAttribPixelFormat,
		                    .flags = VA_SURFACE_ATTRIB_SETTABLE,
		                    .value = { .type = VAGenericValueTypeInteger,
		                               .value = { .i = VA_FOURCC_NV12 } } };
	VA_CHECK(enc,
	         av1_va.vaCreateSurfaces(enc->dpy, VA_RT_FORMAT_YUV420, enc->alignedWidth,
	                                 enc->alignedHeight, enc->surfaces, ARRAYSIZE(enc->surfaces),
	                                 &fmt, 1),
	         "vaCreateSurfaces");
	enc->haveSurfaces = TRUE;
	VA_CHECK(enc,
	         av1_va.vaCreateContext(enc->dpy, enc->config, (int)enc->alignedWidth,
	                                (int)enc->alignedHeight, VA_PROGRESSIVE, enc->surfaces,
	                                ARRAYSIZE(enc->surfaces), &enc->context),
	         "vaCreateContext");

	/* a picture is smaller than its samples: their size and room for the headers */
	const size_t codedSize = 3ull * enc->alignedWidth * enc->alignedHeight / 2 + 65536;
	if (codedSize > UINT32_MAX)
		goto fail;
	VA_CHECK(enc,
	         av1_va.vaCreateBuffer(enc->dpy, enc->context, VAEncCodedBufferType,
	                               (unsigned int)codedSize, 1, nullptr, &enc->coded),
	         "vaCreateBuffer(coded)");

	VAImageFormat nv12 = { .fourcc = VA_FOURCC_NV12,
		                   .byte_order = VA_LSB_FIRST,
		                   .bits_per_pixel = 12 };
	VA_CHECK(enc,
	         av1_va.vaCreateImage(enc->dpy, &nv12, (int)enc->alignedWidth, (int)enc->alignedHeight,
	                              &enc->image),
	         "vaCreateImage");
	enc->haveImage = TRUE;
	/* upload() writes whole rows of both planes */
	{
		const VAImage* img = &enc->image;
		const UINT64 yEnd = img->offsets[0] + 1ull * img->pitches[0] * enc->alignedHeight;
		const UINT64 uvEnd = img->offsets[1] + 1ull * img->pitches[1] * (enc->alignedHeight / 2);
		if ((img->num_planes < 2) || (img->pitches[0] < enc->alignedWidth) ||
		    (img->pitches[1] < enc->alignedWidth) || (yEnd > img->data_size) ||
		    (uvEnd > img->data_size))
		{
			WLog_Print(enc->log, WLOG_WARN, "VA-API: %s: an NV12 image of an unexpected layout",
			           enc->name);
			goto fail;
		}
	}
	return TRUE;

fail:
	return FALSE;
}

/* ---- BGRX to NV12 on the GPU ---- */

static BOOL has_video_proc(VADisplay dpy)
{
	const int max = av1_va.vaMaxNumEntrypoints(dpy);
	if (max <= 0)
		return FALSE;
	VAEntrypoint* eps = calloc((size_t)max, sizeof(VAEntrypoint));
	if (!eps)
		return FALSE;
	int n = 0;
	BOOL found = FALSE;
	if (av1_va.vaQueryConfigEntrypoints(dpy, VAProfileNone, eps, &n) == VA_STATUS_SUCCESS)
	{
		for (int i = 0; (i < n) && (i < max); i++)
			found = found || (eps[i] == VAEntrypointVideoProc);
	}
	free(eps);
	return found;
}

/* the driver's own description of a format (its masks), for vaCreateImage */
static BOOL find_image_format(VADisplay dpy, UINT32 fourcc, VAImageFormat* fmt)
{
	const int max = av1_va.vaMaxNumImageFormats(dpy);
	if (max <= 0)
		return FALSE;
	VAImageFormat* list = calloc((size_t)max, sizeof(VAImageFormat));
	if (!list)
		return FALSE;
	int n = 0;
	BOOL found = FALSE;
	if (av1_va.vaQueryImageFormats(dpy, list, &n) == VA_STATUS_SUCCESS)
	{
		for (int i = 0; (i < n) && (i < max) && !found; i++)
		{
			if (list[i].fourcc == fourcc)
			{
				*fmt = list[i];
				found = TRUE;
			}
		}
	}
	free(list);
	return found;
}

static BOOL vpp_failed(HEVC_VAAPI_ENC* enc, const char* what, VAStatus st)
{
	(void)_snprintf(enc->vppWhy, sizeof(enc->vppWhy), "%s: %s", what, av1_va.vaErrorStr(st));
	vpp_close(enc);
	return FALSE;
}

/* The RGB surface on memory of ours (linear, page aligned): the CPU writes the frame there and
 * the video processor reads it, one copy (with a VAImage, vaPutImage copies it a second time
 * into the driver's tiled surface). FALSE when the driver takes no user pointer. */
static BOOL create_rgb_user_surface(HEVC_VAAPI_ENC* enc)
{
	const size_t page = 4096;
	const size_t pitch = (4ull * enc->alignedWidth + 255) & ~(size_t)255;
	const size_t size = (pitch * enc->alignedHeight + page - 1) & ~(page - 1);
	if (size > UINT32_MAX)
		return FALSE;
	BYTE* buffer = winpr_aligned_calloc(size, 1, page);
	if (!buffer)
		return FALSE;
	uintptr_t address = (uintptr_t)buffer;
	VASurfaceAttribExternalBuffers ext = WINPR_C_ARRAY_INIT;
	ext.pixel_format = VA_FOURCC_BGRX;
	ext.width = enc->alignedWidth;
	ext.height = enc->alignedHeight;
	ext.data_size = (uint32_t)size;
	ext.num_planes = 1;
	ext.pitches[0] = (uint32_t)pitch;
	ext.offsets[0] = 0;
	ext.buffers = &address;
	ext.num_buffers = 1;
	VASurfaceAttrib attribs[3] = {
		{ .type = VASurfaceAttribPixelFormat,
		  .flags = VA_SURFACE_ATTRIB_SETTABLE,
		  .value = { .type = VAGenericValueTypeInteger, .value = { .i = VA_FOURCC_BGRX } } },
		{ .type = VASurfaceAttribMemoryType,
		  .flags = VA_SURFACE_ATTRIB_SETTABLE,
		  .value = { .type = VAGenericValueTypeInteger,
		             .value = { .i = VA_SURFACE_ATTRIB_MEM_TYPE_USER_PTR } } },
		{ .type = VASurfaceAttribExternalBufferDescriptor,
		  .flags = VA_SURFACE_ATTRIB_SETTABLE,
		  .value = { .type = VAGenericValueTypePointer, .value = { .p = &ext } } }
	};
	const VAStatus st =
	    av1_va.vaCreateSurfaces(enc->dpy, VA_RT_FORMAT_RGB32, enc->alignedWidth, enc->alignedHeight,
	                            &enc->rgbSurface, 1, attribs, ARRAYSIZE(attribs));
	if (st != VA_STATUS_SUCCESS)
	{
		WLog_Print(enc->log, WLOG_DEBUG,
		           "VA-API: %s takes no user pointer surface (%s): the frame through a VAImage",
		           enc->name, av1_va.vaErrorStr(st));
		winpr_aligned_free(buffer);
		return FALSE;
	}
	enc->rgbBuffer = buffer;
	enc->rgbPitch = pitch;
	return TRUE;
}

/* The video processor, when the driver has one; the encoder works without it (FALSE, the
 * reason in vppWhy). */
static BOOL setup_vpp(HEVC_VAAPI_ENC* enc)
{
	char env[8] = WINPR_C_ARRAY_INIT;
	const DWORD envLen = GetEnvironmentVariableA("FREERDP_HEVC_VAAPI_VPP", env, sizeof(env));
	if ((envLen > 0) && (envLen < sizeof(env)) && (strcmp(env, "0") == 0))
	{
		(void)_snprintf(enc->vppWhy, sizeof(enc->vppWhy), "FREERDP_HEVC_VAAPI_VPP=0");
		return FALSE;
	}
	if (!has_video_proc(enc->dpy))
	{
		(void)_snprintf(enc->vppWhy, sizeof(enc->vppWhy),
		                "the driver has no video processing (VAEntrypointVideoProc)");
		return FALSE;
	}

	VAStatus st = av1_va.vaCreateConfig(enc->dpy, VAProfileNone, VAEntrypointVideoProc, nullptr, 0,
	                                    &enc->vppConfig);
	if (st != VA_STATUS_SUCCESS)
	{
		enc->vppConfig = VA_INVALID_ID;
		return vpp_failed(enc, "vaCreateConfig(VideoProc)", st);
	}
	if ((strcmp(env, "image") == 0) || !create_rgb_user_surface(enc))
	{
		VASurfaceAttrib fmt = { .type = VASurfaceAttribPixelFormat,
			                    .flags = VA_SURFACE_ATTRIB_SETTABLE,
			                    .value = { .type = VAGenericValueTypeInteger,
			                               .value = { .i = VA_FOURCC_BGRX } } };
		st = av1_va.vaCreateSurfaces(enc->dpy, VA_RT_FORMAT_RGB32, enc->alignedWidth,
		                             enc->alignedHeight, &enc->rgbSurface, 1, &fmt, 1);
		if (st != VA_STATUS_SUCCESS)
			return vpp_failed(enc, "a BGRX surface", st);
	}
	enc->haveRgbSurface = TRUE;
	st = av1_va.vaCreateContext(enc->dpy, enc->vppConfig, (int)enc->alignedWidth,
	                            (int)enc->alignedHeight, VA_PROGRESSIVE, &enc->surfaces[0], 1,
	                            &enc->vppContext);
	if (st != VA_STATUS_SUCCESS)
	{
		enc->vppContext = VA_INVALID_ID;
		return vpp_failed(enc, "vaCreateContext(VideoProc)", st);
	}
	if (enc->rgbBuffer)
	{
		enc->vpp = TRUE;
		enc->rgbValid = FALSE;
		return TRUE;
	}
	VAImageFormat ifmt = WINPR_C_ARRAY_INIT;
	if (!find_image_format(enc->dpy, VA_FOURCC_BGRX, &ifmt))
		return vpp_failed(enc, "a BGRX image", VA_STATUS_ERROR_INVALID_IMAGE_FORMAT);
	st = av1_va.vaCreateImage(enc->dpy, &ifmt, (int)enc->alignedWidth, (int)enc->alignedHeight,
	                          &enc->rgbImage);
	if (st != VA_STATUS_SUCCESS)
		return vpp_failed(enc, "vaCreateImage(BGRX)", st);
	enc->haveRgbImage = TRUE;
	{
		const VAImage* img = &enc->rgbImage;
		const UINT64 end = img->offsets[0] + 1ull * img->pitches[0] * enc->alignedHeight;
		if ((img->num_planes < 1) || (img->pitches[0] < 4ull * enc->alignedWidth) ||
		    (end > img->data_size))
			return vpp_failed(enc, "a BGRX image of an unexpected layout",
			                  VA_STATUS_ERROR_INVALID_IMAGE_FORMAT);
	}
	enc->vpp = TRUE;
	enc->rgbValid = FALSE;
	return TRUE;
}

RECTANGLE_16 hevc_vaapi_copy_bgrx(BYTE* dst, size_t dstPitch, UINT32 alignedWidth,
                                  UINT32 alignedHeight, const BYTE* src, UINT32 srcStep,
                                  UINT32 width, UINT32 height, const RECTANGLE_16* rect)
{
	const RECTANGLE_16 none = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(dst);
	WINPR_ASSERT(src);
	WINPR_ASSERT(rect);
	if ((width == 0) || (height == 0) || (alignedWidth < width) || (alignedHeight < height) ||
	    (alignedWidth > UINT16_MAX) || (alignedHeight > UINT16_MAX))
		return none;
	const UINT32 l = MIN(rect->left, width);
	const UINT32 t = MIN(rect->top, height);
	const UINT32 r = MIN(rect->right, width);
	const UINT32 b = MIN(rect->bottom, height);
	if ((l >= r) || (t >= b))
		return none;
	/* touching the frame's edge: the padding beyond it too */
	const UINT32 outR = (r == width) ? alignedWidth : r;
	const UINT32 outB = (b == height) ? alignedHeight : b;
	for (UINT32 y = t; y < outB; y++)
	{
		const BYTE* s = &src[1ull * MIN(y, height - 1) * srcStep];
		BYTE* d = &dst[1ull * y * dstPitch];
		memcpy(&d[4ull * l], &s[4ull * l], 4ull * (r - l));
		for (UINT32 x = r; x < outR; x++)
			memcpy(&d[4ull * x], &s[4ull * (width - 1)], 4);
	}
	const RECTANGLE_16 out = { (UINT16)l, (UINT16)t, (UINT16)outR, (UINT16)outB };
	return out;
}

/* the changed part into the RGB surface through the VAImage: the CPU copies it into the image,
 * vaPutImage into the surface */
static BOOL put_through_image(HEVC_VAAPI_ENC* enc, const BYTE* src, UINT32 srcStep,
                              const RECTANGLE_16* changed)
{
	void* data = nullptr;
	VA_CHECK(enc, av1_va.vaMapBuffer(enc->dpy, enc->rgbImage.buf, &data), "vaMapBuffer(BGRX)");
	const RECTANGLE_16 put = hevc_vaapi_copy_bgrx(
	    &((BYTE*)data)[enc->rgbImage.offsets[0]], enc->rgbImage.pitches[0], enc->alignedWidth,
	    enc->alignedHeight, src, srcStep, enc->width, enc->height, changed);
	VA_CHECK(enc, av1_va.vaUnmapBuffer(enc->dpy, enc->rgbImage.buf), "vaUnmapBuffer(BGRX)");
	if (put.right > put.left)
	{
		const UINT32 x = put.left;
		const UINT32 y = put.top;
		const UINT32 w = put.right - put.left;
		const UINT32 h = put.bottom - put.top;
		const BOOL whole = (w == enc->alignedWidth) && (h == enc->alignedHeight);
		VAStatus st = VA_STATUS_ERROR_UNIMPLEMENTED;
		if (whole || !enc->putWhole)
			st = av1_va.vaPutImage(enc->dpy, enc->rgbSurface, enc->rgbImage.image_id, (int)x,
			                       (int)y, w, h, (int)x, (int)y, w, h);
		if ((st != VA_STATUS_SUCCESS) && !whole)
		{
			if (!enc->putWhole)
				WLog_Print(enc->log, WLOG_DEBUG,
				           "VA-API: %s puts no part of an image (%s): whole images from now on",
				           enc->name, av1_va.vaErrorStr(st));
			enc->putWhole = TRUE;
			st = av1_va.vaPutImage(enc->dpy, enc->rgbSurface, enc->rgbImage.image_id, 0, 0,
			                       enc->alignedWidth, enc->alignedHeight, 0, 0, enc->alignedWidth,
			                       enc->alignedHeight);
		}
		VA_CHECK(enc, st, "vaPutImage(BGRX)");
	}
	return TRUE;

fail:
	return FALSE;
}

BOOL hevc_vaapi_enc_convert(HEVC_VAAPI_ENC* enc, const BYTE* src, UINT32 srcStep,
                            const RECTANGLE_16* rect)
{
	WINPR_ASSERT(enc);
	WINPR_ASSERT(src);
	VABufferID buf = VA_INVALID_ID;
	if (!enc->vpp)
		return FALSE;

	/* what changed since the last frame, all of it when the surface doesn't hold that frame */
	const RECTANGLE_16 all = { 0, 0, (UINT16)enc->width, (UINT16)enc->height };
	const RECTANGLE_16* changed = (rect && enc->rgbValid) ? rect : &all;
	enc->rgbValid = FALSE;
	if (enc->rgbBuffer)
	{
		/* the surface is this memory: the encoder's vaSyncSurface of the last picture waited
		 * for the video processor's read of it */
		(void)hevc_vaapi_copy_bgrx(enc->rgbBuffer, enc->rgbPitch, enc->alignedWidth,
		                           enc->alignedHeight, src, srcStep, enc->width, enc->height,
		                           changed);
	}
	else if (!put_through_image(enc, src, srcStep, changed))
		goto fail;
	enc->rgbValid = TRUE;

	/* BT.709 full range, as the CPU's conversion (primitives) and the SPS's VUI */
	VARectangle region = { 0, 0, (uint16_t)enc->alignedWidth, (uint16_t)enc->alignedHeight };
	VAProcPipelineParameterBuffer pipe = WINPR_C_ARRAY_INIT;
	pipe.surface = enc->rgbSurface;
	pipe.surface_region = &region;
	pipe.surface_color_standard = VAProcColorStandardSRGB;
	pipe.output_region = &region;
	pipe.output_background_color = 0xff000000;
	pipe.output_color_standard = VAProcColorStandardBT709;
	pipe.filter_flags = VA_FRAME_PICTURE;
	pipe.input_color_properties.color_range = VA_SOURCE_RANGE_FULL;
	pipe.output_color_properties.color_range = VA_SOURCE_RANGE_FULL;
	pipe.output_color_properties.chroma_sample_location =
	    VA_CHROMA_SITING_HORIZONTAL_CENTER | VA_CHROMA_SITING_VERTICAL_CENTER;
	VA_CHECK(enc,
	         av1_va.vaCreateBuffer(enc->dpy, enc->vppContext, VAProcPipelineParameterBufferType,
	                               sizeof(pipe), 1, &pipe, &buf),
	         "vaCreateBuffer(VPP)");
	VA_CHECK(enc, av1_va.vaBeginPicture(enc->dpy, enc->vppContext, enc->surfaces[0]),
	         "vaBeginPicture(VPP)");
	{
		/* the encoder's picture reads the surface after this (the driver orders them) */
		const VAStatus st = av1_va.vaRenderPicture(enc->dpy, enc->vppContext, &buf, 1);
		const VAStatus end = av1_va.vaEndPicture(enc->dpy, enc->vppContext);
		VA_CHECK(enc, (st != VA_STATUS_SUCCESS) ? st : end, "vaRenderPicture(VPP)");
	}
	(void)av1_va.vaDestroyBuffer(enc->dpy, buf);
	return TRUE;

fail:
	if (buf != VA_INVALID_ID)
		(void)av1_va.vaDestroyBuffer(enc->dpy, buf);
	enc->rgbValid = FALSE;
	return FALSE;
}

BOOL hevc_vaapi_enc_read_input(HEVC_VAAPI_ENC* enc, BYTE* y, UINT32 yStride, BYTE* uv,
                               UINT32 uvStride)
{
	WINPR_ASSERT(enc);
	WINPR_ASSERT(y);
	WINPR_ASSERT(uv);
	void* data = nullptr;
	VA_CHECK(enc, av1_va.vaSyncSurface(enc->dpy, enc->surfaces[0]), "vaSyncSurface(input)");
	VA_CHECK(enc,
	         av1_va.vaGetImage(enc->dpy, enc->surfaces[0], 0, 0, enc->alignedWidth,
	                           enc->alignedHeight, enc->image.image_id),
	         "vaGetImage(input)");
	VA_CHECK(enc, av1_va.vaMapBuffer(enc->dpy, enc->image.buf, &data), "vaMapBuffer(image)");
	{
		const BYTE* base = data;
		for (UINT32 r = 0; r < enc->height; r++)
			memcpy(&y[1ull * r * yStride],
			       &base[enc->image.offsets[0] + 1ull * r * enc->image.pitches[0]], enc->width);
		const UINT32 cw = 2 * ((enc->width + 1) / 2);
		for (UINT32 r = 0; r < (enc->height + 1) / 2; r++)
			memcpy(&uv[1ull * r * uvStride],
			       &base[enc->image.offsets[1] + 1ull * r * enc->image.pitches[1]], cw);
	}
	VA_CHECK(enc, av1_va.vaUnmapBuffer(enc->dpy, enc->image.buf), "vaUnmapBuffer(image)");
	return TRUE;

fail:
	return FALSE;
}

const char* hevc_vaapi_enc_vpp_input(const HEVC_VAAPI_ENC* enc)
{
	WINPR_ASSERT(enc);
	if (!enc->vpp)
		return "";
	return enc->rgbBuffer ? "a user pointer surface" : "a VAImage";
}

BOOL hevc_vaapi_enc_has_vpp(const HEVC_VAAPI_ENC* enc, const char** why)
{
	WINPR_ASSERT(enc);
	if (why)
		*why = enc->vpp ? "" : enc->vppWhy;
	return enc->vpp;
}

HEVC_VAAPI_ENC* hevc_vaapi_enc_new(wLog* log, UINT32 width, UINT32 height, HEVC_VAAPI_ENC_RATE rate,
                                   UINT32 kbps, UINT32 qp, INT32 device)
{
	if ((width < 16) || (height < 16) || (width > 16384) || (height > 16384) ||
	    (rate > HEVC_VAAPI_ENC_CQP) || ((rate != HEVC_VAAPI_ENC_CQP) && (kbps == 0)) ||
	    ((rate == HEVC_VAAPI_ENC_CQP) && ((qp == 0) || (qp > 51))))
		return nullptr;
	devices();
	if (deviceCount == 0)
		return nullptr;
	HEVC_VAAPI_ENC* enc = calloc(1, sizeof(HEVC_VAAPI_ENC));
	if (!enc)
		return nullptr;
	init_closed(enc);
	enc->log = log;
	enc->width = width;
	enc->height = height;
	enc->alignedWidth = (width + HEVC_ALIGN - 1) & ~(UINT32)(HEVC_ALIGN - 1);
	enc->alignedHeight = (height + HEVC_ALIGN - 1) & ~(UINT32)(HEVC_ALIGN - 1);
	enc->rate = rate;
	enc->kbps = kbps;
	/* a rate control's start: a middle quantizer */
	enc->qp = (rate == HEVC_VAAPI_ENC_CQP) ? qp : 26;
	enc->poc = -1;
	enc->frameMs = 1000.0 / HEVC_FRAME_RATE;

	/* the devices are the render nodes with an HEVC encoder, in order (/codec-list) */
	INT32 id = 0;
	for (int i = 0; (i < AV1_VA_RENDER_COUNT) && !enc->dpy; i++)
	{
		if (open_device(enc, log, AV1_VA_RENDER_FIRST + i))
		{
			if ((device >= 0) && (id != device))
				close_device(enc);
			id++;
		}
	}
	if (!enc->dpy)
		goto fail;
	if (!configure(enc) || !setup_stream(enc) || !write_param_sets(enc))
		goto fail;
	(void)setup_vpp(enc);
	return enc;

fail:
	hevc_vaapi_enc_free(enc);
	return nullptr;
}

/* I420 into the NV12 input surface, the edges repeated out to the surface size */
static BOOL upload(HEVC_VAAPI_ENC* enc, const BYTE* const planes[3], const UINT32 strides[3])
{
	void* data = nullptr;
	VA_CHECK(enc, av1_va.vaMapBuffer(enc->dpy, enc->image.buf, &data), "vaMapBuffer(image)");
	{
		BYTE* base = data;
		const UINT32 w = enc->width;
		const UINT32 h = enc->height;
		const UINT32 sw = enc->alignedWidth;
		const UINT32 sh = enc->alignedHeight;
		BYTE* y = &base[enc->image.offsets[0]];
		const size_t yPitch = enc->image.pitches[0];
		for (UINT32 r = 0; r < sh; r++)
		{
			BYTE* dst = &y[r * yPitch];
			if (r < h)
			{
				const BYTE* src = &planes[0][1ull * r * strides[0]];
				memcpy(dst, src, w);
				memset(&dst[w], src[w - 1], sw - w);
			}
			else
				memcpy(dst, &y[(h - 1) * yPitch], sw);
		}

		const UINT32 cw = (w + 1) / 2;
		const UINT32 ch = (h + 1) / 2;
		BYTE* uv = &base[enc->image.offsets[1]];
		const size_t uvPitch = enc->image.pitches[1];
		for (UINT32 r = 0; r < sh / 2; r++)
		{
			BYTE* dst = &uv[r * uvPitch];
			if (r < ch)
			{
				const BYTE* u = &planes[1][1ull * r * strides[1]];
				const BYTE* v = &planes[2][1ull * r * strides[2]];
				for (UINT32 c = 0; c < sw / 2; c++)
				{
					const UINT32 s = (c < cw) ? c : cw - 1;
					dst[2 * c] = u[s];
					dst[2 * c + 1] = v[s];
				}
			}
			else
				memcpy(dst, &uv[(ch - 1) * uvPitch], sw);
		}
	}
	VA_CHECK(enc, av1_va.vaUnmapBuffer(enc->dpy, enc->image.buf), "vaUnmapBuffer(image)");
	VA_CHECK(enc,
	         av1_va.vaPutImage(enc->dpy, enc->surfaces[0], enc->image.image_id, 0, 0,
	                           enc->alignedWidth, enc->alignedHeight, 0, 0, enc->alignedWidth,
	                           enc->alignedHeight),
	         "vaPutImage");
	return TRUE;

fail:
	return FALSE;
}

typedef struct
{
	VABufferID ids[16];
	unsigned count;
} HEVC_BUFFERS;

static BOOL add_buffer(HEVC_VAAPI_ENC* enc, HEVC_BUFFERS* bufs, VABufferType type, size_t size,
                       const void* data)
{
	if ((bufs->count >= ARRAYSIZE(bufs->ids)) || (size > UINT32_MAX))
		return FALSE;
	VA_CHECK(enc,
	         av1_va.vaCreateBuffer(enc->dpy, enc->context, type, (unsigned int)size, 1,
	                               WINPR_CAST_CONST_PTR_AWAY(data, void*), &bufs->ids[bufs->count]),
	         "vaCreateBuffer");
	bufs->count++;
	return TRUE;

fail:
	return FALSE;
}

static BOOL add_packed(HEVC_VAAPI_ENC* enc, HEVC_BUFFERS* bufs, UINT32 type, const HEVC_BITS* b)
{
	const VAEncPackedHeaderParameterBuffer param = { .type = type,
		                                             .bit_length = (UINT32)b->bits,
		                                             .has_emulation_bytes = 1 };
	return add_buffer(enc, bufs, VAEncPackedHeaderParameterBufferType, sizeof(param), &param) &&
	       add_buffer(enc, bufs, VAEncPackedHeaderDataBufferType, b->bits / 8, b->buf);
}

static BOOL add_misc(HEVC_VAAPI_ENC* enc, HEVC_BUFFERS* bufs, VAEncMiscParameterType type,
                     const void* data, size_t size)
{
	BYTE buf[sizeof(VAEncMiscParameterBuffer) + 256] = WINPR_C_ARRAY_INIT;
	if (size > 256)
		return FALSE;
	VAEncMiscParameterBuffer* misc = (VAEncMiscParameterBuffer*)buf;
	misc->type = type;
	memcpy(misc->data, data, size);
	return add_buffer(enc, bufs, VAEncMiscParameterBufferType,
	                  sizeof(VAEncMiscParameterBuffer) + size, buf);
}

/* The rate control: the bit rate at an IDR picture; the frame rate when the frames' real one
 * moves off it by more than 5 % (frames come on damage: an encoder gives a frame its bits from
 * the frame rate). */
static BOOL add_rate(HEVC_VAAPI_ENC* enc, HEVC_BUFFERS* bufs, BOOL idr, UINT32 durationMs)
{
	if (enc->rate == HEVC_VAAPI_ENC_CQP)
		return TRUE;
	if (durationMs > 0)
		enc->frameMs += (durationMs - enc->frameMs) / 8.0; /* about the last 8 frames */
	double fps = 1000.0 / enc->frameMs;
	if (fps < 1.0)
		fps = 1.0;
	if (fps > 240.0)
		fps = 240.0;
	const UINT32 fps10 = (UINT32)(fps * 10.0 + 0.5);
	const BOOL rateMoved = (enc->sentFps10 == 0) || (fps10 * 100 < enc->sentFps10 * 95) ||
	                       (fps10 * 100 > enc->sentFps10 * 105);
	const UINT32 bps = enc->kbps * 1000u;

	if (idr)
	{
		/* VBR: kbps is the target, a third more the peak */
		VAEncMiscParameterRateControl rc = WINPR_C_ARRAY_INIT;
		rc.bits_per_second = (enc->rate == HEVC_VAAPI_ENC_VBR) ? bps / 3u * 4u : bps;
		rc.target_percentage = (enc->rate == HEVC_VAAPI_ENC_VBR) ? 75 : 100;
		rc.window_size = 1000;
		rc.initial_qp = enc->qp;
		VAEncMiscParameterHRD hrd = { .initial_buffer_fullness = rc.bits_per_second / 2,
			                          .buffer_size = rc.bits_per_second };
		if (!add_misc(enc, bufs, VAEncMiscParameterTypeRateControl, &rc, sizeof(rc)) ||
		    !add_misc(enc, bufs, VAEncMiscParameterTypeHRD, &hrd, sizeof(hrd)))
			return FALSE;
	}
	if (idr || rateMoved)
	{
		/* the numerator in the low 16 bits, the denominator in the high ones */
		VAEncMiscParameterFrameRate fr = { .framerate = fps10 | (10u << 16) };
		if (!add_misc(enc, bufs, VAEncMiscParameterTypeFrameRate, &fr, sizeof(fr)))
			return FALSE;
		if (enc->sentFps10 != 0)
			WLog_Print(enc->log, WLOG_DEBUG, "VA-API: %s at %.1f fps (was %.1f)", enc->name,
			           fps10 / 10.0, enc->sentFps10 / 10.0);
		enc->sentFps10 = fps10;
	}
	return TRUE;
}

static void fill_sequence(const HEVC_VAAPI_ENC* enc, VAEncSequenceParameterBufferHEVC* seq)
{
	memset(seq, 0, sizeof(*seq));
	seq->general_profile_idc = 1;
	seq->general_level_idc = enc->level;
	seq->general_tier_flag = 0;
	seq->intra_period = HEVC_GOP; /* one IDR picture, at the start */
	seq->intra_idr_period = HEVC_GOP;
	seq->ip_period = 1;
	if (enc->rate != HEVC_VAAPI_ENC_CQP)
		seq->bits_per_second = enc->kbps * 1000u;
	seq->pic_width_in_luma_samples = (uint16_t)enc->alignedWidth;
	seq->pic_height_in_luma_samples = (uint16_t)enc->alignedHeight;
	seq->seq_fields.bits.chroma_format_idc = 1;
	seq->seq_fields.bits.amp_enabled_flag = 1;
	seq->seq_fields.bits.low_delay_seq = 1;
	seq->log2_min_luma_coding_block_size_minus3 = 0;
	seq->log2_diff_max_min_luma_coding_block_size = 2;
	seq->log2_min_transform_block_size_minus2 = 0;
	seq->log2_diff_max_min_transform_block_size = 3;
	seq->max_transform_hierarchy_depth_inter = 3;
	seq->max_transform_hierarchy_depth_intra = 3;
	seq->vui_parameters_present_flag = 1;
}

static void invalid_picture(VAPictureHEVC* pic)
{
	pic->picture_id = VA_INVALID_SURFACE;
	pic->pic_order_cnt = 0;
	pic->flags = VA_PICTURE_HEVC_INVALID;
}

static BOOL out_append(HEVC_VAAPI_ENC* enc, const void* data, size_t size)
{
	if (enc->outSize + size > enc->outCapacity)
	{
		const size_t capacity = MAX(enc->outSize + size, enc->outCapacity * 2);
		BYTE* out = realloc(enc->out, capacity);
		if (!out)
			return FALSE;
		enc->out = out;
		enc->outCapacity = capacity;
	}
	memcpy(&enc->out[enc->outSize], data, size);
	enc->outSize += size;
	return TRUE;
}

/* The coded picture, as the driver wrote it: the packed headers, then the slice data. */
static BOOL collect(HEVC_VAAPI_ENC* enc)
{
	enc->outSize = 0;
	void* data = nullptr;
	VA_CHECK(enc, av1_va.vaMapBuffer(enc->dpy, enc->coded, &data), "vaMapBuffer(coded)");
	{
		BOOL ok = TRUE;
		for (const VACodedBufferSegment* seg = data; seg && ok; seg = seg->next)
		{
			if (seg->status & VA_CODED_BUF_STATUS_SLICE_OVERFLOW_MASK)
			{
				WLog_Print(enc->log, WLOG_WARN, "VA-API: %s: the picture overflowed its buffer",
				           enc->name);
				ok = FALSE;
			}
			else if ((seg->size > 0) && !out_append(enc, seg->buf, seg->size))
				ok = FALSE;
		}
		(void)av1_va.vaUnmapBuffer(enc->dpy, enc->coded);
		if (!ok)
			return FALSE;
	}
	/* an Annex B stream starts with a start code */
	if ((enc->outSize < 4) || (enc->out[0] != 0) || (enc->out[1] != 0) ||
	    ((enc->out[2] != 1) && ((enc->out[2] != 0) || (enc->out[3] != 1))))
	{
		WLog_Print(enc->log, WLOG_WARN, "VA-API: %s: %" PRIuz " bytes of no HEVC access unit",
		           enc->name, enc->outSize);
		return FALSE;
	}
	return TRUE;

fail:
	return FALSE;
}

static void destroy_buffers(HEVC_VAAPI_ENC* enc, HEVC_BUFFERS* bufs)
{
	for (unsigned i = 0; i < bufs->count; i++)
		(void)av1_va.vaDestroyBuffer(enc->dpy, bufs->ids[i]);
	bufs->count = 0;
}

/* the picture in the input surface (surfaces[0]) */
static INT32 encode_input(HEVC_VAAPI_ENC* enc, UINT32 durationMs, BOOL key, const BYTE** ppData,
                          UINT32* pSize)
{
	const BOOL idr = key || (enc->poc < 0) || (enc->poc >= HEVC_POC_RESTART);
	const INT32 poc = idr ? 0 : enc->poc + 1;
	const int recon = idr ? 0 : (enc->last ^ 1);

	UINT32 sliceType = HEVC_SLICE_I;
	if (!idr)
		sliceType = enc->gpb ? HEVC_SLICE_B : HEVC_SLICE_P;

	VAEncPictureParameterBufferHEVC pic = WINPR_C_ARRAY_INIT;
	pic.decoded_curr_pic.picture_id = enc->surfaces[1 + recon];
	pic.decoded_curr_pic.pic_order_cnt = poc;
	pic.decoded_curr_pic.flags = 0;
	for (size_t i = 0; i < ARRAYSIZE(pic.reference_frames); i++)
		invalid_picture(&pic.reference_frames[i]);
	if (!idr)
	{
		pic.reference_frames[0].picture_id = enc->surfaces[1 + enc->last];
		pic.reference_frames[0].pic_order_cnt = enc->poc;
		pic.reference_frames[0].flags = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
	}
	pic.coded_buf = enc->coded;
	pic.collocated_ref_pic_index = 0xff; /* no temporal MV prediction */
	pic.pic_init_qp = (uint8_t)enc->qp;
	pic.diff_cu_qp_delta_depth = 0;
	pic.nal_unit_type = idr ? HEVC_NAL_IDR_W_RADL : HEVC_NAL_TRAIL_R;
	pic.pic_fields.bits.idr_pic_flag = idr ? 1 : 0;
	pic.pic_fields.bits.coding_type = idr ? 1 : 2;
	pic.pic_fields.bits.reference_pic_flag = 1;
	pic.pic_fields.bits.cu_qp_delta_enabled_flag = cu_qp_delta(enc) ? 1 : 0;
	pic.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag = 1;

	VAEncSliceParameterBufferHEVC slice = WINPR_C_ARRAY_INIT;
	const UINT32 ctbCols = (enc->alignedWidth + 31) / 32;
	const UINT32 ctbRows = (enc->alignedHeight + 31) / 32;
	slice.slice_segment_address = 0;
	slice.num_ctu_in_slice = ctbCols * ctbRows;
	slice.slice_type = (uint8_t)sliceType;
	slice.slice_pic_parameter_set_id = 0;
	for (size_t i = 0; i < ARRAYSIZE(slice.ref_pic_list0); i++)
	{
		invalid_picture(&slice.ref_pic_list0[i]);
		invalid_picture(&slice.ref_pic_list1[i]);
	}
	if (!idr)
	{
		slice.ref_pic_list0[0] = pic.reference_frames[0];
		if (sliceType == HEVC_SLICE_B)
			slice.ref_pic_list1[0] = pic.reference_frames[0];
	}
	slice.max_num_merge_cand = 5;
	slice.slice_qp_delta = 0; /* the PPS's init_qp is the picture's */
	slice.slice_fields.bits.last_slice_of_pic_flag = 1;

	HEVC_BITS sliceHdr = WINPR_C_ARRAY_INIT;
	if (!write_slice_header(enc, idr, sliceType, poc, slice.slice_qp_delta, &sliceHdr))
		return -2;

	HEVC_BUFFERS bufs = WINPR_C_ARRAY_INIT;
	INT32 rc = -3;
	if (idr)
	{
		VAEncSequenceParameterBufferHEVC seq = WINPR_C_ARRAY_INIT;
		fill_sequence(enc, &seq);
		if (!add_buffer(enc, &bufs, VAEncSequenceParameterBufferType, sizeof(seq), &seq))
			goto out;
	}
	if (!add_rate(enc, &bufs, idr, durationMs))
		goto out;
	if (!add_buffer(enc, &bufs, VAEncPictureParameterBufferType, sizeof(pic), &pic))
		goto out;
	if (idr && !add_packed(enc, &bufs, VAEncPackedHeaderSequence, &enc->paramSets))
		goto out;
	if (!add_packed(enc, &bufs, VAEncPackedHeaderSlice, &sliceHdr) ||
	    !add_buffer(enc, &bufs, VAEncSliceParameterBufferType, sizeof(slice), &slice))
		goto out;

	rc = -4;
	VA_CHECK(enc, av1_va.vaBeginPicture(enc->dpy, enc->context, enc->surfaces[0]),
	         "vaBeginPicture");
	{
		const VAStatus st =
		    av1_va.vaRenderPicture(enc->dpy, enc->context, bufs.ids, (int)bufs.count);
		const VAStatus end = av1_va.vaEndPicture(enc->dpy, enc->context);
		if ((st != VA_STATUS_SUCCESS) || (end != VA_STATUS_SUCCESS))
		{
			WLog_Print(enc->log, WLOG_WARN, "VA-API: vaRenderPicture / vaEndPicture on %s: %s",
			           enc->name, av1_va.vaErrorStr((st != VA_STATUS_SUCCESS) ? st : end));
			goto out;
		}
	}
	rc = -5;
	VA_CHECK(enc, av1_va.vaSyncSurface(enc->dpy, enc->surfaces[0]), "vaSyncSurface");
	rc = -6;
	if (!collect(enc) || (enc->outSize > UINT32_MAX))
		goto out;

	enc->last = recon;
	enc->poc = poc;
	*ppData = enc->out;
	*pSize = (UINT32)enc->outSize;
	rc = 1;
	goto out;

fail:
out:
	destroy_buffers(enc, &bufs);
	return rc;
}

INT32 hevc_vaapi_enc_encode(HEVC_VAAPI_ENC* enc, const BYTE* const planes[3],
                            const UINT32 strides[3], UINT32 durationMs, BOOL key,
                            const BYTE** ppData, UINT32* pSize)
{
	WINPR_ASSERT(enc);
	WINPR_ASSERT(planes);
	WINPR_ASSERT(strides);
	WINPR_ASSERT(ppData);
	WINPR_ASSERT(pSize);
	*ppData = nullptr;
	*pSize = 0;

	/* the RGB surface misses this frame: the next one through it is copied whole */
	enc->rgbValid = FALSE;
	if (!upload(enc, planes, strides))
		return -1;
	return encode_input(enc, durationMs, key, ppData, pSize);
}

INT32 hevc_vaapi_enc_encode_bgrx(HEVC_VAAPI_ENC* enc, const BYTE* src, UINT32 srcStep,
                                 const RECTANGLE_16* rect, UINT32 durationMs, BOOL key,
                                 const BYTE** ppData, UINT32* pSize)
{
	WINPR_ASSERT(enc);
	WINPR_ASSERT(src);
	WINPR_ASSERT(ppData);
	WINPR_ASSERT(pSize);
	*ppData = nullptr;
	*pSize = 0;

	if (!hevc_vaapi_enc_convert(enc, src, srcStep, rect))
		return -1;
	return encode_input(enc, durationMs, key, ppData, pSize);
}
