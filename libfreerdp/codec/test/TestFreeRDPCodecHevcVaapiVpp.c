/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC on the GPU through VA-API: BGRX to NV12 on the GPU (video processing)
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

/* 1. Everywhere: the copy of the changed part of a frame into the encoder's padded picture
 *    (hevc_vaapi_copy_bgrx): what it writes, the edges it repeats, what it leaves.
 * 2. On a machine with a VA-API HEVC encoder and video processing: the GPU's NV12 against the
 *    CPU's I420 (primitives, BT.709 full range) for a whole frame and after a partial update,
 *    then a few frames encoded from BGRX (VPS, SPS, PPS, IDR, then TRAIL_R). Without one the
 *    test says so and passes. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/environment.h>
#include <winpr/wtypes.h>
#include <winpr/wlog.h>

#include <freerdp/codec/color.h>
#include <freerdp/primitives.h>

#include "../hevc_vaapi_enc.h"

#define FILL 0xA5

static BOOL rect_is(const RECTANGLE_16* r, UINT16 l, UINT16 t, UINT16 ri, UINT16 b)
{
	if ((r->left == l) && (r->top == t) && (r->right == ri) && (r->bottom == b))
		return TRUE;
	(void)fprintf(stderr, "rectangle %u,%u-%u,%u, expected %u,%u-%u,%u\n", r->left, r->top,
	              r->right, r->bottom, l, t, ri, b);
	return FALSE;
}

/* the pixel the copy must have written at (x, y), or nullptr where it must not have */
static const BYTE* expected(const BYTE* src, UINT32 step, UINT32 w, UINT32 h,
                            const RECTANGLE_16* out, UINT32 x, UINT32 y)
{
	if ((x < out->left) || (x >= out->right) || (y < out->top) || (y >= out->bottom))
		return nullptr;
	return &src[1ull * MIN(y, h - 1) * step + 4ull * MIN(x, w - 1)];
}

static BOOL check_copy(const RECTANGLE_16* rect, UINT16 l, UINT16 t, UINT16 r, UINT16 b)
{
	const UINT32 w = 37;
	const UINT32 h = 21;
	const UINT32 aw = 48;
	const UINT32 ah = 32;
	const UINT32 step = 4 * w + 12;
	const size_t pitch = 4ull * aw + 64;
	BYTE src[(4 * 37 + 12) * 21] = WINPR_C_ARRAY_INIT;
	BYTE dst[(4 * 48 + 64) * 32] = WINPR_C_ARRAY_INIT;
	for (size_t i = 0; i < sizeof(src); i++)
		src[i] = (BYTE)(i * 7 + i / 13);
	memset(dst, FILL, sizeof(dst));

	const RECTANGLE_16 out = hevc_vaapi_copy_bgrx(dst, pitch, aw, ah, src, step, w, h, rect);
	if (!rect_is(&out, l, t, r, b))
		return FALSE;
	for (UINT32 y = 0; y < ah; y++)
	{
		for (UINT32 x = 0; x < aw; x++)
		{
			const BYTE* d = &dst[y * pitch + 4ull * x];
			const BYTE* e = expected(src, step, w, h, &out, x, y);
			const BYTE fill[4] = { FILL, FILL, FILL, FILL };
			if (memcmp(d, e ? e : fill, 4) != 0)
			{
				(void)fprintf(stderr, "copy of %u,%u-%u,%u: pixel %" PRIu32 ",%" PRIu32 " %s\n",
				              rect->left, rect->top, rect->right, rect->bottom, x, y,
				              e ? "not copied" : "written");
				return FALSE;
			}
		}
	}
	return TRUE;
}

static BOOL test_copy(void)
{
	const RECTANGLE_16 all = { 0, 0, 37, 21 };
	const RECTANGLE_16 inside = { 5, 3, 10, 7 };
	const RECTANGLE_16 right = { 30, 2, 37, 5 };
	const RECTANGLE_16 bottom = { 4, 18, 9, 21 };
	const RECTANGLE_16 beyond = { 30, 15, 100, 100 };
	const RECTANGLE_16 empty = { 9, 9, 9, 12 };
	const RECTANGLE_16 outside = { 40, 0, 45, 10 };
	return check_copy(&all, 0, 0, 48, 32) && check_copy(&inside, 5, 3, 10, 7) &&
	       check_copy(&right, 30, 2, 48, 5) && check_copy(&bottom, 4, 18, 9, 32) &&
	       check_copy(&beyond, 30, 15, 48, 32) && check_copy(&empty, 0, 0, 0, 0) &&
	       check_copy(&outside, 0, 0, 0, 0);
}

/* a frame with smooth gradients, flat colour fields and a few sharp edges; @p shift moves a
 * box so that a second frame differs in one part only */
