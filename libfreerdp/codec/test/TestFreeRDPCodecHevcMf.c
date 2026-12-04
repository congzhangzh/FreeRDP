/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC 8-bit on the GPU on Windows (D3D12VA, Media Foundation): the stream it makes, and a probe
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

/* Without arguments: a machine with a hardware HEVC encoder (D3D12VA, else Media Foundation)
 * encodes 30 frames of a desktop-like picture through the public HEVC API, 4:2:0 then 4:4:4, and
 * the stream must start with the VPS, SPS, PPS and an IDR picture, then no other key picture, one
 * access unit per frame; a machine without one (for 4:4:4: a GPU without Main 4:4:4, D3D12VA only)
 * says so and passes that form.
 *
 * With arguments it is a probe (whichever encoder the context picks: FREERDP_HEVC_D3D12=off makes
 * it Media Foundation's, both that and FREERDP_HEVC_MF=off Kvazaar's):
 *   TestFreeRDPCodec TestFreeRDPCodecHevcMf <out.hevc> <frames> <width> <height>
 *     [qp|vbr:<kbps>][@444] [<src.bgra> <frames of it>]
 * (@444: HEVC 4:4:4, e.g. 22@444)
 * writes the stream, and the first frames' pixels, and prints the encoder, the frame rate and the
 * process's CPU time. The same probe as TestFreeRDPCodecHevcVaapi (Linux). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include <winpr/wtypes.h>

#include <freerdp/codec/color.h>
#include <freerdp/codec/h264.h>
#include <freerdp/codec/hevc.h>

/* A desktop: a gradient, rows of "text" (short dark bars), and a window that moves and whose
 * content changes, so every frame has a region that changed and most of it stays. */
static void draw(BYTE* bgra, UINT32 w, UINT32 h, UINT32 frame)
{
	for (UINT32 y = 0; y < h; y++)
	{
		BYTE* row = &bgra[4ull * w * y];
		for (UINT32 x = 0; x < w; x++)
		{
			BYTE* p = &row[4ull * x];
			p[0] = (BYTE)(160 + (x * 60) / w);
			p[1] = (BYTE)(110 + (y * 80) / h);
			p[2] = (BYTE)(40 + ((x + y) * 40) / (w + h));
			p[3] = 0xff;
			/* text: 8 px lines, bars of 2 to 9 px, in a column on the left */
			if ((x < w / 2) && ((y % 16) < 9) && ((y % 16) > 1))
			{
				const UINT32 glyph = (x / 7) * 2654435761u ^ (y / 16) * 40503u;
				if (((x % 7) < 5) && ((glyph >> 7) % 5 != 0) && (((glyph >> (x % 7)) & 1) != 0))
					p[0] = p[1] = p[2] = 20;
			}
		}
	}
	const UINT32 ww = MIN(w / 3, 480);
	const UINT32 wh = MIN(h / 3, 320);
	const UINT32 wx = (frame * 7) % (w - ww);
	const UINT32 wy = h / 2 - wh / 2 + (UINT32)((frame * 3) % (h / 4));
	for (UINT32 y = 0; y < wh; y++)
	{
		BYTE* row = &bgra[4ull * w * (wy + y) + 4ull * wx];
		for (UINT32 x = 0; x < ww; x++)
		{
			BYTE* p = &row[4ull * x];
			const BOOL title = (y < 24);
			p[0] = title ? 200 : (BYTE)(255 - ((x + frame) % 64));
			p[1] = title ? 120 : (BYTE)(250 - ((y + 2 * frame) % 48));
			p[2] = title ? 40 : 250;
			if (!title && ((y % 20) == 10) && ((x + frame) % 13 < 9))
				p[0] = p[1] = p[2] = 0;
		}
	}
}

static double now_s(void)
{
	LARGE_INTEGER f = { 0 };
	LARGE_INTEGER c = { 0 };
	(void)QueryPerformanceFrequency(&f);
	(void)QueryPerformanceCounter(&c);
	return (double)c.QuadPart / (double)f.QuadPart;
}

