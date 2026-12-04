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

#include <freerdp/api.h>
#include <freerdp/types.h>

/** A GPU's HEVC encoder through VA-API (Intel through intel-media, AMD through Mesa): HEVC Main,
 * 8 bit 4:2:0 in, an Annex B access unit out, one per frame. One IDR picture (with the VPS, SPS
 * and PPS) starts the stream; every other picture is a P picture that refers to the one before
 * it (low delay, nothing held back). The parameter sets and the slice headers are written here
 * (packed headers), the slice data by the driver: the SPS's VUI says BT.709 full range, as
 * Kvazaar's and x265's do (the YUV conversions in libfreerdp/primitives). libva is loaded at run
 * time.
 *
 * A frame comes in either as I420 the CPU converted (hevc_vaapi_enc_encode) or as BGRX
 * (hevc_vaapi_enc_encode_bgrx), which the GPU's video processor (VPP) converts to NV12, BT.709
 * full range like the CPU: the CPU then only copies the part that changed. That needs the
 * driver's VAEntrypointVideoProc; hevc_vaapi_enc_has_vpp() says whether this encoder has it,
 * and why not. The frame reaches the GPU through a user pointer surface (one copy of the part
 * that changed) or, when the driver takes none, through a VAImage (two). In the environment
 * FREERDP_HEVC_VAAPI_VPP=0 turns VPP off and =image takes the VAImage (to compare, to test). */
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

/** Whether BGRX frames are converted on the GPU (hevc_vaapi_enc_encode_bgrx() works); FALSE with
 * the reason in @p why (the driver has no video processing, ...), "" otherwise. */
BOOL hevc_vaapi_enc_has_vpp(const HEVC_VAAPI_ENC* enc, const char** why);

/** How the frame reaches the GPU: "a user pointer surface", "a VAImage" ("" without VPP). */
const char* hevc_vaapi_enc_vpp_input(const HEVC_VAAPI_ENC* enc);

/** Encode one frame of BGRX or BGRA pixels (the 4th byte is ignored) of the encoder's size,
 * converted to NV12 on the GPU. @p rect is the part that changed since the last frame this
 * function was given (nullptr: all of it); the rest must be as it was. The first frame, and the
 * first after hevc_vaapi_enc_encode(), is copied whole anyway.
 *
 * @return as hevc_vaapi_enc_encode(); < 0 also when there is no VPP (hevc_vaapi_enc_has_vpp). */
INT32 hevc_vaapi_enc_encode_bgrx(HEVC_VAAPI_ENC* enc, const BYTE* src, UINT32 srcStep,
                                 const RECTANGLE_16* rect, UINT32 durationMs, BOOL key,
                                 const BYTE** ppData, UINT32* pSize);

/* for the tests */

/** Copy @p rect of a 32-bit frame of @p width x @p height into @p dst, a picture of
 * @p alignedWidth x @p alignedHeight: where @p rect reaches the frame's right or bottom edge,
 * the columns and rows beyond it are copies of the last ones (the padding the encoder codes).
 * @return the rectangle of @p dst written, empty when @p rect is */
FREERDP_LOCAL RECTANGLE_16 hevc_vaapi_copy_bgrx(BYTE* dst, size_t dstPitch, UINT32 alignedWidth,
                                                UINT32 alignedHeight, const BYTE* src,
                                                UINT32 srcStep, UINT32 width, UINT32 height,
                                                const RECTANGLE_16* rect);

/** The GPU's conversion of a BGRX frame into the input surface, without encoding it. */
FREERDP_LOCAL BOOL hevc_vaapi_enc_convert(HEVC_VAAPI_ENC* enc, const BYTE* src, UINT32 srcStep,
                                          const RECTANGLE_16* rect);

/** The input surface read back: width x height luma samples into @p y, the interleaved CbCr
 * rows (NV12) into @p uv. */
FREERDP_LOCAL BOOL hevc_vaapi_enc_read_input(HEVC_VAAPI_ENC* enc, BYTE* y, UINT32 yStride, BYTE* uv,
                                             UINT32 uvStride);

#endif /* FREERDP_LIB_CODEC_HEVC_VAAPI_ENC_H */