static void draw(BYTE* bgrx, UINT32 step, UINT32 w, UINT32 h, UINT32 shift)
{
	static const BYTE bars[8][3] = { { 255, 255, 255 }, { 0, 255, 255 }, { 255, 255, 0 },
		                             { 0, 255, 0 },     { 255, 0, 255 }, { 0, 0, 255 },
		                             { 255, 0, 0 },     { 16, 16, 16 } };
	for (UINT32 y = 0; y < h; y++)
	{
		for (UINT32 x = 0; x < w; x++)
		{
			BYTE* p = &bgrx[1ull * y * step + 4ull * x];
			if (y < h / 3)
			{
				p[0] = (BYTE)((x * 255) / w);
				p[1] = (BYTE)((y * 255) / h);
				p[2] = (BYTE)(255 - (x * 255) / w);
			}
			else if (y < 2 * h / 3)
				memcpy(p, bars[(x * 8) / w], 3);
			else
				p[0] = p[1] = p[2] = (BYTE)((x * 255) / w);
			p[3] = 0;
		}
	}
	for (UINT32 y = 40; y < 140; y++)
	{
		for (UINT32 x = 200 + shift; x < 360 + shift; x++)
		{
			BYTE* p = &bgrx[1ull * y * step + 4ull * x];
			p[0] = 30;
			p[1] = 200;
			p[2] = (BYTE)(100 + x % 50);
		}
	}
}

typedef struct
{
	UINT32 maxY;
	UINT32 maxUV;
	double meanY;
	double meanUV;
} DIFF;

/* the GPU's NV12 against the CPU's I420 */
static DIFF compare(const BYTE* y, const BYTE* uv, UINT32 uvStride, BYTE* const cpu[3],
                    const UINT32 cpuStride[3], UINT32 w, UINT32 h)
{
	DIFF d = { 0 };
	UINT64 sumY = 0;
	UINT64 sumUV = 0;
	for (UINT32 r = 0; r < h; r++)
	{
		for (UINT32 c = 0; c < w; c++)
		{
			const UINT32 e =
			    (UINT32)abs((int)y[1ull * r * w + c] - (int)cpu[0][1ull * r * cpuStride[0] + c]);
			d.maxY = MAX(d.maxY, e);
			sumY += e;
		}
	}
	const UINT32 cw = (w + 1) / 2;
	const UINT32 ch = (h + 1) / 2;
	for (UINT32 r = 0; r < ch; r++)
	{
		for (UINT32 c = 0; c < cw; c++)
		{
			const BYTE* g = &uv[1ull * r * uvStride + 2ull * c];
			const UINT32 eu = (UINT32)abs((int)g[0] - (int)cpu[1][1ull * r * cpuStride[1] + c]);
			const UINT32 ev = (UINT32)abs((int)g[1] - (int)cpu[2][1ull * r * cpuStride[2] + c]);
			d.maxUV = MAX(d.maxUV, MAX(eu, ev));
			sumUV += eu + ev;
		}
	}
	d.meanY = (double)sumY / (1.0 * w * h);
	d.meanUV = (double)sumUV / (2.0 * cw * ch);
	return d;
}

/* the limits: rounding, and some room for a driver whose chroma filter differs from the CPU's
 * mean of four on a sharp edge (intel-media iHD 26.2 on HD Graphics 500: 1 and 1, means 0.19
 * and 0.11). Limited range or another matrix is off by far more (Y 16 and up). */
#define MAX_Y 2
#define MEAN_Y 0.5
#define MAX_UV 8
#define MEAN_UV 0.5

static BOOL check_frame(HEVC_VAAPI_ENC* enc, const BYTE* bgrx, UINT32 step, UINT32 w, UINT32 h,
                        const RECTANGLE_16* rect, const char* what)
{
	BOOL rc = FALSE;
	const UINT32 uvStride = 2 * ((w + 1) / 2);
	BYTE* y = calloc(w, h);
	BYTE* uv = calloc(uvStride, (h + 1) / 2);
	const UINT32 cpuStride[3] = { w, (w + 1) / 2, (w + 1) / 2 };
	BYTE* cpu[3] = { calloc(w, h), calloc(cpuStride[1], (h + 1) / 2),
		             calloc(cpuStride[2], (h + 1) / 2) };
	if (!y || !uv || !cpu[0] || !cpu[1] || !cpu[2])
		goto fail;
	if (!hevc_vaapi_enc_convert(enc, bgrx, step, rect) ||
	    !hevc_vaapi_enc_read_input(enc, y, w, uv, uvStride))
	{
		(void)fprintf(stderr, "%s: the GPU's conversion failed\n", what);
		goto fail;
	}
	const prim_size_t roi = { w, h };
	if (primitives_get()->RGBToYUV420_8u_P3AC4R(bgrx, PIXEL_FORMAT_BGRX32, step, cpu, cpuStride,
	                                            &roi) != PRIMITIVES_SUCCESS)
		goto fail;
	const DIFF d = compare(y, uv, uvStride, cpu, cpuStride, w, h);
	(void)printf("%s: GPU vs CPU: Y max %" PRIu32 " mean %.3f, CbCr max %" PRIu32 " mean %.3f\n",
	             what, d.maxY, d.meanY, d.maxUV, d.meanUV);
	rc = (d.maxY <= MAX_Y) && (d.meanY <= MEAN_Y) && (d.maxUV <= MAX_UV) && (d.meanUV <= MEAN_UV);
	if (!rc)
		(void)fprintf(stderr,
		              "%s: beyond Y %d/%.1f, CbCr %d/%.1f (limited range or another "
		              "matrix?)\n",
		              what, MAX_Y, MEAN_Y, MAX_UV, MEAN_UV);

fail:
	free(y);
	free(uv);
	for (size_t i = 0; i < 3; i++)
		free(cpu[i]);
	return rc;
}