/* the process's user + kernel time (the encoder's threads too, the GPU's work not) */
static double cpu_s(void)
{
	FILETIME created = { 0 };
	FILETIME exited = { 0 };
	FILETIME kernel = { 0 };
	FILETIME user = { 0 };
	if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
		return 0.0;
	const UINT64 k = ((UINT64)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
	const UINT64 u = ((UINT64)user.dwHighDateTime << 32) | user.dwLowDateTime;
	return (double)(k + u) / 1e7;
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

static BOOL is_rate(const char* arg, BOOL* vbr, UINT32* value)
{
	if (strncmp(arg, "vbr:", 4) == 0)
	{
		*vbr = TRUE;
		*value = (UINT32)strtoul(&arg[4], nullptr, 10) * 1000u;
		return *value > 0;
	}
	*vbr = FALSE;
	*value = (UINT32)strtoul(arg, nullptr, 10);
	return (*value > 0) && (*value <= 51);
}

static int run(int argc, char* argv[], BOOL i444)
{
	const BOOL probe = (argc >= 5);
	const char* outPath = probe ? argv[1] : nullptr;
	const UINT32 frames = probe ? (UINT32)strtoul(argv[2], nullptr, 10) : 30;
	const UINT32 w = probe ? (UINT32)strtoul(argv[3], nullptr, 10) : 1280;
	const UINT32 h = probe ? (UINT32)strtoul(argv[4], nullptr, 10) : 720;
	BOOL vbr = FALSE;
	UINT32 rate = 22;
	if ((argc >= 6) && !is_rate(argv[5], &vbr, &rate))
	{
		(void)fprintf(stderr, "rate: a QP (1 to 51) or vbr:<kbps>, not %s\n", argv[5]);
		return -1;
	}
	const char* form = i444 ? "4:4:4" : "4:2:0";
	const char* srcPath = (argc >= 8) ? argv[6] : nullptr;
	const UINT32 srcFrames = (argc >= 8) ? (UINT32)strtoul(argv[7], nullptr, 10) : 0;
	if ((frames == 0) || (w < 64) || (h < 64) || (w > 8192) || (h > 8192))
	{
		(void)fprintf(stderr, "frames > 0, 64 <= width, height <= 8192\n");
		return -1;
	}

	int rc = -1;
	FILE* out = nullptr;
	FILE* src = nullptr;
	BYTE* bgra = calloc(4ull * w, h);
	FREERDP_HEVC_CONTEXT* hevc = freerdp_hevc_context_new(TRUE);
	if (!bgra || !hevc)
		goto fail;
	if (!freerdp_hevc_context_set_option(hevc, FREERDP_HEVC_CONTEXT_OPTION_PROFILE, i444 ? 1 : 0) ||
	    !freerdp_hevc_context_reset(hevc, w, h) ||
	    !freerdp_hevc_context_set_option(hevc, FREERDP_HEVC_CONTEXT_OPTION_RATECONTROL,
	                                     vbr ? FREERDP_HEVC_VBR : FREERDP_HEVC_Q) ||
	    !freerdp_hevc_context_set_option(
	        hevc, vbr ? FREERDP_HEVC_CONTEXT_OPTION_BITRATE : FREERDP_HEVC_CONTEXT_OPTION_QP, rate))
	{
		(void)fprintf(stderr, "no HEVC %s encoder\n", form);
		goto fail;
	}

	FREERDP_ENCODE_INFO info = { 0 };
	if (!freerdp_hevc_context_get_encode_info(hevc, &info) || !info.backend)
		goto fail;
	const BOOL mf = (info.hardware == FREERDP_DECODE_HARDWARE_YES);
	(void)printf("encoder: %s (%s), HEVC %s\n", info.backend,
	             (info.hardware == FREERDP_DECODE_HARDWARE_YES) ? "hardware" : "software", form);
	if (!probe && !mf)
	{
		/* nothing to test here: the log said why at INFO */
		(void)printf("no hardware HEVC %s encoder on this machine: skipped\n", form);
		rc = 0;
		goto fail;
	}
	if (outPath && !(out = fopen(outPath, "wb")))
		goto fail;
	if (srcPath && !(src = fopen(srcPath, "wb")))
		goto fail;

	UINT64 bytes = 0;
	double encodeS = 0;
	const double cpu0 = cpu_s();
	const double t0 = now_s();
	for (UINT32 f = 0; f < frames; f++)
	{
		draw(bgra, w, h, f);
		if (src && (f < srcFrames) && (fwrite(bgra, 4ull * w, h, src) != h))
			goto fail;
		const RECTANGLE_16 rect = { 0, 0, (UINT16)w, (UINT16)h };
		RDPGFX_H264_METABLOCK meta = { 0 };
		BYTE* data = nullptr;
		UINT32 size = 0;
		const double e0 = now_s();
		const INT32 status = freerdp_hevc_compress(hevc, bgra, PIXEL_FORMAT_BGRA32, 4 * w, w, h,
		                                           &rect, &data, &size, &meta);
		encodeS += now_s() - e0;
		free_h264_metablock(&meta);
		if ((status < 0) || !data || (size == 0))
		{
			(void)fprintf(stderr, "frame %" PRIu32 ": compress %" PRId32 "\n", f, status);
			goto fail;
		}
		bytes += size;
		if (out && (fwrite(data, 1, size, out) != size))
			goto fail;
		if (mf)
		{
			/* the GPU's encoder may add an access unit delimiter (35) or SEI (39, 40) */
			BYTE types[16] = { 0 };
			const size_t n = nal_types(data, size, types, ARRAYSIZE(types));
			BOOL vps = FALSE;
			BOOL sps = FALSE;
			BOOL pps = FALSE;
			size_t irap = 0;
			size_t slices = 0;
			for (size_t x = 0; x < n; x++)
			{
				vps |= (types[x] == 32);
				sps |= (types[x] == 33);
				pps |= (types[x] == 34);
				if ((types[x] >= 16) && (types[x] <= 21))
					irap++;
				if (types[x] <= 21)
					slices++;
			}
			const BOOL ok = (f == 0) ? (vps && sps && pps && (irap > 0) && (irap == slices))
			                         : ((irap == 0) && (slices > 0));
			if (!ok)
			{
				(void)fprintf(stderr,
				              "frame %" PRIu32 ": %" PRIuz " NAL units, the first %u, %" PRIuz
				              " IRAP of %" PRIuz " slices\n",
				              f, n, n ? types[0] : 0xffu, irap, slices);
				goto fail;
			}
		}
	}
	const double wall = now_s() - t0;
	const double cpu = cpu_s() - cpu0;
	if (!freerdp_hevc_context_get_encode_info(hevc, &info) || !info.backend)
		goto fail;
	(void)printf("encoder after: %s (%s), %" PRIu64 " frames\n", info.backend,
	             (info.hardware == FREERDP_DECODE_HARDWARE_YES) ? "hardware" : "software",
	             info.frames);
	(void)printf("%" PRIu32 "x%" PRIu32 ", %" PRIu32 " frames, %s %" PRIu32 ": %.1f fps "
	             "(encode %.2f ms/frame incl. RGB->YUV), CPU %.2f ms/frame (%.0f %% of one core), "
	             "%.1f KiB/frame\n",
	             w, h, frames, vbr ? "bit/s" : "QP", rate, frames / wall, 1000.0 * encodeS / frames,
	             1000.0 * cpu / frames, 100.0 * cpu / wall, bytes / 1024.0 / frames);
	rc = 0;

fail:
	if (out)
		(void)fclose(out);
	if (src)
		(void)fclose(src);
	freerdp_hevc_context_free(hevc);
	free(bgra);
	return rc;
}

int TestFreeRDPCodecHevcMf(int argc, char* argv[])
{
	if (argc >= 5)
		return run(argc, argv, (argc >= 6) && (strstr(argv[5], "@444") != nullptr));
	if (run(argc, argv, FALSE) != 0)
		return -1;
	return run(argc, argv, TRUE);
}
