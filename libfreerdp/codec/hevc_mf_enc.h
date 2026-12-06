/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC 4:2:0 8-bit encoding with a Media Foundation hardware encoder (Windows)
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

#ifndef FREERDP_LIB_CODEC_HEVC_MF_ENC_H
#define FREERDP_LIB_CODEC_HEVC_MF_ENC_H

#include <winpr/wtypes.h>
#include <winpr/wlog.h>

/** A GPU's HEVC or H.264 encoder behind Media Foundation's vendor-neutral interface (an
 * asynchronous hardware encoder MFT: "NVIDIA HEVC Encoder MFT", "NVIDIA H.264 Encoder MFT",
 * Intel's and AMD's): HEVC Main or H.264 High, 8 bit 4:2:0 in, an Annex B access unit out, one
 * per frame, nothing held back (low latency, no B pictures). The first picture is an IDR picture,
 * and every IDR picture carries the parameter sets (HEVC: VPS, SPS, PPS; H.264: SPS, PPS) in band
 * (taken from the output type when the encoder keeps them there). mfplat.dll is loaded at run
 * time. */
typedef struct S_HEVC_MF_ENC HEVC_MF_ENC;

/** The codec: the MFT's output subtype (the file began with HEVC, hence its name) */
typedef enum
{
	HEVC_MF_ENC_HEVC,
	HEVC_MF_ENC_H264
} HEVC_MF_ENC_CODEC;

/** The hardware encoder MFTs of @p codec (the devices), in Media Foundation's order: their names
 * in @p names. @return how many there are, at most @p max */
size_t hevc_mf_enc_list(HEVC_MF_ENC_CODEC codec, char names[][256], size_t max);

/** Why there is no device for @p codec, for the log ("no mfplat.dll ...", "no hardware HEVC
 * encoder MFT ..."), "" when there is one. The answer is the first call's, kept for the process. */
const char* hevc_mf_enc_unavailable(HEVC_MF_ENC_CODEC codec);

typedef enum
{
	HEVC_MF_ENC_VBR, /**< a low delay variable bit rate around kbps */
	HEVC_MF_ENC_CQP  /**< constant quantizer: QP, 1 to 51 */
} HEVC_MF_ENC_RATE;

/** @param i444 HEVC only: Main 4:4:4 from full resolution planes (AYUV into the MFT), else
 *         4:2:0 (NV12); an MFT without AYUV input refuses it
 *  @param device an id of hevc_mf_enc_list() for @p codec, < 0: the first
 *  @return the encoder, or nullptr when there is no such device or it refuses this size or rate
 *          (the reason is logged on @p log) */
HEVC_MF_ENC* hevc_mf_enc_new(wLog* log, HEVC_MF_ENC_CODEC codec, BOOL i444, UINT32 width,
                             UINT32 height, HEVC_MF_ENC_RATE rate, UINT32 kbps, UINT32 qp,
                             INT32 device);

void hevc_mf_enc_free(HEVC_MF_ENC* enc);

/** The encoder's name (UTF-8): the MFT's friendly name. */
const char* hevc_mf_enc_name(const HEVC_MF_ENC* enc);

/** Encode one frame (I420; I444 for a 4:4:4 encoder), shown @p durationMs after the last one (0:
 * unknown); @p key asks for an IDR picture.
 *
 * @return 1 and @p ppData / @p pSize set (valid until the next call) for an access unit,
 *         or < 0 when the encoder failed: it is then of no further use. */
INT32 hevc_mf_enc_encode(HEVC_MF_ENC* enc, const BYTE* const planes[3], const UINT32 strides[3],
                         UINT32 durationMs, BOOL key, const BYTE** ppData, UINT32* pSize);

#endif /* FREERDP_LIB_CODEC_HEVC_MF_ENC_H */