/* the NAL unit types of an Annex B access unit, in order, at most @p max */
static size_t nal_types(const BYTE* data, UINT32 size, BYTE* types, size_t max)
{
	size_t n = 0;
	for (UINT32 i = 0; (i + 3 < size) && (n < max); i++)
	{
		if ((data[i] == 0) && (data[i + 1] == 0) && (data[i + 2] == 1))
		{
			types[n++] = (data[i + 3] >> 1) & 0x3f;
			i += 3;
		}
	}
	return n;
}

static int test_gpu(const char* how)
{
	(void)printf("-- the frame through %s\n", how);
	/* neither size a multiple of 16: the padding is the GPU's to convert too */
	const UINT32 w = 1366;
	const UINT32 h = 766;
	const UINT32 step = 4 * w + 64;
	wLog* log = WLog_Get("com.freerdp.codec.test");
	HEVC_VAAPI_ENC* enc = hevc_vaapi_enc_new(log, w, h, HEVC_VAAPI_ENC_CQP, 0, 22, -1);
	if (!enc)
	{
		(void)printf("no VA-API HEVC encoder (%s): the GPU part skipped\n",
		             hevc_vaapi_enc_unavailable());
		return 0;
	}
	int rc = -1;
	BYTE* bgrx = calloc(step, h);
	const char* why = nullptr;
	if (!bgrx)
		goto fail;
	if (!hevc_vaapi_enc_has_vpp(enc, &why))
	{
		(void)printf("%s: no video processing (%s): the GPU part skipped\n",
		             hevc_vaapi_enc_name(enc), why);
		rc = 0;
		goto fail;
	}
	(void)printf("%s: video processing, the frame through %s\n", hevc_vaapi_enc_name(enc),
	             hevc_vaapi_enc_vpp_input(enc));

	draw(bgrx, step, w, h, 0);
	if (!check_frame(enc, bgrx, step, w, h, nullptr, "whole frame"))
		goto fail;
	/* the box moves: only its old and new place change, only they are given */
	draw(bgrx, step, w, h, 300);
	const RECTANGLE_16 moved = { 192, 32, 672, 144 };
	if (!check_frame(enc, bgrx, step, w, h, &moved, "partial update"))
		goto fail;

	for (UINT32 f = 0; f < 5; f++)
	{
		draw(bgrx, step, w, h, 300 + 8 * f);
		const RECTANGLE_16 rect = { 0, 32, (UINT16)w, 144 };
		const BYTE* data = nullptr;
		UINT32 size = 0;
		if (hevc_vaapi_enc_encode_bgrx(enc, bgrx, step, &rect, 33, FALSE, &data, &size) < 0)
		{
			(void)fprintf(stderr, "frame %" PRIu32 ": encode failed\n", f);
			goto fail;
		}
		BYTE types[8] = { 0 };
		const size_t n = nal_types(data, size, types, ARRAYSIZE(types));
		const BOOL ok = (f == 0) ? ((n == 4) && (types[0] == 32) && (types[1] == 33) &&
		                            (types[2] == 34) && (types[3] == 19))
		                         : ((n == 1) && (types[0] == 1));
		if (!ok)
		{
			(void)fprintf(stderr, "frame %" PRIu32 ": %" PRIuz " NAL units, the first %u\n", f, n,
			              n ? types[0] : 0xffu);
			goto fail;
		}
	}
	(void)printf("5 frames encoded from BGRX\n");
	rc = 0;

fail:
	free(bgrx);
	hevc_vaapi_enc_free(enc);
	return rc;
}

int TestFreeRDPCodecHevcVaapiVpp(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	if (!test_copy())
		return -1;
	(void)printf("copy of the changed part: ok\n");
	/* the way the driver takes first (a user pointer surface where it can), then the VAImage */
	if (test_gpu("the first way the driver takes") != 0)
		return -1;
	if (!SetEnvironmentVariableA("FREERDP_HEVC_VAAPI_VPP", "image"))
		return -1;
	const int rc = test_gpu("a VAImage");
	(void)SetEnvironmentVariableA("FREERDP_HEVC_VAAPI_VPP", nullptr);
	return rc;
}
