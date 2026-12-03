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

#ifndef FREERDP_LIB_CODEC_HEVC_VAAPI_ENC_H
#define FREERDP_LIB_CODEC_HEVC_VAAPI_ENC_H

#include <winpr/wtypes.h>
#include <winpr/wlog.h>

/** A GPU's HEVC encoder through VA-API (Intel through intel-media, AMD through Mesa): HEVC Main,
 * 8 bit 4:2:0 in, an Annex B access unit out, one per frame. One IDR picture (with the VPS, SPS
 * and PPS) starts the stream; every other picture is a P picture that refers to the one before
 * it (low delay, nothing held back). The parameter sets and the slice headers are written here
 * (packed headers), the slice data by the driver: the SPS's VUI says BT.709 full range, as
 * Kvazaar's and x265's do (the YUV conversions in libfreerdp/primitives). libva is loaded at run
 * time. */
typedef struct S_HEVC_VAAPI_ENC HEVC_VAAPI_ENC;

/** The render nodes with an HEVC Main encoder (the devices), in /dev/dri order: their names in
 * @p names. @return how many there are, at most @p max */
size_t hevc_vaapi_enc_list(char names[][256], size_t max);

/** Why there is no device, for the log ("no libva.so.2 / libva-drm.so.2", "/dev/dri/renderD128:
 * Permission denied", ...), "" when there is one. The answer is the first call's, kept for the
 * process. */
const char* hevc_vaapi_enc_unavailable(void);

typedef enum
{
	HEVC_VAAPI_ENC_CBR, /**< constant bit rate, kbps */
	HEVC_VAAPI_ENC_VBR, /**< variable bit rate around kbps */
	HEVC_VAAPI_ENC_CQP  /**< constant quantizer: QP, 1 to 51 */
} HEVC_VAAPI_ENC_RATE;

/** @param device an id of hevc_vaapi_enc_list(), < 0: the first
 *  @return the encoder, or nullptr when there is no such device or it refuses this size or rate
 *          (the reason is logged at INFO on @p log) */
HEVC_VAAPI_ENC* hevc_vaapi_enc_new(wLog* log, UINT32 width, UINT32 height, HEVC_VAAPI_ENC_RATE rate,
                                   UINT32 kbps, UINT32 qp, INT32 device);

void hevc_vaapi_enc_free(HEVC_VAAPI_ENC* enc);

/** The device's name (UTF-8): "<vendor> (/dev/dri/renderDNNN)". */
const char* hevc_vaapi_enc_name(const HEVC_VAAPI_ENC* enc);

/** Encode one frame (I420), shown @p durationMs after the last one (0: unknown); @p key starts
 * the stream again with an IDR picture.
 *
 * @return 1 and @p ppData / @p pSize set (valid until the next call) for an access unit,
 *         or < 0 when the encoder failed: it is then of no further use. */
INT32 hevc_vaapi_enc_encode(HEVC_VAAPI_ENC* enc, const BYTE* const planes[3],
                            const UINT32 strides[3], UINT32 durationMs, BOOL key,
                            const BYTE** ppData, UINT32* pSize);

#endif /* FREERDP_LIB_CODEC_HEVC_VAAPI_ENC_H */
